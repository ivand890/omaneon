// Source: original work for Omaneon; no external protocol.
export function Name() { return "Omaneon Virtual Strip"; }
export function Publisher() { return "Omaneon"; }
export function Type() { return "virtual"; }
export function Size() { return [4, 1]; }
let count = 4;
export function LedNames() { return ["LED 1", "LED 2", "LED 3", "LED 4"]; }
export function LedPositions() { return [[0, 0], [1, 0], [2, 0], [3, 0]]; }
export function Zones() {
    const split = Math.floor(count / 2);
    const leftLeds = [];
    const leftPositions = [];
    for (let i = 0; i < split; ++i) {
        leftLeds.push(i);
        leftPositions.push([i, 0]);
    }
    const rightLeds = [];
    const rightPositions = [];
    for (let i = split; i < count; ++i) {
        rightLeds.push(i);
        rightPositions.push([i - split, 0]);
    }
    const zones = [
        {id: "left", name: "Left", size: [Math.max(1, leftLeds.length), 1],
         leds: leftLeds, positions: leftPositions},
        {id: "right", name: "Right", size: [Math.max(1, rightLeds.length), 1],
         leds: rightLeds, positions: rightPositions}
    ];
    return zones;
}
export function ControllableParameters() {
    return [
        {property: "ledCount", label: "LED count", type: "number", default: 4, min: 1, max: 16, step: 1},
        {property: "enabled", label: "Enabled", type: "boolean", default: true}
    ];
}
function updateLayout() {
    if (count === ledCount) {
        return;
    }
    // Clear LEDs first so shrinking the grid cannot strand an existing position.
    device.setLeds([], []);
    device.setSize([ledCount, 1]);
    const names = [];
    const positions = [];
    for (let i = 0; i < ledCount; ++i) {
        names.push("LED " + (i + 1));
        positions.push([i, 0]);
    }
    count = ledCount;
    device.setLeds(names, positions);
    device.setZones(Zones());
}
export function Initialize() {
    updateLayout();
}
export function Render() {
    updateLayout();
    const rgb = device.colors();
    const packet = [0xa5].concat(enabled ? rgb : rgb.map(() => 0));
    device.write(packet, packet.length);
}
export function Shutdown(systemSuspending) {
    device.log(systemSuspending ? "Virtual strip suspending" : "Virtual strip stopped");
}
