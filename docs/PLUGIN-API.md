# Omaneon plugin API, version 1

This is the authoritative contract for Omaneon's original device plugins.
A plugin is one UTF-8 JavaScript ES module (`.js`), loaded by
`QJSEngine::importModule`. Every driver starts with a comment identifying its
protocol sources; see [CLEAN-ROOM.md](CLEAN-ROOM.md). Plugins from other RGB
applications are not supported.

## Exports

All exports below are functions. Metadata functions run during loading,
including probes, and must be pure: do not access a transport or depend on
parameter globals before initialization.

| Export | Return value |
| --- | --- |
| `Name()` | Required nonempty string, initial display name. |
| `Publisher()` | Optional nonempty string; absent means unspecified. |
| `Type()` | Exactly `"hid"`, `"smbus"`, or `"virtual"`. |
| `VendorId()`, `ProductId()` | Required for hid: integer USB IDs, 0–65535. Ignored otherwise. |
| `Size()` | `[width, height]`: integer cell counts, each 1–65536. |
| `LedNames()` | Array of nonempty strings, at most 65536 entries; may be empty. |
| `LedPositions()` | Array of `[x, y]` integer cells inside Size, matching LedNames length. |
| `ControllableParameters()` | Optional array of parameter specs, at most 256; absent means `[]`. |
| `Validate(endpoint)` | Optional, hid only: boolean indicating whether to open this endpoint. |
| `Initialize()` | Required; called once before rendering. |
| `Render()` | Required; called once per frame. |
| `Shutdown(systemSuspending)` | Required; called once after successful initialization, with a boolean. |

Repeated LED positions and names are allowed. `device.color` returns the first
LED at a repeated position. Coordinates are device cells, not normalized canvas
coordinates. Discovery supplies `Validate` with an object containing `bus`, `vendorId`,
`productId`, `interface`, `usage`, `usagePage`, `collection`, `path`, `serial`,
and `name`. For real USB HID endpoints, interface is the USB interface number;
usage and usagePage describe the first top-level HID collection, and collection
is zero. Path identifies the USB topology and interface, name comes from
HID_NAME, and serial is always empty (HID_UNIQ is discarded). Without Validate, endpoints are accepted.
A rejection is not a plugin failure. An exception or nonboolean return is.

A parameter spec has required `property`, `label`, `type`, and `default` fields:

- `property`: unique ASCII JavaScript identifier, excluding reserved words,
  `device`, and existing engine globals. It becomes a read-only global accessor.
- `label`: nonempty string for the future parameter UI.
- `type: "number"`: finite number; optional finite `min`, `max`, and positive
  `step`. Minimum cannot exceed maximum. Values must lie within bounds and
  on the step grid anchored at `min` (or zero if absent).
- `type: "boolean"`: strictly `true` or `false`.
- `type: "color"`: string `#RRGGBB`, case insensitive hexadecimal digits.
- `type: "combobox"`: string from required `values`, an array of 1–256 unique strings.

Defaults follow the same rules as updates. Numeric bounds and step belong only
to number parameters; values belongs only to combobox parameters. Extra fields
are reserved and ignored. Wrong types are rejected without coercion. Duplicate
properties, conflicting global names, missing defaults and invalid defaults fail
loading. `setProperty` rejects unknown names and invalid values without failing
the device. Successful updates immediately change both `device.property(name)`
and the matching global. Plugins must not assign to parameter globals.

## Host global: device

No extensions are installed. The standard QJSEngine ECMAScript globals remain
available, plus `device` and parameter accessors. There are no supplied filesystem,
network, timer, Qt, or console APIs. The underlying QObject is hidden behind a
closure; only the following members are exposed.

| Member | Behavior |
| --- | --- |
| `write(bytes, length)` | Write exactly length bytes; return bytes written. |
| `read(length, timeoutMs)` | Return a plain number array; timeout returns `[]`. |
| `sendFeatureReport(bytes, length)` | Like write, using the feature-report transport operation. |
| `getFeatureReport(reportId, length)` | Return up to length bytes as a plain number array. |
| `color(x, y)` | Return `[r,g,b]` for a cell in the current frame; missing or out-of-range cell returns black. |
| `colors()` | Plain flat array `[r,g,b,...]` in LedNames order. |
| `setLeds(names, positions)` | Replace LED names and positions together, using the metadata rules. |
| `setSize([width, height])` | Replace grid size; every existing LED must still fit. |
| `pause(ms)` | Block for an integer duration, 0–1000 ms, interruptible by the watchdog. |
| `log(message)` | Emit a host message signal. |
| `name` | Settable display-name string, initially Name(). |
| `property(name)` | Current parameter value, or undefined for an unknown name. |

Packet input is a number array or Uint8Array. Transmitted entries must be integer
bytes (0–255). Short input is zero padded, long input is truncated. Lengths must
be integers, 0–1048576. Read timeout must be an integer, 0–1000 ms. Report ID must
be an integer byte. For hidraw, write and sendFeatureReport include a report-ID byte at index zero
(use zero for unnumbered output/feature reports). Bytes are sent exactly as
supplied, without automatic prefixing. Reads return the raw input report bytes;
numbered input reports include their report ID, while unnumbered input reports
do not gain a zero prefix. sendFeatureReport maps to HIDIOCSFEATURE, and
getFeatureReport to HIDIOCGFEATURE: the host seeds byte zero with reportId, and
the returned array includes that byte. Feature lengths include the report-ID
byte, must be nonzero, and must fit Linux ioctl encoding (less than 16384 bytes).
Feature transfers are not split into 64-byte packets: 185- and 725-byte reports
are passed intact. `sendFeatureReport` returns the transport's actual count,
including a short nonnegative result; plugins requiring an exact transfer must
compare it with the requested length. `getFeatureReport` returns the actual
bytes up to the requested capacity, without padding short results or removing
the report ID. To distinguish an expected 185-byte response from an unexplained
186-byte variant, request capacity 186 and require exactly 185 returned bytes.
Hidraw issues HIDIOCSFEATURE/HIDIOCGFEATURE with the full requested length and
propagates the ioctl count (or throws on error).
Writes and feature operations time out after 250 ms; read uses timeoutMs.
All transport failures and invalid device arguments throw JavaScript Errors.

Layout updates are atomic per operation. Invalid updates fail the host even if
JavaScript catches the resulting Error. Clear LEDs before shrinking a grid if
existing positions would otherwise lie outside it. A successful setLeds clears
the current frame to black, preventing old colors from being assigned to a new
layout. The caller reads metadata again and supplies colors for the new layout
on its next frame. Missing frame data before the first frame is black.

## Host integration and failure behavior

`PluginHost` owns its engine as a QObject child. One instance serves one device;
all operations and destruction belong on its owning thread. It can be moved
with its children before use, using normal QObject thread-affinity rules. There
is no shared plugin state. The caller retains ownership of Transport and must
keep it alive longer than the host; transport calls occur on the host thread.
DeviceManager constructs and destroys both on a per-device QThread. Discovery
may load and validate without a transport, then call `attachTransport` before
initialization to bind the worker-created transport to the same module instance.

`load(path)` is single use. `probe(path, metadata, error, endpoint, accepted)`
creates a temporary host without a transport and reads all metadata. When an
accepted pointer is supplied, it also runs Validate. It never initializes the
plugin or opens a device. Probe code attempting transport I/O gets an Error.
Each probe and device host has an independent module instance.

After successful load, call initialize once, render repeatedly, then shutdown
once. Shutdown is explicit, never invoked by the destructor. Failed hosts do not
execute further lifecycle calls, including shutdown; later renders return false
without executing JavaScript. Lifecycle exceptions record file, line, and error
message. Non-Error thrown values are normalized to Errors at the host invocation
boundary; their diagnostic location identifies that boundary rather than the
original throw. Plugins should throw Error objects to preserve source locations.
Load, metadata, and Validate exceptions also fail the host.

`render` takes one RGB triple of integer bytes per LED; `renderFrame` accepts
compact `QList<QRgb>` frames for the worker mailbox. Both require exactly one
color per LED and expose the same RGB bytes to JavaScript. Invalid caller frames
return false with a diagnostic without executing the plugin or failing it.
The error accessor holds the most recent diagnostic; successful calls do not
clear previous diagnostics. Callers must inspect the boolean result.

Every lifecycle call has a wall-clock budget of 1000 ms by default (constructor
configurable, clamped to 1–60000 ms). Module evaluation plus metadata loading,
and each Validate call, are also guarded. A persistent native watchdog thread per host calls
QJSEngine::setInterrupted directly, independently of the engine event loop.
The watchdog sleeps between calls; hidraw output and feature operations use
one lazily started persistent helper per transport to bound synchronous kernel
requests. A timed-out transport permanently fails and safely abandons its helper;
healthy helpers are stopped and joined when the transport is destroyed.
Budget expiration permanently fails the instance with a clear diagnostic.
Pause counts in full and checks interruption at most every 5 ms. Scheduling and
engine unwinding add small overhead, so the budget is not a real-time deadline.

Transport implementations must bound every native operation: QJSEngine cannot
preempt a blocked C++ transport call. Reads must respect their timeout; other
operations must return promptly with an error on timeout. VirtualTransport never
blocks. Its public packet log records every operation, including attempted
failures, in order with kind, payload, requested length, timeout, and report ID.
Separate FIFO queues script normal and feature replies; empty queues simulate
timeout. nextError fails exactly the next operation. No hardware is accessed.
`featureResults` scripts exact return counts for feature writes; an empty queue
returns the full packet length.

QJSEngine is an in-process runtime, not an operating-system security sandbox.
Plugins are trusted installed code. In particular, ECMAScript module imports
are resolved by Qt; plugins must remain single-file and must not import other
modules. The lack of I/O globals does not make arbitrary hostile code safe.

## Complete original virtual plugin example

This minimal plugin uses an invented packet format: header `0xa5`, then RGB bytes.
The bundled [virtual.js](../plugins/virtual.js) additionally demonstrates changing
LED count at runtime.

```js
// Source: original work for Omaneon; no external protocol.
export function Name() {
    return "Example virtual strip";
}

export function Publisher() {
    return "Omaneon";
}

export function Type() {
    return "virtual";
}

export function Size() {
    return [2, 1];
}

export function LedNames() {
    return ["Left", "Right"];
}

export function LedPositions() {
    return [[0, 0], [1, 0]];
}

export function ControllableParameters() {
    return [{property: "enabled", label: "Enabled", type: "boolean", default: true}];
}

export function Initialize() {
    device.log("Example initialized");
}

export function Render() {
    const colors = device.colors();
    const packet = [0xa5].concat(enabled ? colors : colors.map(() => 0));
    device.write(packet, packet.length);
}

export function Shutdown(systemSuspending) {
    device.log(systemSuspending ? "Example suspending" : "Example stopped");
}
```
