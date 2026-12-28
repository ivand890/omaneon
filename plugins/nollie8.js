// Source: docs/protocols/nollie-gen1.md, citing Hypercolor's Apache-2.0 protocol documentation
// and driver behavior, plus observations on the owner's controller.
// Original implementation for Omaneon; no code ported.
export function Name() {
    return "Nollie 8 v2";
}

export function Publisher() {
    return "Omaneon";
}

export function Type() {
    return "hid";
}

export function VendorId() {
    return 0x16d2;
}

export function ProductId() {
    return 0x1f01;
}

export function Validate(endpoint) {
    return endpoint.interface === 0;
}

let counts = Array(8).fill(21);
let reported = Array(8).fill(21);

export function Size() {
    return [Math.max(1, ...counts), 8];
}

export function LedNames() {
    const names = [];
    for (let c = 0; c < 8; ++c) {
        for (let i = 0; i < counts[c]; ++i) {
            names.push("Ch" + (c + 1) + " LED " + (i + 1));
        }
    }
    return names;
}

export function LedPositions() {
    const positions = [];
    for (let c = 0; c < 8; ++c) {
        for (let i = 0; i < counts[c]; ++i) {
            positions.push([i, c]);
        }
    }
    return positions;
}

export function Zones() {
    const zones = [];
    let offset = 0;
    for (let c = 0; c < 8; ++c) {
        const count = counts[c];
        const leds = [];
        const positions = [];
        for (let i = 0; i < count; ++i) {
            leds.push(offset + i);
            positions.push([i, 0]);
        }
        zones.push({
            id: "ch" + (c + 1),
            name: "Channel " + (c + 1),
            size: [Math.max(1, count), 1],
            leds: leds,
            positions: positions
        });
        offset += count;
    }
    return zones;
}

export function ControllableParameters() {
    const parameters = [];
    for (let c = 1; c <= 8; ++c) {
        parameters.push({property: "channel" + c + "Leds", label: "Channel " + c + " LEDs",
                         type: "number", min: -1, max: 126, step: 1, default: -1});
    }
    parameters.push({property: "idleColor", label: "Idle color", type: "color", default: "#000000"});
    return parameters;
}

function updateLayout() {
    const next = [];
    let changed = false;
    for (let c = 0; c < 8; ++c) {
        const override = device.property("channel" + (c + 1) + "Leds");
        next[c] = override === -1 ? reported[c] : override;
        changed = changed || next[c] !== counts[c];
    }
    if (!changed) {
        return;
    }
    counts = next;
    // Clear old positions before shrinking; the next frame supplies colors for the new layout.
    device.setLeds([], []);
    device.setSize(Size());
    device.setLeds(LedNames(), LedPositions());
    device.setZones(Zones());
}

const command = new Uint8Array(65);
function sendCommand(payload) {
    command.fill(0);
    command.set(payload, 1);
    device.write(command, 65);
}

function storeIdleColor() {
    sendCommand([0xfe, 0x02, 0x00, parseInt(idleColor.slice(1, 3), 16),
                 parseInt(idleColor.slice(3, 5), 16), parseInt(idleColor.slice(5, 7), 16),
                 0x64, 0x0a, 0x00, 0x01]);
}

export function Initialize() {
    sendCommand([0xfc, 0x01]);
    const firmware = device.read(64, 100);
    if (firmware.length > 2) {
        // Which byte is the version is not established; log both.
        device.log("Nollie firmware reply: " + firmware[1] + " " + firmware[2]);
    }
    sendCommand([0xfc, 0x03]);
    const reply = device.read(64, 100);
    const discovered = [];
    let valid = reply.length >= 16;
    for (let c = 0; c < 8 && valid; ++c) {
        discovered[c] = reply[2 * c] + reply[2 * c + 1] * 256;
        valid = discovered[c] <= 126;
    }
    // Reject the entire reply when its unverified format looks implausible.
    reported = valid ? discovered : Array(8).fill(21);
    updateLayout();
    storeIdleColor();
}

const packet = new Uint8Array(65);
export function Render() {
    updateLayout();
    const rgb = device.colors();
    let offset = 0;
    for (let c = 0; c < 8; ++c) {
        for (let p = 0; p < 6; ++p) {
            packet.fill(0);
            packet[1] = c * 6 + p;
            const end = Math.min(counts[c], (p + 1) * 21);
            for (let i = p * 21; i < end; ++i) {
                const source = offset + i * 3;
                const target = 2 + (i - p * 21) * 3;
                packet[target] = rgb[source + 1];
                packet[target + 1] = rgb[source];
                packet[target + 2] = rgb[source + 2];
            }
            device.write(packet, 65);
        }
        offset += counts[c] * 3;
    }
    sendCommand([0xff]);
}

export function Shutdown(systemSuspending) {
    storeIdleColor();
    sendCommand([0xfe, 0x01, 0x00]);
}
