// Source: docs/protocols/msi-mystic-light-185.md, written from OpenRGB (GPL-2.0-or-later)
// by a separate research pass. Original clean-room implementation for Omaneon; no code copied.
export function Name() {
    return "MSI MPG Z690 CARBON WIFI (Mystic Light)";
}

export function Publisher() {
    return "Omaneon";
}

export function Type() {
    return "hid";
}

export function VendorId() {
    return 0x1462;
}

export function ProductId() {
    return 0x7d30;
}

export function Validate(endpoint) {
    // The descriptor can contain a vendor collection; it is not the matching top-level collection.
    return endpoint.vendorId === 0x1462 && endpoint.productId === 0x7d30
        && endpoint.usagePage === 0x0001 && endpoint.usage === 0 && endpoint.collection === 0;
}

const zones = ["Onboard", "PIPE1", "JRGB1", "JRAINBOW1", "JRAINBOW2", "JCORSAIR"];
const capacities = [6, 6, 1, 40, 40, 120];
const frameSlots = [0, 6, 12, 14, 54, 94];
let counts = [6, 6, 1, 0, 0, 0];
let original = null;
let poisoned = false;
let stopped = false;
let active = false;
let lastFrame = null;
let callsSinceSend = 0;

export function Size() {
    return [Math.max(...counts), counts.filter(count => count > 0).length];
}

export function LedNames() {
    const names = [];
    for (let zone = 0; zone < counts.length; ++zone) {
        for (let led = 0; led < counts[zone]; ++led) {
            names.push(zone === 2 ? zones[zone] : zones[zone] + " " + (led + 1));
        }
    }
    return names;
}

export function LedPositions() {
    const positions = [];
    let row = 0;
    for (const count of counts) {
        if (count === 0) {
            continue;
        }
        for (let led = 0; led < count; ++led) {
            positions.push([led, row]);
        }
        ++row;
    }
    return positions;
}

export function ControllableParameters() {
    return [
        {property: "jrainbow1Leds", label: "JRAINBOW1 LEDs", type: "number",
         min: 0, max: 40, step: 1, default: 0},
        {property: "jrainbow2Leds", label: "JRAINBOW2 LEDs", type: "number",
         min: 0, max: 40, step: 1, default: 0},
        {property: "jcorsairLeds", label: "JCORSAIR LEDs", type: "number",
         min: 0, max: 120, step: 1, default: 0}
    ];
}

function integer(value, low, high) {
    if (!Number.isInteger(value) || value < low || value > high) {
        throw new Error("Mystic Light value outside documented bounds");
    }
    return value;
}

function put(packet, offset, value) {
    integer(offset, 0, packet.length - 1);
    packet[offset] = integer(value, 0, 255);
}

function updateLayout() {
    const next = [6, 6, 1,
                  device.property("jrainbow1Leds"), device.property("jrainbow2Leds"),
                  device.property("jcorsairLeds")];
    for (let zone = 0; zone < next.length; ++zone) {
        integer(next[zone], 0, capacities[zone]);
    }
    if (next.every((count, zone) => count === counts[zone])) {
        return;
    }
    counts = next;
    // Clear positions before shrinking; colors for the new layout arrive on the next Render call.
    device.setLeds([], []);
    device.setSize(Size());
    device.setLeds(LedNames(), LedPositions());
}

function readState() {
    // One extra byte of capacity detects the unexplained 186-byte variant instead of truncating it.
    const state = device.getFeatureReport(0x52, 186);
    if (state.length !== 185 || state[0] !== 0x52) {
        throw new Error("Mystic Light requires exactly 185 state bytes with report ID 0x52");
    }
    for (const byte of state) {
        integer(byte, 0, 255);
    }
    return state;
}

function sendFeature(packet) {
    if (poisoned || original === null) {
        throw new Error("Mystic Light session cannot send feature reports");
    }
    // All 0x52 sends pass this single assertion, including both restore images. Flash is never allowed.
    if (packet.length === 185 && packet[0] === 0x52) {
        if (packet[184] !== 0) {
            throw new Error("Mystic Light persistence must be zero");
        }
    } else if (packet.length !== 725 || packet[0] !== 0x53) {
        throw new Error("Mystic Light unexpected feature report");
    }
    for (const byte of packet) {
        integer(byte, 0, 255);
    }
    if (device.sendFeatureReport(packet, packet.length) !== packet.length) {
        throw new Error("Mystic Light short feature write");
    }
}

function directEntry() {
    // Section 5.2 synchronized template: zero RGB, secondary RGB, padding and save byte.
    // The architect selected this complete, evidenced template over an untested read-preserving switch.
    const table = [
        [0, 0x52],
        // JRGB1: static, deliberate brightness byte 0x08, custom color.
        [1, 0x01], [5, 0x08], [9, 0x80],
        // PIPE1 and unused PIPE2: static, speed/brightness 0x2A, custom color.
        [11, 0x01], [15, 0x2a], [19, 0x80],
        [21, 0x01], [25, 0x2a], [29, 0x80],
        // Synchronized JRAINBOW headers: static, 0x29, custom color, fixed capacity 40.
        [31, 0x01], [35, 0x29], [39, 0x80], [41, 0x28],
        [42, 0x01], [46, 0x29], [50, 0x80], [52, 0x28],
        // Corsair overlay: special flag 0x82 and fixed capacity 120; quantity remains zero.
        [53, 0x01], [57, 0x29], [61, 0x82], [63, 0x78],
        // Legacy outer / physical onboard 6, then the direct master with all sync flags.
        [64, 0x01], [68, 0x28], [72, 0x80],
        [74, 0x25], [78, 0xa9], [82, 0xbf],
        // Onboard blocks, including mixed JRGB2 and unexposed positions, retain template controls.
        [84, 0x01], [88, 0x28], [92, 0x80],
        [94, 0x01], [98, 0x28], [102, 0x80],
        [104, 0x01], [108, 0x28], [112, 0x80],
        [114, 0x01], [118, 0x28], [122, 0x80],
        [124, 0x01], [128, 0x28], [132, 0x80],
        [134, 0x01], [138, 0x28], [142, 0x80],
        [144, 0x01], [148, 0x28], [152, 0x80],
        [154, 0x01], [158, 0x28], [162, 0x80],
        [164, 0x01], [168, 0x28], [172, 0x80],
        // Legacy JRGB2 has the distinct 0x2A byte even though it is not exposed.
        [174, 0x01], [178, 0x2a], [182, 0x80], [184, 0]
    ];
    const packet = new Uint8Array(185);
    for (const [offset, value] of table) {
        put(packet, offset, value);
    }
    sendFeature(packet);
}

function firmwareQuery(command, label) {
    integer(command, 0xb0, 0xb6);
    const packet = new Uint8Array(64).fill(0xcc);
    put(packet, 0, 0x01);
    put(packet, 1, command);
    if (device.write(packet, 64) !== 64) {
        throw new Error("Mystic Light short firmware query write");
    }
    const reply = device.read(64, 100);
    if (reply.length === 0) {
        device.log("Mystic Light " + label + " firmware query timed out (no minimum required)");
        return;
    }
    if (reply.length !== 64) {
        throw new Error("Mystic Light short firmware reply");
    }
    // No response signature/echo is established by the notes; this is diagnostic, not identification.
    const version = integer(reply[2], 0, 255);
    device.log("Mystic Light " + label + " firmware (unvalidated reply): "
               + (version >> 4) + "." + (version & 15));
}

export function Initialize() {
    if (poisoned || stopped || original !== null) {
        throw new Error("Mystic Light session cannot initialize again");
    }
    try {
        original = Object.freeze(readState().slice());
        if (original[74] === 0x25) {
            device.log("Mystic Light was already direct; original pixel colors cannot be restored");
        }
        firmwareQuery(0xb0, "application");
        firmwareQuery(0xb6, "loader");
        updateLayout();
        directEntry();
        active = true;
    } catch (error) {
        poisoned = true;
        throw error;
    }
}

export function Render() {
    if (poisoned || stopped || !active) {
        return;
    }
    try {
        updateLayout();
        const colors = device.colors();
        const ledCount = counts.reduce((sum, count) => sum + count, 0);
        if (colors.length !== ledCount * 3) {
            throw new Error("Mystic Light frame does not match layout");
        }
        const packet = new Uint8Array(725);
        put(packet, 0, 0x53);
        put(packet, 1, 0x25);
        put(packet, 2, 0x06);
        let source = 0;
        for (let zone = 0; zone < counts.length; ++zone) {
            integer(counts[zone], 0, capacities[zone]);
            for (let led = 0; led < counts[zone]; ++led) {
                integer(led, 0, capacities[zone] - 1);
                const slot = integer(frameSlots[zone] + led, frameSlots[zone],
                                     frameSlots[zone] + capacities[zone] - 1);
                for (let channel = 0; channel < 3; ++channel) {
                    integer(source, 0, colors.length - 1);
                    put(packet, 5 + slot * 3 + channel, colors[source]);
                    ++source;
                }
            }
        }
        // The plugin API supplies no clock. At the daemon's 30 fps, 60 Render calls are 2 seconds.
        ++callsSinceSend;
        if (lastFrame === null || callsSinceSend >= 60
            || packet.some((byte, offset) => byte !== lastFrame[offset])) {
            sendFeature(packet);
            lastFrame = packet;
            callsSinceSend = 0;
        }
    } catch (error) {
        poisoned = true;
        throw error;
    }
}

export function Shutdown(systemSuspending) {
    if (stopped) {
        return;
    }
    stopped = true;
    active = false;
    if (poisoned || original === null) {
        return;
    }
    try {
        let current;
        try {
            current = readState();
        } catch (error) {
            device.log("Mystic Light restoration was not possible: " + error.message);
            throw error;
        }
        put(current, 184, 0);
        sendFeature(current);
        const restore = original.slice();
        put(restore, 184, 0);
        sendFeature(restore);
        device.log(systemSuspending ? "Mystic Light configuration restored before suspend"
                                   : "Mystic Light configuration restored");
    } catch (error) {
        poisoned = true;
        throw error;
    }
}
