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
| `Zones()` | Optional array of at most 256 zone specs; absent or `[]` means no zones. |
| `ControllableParameters()` | Optional array of parameter specs, at most 256; absent means `[]`. |
| `RefreshInterval()` | Optional integer milliseconds, 100–60000 inclusive, for running refreshes and absent polls. Read once at load time, including probes. A wrong type, out-of-range value or exception fails loading. |
| `Validate(endpoint)` | Optional, hid only: boolean indicating whether to open this endpoint. |
| `Initialize()` | Required; called once before rendering. |
| `Render()` | Required. Called once per delivered frame, plus worker refreshes and absent polls. Return exactly `true` for pending writes. |
| `Shutdown(systemSuspending)` | Required; called once after successful initialization, with a boolean (SMBus cleanup exception below). |

Repeated LED positions and names are allowed. `device.color` returns the first
LED at a repeated position. Coordinates are device cells, not normalized canvas
coordinates. Discovery supplies `Validate` with an object containing `bus`, `vendorId`,
`productId`, `interface`, `usage`, `usagePage`, `collection`, `path`, `serial`,
`name`, and `featureReports`. `featureReports` is an array of `{id, length}` objects,
ordered by report ID, covering all feature reports across the interface's top-level
collections. Each length is the sum of its Feature items' Report Size × Report Count
bits, rounded up to bytes, plus one for the report ID. Unnumbered reports use ID 0
and include hidraw's leading zero byte in that length. Missing or malformed report
descriptors and non-hidraw endpoints give an empty array. For real USB HID
endpoints, interface is the USB interface number;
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

`Zones()` is optional. A plugin that omits it or returns `[]` works as a single
whole device. When `Zones()` returns a nonempty array, each entry is an object
with these required fields:

- `id`: unique ASCII identifier matching `^[A-Za-z0-9][A-Za-z0-9._-]{0,63}$`,
  stable across label and LED-count changes.
- `name`: nonempty display string, at most 64 UTF-8 bytes.
- `size`: `[width, height]` integer cell counts, each 1–65536, defining the
  zone's own grid.
- `leds`: array of integer indices into `LedNames()` (`0..LedNames().length - 1`),
  at most 8192 entries; may be empty (for example an unused channel or header).
- `positions`: array of `[x, y]` integer cells inside the zone's `size`,
  matching `leds` length.

A zone with LEDs must be a rectangular part of the device grid: its `size` has
to fit inside `Size()`, and every LED's zone position must equal its device
position minus the zone's top-left cell. Splitting a device therefore leaves
every LED in place.

Extra fields on zone specs are reserved and ignored. When zones are declared,
every LED index in `0..LedNames().length - 1` must appear in exactly one zone.
Duplicate zone IDs, unknown or repeated LED indices, uncovered LEDs, invalid
sizes or out-of-range zone positions fail loading (and probing) with a clear
error. Empty zones are valid, including when `LedNames()` is empty. Splitting a
device affects only canvas sampling: the plugin still receives one flat color
list in `LedNames()` order via `device.colors()` and `device.color(x, y)`.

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
| `setSize([width, height])` | Replace grid size; every existing LED must still fit. With active zones, call `setZones` afterwards. |
| `setZones(zones)` | Replace zone declarations atomically, validated against the current LEDs using the `Zones()` rules. |
| `setAbsent(absent)` | Report whether the device is temporarily absent. Accepts only `true` or `false` and can be called only during Initialize or Render, including refreshes and polls. |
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
layout. If a plugin has active zones and calls `setLeds`, it must call
`setZones` with matching zone declarations before `Initialize` or `Render`
returns; returning without updating zones fails the host. The caller reads
metadata again and supplies colors for the new layout on its next frame.
Missing frame data before the first frame is black.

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

While the daemon's frame loop runs, it delivers frames at the configured rate
(30 per second by default), even when the colors stay the same. Plugins may
count `Render` calls to pace themselves. On a static effect the daemon waits
for each plugin to complete at least 100 mailbox calls with the same colors.
The count is per device so a plugin that drops frames still gets its full run.
A change wakes the daemon for a new run. Otherwise it wakes every 60 seconds.

Return the boolean `true` from `Render()` if a pass needs another call to
finish writing. The worker excludes that call from the settle count and the
daemon keeps delivering frames. Each continuation receives the latest colors
and must make progress even if they keep changing. Any other successful return
value, including `undefined`, `false`, or `1`, counts as a completion. Finish
deferred changes and periodic rewrites within 100 counted calls. Returning
`true` indefinitely prevents idle. The usual 1000 ms budget applies to each call.

A device that needs Render calls between those runs may export the pure metadata
function `RefreshInterval()`. After its first delivered frame, its worker waits up to that
many milliseconds after each successful Render completion before calling Render
again with the last delivered colors. A pending mailbox frame takes precedence;
normal completions reset the deadline, so a sufficiently fast frame loop adds no
refresh calls. Refreshes use the same execution budget and failure rules, stop
before Shutdown and throughout suspend, and do not run for failed hosts. An LED
count change requires a matching new frame before refreshing can continue.
Refresh calls do not count toward the 100-call settle run: an old-color repeat
must not advance settling for newly submitted colors. These calls never render
or sample the canvas, wake the daemon, change `status.idle`, or alter its 60-second
refresh cadence. For a running device without the export, Render follows the
daemon's frame loop alone.

A plugin can call `device.setAbsent(true)` when its endpoint remains connected
and the device is temporarily off, such as a headset behind a wireless receiver.
The host keeps the device listed with state `absent` and an empty error. Calling
`device.setAbsent(false)` returns it to `running`. Changes take effect when
Initialize or Render returns successfully. Repeating the same value has no
effect. Calls during module evaluation, metadata, Validate, probes or Shutdown,
and calls with nonboolean arguments, throw JavaScript Errors. Lifecycle failures
take precedence and publish `failed`.

While absent, the worker discards pending and newly submitted frames. Parameter
updates return `device_unavailable`. The worker polls through Render at
`RefreshInterval()` or, without the export, every 1000 ms. The interval starts
at completion of the Initialize or Render call that reported absence and starts
again after each poll completes. A poll uses the last delivered colors, trimmed
or padded with black to the current LED count. It uses all black if no frame has
been delivered. Polls have the usual Render budget and do not sample the canvas
or count toward the settle run. When the device stays absent, polls leave the
daemon idle if it was already idle.

The plugin must identify the device again before writing to it when it returns.
Reporting it present wakes the daemon for a fresh settle run, and regular
worker refreshes resume after the next delivered frame. Stop and suspend
interrupt the poll wait. A successfully initialized absent device still receives
one `Shutdown(systemSuspending)` call, with the usual cleanup rules.

After successful load, call initialize once, render repeatedly, then shutdown
once. Shutdown is explicit, never invoked by the destructor. Failed HID/virtual hosts do not
execute further lifecycle calls, including shutdown; SMBus hosts attempt one
Shutdown after Initialize was attempted, with bus I/O disabled on failure; later renders return false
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

Every lifecycle call has a monotonic elapsed-time budget of 1000 ms by default (constructor
configurable, clamped to 1–60000 ms). Module evaluation plus metadata loading,
and each Validate call, are also guarded. A persistent native watchdog thread per host calls
QJSEngine::setInterrupted directly, independently of the engine event loop.
The host also checks the deadline when the call returns, covering native I/O
that finishes before the watchdog thread gets a chance to run.
The watchdog sleeps between calls; hidraw output and feature operations use
one lazily started persistent helper per transport to bound synchronous kernel
requests. A timed-out transport permanently fails and safely abandons its helper;
healthy helpers are stopped and joined when the transport is destroyed.
Budget expiration permanently fails the instance with a clear diagnostic and
logs one journal warning containing the device, lifecycle call name, elapsed
time, bus operation count (including an operation interrupted or still in
progress at expiry), and slowest operation kind and duration, without register
addresses, values, or payload contents. Ordinary runtime failures during
Initialize, Render, and healthy Shutdown are also logged to the journal.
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
LED count and updating zones at runtime.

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

## SMBus plugins

SMBus plugins require three additional exports:

| Export | Contract |
| --- | --- |
| `Addresses()` | Array of 1–4 distinct integer 7-bit addresses, each `0x08`–`0x77`. Reserved addresses, duplicates and other values reject the plugin. |
| `MatchAdapter(adapter)` | Strict boolean; pure metadata filtering, before a bus object or device node is opened. |
| `Probe(bus)` | Strict boolean; positive read-only identification of the bound slave. Only `true` grants write authority for this session. |

`adapter` contains `{name, pciVendor, pciDevice, pciSubsystemVendor,
pciSubsystemDevice, pciClass}`. PCI fields are integers read from sysfs, with
`pciClass` containing the full 24-bit class code. The host exposes only adapters
whose nearest PCI ancestor has complete readable identity and display-controller
class `0x03xxxx`. Chipset SMBus controllers (`0x0c05xx`) and adapters without
PCI identity are denied before plugins see them. A plugin cannot override this
policy. MatchAdapter should further narrow the adapter and PCI identity to its
supported hardware. Metadata and module top level cannot access `device.smbus`.

For every matching adapter and declared address, Probe runs on a device worker,
using a new module instance. Its argument is a frozen object with exactly one
method: `readByteData(command)`. Every other operation is unavailable and calling
it throws. There is no slave-address argument, adapter selector, raw I2C, quick
command, send/receive byte, process call, word read or block read. Commands are
integer bytes (0–255). A probe permits at most 64 read transactions and has the
normal 1000 ms watchdog budget. A bus error (including NACK or timeout), thrown
exception, nonboolean result or exceeded limit rejects the candidate. Catching
a bus error or read-limit exception and returning true still rejects it.
During initial discovery, these failures mean absence. They create no failed
device, trigger no automatic retry and run neither Initialize nor Shutdown.
An adapter change, resume or daemon restart can trigger a fresh probe. Previously
identified devices also get bounded retries on resume and after runtime failure.
Unrelated HID hotplug does not re-probe unchanged adapters.
All plugins' probes on a single adapter are serialized. Waiting workers check
for stop requests; waiting for this lock is outside the JS execution budget.

After a true Probe, that same module instance runs Initialize, Render and
Shutdown with a full `device.smbus` object:

| Method | Result and bounds |
| --- | --- |
| `readByteData(command)` | Integer byte, 0–255. |
| `writeByteData(command, value)` | `true`; integer value 0–255. |
| `writeWordData(command, word)` | `true`; integer word 0–65535, SMBus low byte first. |
| `writeBlockData(command, bytes)` | `true`; number array or Uint8Array of 1–32 integer bytes, using counted SMBus block-write semantics. |

All commands must be integer bytes. Validation and transport errors throw.
The address and adapter are fixed by the host and cannot be changed by a
plugin; each operation targets only the positively identified address.
`device.write`, `read`, `sendFeatureReport` and `getFeatureReport` throw for
SMBus plugins. `device.smbus` is undefined for HID and virtual plugins, and
until a successful Probe for SMBus plugins. A retained Probe argument grants
no additional operations.

Each adapter shares one mutex and backend across all of its device workers.
The lock covers slave selection and the entire individual bus operation. A
sequence such as pointer write, pause, then data is **not atomic against other
programs**, kernel traffic, or other logical adapters connected to the same
wires. Plugins must not assume global ownership; stop competing RGB programs
before manual hardware checks. Separate Omaneon devices on the same adapter
may interleave between operations, so plugins must declare each slave only once.
The first plugin returning true for an adapter/address owns its lifecycle;
later plugins are not probed for that claimed address.

An SMBus Initialize exception publishes a failed device and prevents Render
and further bus I/O. Shutdown is still invoked exactly once, including after
failed Initialize. Plugins are responsible for writing nothing if they never
took over; the host also refuses all SMBus I/O during failed-host cleanup.
When the host refuses an SMBus operation (before positive identification, after
host failure, or when interrupted), the thrown JavaScript `Error` carries
`code === "host_refused"`, whereas transport and bus errors omit that code so
cleanup can distinguish a host refusal from a real bus error.
Normal healthy Shutdown can use the full bound interface. Watchdog interruption
is cleared only to allow this single cleanup callback; cleanup has its own
budget. Devices that never completed Initialize remain failed without automatic
retry until adapter removal/change or suspend/resume. Devices that completed
Initialize and later failed at runtime receive bounded automatic recovery
retries (1, 2, 4, 8, and 16 seconds by default). After the old worker exits,
each new session starts with MatchAdapter, Probe, and Initialize in a fresh
worker and module instance. A busy adapter or a timed-out kernel request still
in flight consumes a retry without starting a new probe. Once the request
retires, a worker can replace the failed backend under the adapter lock while
other devices retain their sessions. Catching the timeout in JavaScript does
not grant the old session access to this replacement. A failed Probe during
recovery keeps the device listed as failed with its reason. The retry allowance refills
only after a sustained healthy period (60 seconds by default), and suspend,
shutdown, adapter removal, or adapter change cancels or supersedes pending
retries. Because cleanup on a failed host cannot write to the bus, a device may
remain in direct mode across recovery; the new session reads whatever hardware
state is present as its original value rather than guessing.

Endpoint IDs are `smbus:<PCI address>:<adapter-name hash>:0x<slave>`. The hash
is the first 16 hex digits of SHA-256 over the UTF-8 adapter name. Kernel adapter
numbers are excluded, so renumbering across reboots preserves identity. A name
change changes identity. Duplicate names under the same PCI function are denied
because they cannot be assigned an unambiguous stable ID. `devices.list` includes
`type: "smbus"` and `adapter` (the adapter name); `plugins.list` includes `type`.
Each probe result and device creation has a journal audit line with adapter name,
PCI IDs/class, slave address and plugin path, without bus data.

### Complete fictional SMBus plugin

This original example describes invented hardware, not an ASUS protocol. It
requires two read-only identity bytes before any writes and retains that state
in the same module for Initialize. Its metadata intentionally uses fictional
PCI IDs and adapter name, so it cannot match the owner's hardware.

```js
// Source: original fictional protocol for Omaneon; no external protocol.
let takenOver = false;

export function Name() { return "Fictional GPU light"; }
export function Type() { return "smbus"; }
export function Addresses() { return [0x60]; }
export function MatchAdapter(adapter) {
    return adapter.name === "Fictional display lighting adapter"
        && adapter.pciVendor === 0x1234 && adapter.pciDevice === 0x5678
        && adapter.pciSubsystemVendor === 0x1234
        && adapter.pciSubsystemDevice === 0x0001
        && adapter.pciClass === 0x030000;
}
export function Probe(bus) {
    return bus.readByteData(0xa0) === 0x46 && bus.readByteData(0xa1) === 0x4c;
}
export function Size() { return [1, 1]; }
export function LedNames() { return ["Light"]; }
export function LedPositions() { return [[0, 0]]; }
export function Initialize() {
    if (device.smbus.readByteData(0xa2) !== 1) {
        throw new Error("Unsupported fictional firmware");
    }
    device.smbus.writeWordData(0x10, 0x0100);
    device.smbus.writeByteData(0x11, 1);
    takenOver = true;
}
export function Render() {
    device.smbus.writeBlockData(0x20, device.colors());
}
export function Shutdown(systemSuspending) {
    if (takenOver) {
        device.smbus.writeByteData(0x11, 0);
        takenOver = false;
    }
}
```
