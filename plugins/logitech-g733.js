// Source: docs/protocols/logitech-g733-hidpp20.md, written from OpenRGB
// (GPL-2.0-or-later, read only), HeadsetControl (GPL-3.0, read only),
// libratbag (MIT, read only), the public USB captures attached to OpenRGB
// issue #1235 by GitLab user martinklaus, and the owner's sysfs descriptors.
// Original clean-room implementation for Omaneon; no code copied.

const VENDOR_ID = 0x046d;
const PRODUCT_ID = 0x0ab5;
const INTERFACE_NUMBER = 3;

const REPORT_ID = 0x11;
const REPORT_LENGTH = 20;
// Interface 3 interrupt IN endpoint 0x83 uses 32-byte packets (notes section 3).
const READ_LENGTH = 32;
const DEVICE_INDEX = 0xff;
const SOFTWARE_ID = 0x0a;
const ERROR_MARKER = 0xff;

const ROOT_FEATURE_INDEX = 0x00;
const FEATURE_DEVICE_INFO = 0x0003;
const FEATURE_DEVICE_NAME = 0x0005;
const FEATURE_COLOR_LED_EFFECTS = 0x8070;

const LIGHTING_FN_GET_INFO = 0;
const LIGHTING_FN_GET_ZONE_INFO = 1;
const LIGHTING_FN_GET_ZONE_EFFECT_INFO = 2;
const LIGHTING_FN_SET_ZONE_EFFECT = 3;
const LIGHTING_FN_SET_SW_CONTROL = 8;

const EXPECTED_MODEL_ID = 0x0ab5;
const EXPECTED_DEVICE_TYPE = 8; // Headset
const EXPECTED_DEVICE_NAME = "G733 Gaming Headset";
const EXPECTED_ZONE_COUNT = 2;
const EXTENDED_CAP_ZONE_EFFECTS = 0x0001;
const EXPECTED_ZONE_LOCATIONS = [0x0002, 0x0001]; // As reported: zone 0 "logo", zone 1 "primary"
const EFFECT_ID_FIXED_COLOR = 0x0001;
// G HUB sends 0x02 at B[9] (P[5]) for fixed-color writes (notes section 6).
const FIXED_COLOR_TRANSITION_NO_FADE = 0x02;
// Persistence at B[16] (P[12]) must stay volatile so nothing is written to flash.
const PERSISTENCE_VOLATILE = 0x00;

// Round trips take ~45-86 ms (notes section 4). 250 ms leaves comfortable wireless margin
// while keeping two requests well inside the 1000 ms lifecycle watchdog budget.
const REQUEST_TIMEOUT_MS = 250;
const MAX_REQUESTS_PER_CALL = 2;
// Rewrite both zones at least once every 50 Render calls so everything is refreshed
// well inside the host's 100-call settle run even if the headset silently drops a color.
const FULL_REWRITE_INTERVAL_RENDERS = 50;

// Serves both the running idle refresh cadence and the absent-headset poll interval:
// 2 seconds bounds USB traffic while the headset is switched off, yet detects power-on
// and idle power-off promptly.
const REFRESH_INTERVAL_MS = 2000;
// Small tolerance below RefreshInterval so wall-clock jitter never skips a worker refresh.
const PRESENCE_CHECK_MIN_MS = REFRESH_INTERVAL_MS - 100;

const STEP_PROTOCOL_VERSION = 0;
const STEP_FEATURE_DEVICE_INFO = 1;
const STEP_DEVICE_INFO = 2;
const STEP_FEATURE_DEVICE_NAME = 3;
const STEP_DEVICE_TYPE = 4;
const STEP_DEVICE_NAME_COUNT = 5;
const STEP_DEVICE_NAME = 6;
const STEP_FEATURE_LIGHTING = 7;
const STEP_LIGHTING_INFO = 8;
const STEP_ZONE_INFO = 9;
const STEP_ZONE_EFFECT_INFO = 10;
const STEP_READY = 11;

export function Name() { return "Logitech G733"; }
export function Publisher() { return "Omaneon"; }
export function Type() { return "hid"; }
export function VendorId() { return VENDOR_ID; }
export function ProductId() { return PRODUCT_ID; }
export function Size() { return [1, 2]; }
export function RefreshInterval() { return REFRESH_INTERVAL_MS; }

// Keep LED order identical to protocol zone order (notes section 6):
// zone 0 reports location "logo" but lights the bottom of the strips; zone 1 is the top.
export function LedNames() { return ["Bottom", "Top"]; }
export function LedPositions() { return [[0, 1], [0, 0]]; }

let validated = false;
let attempted = false;
let failed = false;
let stopped = false;
let absent = false;

let nextPing = 0x39;
let lastQueryAt = 0;

let gateStep = STEP_PROTOCOL_VERSION;
let protocolMajor = 0;
let protocolMinor = 0;
let deviceInfoIndex = 0;
let deviceNameIndex = 0;
let lightingIndex = 0;
let nameOffset = 0;
let zoneCursor = 0;
let effectCursor = 0;
let zoneEffectCounts = [0, 0];
// Looked-up fixed-color effect index per zone (setZoneEffect takes index, not effect ID).
let fixedEffectIndices = [-1, -1];
let swControlAcquired = false;
let lastAckColors = [null, null];
let rendersSinceFullRewrite = 0;

function resetGate() {
    gateStep = STEP_PROTOCOL_VERSION;
    protocolMajor = 0;
    protocolMinor = 0;
    deviceInfoIndex = 0;
    deviceNameIndex = 0;
    lightingIndex = 0;
    nameOffset = 0;
    zoneCursor = 0;
    effectCursor = 0;
    zoneEffectCounts = [0, 0];
    fixedEffectIndices = [-1, -1];
    swControlAcquired = false;
    lastAckColors = [null, null];
    rendersSinceFullRewrite = 0;
}

function markAbsent() {
    resetGate();
    absent = true;
    lastQueryAt = 0;
    device.setAbsent(true);
}

function readU16BE(bytes, offset) {
    return ((bytes[offset] & 0xff) << 8) | (bytes[offset + 1] & 0xff);
}

function sendRequest(featureIndex, fn, params) {
    const packet = new Uint8Array(REPORT_LENGTH);
    const feat = featureIndex & 0xff;
    const fnSwId = ((fn & 0x0f) << 4) | SOFTWARE_ID;
    packet[0] = REPORT_ID;
    packet[1] = DEVICE_INDEX;
    packet[2] = feat;
    packet[3] = fnSwId;
    if (params) {
        for (let i = 0; i < params.length && i < REPORT_LENGTH - 4; ++i) {
            packet[4 + i] = params[i] & 0xff;
        }
    }
    if (device.write(packet, REPORT_LENGTH) !== REPORT_LENGTH) {
        throw new Error("Logitech G733 short HID++ report write");
    }

    // Bound waiting strictly by the request deadline so bursts of unrelated reports
    // (volume, mute, battery or other software IDs) never masquerade as headset absence.
    const started = Date.now();
    while (true) {
        const elapsed = Date.now() - started;
        if (elapsed < 0 || elapsed >= REQUEST_TIMEOUT_MS) {
            return null;
        }
        const remaining = REQUEST_TIMEOUT_MS - elapsed;
        const report = device.read(READ_LENGTH, remaining);
        if (report.length === 0) {
            // HidrawTransport waits up to remaining ms; an empty return means timeout.
            return null;
        }
        if (report[0] !== REPORT_ID) {
            // Skip consumer, telephony (volume/mute) and collection-4 reports on interface 3.
            continue;
        }
        // Check HID++ 2.0 error replies before software-ID-0 filtering because an error
        // for feature index 0x00 (root) carries 0x00 in B[3].
        if (report.length >= 6 && report[1] === DEVICE_INDEX && report[2] === ERROR_MARKER
            && report[3] === feat && report[4] === fnSwId) {
            return null;
        }
        if (report.length >= 4 && report[2] !== ERROR_MARKER && (report[3] & 0x0f) === 0) {
            // Skip unsolicited HID++ notifications (battery, lighting events).
            continue;
        }
        if (report.length >= 4 && report[1] === DEVICE_INDEX
            && report[2] === feat && report[3] === fnSwId) {
            if (report.length !== REPORT_LENGTH) {
                throw new Error("Logitech G733 unexpected HID++ report length");
            }
            return report;
        }
        // Skip reports addressed to other software IDs or mismatched requests.
    }
}

function queryProtocolVersion() {
    const ping = nextPing;
    nextPing = nextPing >= 0xfe ? 0x01 : nextPing + 1;
    const reply = sendRequest(ROOT_FEATURE_INDEX, 1, [0x00, 0x00, ping]);
    if (reply === null) {
        return null;
    }
    if (reply[6] !== ping || reply[4] < 2) {
        throw new Error("Logitech G733 unsupported HID++ protocol version");
    }
    return { major: reply[4], minor: reply[5] };
}

function queryFeatureIndex(featureId) {
    const reply = sendRequest(ROOT_FEATURE_INDEX, 0, [(featureId >> 8) & 0xff, featureId & 0xff]);
    if (reply === null) {
        return null;
    }
    const index = reply[4];
    // Root answers missing features with index 0; 0xFF is reserved for error replies.
    if (index === 0 || index === ERROR_MARKER) {
        throw new Error("Logitech G733 missing required HID++ feature");
    }
    return index;
}

// The receiver itself answers root, device-info and name queries while the headset is
// off (notes section 4), so only a lighting query proves that the headset is there.
function queryHeadsetPresent(featureIndex) {
    return sendRequest(featureIndex, LIGHTING_FN_GET_INFO) !== null;
}

function runGateStep() {
    switch (gateStep) {
    case STEP_PROTOCOL_VERSION: {
        const version = queryProtocolVersion();
        if (version === null) {
            markAbsent();
            return false;
        }
        protocolMajor = version.major;
        protocolMinor = version.minor;
        gateStep = STEP_FEATURE_DEVICE_INFO;
        break;
    }
    case STEP_FEATURE_DEVICE_INFO: {
        const index = queryFeatureIndex(FEATURE_DEVICE_INFO);
        if (index === null) {
            markAbsent();
            return false;
        }
        deviceInfoIndex = index;
        gateStep = STEP_DEVICE_INFO;
        break;
    }
    case STEP_DEVICE_INFO: {
        const reply = sendRequest(deviceInfoIndex, 0);
        if (reply === null) {
            markAbsent();
            return false;
        }
        // Never log P[1..4] (unit ID) or raw getDeviceInfo bytes.
        if (readU16BE(reply, 11) !== EXPECTED_MODEL_ID) {
            throw new Error("Logitech G733 unexpected device model ID");
        }
        gateStep = STEP_FEATURE_DEVICE_NAME;
        break;
    }
    case STEP_FEATURE_DEVICE_NAME: {
        const index = queryFeatureIndex(FEATURE_DEVICE_NAME);
        if (index === null) {
            markAbsent();
            return false;
        }
        deviceNameIndex = index;
        gateStep = STEP_DEVICE_TYPE;
        break;
    }
    case STEP_DEVICE_TYPE: {
        const reply = sendRequest(deviceNameIndex, 2);
        if (reply === null) {
            markAbsent();
            return false;
        }
        if (reply[4] !== EXPECTED_DEVICE_TYPE) {
            throw new Error("Logitech G733 unexpected HID++ device type");
        }
        gateStep = STEP_DEVICE_NAME_COUNT;
        break;
    }
    case STEP_DEVICE_NAME_COUNT: {
        const reply = sendRequest(deviceNameIndex, 0);
        if (reply === null) {
            markAbsent();
            return false;
        }
        if (reply[4] !== EXPECTED_DEVICE_NAME.length) {
            throw new Error("Logitech G733 unexpected device name length");
        }
        nameOffset = 0;
        gateStep = STEP_DEVICE_NAME;
        break;
    }
    case STEP_DEVICE_NAME: {
        const reply = sendRequest(deviceNameIndex, 1, [nameOffset]);
        if (reply === null) {
            markAbsent();
            return false;
        }
        const chunkLength = Math.min(REPORT_LENGTH - 4, EXPECTED_DEVICE_NAME.length - nameOffset);
        for (let i = 0; i < chunkLength; ++i) {
            if (reply[4 + i] !== EXPECTED_DEVICE_NAME.charCodeAt(nameOffset + i)) {
                throw new Error("Logitech G733 unexpected device name");
            }
        }
        nameOffset += chunkLength;
        if (nameOffset >= EXPECTED_DEVICE_NAME.length) {
            gateStep = STEP_FEATURE_LIGHTING;
        }
        break;
    }
    case STEP_FEATURE_LIGHTING: {
        const index = queryFeatureIndex(FEATURE_COLOR_LED_EFFECTS);
        if (index === null) {
            markAbsent();
            return false;
        }
        lightingIndex = index;
        gateStep = STEP_LIGHTING_INFO;
        break;
    }
    case STEP_LIGHTING_INFO: {
        const reply = sendRequest(lightingIndex, LIGHTING_FN_GET_INFO);
        if (reply === null) {
            markAbsent();
            return false;
        }
        const zoneCount = reply[4];
        const extendedCaps = readU16BE(reply, 7);
        if (zoneCount !== EXPECTED_ZONE_COUNT || (extendedCaps & EXTENDED_CAP_ZONE_EFFECTS) === 0) {
            throw new Error("Logitech G733 unsupported lighting zone capabilities");
        }
        zoneCursor = 0;
        gateStep = STEP_ZONE_INFO;
        break;
    }
    case STEP_ZONE_INFO: {
        const reply = sendRequest(lightingIndex, LIGHTING_FN_GET_ZONE_INFO, [zoneCursor]);
        if (reply === null) {
            markAbsent();
            return false;
        }
        const location = readU16BE(reply, 5);
        const effectCount = reply[7];
        if (reply[4] !== zoneCursor || location !== EXPECTED_ZONE_LOCATIONS[zoneCursor]
            || effectCount === 0) {
            throw new Error("Logitech G733 unexpected lighting zone layout");
        }
        zoneEffectCounts[zoneCursor] = effectCount;
        zoneCursor += 1;
        if (zoneCursor >= EXPECTED_ZONE_COUNT) {
            zoneCursor = 0;
            effectCursor = 0;
            gateStep = STEP_ZONE_EFFECT_INFO;
        }
        break;
    }
    case STEP_ZONE_EFFECT_INFO: {
        const reply = sendRequest(lightingIndex, LIGHTING_FN_GET_ZONE_EFFECT_INFO, [zoneCursor, effectCursor]);
        if (reply === null) {
            markAbsent();
            return false;
        }
        if (reply[4] !== zoneCursor || reply[5] !== effectCursor) {
            throw new Error("Logitech G733 unexpected zone effect reply");
        }
        const effectId = readU16BE(reply, 6);
        if (effectId === EFFECT_ID_FIXED_COLOR) {
            fixedEffectIndices[zoneCursor] = effectCursor;
            zoneCursor += 1;
            effectCursor = 0;
            if (zoneCursor >= EXPECTED_ZONE_COUNT) {
                gateStep = STEP_READY;
                device.log("Logitech G733 identified (HID++ " + protocolMajor + "." + protocolMinor + ")");
            }
        } else {
            effectCursor += 1;
            if (effectCursor >= zoneEffectCounts[zoneCursor]) {
                throw new Error("Logitech G733 zone lacks fixed-color effect");
            }
        }
        break;
    }
    default:
        return true;
    }
    lastQueryAt = Date.now();
    return true;
}

function acquireSwControl() {
    // Notes section 7: request software ownership with P[1]=0x00 and require an exact echo.
    const reply = sendRequest(lightingIndex, LIGHTING_FN_SET_SW_CONTROL, [0x01, 0x00]);
    if (reply === null) {
        markAbsent();
        return false;
    }
    if (reply[4] !== 0x01 || reply[5] !== 0x00) {
        throw new Error("Logitech G733 software control rejected");
    }
    swControlAcquired = true;
    lastAckColors = [null, null];
    rendersSinceFullRewrite = 0;
    lastQueryAt = Date.now();
    return true;
}

function zoneColorMatches(zone, r, g, b) {
    const ack = lastAckColors[zone];
    return ack !== null && ack[0] === r && ack[1] === g && ack[2] === b;
}

function writeZoneColor(zone, r, g, b) {
    // Notes section 6: P[0]=zone, P[1]=fixed effect index, P[2..4]=R,G,B,
    // P[5] (B[9])=0x02, P[12] (B[16])=0x00 (volatile persistence only).
    const params = [
        zone & 0xff,
        fixedEffectIndices[zone] & 0xff,
        r & 0xff,
        g & 0xff,
        b & 0xff,
        FIXED_COLOR_TRANSITION_NO_FADE,
        0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
        PERSISTENCE_VOLATILE,
        0x00, 0x00, 0x00
    ];
    const reply = sendRequest(lightingIndex, LIGHTING_FN_SET_ZONE_EFFECT, params);
    if (reply === null) {
        markAbsent();
        return false;
    }
    lastAckColors[zone] = [r & 0xff, g & 0xff, b & 0xff];
    lastQueryAt = Date.now();
    return true;
}

export function Validate(endpoint) {
    // Only the 046d:0ab5 receiver's HID interface 3 is supported; 0afe and 0b1f stay refused.
    validated = Boolean(endpoint)
        && endpoint.vendorId === VENDOR_ID
        && endpoint.productId === PRODUCT_ID
        && endpoint.interface === INTERFACE_NUMBER;
    return validated;
}

export function Initialize() {
    if (!validated || attempted || stopped) {
        throw new Error("Logitech G733 session cannot initialize");
    }
    // Latch before I/O so an initialization error cannot allow a second session.
    attempted = true;
    resetGate();
    absent = false;
    try {
        for (let count = 0; count < MAX_REQUESTS_PER_CALL && gateStep < STEP_READY; ++count) {
            if (!runGateStep()) {
                return;
            }
        }
    } catch (error) {
        failed = true;
        resetGate();
        throw error;
    }
}

export function Render() {
    if (!validated || !attempted || failed || stopped) {
        return;
    }
    try {
        if (absent) {
            // While absent, look the lighting feature up again and query it, two gate
            // queries per poll, until the headset answers.
            const index = queryFeatureIndex(FEATURE_COLOR_LED_EFFECTS);
            if (index === null || !queryHeadsetPresent(index)) {
                return;
            }
            // Headset answered: report present and run the full gate again from the start.
            resetGate();
            absent = false;
            lastQueryAt = Date.now();
            device.setAbsent(false);
            return;
        }

        let requestsUsed = 0;

        if (gateStep < STEP_READY) {
            while (requestsUsed < MAX_REQUESTS_PER_CALL && gateStep < STEP_READY) {
                if (!runGateStep()) {
                    return;
                }
                requestsUsed += 1;
            }
            if (gateStep < STEP_READY) {
                return;
            }
        }

        if (!swControlAcquired) {
            if (requestsUsed >= MAX_REQUESTS_PER_CALL) {
                return;
            }
            if (!acquireSwControl()) {
                return;
            }
            requestsUsed += 1;
        }

        rendersSinceFullRewrite += 1;
        if (rendersSinceFullRewrite >= FULL_REWRITE_INTERVAL_RENDERS) {
            lastAckColors = [null, null];
            rendersSinceFullRewrite = 0;
        }

        if (requestsUsed < MAX_REQUESTS_PER_CALL) {
            const colors = device.colors();
            if (colors.length !== EXPECTED_ZONE_COUNT * 3) {
                throw new Error("Logitech G733 frame does not match layout");
            }
            for (let zone = 0; zone < EXPECTED_ZONE_COUNT && requestsUsed < MAX_REQUESTS_PER_CALL; ++zone) {
                const r = colors[zone * 3] & 0xff;
                const g = colors[zone * 3 + 1] & 0xff;
                const b = colors[zone * 3 + 2] & 0xff;
                if (!zoneColorMatches(zone, r, g, b)) {
                    if (!writeZoneColor(zone, r, g, b)) {
                        return;
                    }
                    requestsUsed += 1;
                }
            }
        }

        // On running refreshes that sent nothing else, send one cheap presence query
        // so an idle power-off is noticed.
        if (requestsUsed === 0) {
            const elapsed = Date.now() - lastQueryAt;
            if (elapsed < 0 || elapsed >= PRESENCE_CHECK_MIN_MS) {
                if (!queryHeadsetPresent(lightingIndex)) {
                    markAbsent();
                    return;
                }
                lastQueryAt = Date.now();
            }
        }
    } catch (error) {
        failed = true;
        resetGate();
        throw error;
    }
}

export function Shutdown(systemSuspending) {
    // Release software control once if it was acknowledged and the headset is not known absent.
    const shouldRelease = validated && attempted && !failed && !stopped
        && swControlAcquired && !absent && lightingIndex !== 0;
    const releaseLightingIndex = lightingIndex;
    stopped = true;
    resetGate();
    if (!shouldRelease) {
        return;
    }
    try {
        const reply = sendRequest(releaseLightingIndex, LIGHTING_FN_SET_SW_CONTROL, [0x00, 0x00]);
        if (reply === null || reply[4] !== 0x00 || reply[5] !== 0x00) {
            device.log("Logitech G733 software control release not acknowledged");
        }
    } catch (error) {
        device.log("Logitech G733 software control release failed");
    }
}
