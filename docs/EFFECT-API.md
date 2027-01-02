# QML effect API

Effects are original `.qml` files with an `Item` root. The file base name is the
ID. Use only code and assets with sources permitted by [CLEAN-ROOM.md](CLEAN-ROOM.md).
The host fills the root to the canvas; use anchors, fractions of width/height,
and normalized geometry rather than fixed pixel dimensions.

The root declares `readonly property string name`, an optional readonly string
`description`, and an optional readonly `var parameters` array. Specs use the
[plugin parameter API](PLUGIN-API.md): `property`, `label`, `type`, `default`,
optional numeric `min`, `max`, `step`, or combobox `values`. Every spec requires a
writable root property. Types are `number`, `boolean`, `color` (`#rrggbb`), or
`combobox` (a member string). Defaults, bounds, steps, types, duplicate properties
and unknown updates are validated by the same code as device plugins. Updates
are transactional: a failed candidate never replaces the active effect.

Declared host inputs are `time` (real seconds), `accent`, `background`, and
`foreground` (colors), and `palette` (a var array of colors; on Qt 6.12 declare it as
`override property var palette: []` to override Item’s UI palette). Palette order is
**red, yellow, orange, green, cyan, blue, magenta**. Missing or malformed theme
entries use per-key defaults. Both named and ANSI-numbered Omarchy theme files
are supported. Named keys take precedence. Otherwise color1 maps to red, color2
to green, color3 to yellow, color4 to blue, color5 to magenta and color6 to cyan.
Absent orange is the RGB midpoint of red and yellow. Accent falls back to color4;
background and foreground fall back to color0 and color7. Empty files keep defaults. The host updates these inputs on the running root
when the theme changes, without reloading the effect. Derive all motion from
`time`; do not use animations or timers. The same sequence of render times,
palette, parameters, and host inputs must produce the same images. An effect
that never moves should omit `time`, audio inputs, and `screen`. The host
treats it as static and stops its frame loop once the devices show it, which
brings the daemon's CPU use close to zero. An effect that declares `time`, any
audio input, or `screen` is rendered every frame.

## Audio host inputs

An effect may declare any subset of these writable root properties:

| Input | QML declaration | Meaning |
|---|---|---|
| `audioLevel` | `property real audioLevel: 0` | Mono RMS level |
| `audioBass` | `property real audioBass: 0` | Strongest spectral amplitude in 20–250 Hz |
| `audioMid` | `property real audioMid: 0` | Strongest spectral amplitude in 250–4000 Hz |
| `audioTreble` | `property real audioTreble: 0` | Strongest spectral amplitude in 4000–16000 Hz |
| `audioSpectrum` | `property var audioSpectrum: []` | Array of 32 logarithmic spectral bands |

All scalar values and array elements are in 0–1. The host initializes declared
inputs to zero (the spectrum to 32 zeros) and updates only declared inputs each
frame. Audio names are reserved, like `time` and the theme inputs: parameter
metadata cannot reuse them. Scalar inputs must be writable `real` properties;
the spectrum must be a writable `var`. Defaults and bindings are replaced by the host.
An audio effect keeps rendering even without `time`, with no source, after a
capture start failure, or in silence. The daemon captures the default sink's
monitor through PipeWire; there is no source setting. A capture-sink stream with
no explicit target lets the session manager link the default sink's monitor and
move the stream when the default sink changes. It requests interleaved F32 stereo
at 48 kHz and reads the negotiated format. Missing PipeWire, a missing sink and
silence are non-fatal: the effect keeps running with zero inputs.

Analysis uses the reported sample rate (48 kHz is typical), with consecutive,
non-overlapping 2048-sample mono blocks, a symmetric Hann window, and Omaneon's
own iterative radix-2 FFT. Interleaved channels are averaged to mono; non-finite
samples become zero and samples are clamped to −1..1 before downmixing. Spectrum
band `i` covers `[30 * (16000/30)^(i/32), 30 * (16000/30)^((i+1)/32))` Hz.
Each band takes the maximum window-normalized, single-sided FFT amplitude among
bin centers in that interval. For a band without a bin center, the amplitude at
its geometric center frequency is interpolated linearly between the neighboring
FFT bin amplitudes. Thus narrow low bands respond at this FFT resolution. Empty
bands whose center is above Nyquist stay zero. Bass/mid/treble use the same
maximum amplitude over their ranges (lower bound inclusive, upper exclusive,
except treble includes 16000 Hz). `audioLevel` uses unwindowed mono RMS.
Amplitudes map linearly from −60..0 dBFS to 0..1, clamped; values at or below
−60 dBFS map to zero. A full-scale bin-centered sine has spectral amplitude 1;
its RMS level is about −3 dBFS.

Every completed block smooths the mapped levels and bands with a 30 ms attack
and 250 ms release: `value += (target - value) * (1 - exp(-blockSeconds/tau))`.
Values below 0.0001 snap to zero, ending the release tail in silence. Given the
same sample stream and sample rate, analysis is deterministic regardless of
callback chunk sizes. Frames between completed blocks reuse the last values;
initial incomplete blocks produce zeros. No PCM for 250 ms resets all values to
zero. Continuous PCM at or below −60 dBFS on every channel for 250 ms also resets
all values to zero. A rate/channel change or source-reported discontinuity discards
partial analysis.

The daemon owns an injectable `AudioSource` (`src/audiosource.h`). `start` and
`stop` run on the daemon thread; the source may deliver serialized PCM callbacks
from a capture thread, with explicit frame count, channel count (1–64), and sample
rate (1–768000 Hz). Invalid formats reset analysis.
A null PCM buffer signals a lost stream/discontinuity. `stop` must quiesce callbacks,
also after a failed `start`. Callbacks only copy interleaved PCM into a mutex-protected
mailbox of at most 8192 frames (up to 64 channels). Each frame drains it, sanitizes
and downmixes, and analyzes at most four blocks on the daemon thread, keeping FFT
and QML off the capture thread. PipeWire runs a thread loop without RT_PROCESS;
its stream is disconnected/destroyed under the loop lock before stopping/joining
the loop. Source state is read through a mutex-protected snapshot, with no Qt
object calls from the capture thread.
Overflow drops queued older PCM and resets analysis to avoid growing latency.
The callback does not retain the daemon and each session has its own mailbox.

Capture starts only after successfully loading an audio effect. Successful
replacement stops the previous session and clears analysis, then starts a fresh
session if the new effect uses audio. Failed effect loads preserve the session.
Installing/replacing a source follows the same rules. Suspend and destruction
stop capture; resume starts it again only for an audio effect. Without an audio
effect there is no capture, buffering, or analysis. No test opens a real stream.
The performance budget below still applies to audio effects.

`omaneon status` and `omaneon status --json` report `audio`, an object with a
`state` string and an `error` string when unavailable:

| State | Meaning |
|---|---|
| `inactive` | The active effect declares no audio input, or capture is suspended for sleep |
| `connecting` | The source is connecting, or a streaming link has not delivered its first PCM yet |
| `capturing` | PCM is arriving with samples above −60 dBFS on at least one channel |
| `silent` | Connected PCM is quiet; after sound, all channels must stay at or below −60 dBFS for 250 ms |
| `no-sink` | The stream is paused/unlinked, or PCM stopped arriving for 250 ms |
| `unavailable` | No source is installed, startup failed, or the PipeWire connection/stream failed; `error` explains why |

Silence detection uses raw PCM before mono downmixing, independently of the FFT's
smoothed levels. Sound resumes `capturing` immediately. Startup quiet PCM reports
`silent` immediately. Unlinked/unavailable streams clear analysis immediately;
connecting streams start with zero inputs. A PipeWire connection failure is
reported without stopping the effect; reselecting the effect retries capture.

## Screen host input

Declare `property var screen: null` on the effect root to request the screen.
The property must be writable and is reserved from parameter metadata. The
host replaces its initializer with a null image and supplies the latest frame
as an opaque Qt image value when it changes. Use `ScreenView` from
`Omaneon.Effects 1.0` to draw the image on either renderer:

```qml
import QtQuick
import Omaneon.Effects 1.0

Item {
    id: root
    readonly property string name: qsTr("Screen mirror")
    property var screen: null

    ScreenView {
        anchors.fill: parent
        frame: root.screen
    }
}
```

Frames are stretched to fill the 320×200 canvas, preserving the full screen
area. `ScreenView` paints black for a missing frame. Its optional `saturation`
ranges from 0 (grayscale) through 1 (original colors, the default) to 2.
Its optional `smoothing` is an exponential blend time constant of 0–1 seconds.
The default, 0, shows new frames immediately. For smoothing, declare the
root's `property real time: 0` and bind the view's `time` to it. Each changed
frame blends from the previous rendered image using that clock. The first
frame after loading or a missing frame is displayed immediately. Given the same
sequence of inputs and render times, the blend produces the same images.

The daemon owns an injectable `ScreenSource` (`src/screensource.h`).
A source delivers borrowed CPU-readable frames in display orientation, with
serialized callbacks that can run on a capture thread. A null image invalidates
the latest frame. A callback copies the pixels directly into a canvas-sized
image and replaces the previous image in a mutex-protected slot. No full-size
images are retained. QML and Qt object calls stay on the daemon thread.
`stop()` quiesces callbacks even after a failed `start()`.

Capture starts after a screen effect loads successfully. Effect replacement
clears the previous session and restarts capture if the new effect uses
`screen`. Parameter edits to the active screen effect and failed effect loads
preserve the session. Suspend and shutdown stop capture. Resume restarts capture
for a screen effect that was active before suspend, unless its request was
denied. A static or audio-only effect has no screen mailbox.

The daemon asks the desktop's ScreenCast portal for one source with the cursor
hidden: a monitor, a window or a region, whichever the owner picks in the
consent dialog. Once granted, it reads CPU-mapped PipeWire video at up to 30 fps. The
portal may return a single-use restore token that lets it grant the same source
on the next start. Omaneon stores it in a private file under the user's state
directory and saves the replacement provided by the portal. If the portal
cannot restore the grant, it prompts for consent during the request.

`omaneon status` and `omaneon status --json` report `screen` with a `state`
string and an `error` string when unavailable:

| State | Meaning |
|---|---|
| `inactive` | The effect declares no screen input, or the daemon is suspended |
| `requesting` | The source is connecting or waiting for permission |
| `capturing` | The source is streaming |
| `denied` | The screen capture request was cancelled or denied |
| `unavailable` | No source is installed, or startup or streaming failed. `error` explains why |

The effect continues rendering with an empty screen input while waiting for
frames or after denial or failure. Reselecting the effect starts a new session.

## Parameters and loading

Effect color defaults may be a hex color or one of `accent`, `background`,
`foreground`, `red`, `yellow`, `orange`, `green`, `cyan`, `blue`, `magenta`.
A key default follows that theme color until explicitly changed.
`effect.get` and `effects.list` include the resolved hex `value` and a `linked`
key for linked colors. Setting a hex color unlinks; setting a key re-links, for
example `omaneon effect color=accent`. The window's Theme toggle restores the
default link (or accent for a literal default); choosing a swatch unlinks.
Device plugin parameters accept only literal hex colors.

Bundled solid links to accent; gradient links from accent to background.
Theme breathe interpolates between linked first/second colors over period seconds;
Aurora drifts soft bands using the full palette, controlled by speed, scale and intensity.
Spectrum shows 32 audio bars in palette order, controlled by gain and vertical mirroring.
Ambilight mirrors the screen across the canvas with saturation and smoothing
controls. Its default blend time constant is 0.15 seconds.

```qml
// Source: original work for Omaneon; no external effect sources.
import QtQuick

Item {
    id: root
    readonly property string name: qsTr("Example solid")
    readonly property string description: qsTr("Fill every LED with one color")
    property real time: 0
    property color accent: "#ffffff"
    property color color: accent
    readonly property var parameters: [
        {property: "color", label: qsTr("Color"), type: "color", default: "accent"}
    ]
    Rectangle {
        anchors.fill: parent
        color: root.color
    }
}
```

Discovery uses `OMANEON_EFFECT_PATH` (colon-separated, including an empty override)
when set; otherwise `effects` under the host configuration directory
(`OMANEON_CONFIG_DIR`, `$XDG_CONFIG_HOME/omaneon`, or `~/.config/omaneon`), then
`/usr/share/omaneon/effects`. When `OMANEON_EFFECT_PATH` is set, its first
directory is the user's effects directory; if it is set and empty there is no
user directory, and import and delete fail with an error.
The first healthy file with an ID wins. Rejected overrides do not shadow bundled effects. Discovery reports broken files
with their errors; they cannot be activated. The daemon also includes an embedded
solid fallback so source builds can start without installing system effects. Startup
restores a healthy saved selection independently; otherwise it uses bundled solid,
then a minimal solid compiled separately into the binary if discovery has no usable solid.

Each candidate has a separate QML engine without daemon or UI context properties.
Local components are created synchronously when ready; incomplete asynchronous
imports fail without changing the active effect. QML errors and binding warnings
during creation reject the candidate. A persistent watchdog interrupts JavaScript
after 1000 ms during creation or frame evaluation. Runtime errors freeze the last
good frame and report a warning until another effect is selected. Effects are trusted local QML programs,
not a security sandbox: Qt APIs and native scenegraph code remain in-process.

Rendering uses a hidden 320×200 canvas, opaque black clear, premultiplied RGBA
storage, then RGB readback. OpenGL uses QQuickRenderControl, an offscreen context,
and an FBO; software uses the same control with a paint-device image. Neither
creates a visible window. `OMANEON_RENDER_BACKEND=software|opengl` forces selection;
a forced OpenGL failure is reported rather than hidden by software fallback.
Headless offscreen startup defaults to software. Backend selection is fixed for
the process. Plain rectangles work in both backends; GPU-specific effects should
expect backend restrictions. Ambilight also imports the host-provided
`Omaneon.Effects` module.

Minimum control socket methods:

- `effect.set {"id":"rainbow","parameters":{"speed":0.5}}` selects an effect,
  restoring its last-used values (defaults on first selection), and returns its state.
  With only `parameters`, updates the active effect. Updates merge; omitted values stay unchanged.
- `effect.get` returns `{"id":"…","parameters":[spec with current value,…]}`.
- Invalid IDs, parameters or QML return `invalid_params` and preserve active state.
- `color.set` selects solid with the given color; `color.get` returns the last solid
  color. `status` includes `effect`, `renderBackend`, `audio` and `screen` (see above).

`effects.list` returns all discovered effects, including rejected entries with their
error, name, description, validated parameter specs and a boolean `user` flag
indicating whether the entry belongs to the user's effects directory. `canvas.get` returns an
on-demand PNG snapshot; `layout.get` returns effective device placements.
Effect selection and parameter values persist in state.json (see ARCHITECTURE.md).
The CLI supports `effects [--json]`, `effects import <file> [--as <id>] [--replace] [--trust] [--json]`,
`effects export <id> <file> [--replace] [--json]`, `effects delete <id> [--json]`,
`effect [--json]`, and
`effect [id] [name=value ...] [--json]`. Values follow each parameter's declared
type; booleans use `true` or `false`, colors use `#rrggbb` or a theme key.
`omaneon theme [--json]` prints the current theme colors and mode.
The window previews the daemon canvas and edits effects and device parameters.
The canvas editor edits persistent placements through layout.set and layout.reset.

## Sharing effect files

Effects are shared as single self-contained `.qml` files, transferred verbatim
as base64-encoded UTF-8 bytes over the control socket (`effects.import`,
`effects.export`, `effects.delete`) so only the daemon writes to the user's
effects directory and the client reads and writes the user's chosen paths
(compatible with `ProtectHome=read-only` and `PrivateTmp=yes`). Current parameter
values are not included in exported files; original source bytes (including
comments, line endings, UTF-8 BOM and final newline presence) round trip
identically.

- **Size and encoding**: sources larger than 256 KiB or not valid UTF-8 are
  rejected by both the client and the daemon.
- **Trust warning**: because an effect is a QML program that runs with the
  user's permissions and has no sandbox, nothing from a file is executed or
  stored until the user accepts the warning ("Warning: An effect is a program
  that runs with your user permissions. Only import effects from an author you
  trust."). The window reads the chosen file once and shows this warning on
  every import with Cancel initially focused before sending anything to the
  daemon; taken bundled names require renaming, taken user names offer rename
  or explicit replace, and a new effect is highlighted in the list without
  selecting it. The CLI prompts interactively on a terminal; `--trust` accepts in
  advance and is required without an interactive terminal or with `--json`.
  `effects.import` requires `"trust": true`. With `--json`, stdout contains only
  JSON and never the warning or prompt.
- **IDs and collisions**: import IDs come from the file name (stripping `.qml`)
  or `--as <id>` and allow only ASCII letters, digits, `-` and `_`, starting
  with a letter or digit (never a path), up to 251 characters so `<id>.qml`
  fits within the 255-byte file name limit. Imports never shadow bundled effects
  (in `/usr/share/omaneon/effects` or embedded `:/effects`, even if the bundled
  copy is broken) and suggest `--as`. Replacing an existing user effect requires
  `--replace` (`"replace": true`).
- **Atomicity and live reload**: after acceptance, `effects.import` validates
  the candidate fully (with the same checks as discovery, plus validation with
  any still-valid remembered parameter values for both active reloads and
  inactive replacements) before staging to a hidden temporary file inside the
  pinned user effects directory, syncing it, publishing atomically (using
  `RENAME_NOREPLACE` unless `replace` is true), updating the catalogue and
  flushing `state.json` when saved parameters change. A failed validation, write
  or reload leaves no new, changed or staging file and preserves the catalogue
  and active effect. Replacing the active effect reloads it, keeping remembered
  parameter values that remain valid and using defaults for the rest. Importing
  a different effect leaves the active effect, its clock, audio capture and
  screen capture untouched.
- **Export and delete**: `effects.export` returns the source of any listed
  bundled or user effect (including a broken one when no healthy entry exists,
  with a healthy entry winning when both exist, subject to the same size and
  UTF-8 checks); the CLI writes the destination file atomically and never
  overwrites an existing file without `--replace` (closing the existence race
  with `RENAME_NOREPLACE`). `effects.delete` removes only regular `.qml` files
  directly inside the user's effects directory (including hand-placed broken
  files whose names are not legal import IDs, without permitting path traversal
  or deleting/writing through symlinks). Bundled effects and the currently
  active user effect are refused; deleting a hand-placed user shadow reveals the
  bundled effect again. Profiles referencing a deleted effect keep returning
  `invalid_profile`.

## Performance

Every bundled effect must stay within 8% of one CPU core on the GPU backend and
12% on the software backend at 30 fps. Measure daemon process CPU over five seconds
of steady state with one virtual device, after warmup, on each backend.
Avoid per-pixel item grids: bind only a few properties to `time`, and reuse static
gradients or geometry. Derive motion from translations where possible.

`status.renderMs` is the recent average time in milliseconds spent rendering the
effect and reading back the canvas, excluding sampling and device I/O. It uses a
30-frame exponentially weighted average after startup. The CLI and canvas info
line show this cost; process CPU remains the budget measurement because rendering
can also involve worker threads.

The host targets 30 fps by default. Set integer `fps` (1–60) in `config.json`
and restart the daemon to change it. `status.fps` reports the target and
`status.measuredFps` reports completed frames per second over a two-second
monotonic sliding window. Frame-rate measurement does not affect effect time.
On a static effect the frame loop stops after the output settles, so
`status.measuredFps` falls to zero and `status.idle` is true.
LED colors average pixel centers in a rotated, placed device grid-cell footprint;
clipped or tiny footprints always sample at least one canvas pixel.
