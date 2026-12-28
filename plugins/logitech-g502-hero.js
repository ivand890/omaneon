// Source: docs/protocols/logitech-g502-hero-hidpp20.md, written from Logitech's
// public HID++ 2.0 documents, libratbag (MIT, reference only), Solaar and OpenRGB
// (GPL, read only for the notes). Original clean-room implementation; no code copied.
export function Name() { return "Logitech G502 HERO"; }
export function Publisher() { return "Omaneon"; }
export function Type() { return "hid"; }
export function VendorId() { return 0x046d; }
export function ProductId() { return 0xc08b; }
export function Size() { return [2, 1]; }
export function LedNames() { return ["Primary", "Logo"]; }
export function LedPositions() { return [[0, 0], [1, 0]]; }
export function Validate(endpoint) {
    // Usage describes the keyboard collection on this shared HID++ interface.
    return endpoint.vendorId === 0x046d && endpoint.productId === 0xc08b
        && endpoint.interface === 1;
}

let lighting = 0;
let controlled = false;
let gateDeadline = 0;
let zones = [];
let calls = 0;

function require(condition, message) {
    if (!condition) throw new Error(message);
}

function request(feature, fn, params = [], longReport = false) {
    // One deadline includes busy retries; the gate also bounds large effect tables.
    // 100 ms leaves room for a first reply after USB autosuspend while two zone
    // writes still fit well inside the 1000 ms Render budget.
    const deadline = Math.min(Date.now() + 100, gateDeadline || Infinity);
    const packet = new Array(longReport ? 20 : 7).fill(0);
    packet[0] = longReport ? 0x11 : 0x10;
    packet[1] = 0xff;
    packet[2] = feature;
    packet[3] = (fn << 4) | 0x0a;
    for (let i = 0; i < params.length; ++i) packet[4 + i] = params[i];
    for (let attempt = 0; attempt <= 3; ++attempt) {
        require(Date.now() < deadline, "HID++ request timed out");
        require(device.write(packet, packet.length) === packet.length, "Short HID++ write");
        let busy = false;
        while (Date.now() < deadline) {
            const reply = device.read(20, Math.min(5, Math.max(1, deadline - Date.now())));
            if (!reply.length) {
                device.pause(1);
                continue;
            }
            if ((reply[0] !== 0x10 && reply[0] !== 0x11)
                || reply.length !== (reply[0] === 0x10 ? 7 : 20) || reply[1] !== 0xff) continue;
            const error = (reply[2] === 0xff || (reply[0] === 0x10 && reply[2] === 0x8f))
                && reply[3] === feature && reply[4] === packet[3];
            if (error) {
                if (reply[2] === 0xff && reply[5] === 8 && attempt < 3) {
                    busy = true;
                    device.pause(2);
                    break;
                }
                throw new Error("HID++ request rejected");
            }
            if (reply[2] === feature && reply[3] === packet[3]) return reply.slice(4);
        }
        if (!busy) break;
    }
    throw new Error("HID++ request timed out");
}

function feature(id) {
    const index = request(0, 0, [id >> 8, id & 255])[0];
    require(index !== 0, "Required HID++ feature absent");
    return index;
}
function word(bytes, offset) { return (bytes[offset] << 8) | bytes[offset + 1]; }

export function Initialize() {
    gateDeadline = Date.now() + 800;
    const ping = 0x5a;
    const protocol = request(0, 1, [0, 0, ping]);
    require(protocol[0] >= 2 && protocol[2] === ping, "Unsupported HID++ protocol or ping echo");
    const info = request(feature(0x0003), 0);
    require(info.length >= 9 && word(info, 7) === 0xc08b, "Unexpected mouse model");
    const nameFeature = feature(0x0005);
    const expected = "G502 HERO Gaming Mouse";
    require(request(nameFeature, 0)[0] === expected.length, "Unexpected mouse name length");
    let name = "";
    for (let offset = 0; offset < expected.length;) {
        const part = request(nameFeature, 1, [offset]);
        for (let i = 0; i < part.length && offset < expected.length; ++i, ++offset)
            name += String.fromCharCode(part[i]);
        require(name === expected.slice(0, offset), "Unexpected mouse name");
    }
    require(request(nameFeature, 2)[0] === 3, "Unexpected device type");
    lighting = feature(0x8070);
    require(request(lighting, 0)[0] === 2, "Unexpected lighting zone count");
    zones = [];
    for (let index = 0; index < 2; ++index) {
        const zone = request(lighting, 1, [index]);
        const location = word(zone, 1);
        require(zone.length >= 5 && zone[0] === index && (location === 1 || location === 2)
            && !zones[location - 1], "Unexpected lighting zone");
        let fixed = null;
        for (let effect = 0; effect < zone[3]; ++effect) {
            const details = request(lighting, 2, [index, effect]);
            require(details.length >= 8 && details[0] === index && details[1] === effect,
                "Unexpected lighting effect reply");
            if (word(details, 2) === 1 && fixed === null)
                fixed = {index: index, effect: effect, transition: (word(details, 4) & 4) ? 2 : 0,
                    last: null, sent: 0};
        }
        require(fixed !== null, "Fixed color effect absent");
        zones[location - 1] = fixed;
    }
    try {
        request(lighting, 8, [1, 0]);
        controlled = true;
    } catch (error) {
        // The mouse may have switched to software control even when its reply
        // was lost or late; clear the init gate so cleanup gets its own window.
        gateDeadline = 0;
        release(true);
        throw error;
    }
    gateDeadline = 0;
}

export function Render() {
    ++calls;
    for (let cell = 0; cell < 2; ++cell) {
        const zone = zones[cell];
        const color = device.color(cell, 0);
        if (zone.last && color.every((value, i) => value === zone.last[i])
            && calls - zone.sent < 90) continue;
        // Remaining bytes, including persistence at B[16], stay zero: RAM only.
        try {
            request(lighting, 3, [zone.index, zone.effect, ...color, zone.transition], true);
        } catch (error) {
            // A failed host never gets Shutdown, so hand the LEDs back to the
            // firmware now, while the transport may still work.
            release();
            throw error;
        }
        zone.last = color.slice();
        zone.sent = calls;
    }
}

function release(force = false) {
    if (!controlled && !force) return;
    controlled = false;
    try {
        request(lighting, 8, [0, 0]);
    } catch (error) {
        // Best effort on the failure path; the original error is the one to report.
    }
}

export function Shutdown(systemSuspending) {
    if (controlled) {
        controlled = false;
        request(lighting, 8, [0, 0]);
    }
}
