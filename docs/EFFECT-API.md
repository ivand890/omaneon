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
`foreground` (colors). The host sets time explicitly before rendering. Derive
all motion from it; do not use animations or timers. The same time and parameters
must produce the same image. Accent is read from the Omarchy theme at load;
background and foreground are currently black and white. Live theme sync is a
future extension at the host input assignment seam.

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
        {property: "color", label: qsTr("Color"), type: "color", default: accent.toString()}
    ]
    Rectangle {
        anchors.fill: parent
        color: root.color
    }
}
```

Discovery uses `OMANEON_EFFECT_PATH` (colon-separated, including an empty override)
when set; otherwise `~/.config/omaneon/effects`, then `/usr/share/omaneon/effects`.
The first file with an ID wins, even if broken. Discovery reports broken files
with their errors; they cannot be activated. The daemon also includes an embedded
solid fallback so source builds can start without installing system effects.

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
type; booleans use `true` or `false`, colors use `#rrggbb`.
The window previews the daemon canvas and edits effects and device parameters.
The canvas editor edits persistent placements through layout.set and layout.reset.
