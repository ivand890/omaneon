// Source: docs/protocols/asus-aura-gpu-ene.md, describing the Apache-2.0 Hypercolor
// project's documentation and driver behavior, plus observations on the owner's GPU.
// Original implementation for Omaneon. No code ported.
export function Name() {
    return "ASUS Aura GPU (NVIDIA, ENE)";
}

export function Publisher() {
    return "Omaneon";
}

export function Type() {
    return "smbus";
}

export function Addresses() {
    return [0x67];
}

// Leave room in the 1000 ms budget for a final pointer/data pair of up to 250 ms each.
const CHUNK_MS = 250;

let adapterName = "";
let stage = "probe";
let failed = false;
let takenOver = false;
let pointer = null;
let applyPending = false;
let count = 1;
let countValidated = false;
let originalDirect = null;
let lastFrame = null;
let passActive = false;
let passCursor = 0;
let passFull = false;
let callsSinceFull = 0;
let cadenceCredit = 1;
let stableCalls = 0;
const candidate = [];
const block = [0, 0, 0];

export function MatchAdapter(adapter) {
    const accepted = adapter.pciVendor === 0x10de && adapter.pciSubsystemVendor === 0x1043
        && Number.isInteger(adapter.pciClass) && adapter.pciClass >= 0x030000
        && adapter.pciClass <= 0x03ffff && typeof adapter.name === "string"
        && adapter.name.startsWith("NVIDIA i2c adapter");
    // Retain only diagnostic metadata; matching neither touches the bus nor grants write authority.
    if (accepted) {
        adapterName = adapter.name;
    }
    return accepted;
}

export function Size() {
    return [count, 1];
}

export function LedNames() {
    const names = [];
    for (let led = 0; led < count; ++led) {
        names.push("GPU LED " + (led + 1));
    }
    return names;
}

export function LedPositions() {
    const positions = [];
    for (let led = 0; led < count; ++led) {
        positions.push([led, 0]);
    }
    return positions;
}

export function ControllableParameters() {
    return [
        {property: "updatesPerSecond", label: "Updates per second", type: "number",
         min: 1, max: 30, step: 1, default: 2}
    ];
}

function inRange(value, low, high) {
    return Number.isInteger(value) && value >= low && value <= high;
}

function identityAddress(address) {
    return inRange(address, 0x1000, 0x100f);
}

function configAddress(address) {
    return inRange(address, 0x1c00, 0x1c3f)
        || (countValidated && address === 0x8020);
}

function colorAddress(address) {
    return countValidated && inRange(count, 1, 32)
        && inRange(address, 0x8100, 0x8100 + 3 * count - 3)
        && address + 2 < 0x8160 && (address - 0x8100) % 3 === 0;
}

function busOperation(operation, value, probeBus) {
    // Every bus access passes this stage/range gate, including pointer selection and cleanup.
    let allowed = false;
    if (!failed && stage !== "released") {
        if (applyPending) {
            // Only the next pointer/data pair may apply the just-written direct flag.
            allowed = (stage === "takeover" || stage === "restore")
                && ((operation === "pointer" && pointer === null && value === 0x80a0)
                    || (operation === "byte" && pointer === 0x80a0 && value === 0x01
                        && value !== 0xaa));
        } else if (operation === "signature") {
            allowed = stage === "probe" && inRange(value, 0xa0, 0xaf);
        } else if (operation === "pointer") {
            allowed = (stage === "identity" && identityAddress(value))
                || (stage === "config" && configAddress(value))
                || ((stage === "takeover" || stage === "restore") && value === 0x8020)
                || (stage === "owned" && colorAddress(value));
        } else if (operation === "read") {
            allowed = (stage === "identity" && identityAddress(pointer))
                || (stage === "config" && configAddress(pointer));
        } else if (operation === "byte") {
            allowed = pointer === 0x8020 && value !== 0xaa && (originalDirect === 0 || originalDirect === 1)
                && countValidated && ((stage === "takeover" && value === 1)
                    || (stage === "restore" && value === originalDirect));
        } else if (operation === "block") {
            allowed = stage === "owned" && colorAddress(pointer) && Array.isArray(value)
                && value.length === 3 && value.every(byte => inRange(byte, 0, 255));
        }
    }
    if (!allowed) {
        throw new Error("Aura GPU operation outside the session allow-list");
    }
    try {
        if (operation === "signature") {
            return probeBus.readByteData(value);
        }
        if (operation === "pointer") {
            // SMBus sends the low word byte first; ENE expects the high address byte first.
            device.smbus.writeWordData(0x00, ((value & 255) << 8) | (value >> 8));
            pointer = value;
            device.pause(1);
            return;
        }
        // Consume each pointer once: a failed transfer must never leave a reusable data target.
        const target = pointer;
        pointer = null;
        if (operation === "read") {
            return device.smbus.readByteData(0x81);
        }
        if (operation === "byte") {
            // Consume permission before I/O; a failed apply cannot be retried.
            applyPending = false;
            device.smbus.writeByteData(0x01, value);
            applyPending = target === 0x8020;
            return;
        }
        return device.smbus.writeBlockData(0x03, value);
    } catch (error) {
        failed = true;
        applyPending = false;
        pointer = null;
        lastFrame = null;
        passActive = false;
        passCursor = 0;
        passFull = false;
        throw error;
    }
}

export function Probe(bus) {
    if (stage !== "probe" || failed) {
        return false;
    }
    for (let byte = 0; byte < 16; ++byte) {
        if (busOperation("signature", 0xa0 + byte, bus) !== byte) {
            stage = "released";
            return false;
        }
    }
    // The complete read-only signature identifies ENE, authorizing only firmware pointer reads.
    stage = "identity";
    return true;
}

function readRegister(address) {
    busOperation("pointer", address);
    return busOperation("read");
}

function readRegisters(start, length) {
    const bytes = [];
    for (let offset = 0; offset < length; ++offset) {
        bytes.push(readRegister(start + offset));
    }
    return bytes;
}

// All GPU variants use count offset 3 and direct base 0x8100. The 0008 channel offset differs,
// but channel IDs have no established spatial interpretation and are deliberately not decoded.
const variants = [
    {name: "AUMA0-E6K5-0107", countOffset: 3},
    {name: "AUMA0-E6K5-0008", countOffset: 3},
    {name: "AUMA0-E6K5-1107", countOffset: 3},
    {name: "AUMA0-E6K5-1110", countOffset: 3},
    {name: "AUMA0-E6K5-1111", countOffset: 3},
    {name: "AUMA0-E6K5-1113", countOffset: 3}
];

function applyDirect() {
    // Hardware requires this transient latch only on entry and exit, never per frame or to flash.
    busOperation("pointer", 0x80a0);
    busOperation("byte", 0x01);
}

export function Initialize() {
    if (stage !== "identity" || failed) {
        throw new Error("Aura GPU initialization requires the complete ENE signature");
    }
    try {
        const firmware = readRegisters(0x1000, 16);
        const variant = variants.find(candidate => firmware.every((byte, index) =>
            index < candidate.name.length ? byte === candidate.name.charCodeAt(index)
                                          : byte === 0 || byte === 0x20));
        if (!variant) {
            throw new Error("Aura GPU unsupported firmware or invalid identity padding");
        }
        device.log("Aura GPU adapter: " + adapterName);
        device.log("Aura GPU firmware: " + variant.name);
        stage = "config";
        const configuration = readRegisters(0x1c00, 64);
        const nextCount = configuration[variant.countOffset];
        if (!inRange(nextCount, 1, 32)) {
            throw new Error("Aura GPU LED count must be 1..32");
        }
        count = nextCount;
        countValidated = true;
        device.log("Aura GPU LED count: " + count);
        originalDirect = readRegister(0x8020);
        device.log("Aura GPU original 0x8020: 0x" + originalDirect.toString(16).padStart(2, "0"));
        if (originalDirect !== 0 && originalDirect !== 1) {
            throw new Error("Aura GPU unsupported original direct-enable value");
        }
        // One Lighting row; the host API has LED names/positions but no segment-label field.
        device.setLeds([], []);
        device.setSize(Size());
        device.setLeds(LedNames(), LedPositions());
        stage = "takeover";
        busOperation("pointer", 0x8020);
        busOperation("byte", 1);
        applyDirect();
        takenOver = true;
        stage = "owned";
    } catch (error) {
        failed = true;
        lastFrame = null;
        throw error;
    }
}

function startPass(full) {
    passActive = true;
    passCursor = 0;
    passFull = full;
    if (full) {
        callsSinceFull = 0;
    }
}

function writePassChunk() {
    const started = Date.now();
    let previous = started;
    while (passCursor < count) {
        const led = passCursor++;
        const base = 3 * led;
        const unwritten = lastFrame[base] === undefined;
        let different = unwritten;
        let perceptible = unwritten;
        if (!unwritten) {
            for (let channel = 0; channel < 3; ++channel) {
                const delta = Math.abs(candidate[base + channel] - lastFrame[base + channel]);
                different = different || delta !== 0;
                perceptible = perceptible || delta > 2;
            }
        }
        if (passFull || perceptible || (different && stableCalls >= 15)) {
            block[0] = candidate[base];
            block[1] = candidate[base + 2];
            block[2] = candidate[base + 1];
            busOperation("pointer", 0x8100 + base);
            busOperation("block", block);
            // Suppressed deltas must accumulate against the last successful LED write.
            for (let channel = 0; channel < 3; ++channel) {
                lastFrame[base + channel] = candidate[base + channel];
            }
            // Check only after a whole LED so even a clock step cannot stop progress.
            // A backwards step can still leave the clock ahead of the starting time.
            const now = Date.now();
            if (now < previous || now - started >= CHUNK_MS) {
                break;
            }
            previous = now;
        }
    }
    if (passCursor >= count) {
        passActive = false;
        passCursor = 0;
        passFull = false;
    }
    return passActive;
}

export function Render() {
    if (failed || stage !== "owned") {
        return;
    }
    try {
        const colors = device.colors();
        if (colors.length !== count * 3 || !colors.every(byte => inRange(byte, 0, 255))) {
            throw new Error("Aura GPU frame does not match the validated layout");
        }
        let stable = true;
        for (let channel = 0; channel < colors.length; ++channel) {
            stable = stable && candidate[channel] === colors[channel];
            candidate[channel] = colors[channel];
        }
        stableCalls = stable ? Math.min(stableCalls + 1, 15) : 1;
        // Pace passes by Render calls so wall-clock adjustments cannot postpone a keepalive.
        ++callsSinceFull;
        if (lastFrame === null) {
            lastFrame = new Array(colors.length);
            cadenceCredit = 0;
            startPass(true);
            return writePassChunk();
        }
        // Accumulate at most one pass of credit while waiting or finishing a split pass.
        if (cadenceCredit < 1 - 1e-9) {
            cadenceCredit += updatesPerSecond / 30;
        }
        if (passActive) {
            cadenceCredit = Math.min(1, cadenceCredit);
            return writePassChunk();
        }
        if (cadenceCredit >= 1 - 1e-9) {
            cadenceCredit = Math.max(0, cadenceCredit - 1);
            startPass(callsSinceFull >= 60);
            return writePassChunk();
        }
    } catch (error) {
        lastFrame = null;
        passActive = false;
        passCursor = 0;
        passFull = false;
        failed = true;
        throw error;
    }
}

export function Shutdown(systemSuspending) {
    if (stage === "released") {
        return;
    }
    let restored = false;
    try {
        if (takenOver && !failed && stage === "owned") {
            stage = "restore";
            busOperation("pointer", 0x8020);
            busOperation("byte", originalDirect);
            restored = true;
            applyDirect();
            device.log("Aura GPU shutdown: original 0x8020 restoration written");
        } else {
            device.log("Aura GPU shutdown: restoration not written (failed or no takeover)");
        }
    } catch (error) {
        failed = true;
        const refused = error && error.code === "host_refused";
        device.log(restored
            ? "Aura GPU shutdown: exit apply failed; the card may stay on its last colors"
                + " until the next power cycle"
            : refused
                ? "Aura GPU shutdown: restoration not written (refused by host)"
                : "Aura GPU shutdown: restoration not written (bus error)");
        throw error;
    } finally {
        stage = "released";
        applyPending = false;
        pointer = null;
        lastFrame = null;
        passActive = false;
        passCursor = 0;
        passFull = false;
    }
}
