// Source: docs/protocols/aula-f75-sinowealth-010c.md, written from OpenRGB
// (GPL-2.0-or-later, read only), the owner's sysfs descriptors and hardware observations.
// Original clean-room implementation for Omaneon; no code copied.
export function Name() { return "Aula F75"; }
export function Publisher() { return "Omaneon"; }
export function Type() { return "hid"; }
export function VendorId() { return 0x258a; }
export function ProductId() { return 0x010c; }
export function Size() { return [15, 6]; }
export function RefreshInterval() { return 500; }

let validated = false;
let attempted = false;
let active = false;
let stopped = false;

export function Validate(endpoint) {
    // The USB ID is shared: require the vendor feature report before any identification write.
    validated = endpoint.vendorId === 0x258a && endpoint.productId === 0x010c
        && endpoint.interface === 1 && Array.isArray(endpoint.featureReports)
        && endpoint.featureReports.some(report => report.id === 6 && report.length === 520);
    return validated;
}

// Notes section 7: each key's sparse protocol index also defines column * 6 + row.
const keys = [
    ["Esc", 0], ["`", 1], ["Tab", 2], ["Caps Lock", 3], ["Left Shift", 4], ["Left Ctrl", 5],
    ["1", 7], ["Q", 8], ["A", 9], ["Z", 10], ["Left Win", 11],
    ["F1", 12], ["2", 13], ["W", 14], ["S", 15], ["X", 16], ["Left Alt", 17],
    ["F2", 18], ["3", 19], ["E", 20], ["D", 21], ["C", 22],
    ["F3", 24], ["4", 25], ["R", 26], ["F", 27], ["V", 28],
    ["F4", 30], ["5", 31], ["T", 32], ["G", 33], ["B", 34], ["Space", 35],
    ["F5", 36], ["6", 37], ["Y", 38], ["H", 39], ["N", 40],
    ["F6", 42], ["7", 43], ["U", 44], ["J", 45], ["M", 46],
    ["F7", 48], ["8", 49], ["I", 50], ["K", 51], [",", 52], ["Fn", 53],
    ["F8", 54], ["9", 55], ["O", 56], ["L", 57], [".", 58], ["Right Ctrl", 59],
    ["F9", 60], ["0", 61], ["P", 62], [";", 63], ["/", 64],
    ["F10", 66], ["-", 67], ["[", 68], ["'", 69], ["Right Shift", 70],
    ["F11", 72], ["=", 73], ["]", 74], ["Left", 77],
    ["F12", 78], ["Backspace", 79], ["\\", 80], ["Enter", 81], ["Up", 82], ["Down", 83],
    ["Delete", 85], ["Page Up", 86], ["Page Down", 87], ["End", 88], ["Right", 89]
];

export function LedNames() { return keys.map(key => key[0]); }
export function LedPositions() { return keys.map(key => [Math.floor(key[1] / 6), key[1] % 6]); }

export function Initialize() {
    if (!validated || attempted || stopped) {
        throw new Error("Aula F75 session cannot initialize");
    }
    // Latch before I/O: even a transport exception must never allow a second identification write.
    attempted = true;
    const request = new Uint8Array(520);
    request.set([0x06, 0x82, 0x01, 0x00, 0x01, 0x00, 0x06]);
    if (device.sendFeatureReport(request, 520) !== 520) {
        throw new Error("Aula F75 short identification write");
    }
    // An immediate read can stall. Give the keyboard time to prepare the reply.
    let reply = [];
    for (const delay of [50, 100]) {
        device.pause(delay);
        try {
            // Extra capacity lets us detect replies larger than 520 bytes.
            reply = device.getFeatureReport(0x06, 521);
        } catch (error) {
            continue;
        }
        if (reply.length > 0) {
            break;
        }
    }
    if (reply.length < 14 || reply.length > 520 || reply[0] !== 0x06 || reply[13] !== 0xcd) {
        throw new Error("Aula F75 identification refused");
    }
    active = true;
}

export function Render() {
    if (!active || stopped) {
        return;
    }
    try {
        const packet = new Uint8Array(520);
        packet.set([0x06, 0x08, 0x00, 0x00, 0x01, 0x00, 0x7a, 0x01]);
        const colors = device.colors();
        for (let led = 0; led < keys.length; ++led) {
            const offset = 8 + 3 * keys[led][1];
            for (let channel = 0; channel < 3; ++channel) {
                packet[offset + channel] = colors[3 * led + channel];
            }
        }
        // Every Render is a frame, including unchanged colors: the stream keeps direct mode alive.
        if (device.sendFeatureReport(packet, 520) !== 520) {
            throw new Error("Aula F75 short frame write");
        }
    } catch (error) {
        active = false;
        throw error;
    }
}

export function Shutdown(systemSuspending) {
    // Stopping the stream returns control to the stored effect; no exit or save command exists.
    stopped = true;
    active = false;
}
