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
`time`; do not use animations or timers. The same time, palette and parameters
must produce the same image. An effect that never moves should not declare
`time` at all: the host treats an effect without that property as static and
stops its frame loop once the devices show it, which brings the daemon's CPU
use close to zero. An effect that declares `time` is rendered every frame.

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
when set; otherwise `~/.config/omaneon/effects`, then `/usr/share/omaneon/effects`.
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
expect backend restrictions. Bundled effects need only `QtQuick`.

Minimum control socket methods:

- `effect.set {"id":"rainbow","parameters":{"speed":0.5}}` selects an effect,
  restoring its last-used values (defaults on first selection), and returns its state.
  With only `parameters`, updates the active effect. Updates merge; omitted values stay unchanged.
- `effect.get` returns `{"id":"…","parameters":[spec with current value,…]}`.
- Invalid IDs, parameters or QML return `invalid_params` and preserve active state.
- `color.set` selects solid with the given color; `color.get` returns the last solid
  color. `status` includes `effect` and `renderBackend`.

`effects.list` returns all discovered effects, including rejected entries with their
error, name, description and validated parameter specs. `canvas.get` returns an
on-demand PNG snapshot; `layout.get` returns effective device placements.
Effect selection and parameter values persist in state.json (see ARCHITECTURE.md).
The CLI supports `effects [--json]`, `effect [--json]`, and
`effect [id] [name=value ...] [--json]`. Values follow each parameter's declared
type; booleans use `true` or `false`, colors use `#rrggbb` or a theme key.
`omaneon theme [--json]` prints the current theme colors and mode.
The window previews the daemon canvas and edits effects and device parameters.
The canvas editor edits persistent placements through layout.set and layout.reset.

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
