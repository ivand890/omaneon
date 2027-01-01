# Architecture

The daemon, control socket, virtual device discovery and per-device JavaScript
workers, Linux hidraw access and the effect engine core are implemented
(see [DECISIONS.md](DECISIONS.md)).

```text
            omaneon (window, CLI)
                    |  local socket
                    v
  +-------------- omaneon daemon ---------------+
  |                                             |
  |  Effect renderer  ->  Canvas  ->  Sampler   |
  |  (QML / shaders)     (RGBA)     (layout)    |
  |                                    |        |
  |                          Output correction  |
  |                                    |        |
  |                             Device manager  |
  |                                    |        |
  |                        Plugin host (JS)     |
  +------------------------------------|--------+
                                       v
                          hidraw / libusb / i2c-dev
```

## Frame loop

1. The effect renderer draws the active effect to an offscreen RGBA canvas at
   a fixed rate.
2. The sampler averages canvas pixels in each LED's footprint, taken from the layout.
3. OutputCorrection transforms sampled colors with global or per-device settings.
4. The device manager hands each device its corrected colors.
5. The plugin for that device turns colors into packets and writes them.

The daemon uses QGuiApplication and a hidden QQuickRenderControl canvas at
320×200. EffectRenderer selects OpenGL once at startup, or software for headless
operation. The isolated effect engine receives explicit time and declared theme,
audio and screen inputs, without daemon objects. Candidate loads are transactional.
See [EFFECT-API.md](EFFECT-API.md) for discovery and parameter contracts.

At the configured frame rate (default 30 fps, `config.json` key `fps`, integer 1–60),
the main thread renders one canvas, then samples every running device. Changes apply
on daemon restart; invalid values log a warning and fall back to 30.
A single-shot timer schedules the next future deadline after rendering: overrun
frames are skipped. Device workers independently replace pending frames in their
existing mailboxes. Daemon::FrameSource remains an injectable testing seam.

The frame loop stops when there is nothing to show. An effect whose root declares
no `time` property, audio inputs, or `screen` property is static. Once every
running device has been handed the same colors for 100 consecutive frames,
and its plugin has completed 100 Render calls with them (a worker slower
than the frame rate drops mailbox frames, so
submissions alone do not count), the daemon stops rendering, sampling and
feeding devices, and `status.idle` becomes true. Anything that can change the
output wakes it: an effect, color, theme, layout, output or device-parameter
change, a device appearing, returning from `absent` or restarting, and resume
from sleep. While idle it also wakes by itself every 60 seconds and runs another
100 frames, so each device gets its periodic full rewrite. The loop feeds every
frame to the worker mailboxes because device plugins use Render calls as their clock (see
[PLUGIN-API.md](PLUGIN-API.md)); 100 frames cover a plugin's 60-call keepalive
plus its slowest rate-limit interval. Animated effects, and daemons with a
FrameSource, never go idle.

A plugin may request a shorter device refresh cadence with the optional pure
metadata export `RefreshInterval()`: an integer from 100 through 60000 milliseconds,
validated once during loading (including probes). Invalid values or exceptions
reject the plugin. For each requesting device, the worker arms one monotonic
deadline after its first delivered frame. Its existing condition-variable wait
also serves as the timer; no extra thread or main-thread timer is needed. When
the interval since the last successful Render completion expires, it repeats
Render with the last delivered colors. Pending mailbox frames take precedence
and reset the deadline on completion, so active frame delivery adds no redundant
calls. A changed LED count waits for a matching new frame. Refresh completions
are excluded from `renderedFrames`: repeating an old frame must not advance the
daemon's settle count for new colors. The worker stops refreshing before
Shutdown, including suspend, and failed hosts never refresh.
This does not render or sample the canvas: `status.idle` stays true and the
daemon's 60-second refresh timer is unchanged. Plugins without the export keep
the existing cadence.

An `absent` device receives no sampled frames. Its worker uses the same deadline
to poll through Render at `RefreshInterval()` or every 1000 ms by default, measured
from the completion of Initialize or Render. Polls reuse the last delivered
colors or start with black and contribute no `renderedFrames`. A poll wakes the
daemon when it reports recovery or failure. A return to `running` starts a fresh
settle run, and the worker waits for a new frame before arming regular refreshes.

## Screen input

The daemon starts its screen source when the active effect requests `screen`.
The source requests a monitor or window through the ScreenCast portal over asynchronous
D-Bus calls. Only a successful grant can open the portal's PipeWire remote.
The PipeWire loop delivers borrowed CPU images and returns every dequeued buffer
after the callback. The callback copies each frame directly onto a canvas-sized
image and replaces the latest image in a mutex-protected mailbox. The render
thread passes it to QML as an image value. The `ScreenView` item paints the
image through Qt Quick on either backend. Capture is stopped on effect
replacement, suspend, shutdown, and portal revocation. Each new session starts
with an empty mailbox. Tests inject the source or use synthetic buffers.
See [EFFECT-API.md](EFFECT-API.md) for the source and status contracts.

## Output correction

The sampler produces display-space RGB bytes. Before DeviceManager::setFrame,
OutputCorrection applies saturation, gamma, brightness, then per-channel white
balance to every LED. Canvas snapshots and layout editor LED dots retain the original effect colors.

Saturation uses Rec.709 luma `Y = 0.2126 R + 0.7152 G + 0.0722 B` and maps each
channel to `clamp(round(Y + saturation * (channel - Y)), 0, 255)`. This scales
chroma without reordering hue channels; clipping can reduce chroma at gamut edges.
Saturation 1 bypasses the arithmetic for exact identity. Gamma maps each resulting
byte to `round(255 * (channel / 255)^gamma)`; endpoints are exactly 0 and 255.
Brightness maps that byte to `round(channel * brightness)`, then white balance
maps it to `round(channel * gain)` for red, green or blue. Each round is nearest
integer, with halves rounded up: `round(round(round(255 * (s / 255)^gamma)
* brightness) * gain)`, where `s` is the saturated byte. Gains of 1 are exact
identity. The three gains (0–1, default 1) are folded into per-channel 256-entry
brightness tables, so the per-LED lookup count stays constant. Tables rebuild
only when the corresponding values change. Cached effective transforms operate in place on the sampled output list without per-LED allocation.

Defaults are gamma 2.2 (range 1–3), saturation 1 (0–2), brightness 1 (0–1).
`state.json.output` contains these globals (including `red`, `green`, `blue`) and
a `devices` object keyed by device ID with partial overrides. Missing keys inherit globals; absent devices retain
saved overrides. Old state without output settings uses defaults. Invalid stored
output fields are ignored. Changes use the existing 500 ms atomic save debounce.

`output.get` returns `{gamma, saturation, brightness, red, green, blue, devices: {id: {overrides}}}`.
`output.set` accepts one or more numeric fields and optional exact connected
`device` ID; null clears a device override. Global nulls, unknown fields, invalid
types/ranges, unknown devices and empty updates return `invalid_params` atomically.
The reply has the same shape as get; changes affect the next frame.

## Hardware identification

`Identify` overlays a transient locate blink on the daemon's frame output after
`OutputCorrection` and before `DeviceManager::setFrame`, so targets stay visible
even with global or device brightness at 0 while the preview canvas, layout,
output settings, saved state and profiles remain untouched. Targeted LEDs
alternate between half-intensity white (`#808080`, limiting power draw on long
strips) and off (`#000000`) with a 500 ms half-period (1 Hz, well below 3 Hz)
for 5000 ms, driven by a monotonic clock and a dedicated transition timer so
every phase edge and the expiry render even at low configured fps or when the
daemon was idle on a static effect. Rapid replacements preserve the phase clock
and apply a per-target full-period cooldown to dropped targets; rapid stop/start
waits until the next full cycle boundary, keeping the flash rate within 1 Hz.

Zones can be targeted whether or not their device is split: `Identify::apply`
maps zone LED indices from the current device snapshot while leaving other
devices and other zones on the active effect. `m_lastFrames` and settle
baselines observe the actual delivered colors, and static idle settling is
suppressed while a blink is active so the daemon renders every phase and
returns to idle after the effect's colors settle again. When a target device
disconnects, fails, becomes `absent` or stops reporting its zone, that target
is pruned immediately and does not resume blinking if it returns within the
remaining duration; when no targets remain, the blink ends. Suspending cancels
any active blink without resuming it after wake.

In the window, right-clicking an item on the canvas or in the Devices/Groups
list sends `identify.start` for what a plain left click there would select
(whole group unless the clicked member is isolated on the canvas or clicked as
a member row in Groups view) without changing selection, focus, click-cycling
state or any active drag/pan/rectangle gesture. Right-clicking the same blinking
item stops it with `identify.stop`, and right-clicking anything else replaces
the blink. The `L` shortcut (guarded like `V`, without autorepeat) and the
inspector's **Identify** button do the same for the current selection, including
hidden items. Before sending, `LayoutEditor` deduplicates targets, drops zones
covered by a whole-device target, and omits remembered unplugged devices or
unreported zones when at least one known target remains (falling back to the
normalized list otherwise so the daemon reports its error). `DaemonClient`
tracks `status.identify` with a dedicated request floor so older status replies
cannot clear or revive the highlight, polls `status` every 100 ms while a blink
is active so expiry or CLI changes appear promptly, and clears the highlight on
disconnect. `LayoutEditor::paint` draws a steady translucent wash and high-contrast
outer halo over blinking targets (0 Hz, distinct from selection and hover), and
list rows show an `Identifying` badge. Identify requests never modify layout
history, drag state or profile unsaved status.

## Layout

Layout is a value class with validated JSON serialization and independent layout.json persistence. Each device
ID maps to normalized x, y, width, height and a rotation in degrees about its
center. Unplaced devices occupy separate slots in a grid sorted by device ID.
Slots stay reserved when a device is moved. Boxes follow the LED grid aspect
ratio on the 320 × 200 canvas, leaving space between neighbors. Each grid
column spans at most 1/8 of the canvas to avoid averaging away effect colors.
A minimum of 0.02 on each axis limits the proportions of very long strips.
Sampler maps each LED cell center into its placement, rotates in normalized
canvas coordinates, and clamps the center. Each footprint is one device grid cell,
scaled and rotated by the placement. Pixel centers inside that rectangle contribute
equally to the RGB average (integer division).
Footprints clip to the canvas, with the nearest pixel as a fallback when no pixel
center is covered. The window uses the same Layout geometry for polygons, hit tests, LED points,
movement, anchored resizing and rotation. Polygons rotate in normalized canvas
coordinates. Grid LED points clamp to the canvas before footprint sampling.
Hits cycle in top-to-bottom stacking order on repeated clicks (descending ID order
for items without a stored order, below those that have one). The selection is painted
last (preserving its members' relative stacking order) so its handles remain accessible. Cycling waits for release so a drag
can move a device under another one. A window-local zoom and offset map
canvas coordinates to screen pixels for painting and back for pointer events.
Fit includes the bounds of rotated boxes. View changes bypass layout edits and undo.
The canvas itself is never mirrored in right-to-left locales.

A plugin may optionally declare named zones, each with a stable ID, its own
grid and the subset of LED indices it owns (see [PLUGIN-API.md](PLUGIN-API.md)).
Every device starts whole (one placement). A zoned device can be split into
its zones so each zone has its own placement, and rejoined back to its whole
placement. Splitting affects only sampling: `Sampler::sampleZones` samples each
zone with its placement and reassembles one flat color list in `LedNames` order,
so plugin packets do not change. The bundled Nollie 8 v2 plugin declares its
eight channels (`ch1`–`ch8`), the MSI Mystic Light plugin declares its six
lighting zones (`onboard`, `pipe1`, `jrgb1`, `jrainbow1`, `jrainbow2`, `jcorsair`),
and the virtual strip declares `left` and `right`.

On a device's first split, each non-empty zone receives the exact rotated
sub-rectangle its LEDs occupied inside the whole device's effective placement
(stored or automatic), preserving cell dimensions. A zone that has not moved since is sampled with the
whole device's geometry, so no LED changes color.
A zone placed explicitly before the split keeps that placement instead.
Empty zones (such as unused channels or headers) receive the whole device's
placement until moved and affect no LEDs. Because splitting a small or
edge-hanging whole device produces zones smaller than 0.02 or with centers
outside `[0, 1]`, zone placements accept width and height in `[1e-7, 4]` and
unrotated centers in `[-3, 4]` on both axes (whole-device placements keep
`[0.02, 4]` and `[0, 1]`). Zone placements are keyed by stable zone ID and
survive LED-count changes (including to zero and back), daemon restarts and
unplugged devices. Rejoining restores the device's whole placement (or
automatic placement if none was stored).

A zone, or a device without zones, can also have an LED shape (`line`, `ring`,
`frame` or `matrix`) computed by Omaneon from the LED count without changing
plugin-declared positions. `line` is the default and uses the plugin's grid
verbatim, producing identical sampled colors to an unshaped device or zone.
`ring` spaces LEDs evenly on a circle (clockwise from 12 o'clock, or
counter-clockwise when `reverse` is true); `frame` spaces LEDs evenly along the
inset outline of the rotated rectangle measured on the 320 × 200 canvas
(clockwise from top-left, or counter-clockwise when `reverse` is true); and
`matrix` arranges LEDs into rows of `columns` (1–8192) cells, optionally
alternating row direction (`zigzag`) and/or reversing LED order (`reverse`).
The placement's `rotation` sets the position of the first LED. A ring keeps its
outline when rotated: only the LEDs move around it, because rotating its box in
normalized coordinates would squash it on the non-square canvas. All shapes adapt
automatically when the LED count changes, including 0 LEDs (no samples) and
1 LED (centered with the full placement footprint).

A frame normally sits half a footprint inside its placement. The inset leaves
at least one pixel between opposite edges, or half the short side when the
placement is thinner than two pixels. Each
footprint spans one LED interval along the resulting perimeter. Multi-LED
frames keep distinct centers even beyond the canvas edge. The sampler clips
their footprints to the canvas and falls back to the nearest pixel for an
empty footprint.

`Shape::samples` computes normalized centers and rotated footprint half-axes
for the sampler and the window's LED dots. `Sampler` caches prepared pixel
footprints per `(shape, ledCount, placement, canvasSize)` in a bounded LRU
cache so steady frames avoid repeated
trigonometry. A shaped zone is always sampled through its shape while its
device is split, including when its placement has not moved from the seeded
whole-grid rectangle. Choosing `ring` adjusts the placement around its center
(`Shape::roundPlacement`) so it is round on the 320 × 200 canvas. For an unsplit
zone the whole device's placement stays untouched: a zone placement stored by an
earlier split is adjusted at once, otherwise the adjustment applies when the
zone receives its placement on first split. Rejoining keeps zone shapes for the next split.
Shapes describe hardware, like LED counts and custom zone names, so
`layout.reset` preserves them and profiles never capture, restore or compare
them.

The window paints the preview, outlines, labels, handles and LED dots in one
LayoutEditor QQuickPaintedItem. QML owns shortcuts and numeric controls; C++
owns geometry and edits. Canvas targets pair a device ID with an optional zone ID.
A split device contributes only its non-empty zones to paint, hit testing and Tab
order. The editor caches LED centers from full device details and the layout,
calling `Shape::samples` for shaped items and keeping the sampler's exact
whole-grid and plugin-position paths for default `line` items. While an item is
selected, LED 0 is drawn last on top with a larger ringed halo and a
high-contrast triangular arrow pointing toward LED 1 so position and direction
stay legible without relying on color. Labels shift vertically to clear the
markers where space permits. Painting, hit testing and stacking use the same
ellipse inscribed in a ring's unrotated placement box. A ring selected alone
has an unrotated dashed guide and resize handles. A stem extends from the
outline toward the rotation handle along the ray from the center through LED 0.
Dragging the handle moves LED 0 without colliding with the corner handles.
Group bounds and orbit transforms ignore the ring's box rotation while still
moving its center and advancing its LED 0 angle. Drag edits update
locally and coalesce until release. Losing the grab or changing selection
discards the pending drag. Layout polls carry a revision and are ignored
during a drag, while edits are queued/in flight, or after a newer local edit.
The next successful poll reflects changes from other clients. Transform history
keeps the before and after placements of changed targets. Split, rejoin and
device reset history includes hidden zone placements on rejoined controllers.
Automatic placements stay automatic across reset, undo and redo. `LayoutState`
holds a map of target shapes alongside target placements, so both single-target
shape edits (including `ring` rounding) and multi-target pastes send all shape
and placement patches (merging zones of the same controller into one
`zoneShapes` object) in a single `layout.restore` request with one undo step.
The client updates the history stacks only after the daemon accepts the request,
including undo and redo, and rolls back the optimistic preview while repairing
any later pending edits on rejection. Geometry undo steps preserve current shapes.

Groups are named sets of whole devices and split zones. Each target keeps its
own placement, including automatic placement, and belongs to at most one group.
The sampler never consults groups. A group stores an angle in degrees. To get
its placement, the editor turns the visible members' centers and outlines
back by that angle in normalized coordinates, measures their bounds, then
turns the center back into canvas space. Rings contribute their round boxes
independently of the first LED's angle. A turned group outline can cut
slightly through a ring because the ring keeps its unrotated box, preserving
a tight fit and an exact return at zero degrees. X and Y locate the unrotated upper
left corner. The editor caches these boxes with the visible placements.
The group has one outline and name. Selecting it adds one set of handles,
thin member outlines and the members' first-LED markers. Hit testing still
requires a member or handle. Isolating a member restores its individual
controls. Changing it recomputes the bounds without changing the group angle.

The editor computes one transform from the placements at press time in
normalized canvas coordinates. It snaps the bounding
box, scale or angle once and limits the common transform against every member's
size and center limits. Rotation stops at the first boundary crossing.
For typed angles the editor tries the shorter arc first and takes the other
arc only if the shorter one stops early and the other reaches the value. Corner
drags scale uniformly about the opposite corner. Keyboard scaling and rotation
use the center of the visible bounds, falling back to the combined bounds
when every member is hidden. A mixed selection has upright bounds. Rotation
adds the actual limited angle to each fully selected group. Shift+Wheel
rotates the selection by 15 degrees per step. A drag previews
placements and angles locally and sends one restore request on release.
Keyboard, wheel and inspector transforms are ignored during a drag.
Cancellation restores both placements and angles. Multi-target transforms,
group resets and their undo and redo patch only the affected targets and
group angles in the daemon's current layout. They update history on
acknowledgement and roll back the preview on rejection.

Stacking order is stored alongside groups as one bounded bottom-to-top list of
unique targets (`order` in `layout.json`, profiles and `layout.restore`, at most
1024 entries). Unordered items stay in ascending `(device, zone)` order below
ordered ones, so layouts and profiles saved without an order load unchanged.
If a reorder would exceed the limit, the editor omits the ascending prefix
that the default order reproduces. If the rest still exceeds the limit,
the action is unavailable.
Order affects only editor painting and click hit-testing; the sampler never reads
it. Pure helpers in `Layout` (`overlaps`, `stackingOrder`, `reorder`) apply
Bring to front, Bring forward, Send backward and Send to back to the whole
selection as a block while keeping member order. Forward and backward use
the Separating Axis Theorem for rotated rectangles. For rings the editor
scales the ellipse to a unit disk and checks the distance to the other
outline. Both actions step past the nearest overlapping unselected item,
gathering a scattered selection at its topmost (or bottommost) member so no
member moves the other way. Actions that change nothing send no write and add
no undo step. Reordering fills only the slots of visible items. Stored targets
missing from the canvas keep their slots, including zones a connected plugin no
longer reports. Restore accepts these remembered zones. Splitting removes
whole-device entries and rejoining (or resetting a connected split device)
removes zone entries.

The daemon stores canvas visibility as a set of up to 1024 unique targets
in `hidden` in `layout.json`, profiles and `layout.restore`. The window requests
the set with `includeHidden` in `layout.get`. A missing set means all items
are visible. Each visibility edit records one undo step. Undo and redo apply
only the changed targets to the latest set received from the daemon, including
when a split, rejoin or reset removed hidden targets. Unplugging preserves
the set. Splitting removes the whole device from it, and rejoining removes
its zones. The newly active items start visible. Restore accepts remembered
zones that a plugin no longer reports. Invalid saved entries trigger a
`.bad` backup while valid entries survive.

The sampler ignores visibility. Hidden targets keep their lights, placements
and stacking slots. The editor filters them out of drawing, marker and label
placement, clicks, hover, rectangle selection, `Tab` and `N` navigation, Fit
and stacking actions. Only visible members contribute to the selection box
and handles. Transforms still move, scale and rotate every member together
and respect every member's limits.

`Layout::arrange` treats each group as one object, including its inactive
members. Other objects are whole devices or individual split zones. Saved
placements shown while unplugged participate. Selecting at least two distinct
objects limits the operation to that selection, even when some are hidden.
Only visible objects take part. Empty zones and hidden members travel with
a participating group. The result stays as close as possible to the original
center of the participating selection, or uses the canvas center for a
whole-canvas arrangement.

The packer uses rotated polygon bounds, or the unrotated box for a ring whose
angle sets the first LED. It reads rows from top to bottom and left to right,
gathering each controller's ungrouped zones together. It prefers full-size
rows that keep those zones side by side, preserving existing row breaks
where possible. It checks alternative breaks in reading order before reducing
all sizes and offsets within groups by one common factor. The minimum and
full-size checks allow the same rounding error. A 10-pixel gap on the
320 × 200 canvas drops to 2 pixels if minimum sizes require it.

If no ordered layout fits, the packer tries filling space at each row break
with a later object. For two independent rectangles whose bounds still
cannot fit, it tests a bounded set of horizontal and vertical offsets against
the actual outlines in pixels. A pair already inside the canvas with enough
clearance stays in place. If no candidate fits, placements stay unchanged.
Objects in each packed row share a vertical center so the next run recovers
the same rows. Roundoff alone never turns an automatic placement into an
explicit one.

## Window

The Qt Quick window (`Main.qml`, `ProfileMenu.qml`, `ShortcutsOverlay.qml`,
`InspectorPanel.qml`, `DevicesPage.qml`, `ParameterControl.qml`,
`OutputControls.qml`, `ModelTextField.qml` and `PanelScrollView.qml`) separates
day-to-day lighting control from rarely changed
hardware setup across two pages switched from the header (`Lights` and `Devices`).
Warnings (competing RGB programs and daemon errors) sit in banners directly below
the header.

On the `Lights` page at desktop sizes (e.g. 1160 × 800), a left sidebar holds a
compact single-line `Effects` list sized to its content above a `Devices` list.
The center workspace keeps the 16:10 `LayoutEditor` canvas centered above a bottom
bar with contextual hint, render timing, `Fit`, `Arrange` and `Reset all`. The right
contextual inspector shows the active effect's description, parameters and
global brightness when nothing is selected, or the selected device's full
name, state, placement fields, `Reset placement`, per-device brightness (with
inheritance status) and `Set up device →` jump when a device is selected.
Zoned devices offer
`Split into zones` or `Rejoin` (canvas shortcut `S`). Split devices fold their
indented zone rows under the device in the list; folded state is kept in
window-local `LayoutEditor` state keyed by a generic fold key (so future
foldable rows share the same mechanism) and is exposed through an incremental
`QAbstractListModel` so periodic refreshes and fold toggles preserve delegate
identity, keyboard focus and scroll position. Zones start folded (including
after undo/redo, profile apply, CLI split or window reopen), unfold when split
in the window or when selection changes to a zone (revealing the row), and can
be toggled by mouse on the row arrow or with `Right`/`Left` on the focused row
(mirrored in right-to-left layouts). A folded row shows its zone count and a
text badge when a zone inside is selected, with empty zones marked in text when
unfolded. The sidebar list header switches between **Devices** (hardware order)
and **Groups** (user-defined groups first, each with its member count and folded
members, followed by **Not grouped**) via mouse, `Tab`/arrow/`Space` focus, or
`G`; the chosen view lives on `LayoutEditor` for the window lifetime and never
alters selection or layout. In **Groups** view, zone members include their
controller name (e.g. `Channel 2 · Nollie 8 v2`), clicking a group row selects
the whole group without unfolding it, clicking a member row isolates that member,
and selecting a single member unfolds and reveals it while a folded group with a
partial selection shows the `N selected` badge. Groups containing only empty
zones can still be selected, renamed and ungrouped from the sidebar. They have
no canvas outline or movement handles. A split controller's ungrouped
zones stay folded under its controller row in **Not grouped** (counting only its
ungrouped zones) so the list stays short; when all of its zones are grouped, the
controller row still appears in **Not grouped** without a fold arrow so its
brightness, rejoin and setup controls stay reachable. `m_foldableKeys` tracks
both views so fold state survives view switches and group renames, and
`RowModel::sync` applies minimal move operations (longest increasing subsequence)
instead of resetting the model when group edits, undo or profile apply reorder
rows, preserving delegate identity, keyboard focus and scroll position. When
grouping hides the focused row, focus follows it to the group header. Dissolving
a focused group moves focus to a visible former member. A hidden compact list
resolves a pending scroll against the current view and selection when it opens.
Clearing the selection cancels that scroll. The parent row keeps device
settings available. Selecting a zone exposes its placement, LED **Shape**
controls (`Line`, `Ring`, `Frame`, `Matrix` with only the chosen shape's
options: `Reversed`, `Columns`, `Zigzag`), and a Zone name field (F2 from the
canvas). Devices without zones expose the same shape controls directly; an
unsplit zoned device explains that shapes are set per zone after splitting. The
label includes the plugin name. Enter or
focus loss commits the edit, Escape cancels it and clearing restores the
plugin name. Undo and redo send only that zone's name change. Brightness
and setup stay tied to the parent. Clicking empty canvas or
pressing `Escape` deselects. In compact layouts (640 × 460), the canvas stays on
top while `Effects`, `Devices` and the inspector become tabs below, reusing the
same `LayoutEditor` instance. Only groups and selected items keep their
labels. Small boxes use compact corner handles.

Shift+click toggles items or groups. Dragging from empty canvas selects intersecting
items. Tab and Shift+Tab cycle in device and zone order. N adds the next
object and Shift+N replaces the last one. Each group has just one stop at
its first visible member. N skips a group only when all its members are
selected. Ctrl+click or I isolates a member for editing.
Ctrl+G adds ungrouped items to a single selected group, keeping its ID, name
and angle. Otherwise it creates a group at zero degrees, flattening any
selected groups. Ctrl+Shift+G removes an isolated member or dissolves
selected groups. The inspector offers the same membership actions. For one
whole group it also shows placement fields. Either dimension scales the
group proportionally around its center. Resetting the group clears its angle.
The `Arrange` button and canvas key `A` send only changed placements through
`DaemonClient::setItems` in one atomic write and one undo step. This preserves
stacking order, groups, names, split state, shapes, selection and the view.
The button is disabled when there are no changes to make. The editor reuses
the computed changes for the action until the selection changes or it rebuilds
visible placements after a layout, group, shape or visibility update.

`LayoutEditor` keeps a window-local copied style (`width`, `height`, `rotation`
and optional `Shape`, omitted when copied from a target that cannot have a
shape) independent of the system clipboard. `copySize()` snapshots the single
selected item's effective geometry (including automatic placements);
`pasteSize(withShape)` computes exact center-preserving placements for every
selected target (including members of selected groups without altering group
rotations, nudging edge centers by at most one ulp so reconstructed centers stay
within wire limits), validates every target against `Layout::placementFromJson`
so out-of-range sizes (such as a sub-`0.02` zone copied onto a whole device)
disable pasting rather than partially applying or clamping, and sends all
changed placements and shapeable targets' shapes through
`DaemonClient::setItemsAndShapes` in one acknowledged `layout.restore` without
ring rounding or no-op undo steps. Window shortcuts bind `Meta+C`/`Ctrl+C`,
`Meta+V`/`Ctrl+V` and `Meta+Shift+V`/`Ctrl+Shift+V` with `autoRepeat: false`,
disabled while `win.typing` is true, during a canvas drag, when disconnected,
with overlays open, or outside the Lights page; the inspector exposes matching
**Copy size**, **Paste size** and **Paste size and shape** buttons.
The list shows membership and highlights all selected rows. The inspector
offers a name field for a group, stacking order actions
(Bring to front, Bring forward, Send backward and Send to back, also bound to
`Ctrl+Shift+]` / `Ctrl+]` / `Ctrl+[` / `Ctrl+Shift+[` on the canvas) and reset
for all selected placements.

`V` hides the selection if any member is visible and shows it otherwise.
A group selection includes stored members the plugin no longer reports.
Clicking a member in Groups or Ctrl+clicking its Devices row isolates even
an empty or unreported zone for removal and visibility changes. Such zones
have no individual placement, shape or stacking controls and cannot be
selected once ungrouped.
`Shift+V` or **Show all** restores every target.
The inspector offers **Hide** for multiple items and **Show** when any
selected item is hidden. In both list views the eye button changes visibility
without changing selection. Parent rows summarize hidden children even when
folded. The button on a split controller in **Groups** acts on its ungrouped
zones. A hidden zone stays listed even if its plugin stops reporting it.
Empty and missing zones keep their Show button available by mouse and keyboard
while placement controls stay disabled. The row's accessible name includes its
hidden status.

Placement resets retain membership. Splitting removes a whole-device member.
Rejoining (including reset of a connected split device) removes zone members.
Groups with fewer than two members disappear. Unplugging preserves membership.

The `Devices` page uses a master-detail layout with `All devices` (global output
correction and white balance) above a divider followed by individual devices.
Integer plugin parameters (`step: 1`) render as `SpinBox` grids and display
`Automatic` when `min === -1` and the value is `-1`. Every scrolling panel uses
`PanelScrollView` to reserve vertical scrollbar space on both edges so scrollbars
never overlap controls in LTR or RTL layouts.

## Device plugins

One JavaScript file per device or device family, in `plugins/` (bundled) or
`~/.config/omaneon/plugins/` (user). A plugin exports metadata functions and
lifecycle functions (`Initialize`, `Render`, `Shutdown`), and writes to the
device through a small `device` object the host provides. The full API is
specified in [PLUGIN-API.md](PLUGIN-API.md).

`DeviceEnumerator` supplies endpoint candidates (bus, VID/PID, interface, usage,
usage page, collection, path, serial and name), a hotplug `changed` signal and
`open(endpoint, error)`. Enumeration and mutations belong on the main thread;
open runs on a worker and must be thread-safe, bounded and safe during removal.
It returns an owned transport created on the calling thread. `VirtualEnumerator`
exposes `OMANEON_VIRTUAL_DEVICES` endpoints (default zero), permits hotplug in tests
and opens only VirtualTransport, which records packets and scripts replies.

Plugin directories come from `OMANEON_PLUGIN_PATH` (colon-separated) when set,
otherwise `~/.config/omaneon/plugins` then `/usr/share/omaneon/plugins`. An empty
override disables discovery. Each directory's `.js` files are sorted by name.
Every plugin is probed without a transport; invalid plugins are listed with their
errors and skipped. The first plugin claiming a bus and VID/PID wins; IDs apply
only to HID. Later conflicts are listed as rejected. Endpoint matching uses bus,
then HID IDs, then the optional Validate function on the device worker. A false
Validate removes the candidate without opening it; exceptions fail only that
candidate. Plugins are discovered at manager startup; hotplug re-enumerates
endpoints without reloading plugins.

DeviceManager lives on the daemon thread and publishes snapshots. Each matched
endpoint has one worker QThread. That worker creates, uses and destroys its
PluginHost, QJSEngine and transport. States are `starting`, `running`, `absent`
and `failed`. An absent device stays listed with an empty error. Failed
snapshots retain an error until unplug. IDs are `virtual:<index>` or
`hid:<four-digit-hex-vid>:<four-digit-hex-pid>:<USB-interface-topology>`.
A device's display name, grid, LEDs and parameter values are published after
initialization and whenever a lifecycle call or property update changes them.
Updates made during absent polls are published when the device leaves `absent`.

Each worker has a mutex-protected mailbox containing at most one pending compact
frame. Submission replaces that frame without waiting for JavaScript. The worker
releases the mutex before calling JavaScript or a transport. A frame overtaken
by an LED-count change is discarded. Parameter requests are validated by the host
on the worker and acknowledged asynchronously. At most 256 may wait per device.
Requests for an absent device return `device_unavailable`.
Removal hides the device immediately and requests stop without joining on the
main thread. Worker completion resolves unapplied parameter requests with an
error. Replug starts a separate worker; late snapshots cannot modify it.

On shutdown all workers are stopped together, discard pending frames and call
Shutdown on their own threads if initialized and healthy, including absent
devices. SMBus also attempts one cleanup after a failed Initialize, with I/O
blocked. Workers are joined before the enumerator or manager is destroyed. Each
host has a persistent native watchdog independent of its event loop. Each JS
call has a 1000 ms budget. Stops are checked between startup stages, so shutdown waits at most an active JS call
plus Shutdown, normally within two seconds. A three-second join bound detects a
violation of the native transport contract as a fatal internal error. The watchdog
cannot preempt blocked C++; future transports must bound every native operation.

## Device access

The daemon combines VirtualEnumerator, HidrawEnumerator and (unless disabled) SmbusEnumerator. The latter reads
USB endpoints from sysfs without opening device nodes. It finds the USB interface
number in an ancestor's `bInterfaceNumber` and the first top-level collection's
usage page and usage in the HID report descriptor. Non-USB buses are ignored.
Serial numbers are discarded, never published or used for identity. Endpoint IDs
use USB topology and interface, for example `hid:16d2:1f01:1-13.2:1.0`, so hidraw
node renumbering preserves identity. Moving to another USB port changes identity.
If the USB interface path is unavailable, HID_PHYS supplies a controller/topology
fallback with the interface number appended.

QFileSystemWatcher watches the dev root and sysfs hidraw class (and existing
parents), debouncing directory events for 250 ms. A rescan emits changed only
when endpoint metadata changes; node renumbering updates the internal open map.
Both roots are injectable for tests. The endpoint list and node map are protected
by a mutex because open runs on a device worker.

Only a plugin matching bus and VID/PID, and accepting Validate, can cause an open.
The bundled HID plugins claim Nollie 8 v2, the verified MSI MS-7D30 board and
the Logitech G502 HERO (interface 1, identified over HID++ before any lighting write);
other HID devices are never opened without a matching plugin.
HidrawTransport owns a nonblocking, close-on-exec descriptor. Reads use poll with
up to a 1000 ms timeout; writes use a 250 ms deadline and reject short reports.
Output writes and feature ioctls share one persistent helper per transport,
started lazily and fed through a single-operation mailbox with a 250 ms deadline:
Linux drivers can ignore O_NONBLOCK for these requests. The helper owns a private
descriptor and buffers. After a timeout the transport permanently refuses further
requests and detaches the helper; shared state survives until the kernel returns
and the helper closes its descriptor. Healthy helpers stop and join at destruction.
Socket descriptors are identified once at construction and use send with
MSG_NOSIGNAL; hidraw descriptors use write directly.
Unplug and permission errors fail the device. Failed snapshots remain until
removal and are never automatically reopened while still present; replug starts
a fresh worker.

The package ships `60-omaneon.rules` with per-device hidraw `uaccess` grants for
the active local session. Source users install that file manually (see README).
Access errors explain the rules requirement; the daemon never needs root.
Libusb remains reserved for a future device. SMBus host support and the ASUS Aura GPU
plugin are implemented; entry, colors and restoration were verified on the owner's RTX 3060.

### SMBus access

SmbusEnumerator reads the adapters under `/sys/bus/i2c/devices`, their names, and the nearest PCI
ancestor's vendor, device, subsystem vendor/device and full class code. It never
opens a device node or performs a bus transaction during enumeration. Only
complete, readable PCI display-controller identities (`0x03xxxx`) are exposed.
Chipset SMBus controllers (`0x0c05xx`, including RAM SPD buses) and adapters with
missing identity are denied before plugin code. Roots and backend factories are
injectable; tests use temporary trees and fake backends exclusively. Directory
changes are debounced 250 ms; unchanged metadata and route emit no changed signal.
Removal, changed PCI identity or a changed device node revokes the old connection
before further operations. Node changes create a fresh adapter generation and
emit changed, while PCI/name-based public device IDs stay stable. The retired
backend remains alive only until its existing users finish; it is never reused.
Stable identity uses PCI address and an adapter-name hash, never the global
kernel adapter number. Ambiguous duplicate adapter names are excluded.

Each candidate worker loads metadata and runs MatchAdapter without I/O. Only
accepted adapters can obtain a transport, bound permanently to one of at most
four validated plugin addresses (`0x08..0x77`). Probe receives only
readByteData; a host gate prevents all writes until strict true, in that same
module/session. The host caps reads at 64 and uses the normal 1000 ms watchdog.
Host wrappers capture their required JavaScript intrinsics before evaluating any
plugin module. Probe wrapper construction and Probe share one watchdog budget;
module/metadata loading, adapter argument construction and MatchAdapter are also
guarded. Device/SMBus wrapper construction, parameter accessor definition,
invocation/exception normalization and packet-type helpers use the same captured
intrinsics and execute under a guard.
Bus errors, exceptions and false results are ordinary absence; no device failure
or retry loop results. Probes run off the main thread, serialized per adapter,
at startup and after adapter-set changes. Unrelated HID changes do not repeat
them. Unchanged live sessions survive adapter additions and removals untouched.
One ownership registry reserves each stable (adapter, address) before a worker
starts, covering both probing and the entire session. The worker's completion
handler releases the reservation only after Shutdown, local destruction and a
successful thread join, including thread-local cleanup. Replacement discovery
then runs with the current adapter generation. Stop requests never release a
reservation. After three seconds a retiring worker that has not ended is reported
and its address is quarantined against replacement until daemon restart; the
event loop remains responsive and no second owner is admitted.
The first positive plugin owns the address. Device creation and probe
outcomes are audited with adapter name, PCI IDs, slave and plugin file name, never
reply bytes. Initialize failures publish failed snapshots, suppress Render and
bus access, and still attempt one bounded Shutdown callback.

For the ASUS NVIDIA ENE plugin at 0x67, all sixteen read-only signature bytes
(commands 0xA0..0xAF returning 0x00..0x0F) constitute positive ENE identification
under decision 16. This authorizes only pointer writes for firmware reads at
0x1000..0x100F. Exact supported GPU firmware with NUL/space padding then authorizes
configuration reads; a validated count of 1..32 and original direct flag of 0/1
are required before takeover. The direct bank ends before the effect bank at 0x8160.
Entry and shutdown each write the direct flag at 0x8020, then one transient apply
(0x80A0 = 0x01); frames need no apply. A one-shot permission armed by the flag write
allows only that immediately following apply. The persistent-save value 0xAA is
never sent. One plugin gate enforces stage-specific operations, register ranges
and values, including cleanup; a bus error ends write authority. If restoring the
flag succeeds but the exit apply fails, the log warns that the card may stay on
its last colors until the next power cycle.

SmbusTransport exposes four bound operations through device.smbus. Every device
on an adapter shares one backend and mutex, covering slave selection and one
complete operation. A plugin's pointer-write/data sequence is not atomic against
other programs or kernel traffic. I2cDevBus lazily opens i2c-dev unprivileged,
checks the exact byte-read and byte/word/block-write functionality mask once,
selects slaves without overriding kernel ownership, and uses only SMBus ioctls.
Block writes include the SMBus count byte, with 1–32 data bytes. No raw I2C,
quick command, receive/send byte, or general bus scan exists. Kernel timeout
and retry settings remain unchanged. A persistent helper bounds each request
(including open/setup) to 250 ms. After a deadline its backend refuses further
work; detached helper state retains the descriptor/buffers until the kernel
returns, then closes it. The already submitted kernel operation cannot be
cancelled; no subsequent payload is submitted by that helper. Adapter mutex
waits are also bounded to 250 ms. EINTR is handled within the deadline.

Suspend stops all sessions and waits asynchronously for their full thread exits.
Resume waits two seconds for adapters to settle and remains pending if any old
worker still needs to be joined. The manager then retires the cached SMBus
connections, rescans routes, and allows fresh probes. Each backend opens lazily
on the next probe, even when its node number stayed the same.

Previously identified SMBus devices missing after that first pass get up to five
more read-only identification probes, with delays of 1, 2, 4, 8, and 16 seconds
between rounds. A retry can reopen the backend on a route with no active worker
to recover from a failed open or a timeout. A new suspend cancels both timers and
preserves missing device IDs for the next resume.

SMBus defaults to enabled. `OMANEON_SMBUS=0` or `{"smbus":false}` in
`<config dir>/config.json` disables construction of the SMBus enumerator, so no
I2C node can be opened. The config directory is `OMANEON_CONFIG_DIR` when set,
otherwise `$XDG_CONFIG_HOME/omaneon` or `~/.config/omaneon`. This small optional
JSON object is read at daemon construction; missing, unreadable or malformed
files use defaults, and only boolean false disables SMBus. It is separate from
saved state and requires a daemon restart. Environment disabling takes priority.
The package loads i2c-dev through `/usr/lib/modules-load.d/omaneon.conf` and grants
uaccess only to NVIDIA-named adapters with display-class PCI ancestry. Other
GPU vendors require separately reviewed permission rules before hardware use.
The daemon never elevates privileges.

## Theme

Theme owns one tolerant flat TOML parser shared by the window and daemon.
It reads colors and mode from `theme/colors.toml` beneath
`OMANEON_THEME_DIR` (default `~/.local/state/omarchy/current`), and the name from
`theme.name`. Files, theme directory and parents are watched and re-armed after
an 80 ms debounce, including directory replacement and symlink switches.
The daemon disables Hyprland rounding processes; only the window polls hyprctl.

Beside the effect palette (`Theme::palette()` / `theme.get`, whose keys and
fallback values stay unchanged), `Theme::readUiPalette()` derives the window's
interface colors: `light`, `background`, `surface` (`lighter_background` in dark
mode, `dark_background` then `lighter_background` in light mode), `selection`,
`border` (`muted`), `foreground`, `secondaryText` (`dark_foreground` or
`light_foreground`), `accentText`, `warning` (`yellow`/`orange`) and `error`
(`red`), alongside `accent`, `accentForeground` and `radius`. When Omarchy or
individual keys are missing, `Theme` falls back to one documented palette (dark:
`#0e0e10` background, `#1c1c20` surface, `#292930` selection, `#3d3d46` border,
`#f0f0f2` foreground, `#a8a8b2` secondary text, `#ffd60a` accent, `#f0c05a`
warning, `#ff8080` error; light: `#f6f6f8` background, `#eaeaf0` surface,
`#d8d8e2` selection, `#b4b4c0` border, `#16161a` foreground, `#52525c` secondary
text, `#ffd60a` accent, `#8a5600` warning, `#b81d24` error) or derives missing
surfaces from the supplied background and foreground. Text roles are adjusted by
the smallest 8-bit step toward the high-contrast pole when a theme's own color
falls below a 4.5:1 WCAG contrast ratio on any surface it is drawn on. On the
canvas, `LayoutEditor` paints dual dark/light strokes on outlines, handles and
LED dots, and backs labels with a dark pill and light rim so they stay readable
over arbitrary effect colors.

`EffectRenderer::setTheme` updates declared inputs and linked parameter properties
on the active root without replacing its engine or resetting time.
`EffectRenderer::catalog` reports resolved parameter defaults and active values.
The next frame samples the updated canvas for device workers. Palette array order
and link rules are documented in EFFECT-API.md. Default links are omitted from
saved effect values, explicit colors are retained, and non-default link choices
are stored as key names so they also survive restarts.

## Control socket

The daemon listens at `$XDG_RUNTIME_DIR/omaneon/daemon.sock`. The directory
is owned by the user with mode 0700; the socket allows only that user.
A lock file serializes startup. An existing listener is preserved; a stale
socket is removed. The daemon removes its socket on graceful shutdown.

Messages are newline-delimited UTF-8 JSON objects. Request lines are limited to
1 MiB before the newline; clients accept reply lines up to 8 MiB. Connections support multiple requests and concurrent clients.
Requests have `{"id": <any JSON value>, "method": "<name>", "params": {}}`;
`params` is optional (defaults to `{}`) and must be an object. Extra parameter
keys are ignored for forward compatibility. Responses echo `id` with either
`"result": <object or array>` or `"error": {"code": "<snake_case>", "message": "<English>"}`.
Missing IDs and unparseable requests use a null response ID.

| Method | Result |
|---|---|
| `output.get` / `output.set` | Global output values and partial device overrides (see Output correction) |
| `theme.get` | `{mode, accent, background, foreground, palette: {red, yellow, orange, green, cyan, blue, magenta}}` |
| `ping` | `{}` |
| `status` | `{"version":"0.1.0","protocol":1,"pid":123,"uptimeSeconds":0,"devices":2,"deviceStates":{"running":1,"absent":1},"fps":30,"measuredFps":29.9,"idle":false,"effect":"solid","renderBackend":"software","renderMs":0.2}` |
| `devices.list` | Array of compact device summaries (below) |
| `devices.get` | One device snapshot with LEDs; requires `id` |
| `devices.setProperty` | Params: `{"id":"virtual:0","property":"ledCount","value":2}`; result `{}` after the worker validates and applies the value |
| `plugins.list` | Array of `{"name":"…","path":"…","type":"hid/smbus/virtual","state":"loaded" or "rejected","error":"…"}` |
| `effects.list` | Array of `{id, name, description, parameters: [spec], error, path, user}` including rejected effects; `user` is true for entries in the user's effects directory |
| `effects.import` | Params: `{id, data, trust, replace?}` where `data` is base64-encoded UTF-8 `.qml` source (at most 256 KiB) and `trust` must be `true`; validates before writing atomically to the user's effects directory, updates the catalogue live (reloading with valid remembered values if active), and returns the imported catalogue entry |
| `effects.export` | Params: `{id}`; returns `{id, data}` with the exact base64-encoded UTF-8 source bytes of a listed bundled or user effect (preferring a healthy entry) |
| `effects.delete` | Params: `{id}`; deletes a regular `.qml` file directly in the user's effects directory (including a broken one), refusing bundled, active or symlinked targets, reveals any shadowed bundled effect, and returns `{id}` |
| `canvas.get` | Latest canvas as `{width, height, format: "png", data: "<base64>"}`; PNG is encoded only on request |
| `canvas.subscribe` | Params: `{"enabled": true/false}`; result `{"subscribed": true/false}`. Subscribed connections receive pushed `{"event": "canvas.frame", "params": {width, height, format: "rgb888", data: "<base64>"}}` lines on subscribe and whenever the rendered canvas changes, skipping frames while the socket write buffer is non-empty and sending nothing while idle or unchanged |
| `layout.get` | Object keyed by connected (and remembered) device ID containing effective `{x, y, width, height, rotation, automatic, name, connected}` and optional `shape` for devices without zones. Optional `includeZones: true` includes devices remembered only by zone and adds stored `zoneLayout`, `customZoneNames` and `zoneShapes` (and `zoneNames` for disconnected devices or when `includeHidden` is set) where present. Optional `includeGroups: true`, `includeOrder: true` and `includeHidden: true` wrap this result as `{devices, groups?, order?, hidden?}`. Groups and hidden items include unplugged automatic targets in `devices`. Order alone adds no device entries and retains unplugged targets in `order` |
| `layout.restore` | Params: `{devices: {id: {placement, zones}, …}}`. Each placement is a whole placement or null for automatic. Each zones value is a stored `{split, placements: {zoneId: placement}}` or null to remove zone state. A device may supply `customZoneNames`, `shape` (for devices without zones) or `zoneShapes` (for zoned devices) patches alone or alongside both geometry fields; shape changes commit atomically to `layout.json`. Optional `groups` replaces the complete group map, optional `order` replaces the bottom-to-top stacking order array and optional `hidden` replaces the hidden canvas target set atomically with the device edits. With `groups`, `order` or `hidden`, `devices` may be empty. Optional `placements` and `groupRotations` patch individual entries as described below. Returns `{}` |
| `layout.zones` | Params: `{id?}`; object keyed by device ID with `{name, connected, split, zones: [{id, name, customName?, shape?, size, ledCount, x, y, width, height, rotation, automatic}]}` |
| `layout.split` | Params: `{id}`; splits a zoned device into its zones (initializing unplaced zones from the whole placement, rounded when a zone has shape `ring`) and returns its zone entry |
| `layout.rejoin` | Params: `{id}`; rejoins a device to its whole placement and returns that placement entry |
| `layout.set` | Params: `{id, zone?, placement: {x, y, width, height, rotation}}`; sets a whole device or one zone and returns the normalized placement |
| `layout.setShape` | Params: `{id, zone?, shape}` where `shape` is `{type: "line"}`, `{type: "ring"\|"frame", reverse?}`, `{type: "matrix", columns, zigzag?, reverse?}` or `null` to clear; adjusts placement around its center when choosing `ring` (on a zone with its own placement or an unzoned device), commits shape and placement in one atomic write, and returns the updated zone or device entry |
| `layout.reset` | Params: `{id?, zone?}`; resets one zone, one device (and its zone state), or all devices; preserves custom zone names and shapes; returns `{}` |
| `profile.list` | All profile methods return the list and active state described below |
| `profile.save` | `{name, replace?: boolean}` saves the current setup and activates it |
| `profile.apply` | `{name}` restores and activates the saved setup |
| `profile.update` | `{name}` overwrites an existing profile with the current setup, keeping the active selection |
| `profile.rename` | `{name, newName}` changes the name while retaining the ID |
| `profile.duplicate` | `{name, newName}` copies the saved snapshot to a new ID, keeping the active selection |
| `profile.delete` | `{name}` deletes that profile and clears the selection if active, leaving the lighting unchanged |
| `effect.get` | Active effect ID and parameter specs with values |
| `effect.set` | Params: `{"id":"rainbow","parameters":{"speed":0.5}}`; either field may be omitted, but not both; updates merge into remembered values and return active state |
| `color.get` | `{"color":"#rrggbb"}` |
| `color.set` | Params: `{"color":"#rrggbb"}` (exactly six hex digits, case insensitive); returns the normalized lowercase color |
| `identify.start` | Params: `{"targets": [{"id": "virtual:0"}, {"id": "virtual:1", "zone": "left"}]}` (1–1024 unique non-overlapping targets); rejects unknown devices (`device_not_found`) or unknown/undeclared zones (`invalid_params`) atomically, skips unavailable (`absent`, `failed`, `starting`) devices if at least one target is running (otherwise returns `device_unavailable`), replaces any active blink, and returns `{"active": true, "targets": [...], "skipped": [{"id": ..., "zone"?: ..., "state": ...}]}` |
| `identify.stop` | Stops any active identify blink (succeeding quietly when none is active) and returns `{"active": false, "targets": []}` |

A device snapshot is `{"id":"virtual:0","name":"Omaneon Virtual Strip",
"plugin":"virtual.js","type":"virtual","state":"running","error":"",
"size":[4,1],"ledCount":4,"leds":[{"name":"LED 1","x":0,"y":0},…],
"parameters":[{"property":"ledCount","label":"LED count","type":"number",
"default":4,"min":1,"max":16,"step":1,"value":4},…]}`. Parameter entries contain
the plugin's validated spec plus the current `value`. Error text is empty for
healthy devices, including those in `absent` state. Status counts all visible
devices in `devices`, including those starting, absent or failed, and breaks
them down by state in `deviceStates` (mapping each state present to its count,
e.g. `{"running": 2, "absent": 1}`). `fps` is the configured
frame-loop target. `measuredFps` counts completed frames over the last two seconds
using a monotonic clock (or elapsed time since startup during the first two seconds).
It decays to zero when rendering stops,
which is the normal state on a static effect: `idle` is then true.
Worker-only refreshes and polls contribute no `measuredFps`. `idle` can change
when a worker reports a device state transition.

`devices.list` returns compact device summaries: id, name, plugin, type, state,
error, size, ledCount, parameters and (when declared) compact `zones` entries
(`id`, `name`, optional `customName`, `size`, `ledCount`), without per-LED metadata. `devices.get {"id":"…"}`
returns one device with those fields, its `leds` array and full `zones` entries
including `leds` indices and `positions`. The window fetches details
in C++ for its existing layout-editor device property; `omaneon device <id> --json`
also fetches details. The host accepts at most 8192 LEDs per device and at most
64 UTF-8 bytes per LED name. Even maximally JSON-escaped names fit within the
8 MiB reply limit for one layout; listing many layouts does not multiply LED metadata.

`devices.setProperty` requires nonempty string `id` and `property` and a `value`
whose type and bounds follow the plugin spec. Invalid updates never fail a
healthy device. A successful reply confirms the parameter value; plugin-driven
layout changes become visible after the next render. Replies can arrive out of
request order; clients correlate them by ID. Effect selection, each effect’s parameter values and validated device parameter updates persist across restarts. `color.set` selects
the solid effect. Status also reports `effect`, `renderBackend`, `theme` (theme.name, or empty) and `identify` (`{"active": true/false, "targets": [{"id", "zone"?}, ...]}`).

Uptime is monotonic whole seconds since listening started.

| Error code | Meaning |
|---|---|
| `malformed_json` | Invalid JSON or more than one JSON value |
| `non_object` | Valid JSON that is not an object |
| `missing_method` | Absent, empty or non-string method |
| `unknown_method` | Unrecognized method name |
| `line_too_long` | Line exceeds 1 MiB; that client is closed after the error |
| `invalid_params` | Params is not an object, required fields are missing/wrongly typed, or a parameter value is invalid |
| `profile_not_found` | No profile with that name |
| `profile_exists` | Name already taken, including save without explicit `replace: true` |
| `invalid_profile` | The saved effect or its parameters or layout cannot be applied |
| `profile_io_error` | The daemon could not persist the operation |
| `layout_io_error` | The daemon could not persist an atomic layout/shape update |
| `device_not_found` | No device with the supplied ID |
| `device_unavailable` | Device is starting, absent, failed, stopping, or its parameter queue is full |
| `effect_not_found` | No effect with the supplied ID |
| `effect_exists` | A user effect with that ID already exists and `replace` was not true |
| `effect_bundled` | Attempted to shadow a bundled effect on import or delete a bundled effect |
| `effect_active` | Attempted to delete the currently active user effect |
| `effect_untrusted` | `effects.import` called without `trust: true` |
| `invalid_effect` | Imported effect source failed QML/API validation (including with saved parameter values) |
| `effect_io_error` | No user effects directory is configured, a symlink was refused, or filesystem I/O failed |

Other request errors keep the connection open. The shared async client has
per-request timeouts and supports array results; the window retries connections
and refreshes status, devices, effects, output, layout and color about once per second.
The header reads the active profile and unsaved flag from status. Before a
profile request the client commits a live drag and flushes queued edits on
the same socket. The daemon increments the process-local `profileApplyCount`
in `status` on every successful apply, including reapplying the active profile.
Applying a profile, seeing the count change or observing a switch to another
profile cancels any drag, drops queued lighting edits and layout history and
refreshes the setup, ignoring older replies.
Saving a new profile in the window preserves layout history.
The window subscribes to canvas frames while it is visible and unsubscribes when it
is hidden, minimized or closed. Parameter controls coalesce edits every 60 ms on the C++ client. CLI status emits a single object containing `running: true`
and the status fields, or `{"running":false}` when no daemon is listening.

Layout set requires a known device ID and all five finite numeric
fields. For whole devices, width and height are in [0.02, 4] and the unrotated
rectangle center (x + width/2, y + height/2) must lie in [0, 1] on both axes.
When `zone` is supplied, width and height are in [1e-7, 4] and the unrotated
center must lie in [-3, 4] on both axes. Rotation normalizes
to [0, 360). Invalid edits or unknown zones return `invalid_params`; unknown
device IDs return `device_not_found`. `layout.split` returns `invalid_params`
when a device declares no zones. Reset also accepts an absent device or zone
and resets its stored geometry to the full canvas so it stays arrangeable.
Restore validates every entry before changing any device, using the same
placement limits and known IDs. The daemon supplies names, retaining remembered
names for disconnected controllers. Omitting a zone from the stored placements
leaves it automatic. Restore validates membership and stacking order against the resulting split state
and known device and zone IDs. A group can retain a remembered zone that a
connected plugin no longer reports. Its stored placement may travel unchanged
with edits to the controller's other zones. Omitting groups or order preserves existing values except
for targets invalidated by splitting or rejoining. Set, split, rejoin, reset and restore change the layout
used by the very next rendered frame.

A `layout.restore` request can supply either or both of the following fields
and omit `devices` when patching geometry.

- `placements` is an array of 1–1024 unique targets, each with `id`, optional
  `zone` and a required `placement` object or `null` for automatic placement.
  Targets must be known whole devices or zones of split devices. Connected
  devices must still report the zone. The same controller cannot also have
  full geometry in `devices`.
- `groupRotations` maps 1–128 existing group IDs to finite angles in degrees,
  normalized to [0, 360). It cannot accompany a replacement `groups` map.

For example, `{"placements":[{"id":"virtual:0","zone":"left","placement":null}],"groupRotations":{"aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa":0}}`
restores one automatic zone and clears one group angle. The daemon validates
the entire request and commits it atomically to `layout.json`, leaving
unmentioned placements, angles and memberships untouched.

A name patch such as
`{"devices":{"virtual:0":{"customZoneNames":{"left":"Top fans"}}}}`
changes only the left zone's display name. Omitted names stay unchanged.
An empty string or null clears one name. Other values must be strings of
1–64 Unicode characters after trimming, without control characters.
The daemon validates the entire request before applying it. The same
name can be used on multiple zones, including empty or rejoined zones.
In `layout.zones`, `devices.list` and `devices.get`, `name` remains the
plugin name. Display `customName` verbatim when present, otherwise
translate `name`. Disconnected devices use remembered plugin names.

The `omaneon layout` CLI exposes zone operations alongside whole-device
placement, all supporting `--json`:

- `omaneon layout zones [device-id] [--json]` — list zones, split state and placements
- `omaneon layout split <device-id> [--json]` — split a device into its zones
- `omaneon layout rejoin <device-id> [--json]` — rejoin a device to its whole placement
- `omaneon layout <device-id> --zone <zone-id> [field=value ...] [--json]` — show or place one zone
- `omaneon layout <device-id> --zone <zone-id> --name "Top fans" [--json]` — rename a zone, or use `--name ""` to clear it
- `omaneon layout shape [device-id] [--zone <zone-id>] [line | ring | frame | matrix | --clear] [--columns <n>] [--zigzag] [--reverse] [--json]` — show, set or clear the LED shape of a zone or of a device without zones
- `omaneon layout reset <device-id> --zone <zone-id> [--json]` — reset one zone

## Lighting profiles

Every successful `profile.*` call returns the same object. For example,
after `{"method":"profile.save","params":{"name":"Work"}}` the result might be

```json
{
  "profiles": [{"id": "bcbfd0a82fc645548681a57b3a5064e3", "name": "Work"}],
  "activeProfile": {"id": "bcbfd0a82fc645548681a57b3a5064e3", "name": "Work"},
  "unsavedChanges": false
}
```

Names are trimmed, 1–64 Unicode characters long, without control characters.
Lookup uses the entire name and ignores case. The list is sorted by name.
`status` also includes `activeProfile` and `unsavedChanges`. These are `null`
and `false` when no profile is selected. Polling compares cached values
against the saved snapshot, so undoing edits clears the indicator and
connecting a new device leaves it unchanged. The protocol remains version 1.

The daemon reads `profiles/<id>.json` on startup. The ID is a generated UUID
in 32 lowercase hexadecimal digits. The version 1 object contains `version`,
`name`, `effect` (ID), `parameters` (property to value, including theme keys
for all linked colors), `output` (as in `output.get`), `layout` (as in
`layout.json` except for `customZoneNames`, `shapes` and `zoneShapes`) and `knownDevices` (array of device IDs connected or with
stored settings at capture time). Plugin parameter values and remembered
values of other effects stay in `state.json`. The optional `activeProfile`
field there holds only the selected ID. Startup restores the current setup
independently of the snapshot, preserving unsaved changes.

Custom zone names and LED shapes describe the hardware. Profiles never capture,
restore or compare them. Applying a profile keeps current names, shapes and
their remembered plugin labels, even for an unplugged controller.

Apply restores the whole layout and correction overrides for each known ID,
including unplugged devices. Missing entries mean automatic placement,
whole device and inherited correction respectively. Other IDs keep their
settings. A missing group map (including in older profiles) means the known
devices are ungrouped. Apply detaches known devices from current groups before
restoring saved groups, retaining groups of at least two other members. If their
ID conflicts with a restored group they receive a new ID. The unsaved indicator
compares groups touching known devices, including names, membership and rotation.
For stacking, the indicator compares the relative order of known targets,
including the implicit ID order. Apply restores that sequence in the slots
held by known targets, leaving newer devices in place. If the merged order
cannot fit in 1024 entries, the saved order takes priority.
Visibility comparisons and restores cover only known devices. Applying an
older profile without `hidden` shows its known devices and leaves newer
devices' visibility unchanged.
The daemon validates the saved values and merged layout, writes
both settings files synchronously and loads the effect before the next frame.
It retains the previous files for rollback if a write or effect load fails.
Each file is replaced atomically. Ordinary edits never rewrite a profile.

The profiles directory is created on first save. The loader skips symlinks
and unrelated filenames. Invalid profile documents are logged, copied to
`.bad` (then `.1.bad`, etc.) and skipped independently. A parameter the
effect gained later takes its default. A missing effect or a
parameter that no longer validates produces an error on apply, so the user
can still manage the profile.

## State

`Settings` stores version 1 JSON in `state.json` under `OMANEON_CONFIG_DIR` when
set, otherwise `$XDG_CONFIG_HOME/omaneon` or `~/.config/omaneon`. The top-level
fields are `version`, `activeEffect`, `effects` (effect ID → parameter values),
and `devices` (device ID → plugin parameter values). Layout uses the same Settings storage implementation in `layout.json`, with
`{version: 1, placements: {deviceId: {x, y, width, height, rotation}}, names: {...}, zones?: {deviceId: {split, placements: {zoneId: {...}}}}, zoneNames?: {deviceId: {zoneId: name}}, customZoneNames?: {deviceId: {zoneId: name}}, shapes?: {deviceId: shape}, zoneShapes?: {deviceId: {zoneId: shape}}, groups?: {groupId: {name, members: [{id, zone?}], rotation?}}}`.
`zoneNames` remembers plugin labels, including those for temporarily missing
zones with a saved placement, shape, custom name, group, stacking entry or
hidden state. A connected device only accepts placement, shape and name edits
to zones it currently reports. `customZoneNames` stores only user
overrides, up to 256 per device and 1024 total. `shapes` stores non-default
shapes for devices without zones (up to 1024), and `zoneShapes` stores
non-default zone shapes (up to 256 per device and 1024 total). Both records
can coexist for one ID. The CLI shows the zone shapes when the connected
device reports zones and the whole-device shape otherwise. A saved whole-device
shape retains a device name, falling back to the ID for an unnamed unplugged
device. Placement resets, changes to LED counts and rejoining a device leave
the overrides and shapes intact.
Existing `layout.json` files without `zones`, `shapes` or `zoneShapes` load
without loss. Disconnected
device and zone placements are retained. Invalid layout files are renamed
to `layout.json.bad`; automatic bands are then used. Invalid `zones` entries log a
warning and are skipped; the valid ones are kept and the original file is copied
to `layout.json.bad`. The same recovery applies to corrupt groups, custom zone names and shapes. Each group
ID is 32 lowercase hexadecimal digits and the trimmed name has 1–64 Unicode
characters without control characters. There are at most 128 groups, 2–256
distinct targets per group and 1024 members total. A member supplies its
device ID and, only for a split device, its zone ID. Remembered names identify
automatic members across restarts. The optional group `rotation` uses the
same finite degrees and normalization as a placement. Zero is the default
and is omitted in layout files, profiles and socket messages.
Changes are debounced for 500 ms, committed with QSaveFile, and flushed on clean
shutdown. Corrupt or unsupported state is renamed to `state.json.bad`; defaults
are used. Storage failures warn once and leave the daemon running in memory.

When a device reaches running state, stored parameters are applied once through
the normal validated asynchronous setProperty path, including on replug.
Rejected stored device values are removed with a warning. A failed effect restore
warns and selects solid. Effect switching merges explicit changes into that
effect's last successful values; failed changes preserve active state and memory.

OpenGL startup probes context creation, offscreen surface validity, makeCurrent,
RHI initialization, an offscreen frame and framebuffer allocation before creating
any QQuickWindow. The retained RHI is imported by Qt Quick to avoid probing one
context but rendering on another. Automatic failure warns and selects software;
forced `OMANEON_RENDER_BACKEND=opengl` fails startup. This uses Qt's version-bound
RHI headers, so builds must use a matching Qt GUI development package.

## Sleep, conflicts and installation diagnostics

`SleepNotifier` isolates sleep notification and inhibitor ownership from the daemon;
unit tests inject a fake. The production implementation subscribes to logind's
system-bus `PrepareForSleep(bool)` and asynchronously acquires a delay inhibitor
(`sleep`, `Omaneon`, `Restore device lighting state`, `delay`) at startup.
Failure warns once and leaves the daemon operational. On sleep the frame timer
stops and device mailboxes discard pending frames. Workers call `Shutdown(true)`
on their own threads. The inhibitor is released after all workers complete or
three seconds, whichever comes first. Resume reacquires the inhibitor immediately.
After the settle wait and worker cleanup, discovery starts fresh HID and SMBus
sessions. Discovery wakes rendering as devices appear, including on an SMBus
retry, and saved parameters are reapplied to initialized devices.

`ConflictDetector` reads numeric `/proc` directories, checking `comm` and the
basename of the `exe` symlink. The canonical case-insensitive list lives in
`src/conflictdetector.cpp`: openrgb, hypercolor, hypercolord, signalrgb. This covers
OpenRGB, SignalRGB and SignalRgb variants. Startup and 30-second scans publish
`status.conflicts` as `{name, pid}` entries, one per process. No signals are sent.
The window offers a dismissible banner and the status CLI prints each conflict.

`doctor` combines a bounded socket status request with local metadata inspection.
It discovers effects and probes plugin metadata without opening transports.
HID and GPU enumeration reads sysfs; node permissions use `access(R_OK|W_OK)` only.
All filesystem roots and discovery directories are injectable through DoctorPaths.
No device or bus transaction is performed, including when the daemon is absent.
Warnings and problems both yield exit 1; all-ok results yield exit 0. The GUI's
Start daemon action runs an injectable QProcess command, defaulting to
`systemctl --user start omaneon`, without blocking its event loop.

## Translation of plugin and effect strings

The window translates daemon metadata at display time with `Translator::dynamic`,
using exact English source keys and falling back to the source. QML bindings read
`translator.language` to track language changes. Combo boxes retain their original
values on the wire. The daemon does not select the window's language.

`DisplayText::error` conservatively splits the existing PluginHost diagnostic
`file:line: Error: message` (one line, decimal line number) into file, line and
message. The window translates the message as a whole and composes its own
translated device/effect wrapper and location. Other diagnostics remain opaque.
The existing error string remains the CLI and compatibility representation;
separate error kind, message, file and line snapshot fields would remove this
format dependency in a future protocol revision.

The catalog test loads plugin/effect metadata through their normal probe/discovery
paths without opening hardware. Fixed throws are extracted with the documented
`throw\s+new\s+Error\(\s*("(?:[^"\\]|\\.)*"|'(?:[^'\\]|\\.)*')\s*\)`
regular expression. Computed messages fall back to their original source text.
