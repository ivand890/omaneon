# Omaneon

Omaneon is an RGB lighting engine for Omarchy. A user daemon paints QML effects
across a shared canvas and samples it at each LED's position; the Qt Quick window
lets you choose effects and arrange devices. Lighting keeps running when you close
the window and is restored after suspend.

![Omaneon Lights view with Rainbow wave and a selected device](docs/screenshot.png)

## Supported devices

| Device | Verified status |
|---|---|
| Nollie 8 v2 | Solid colors verified on the owner's hardware, 2026-11-14 |
| MSI MPG Z690 CARBON WIFI (MS-7D30, `1462:7d30`) | Onboard LEDs and JRAINBOW, verified 2026-11-14 |
| ASUS NVIDIA Aura GPU, ENE at `0x67` | RTX 3060, AUMA0-E6K5-0107, 19 LEDs, verified 2026-11-14 |
| Logitech G502 HERO (`046d:c08b`), primary and logo zones | Protocol checked on the owner's mouse; colors, hand-back and reconnect confirmed |
| Aula F75 (`258a:010c`, model `0xCD`, wired) | Every key checked on the owner's keyboard, 2026-11-30; it returns to its own effect when Omaneon stops |
| Logitech G733 (`046d:0ab5` receiver, interface 3) | Protocol checked on the owner's headset; keeps the last color after Omaneon stops, until a power cycle |
| Virtual strip | Hardware-free automated tests |

Other MSI boards are not supported by the verified board-specific plugin.
MSI `updatesPerSecond` defaults to 30 (range 1–30), as verified on the owner's hardware.
Each update is a 725-byte feature report. Lowering it did not reduce CPU use in measurements;
the control remains available for boards where it might.
ASUS GPU `updatesPerSecond` defaults to 2 (range 1–30). The NVIDIA driver spends CPU on every
bus transaction, so GPU lighting is the expensive device. Measured on an ASUS RTX 3060 (19 LEDs)
with a moving effect and two other devices: daemon CPU of one core was 25% at 2 updates per
second, 40% at 5, 54% at 10 and 77% at 30, against 13% with the GPU device disabled. Static
effects cost almost nothing on the GPU. Raise it if smooth GPU animation matters more than CPU.

## Install from source

Omaneon is at an early version and runs on Arch Linux and Omarchy. Each device
above was checked on a single unit.

```sh
sudo pacman -S --needed base-devel git qt6-base qt6-declarative qt6-wayland libpipewire
git clone https://github.com/ivand890/omaneon.git
cd omaneon
bin/install
systemctl --user enable --now omaneon
omaneon doctor
omaneon devices
omaneon
```

`bin/install` builds and interactively installs with `makepkg -fsi`.
For a build without installation, run `bin/package`; packages go in `build/pkg/`
and the script prints their contents and runs `namcap` when available. `bin/build` builds just the binary and
`bin/test` runs the offscreen virtual-device suite and packaging consistency check.

Ambilight requires `xdg-desktop-portal`, a ScreenCast backend for your desktop
(such as `xdg-desktop-portal-hyprland` on Omarchy), and a running PipeWire
session. The desktop portal handles the choice of monitor, window or region and consent.

The service follows `graphical-session.target`. Hyprland must activate that target
and import `WAYLAND_DISPLAY` into the systemd user manager before starting it.
The package loads `i2c-dev` at the next boot. For immediate use:

```sh
sudo modprobe i2c-dev
sudo udevadm control --reload && sudo udevadm trigger
```

Alternatively reboot and reconnect devices to apply the new udev rules.

Removing the package stops and disables Omaneon for reachable running user
managers. It keeps `~/.config/omaneon/`. After upgrading, restart your user
service with `systemctl --user restart omaneon`.

## Commands

| Command | Purpose |
|---|---|
| `omaneon` | Open the window |
| `omaneon daemon` | Run the daemon in the foreground within the graphical session |
| `omaneon doctor [--json]` | Diagnose installation without device transactions; exit 0 if all checks are ok, 1 otherwise |
| `omaneon status [--json]` | Version, uptime, device states, rendering, theme, effect and competing RGB processes |
| `omaneon devices [--json]` | List connected devices and their state |
| `omaneon device <id> [name=value ...] [--json]` | Inspect or update typed plugin parameters |
| `omaneon effects [--json]` | List effects and rejected effects with errors |
| `omaneon effects import <file> [--as <id>] [--replace] [--trust] [--json]` | Import a `.qml` effect into the user effects directory without restarting the daemon |
| `omaneon effects export <id> <file> [--replace] [--json]` | Export a bundled or user effect's `.qml` source unchanged |
| `omaneon effects delete <id> [--json]` | Delete a user effect (including a broken one; bundled and active effects are refused) |
| `omaneon effect [id] [name=value ...] [--json]` | Read or select an effect and update its parameters |
| `omaneon color [#rrggbb] [--json]` | Read or select the solid fill; quote hex colors in the shell |
| `omaneon output [--device <id-prefix>] [gamma=value saturation=value brightness=value] [--json]` | Show or adjust LED correction; device values accept `inherit` |
| `omaneon theme [--json]` | Read the active Omarchy palette |
| `omaneon layout [id] [field=value ...] [--json]` | Read layout or set x, y, width, height, rotation |
| `omaneon layout <id> --zone <zone-id> --name "Top fans" [--json]` | Name a zone or pass `--name ""` to restore the plugin name |
| `omaneon layout shape [id] [--zone <zone-id>] [line \| ring \| frame \| matrix \| --clear] [--columns <n>] [--zigzag] [--reverse] [--json]` | Show, set or clear the LED shape of a zone or of a device without zones |
| `omaneon layout reset [id] [--json]` | Reset one placement or all remembered placements |
| `omaneon profile [list] [--json]` | List profiles and mark the active one and unsaved changes |
| `omaneon profile save <name> [--replace] [--json]` | Save the current setup and make it active |
| `omaneon profile apply <name> [--json]` | Restore a saved setup |
| `omaneon profile update <name> [--json]` | Replace a saved setup with the current one |
| `omaneon profile rename <name> <new-name> [--json]` | Change a profile’s name |
| `omaneon profile duplicate <name> <new-name> [--json]` | Copy a saved setup |
| `omaneon profile delete <name> [--json]` | Delete a profile and keep the current lighting |
| `omaneon identify <device> [zone] [--json]` | Blink a device or zone white and off for 5 seconds to locate it |
| `omaneon identify --stop [--json]` | Stop an active identify blink immediately |
| `omaneon --help` | Usage |
| `omaneon --version` | Client version |

Device IDs accept unique prefixes. For example, `omaneon effect rainbow speed=2`
selects Rainbow wave, and `omaneon color '#ff8800'` selects solid orange.
Multi-zone devices such as the Nollie 8 v2 (`ch1`–`ch8`) and the MSI Mystic
Light board can be split into channels on the **Lights** page. Each channel
keeps its placement when you rejoin the device, change LED counts or unplug it.
From the CLI, split with `omaneon layout split <id>`, list zones with
`omaneon layout zones <id>`, place one with
`omaneon layout <id> --zone ch1 x=0 y=0 width=0.5 height=0.1 rotation=0`, and
rejoin with `omaneon layout rejoin <id>`.
Use `omaneon layout <id> --zone ch3 --name "Top fans"` to label a channel,
even if it has no LEDs. Its ID stays `ch3`. Pass `--name ""` to clear the label.
To match a fan, strip frame or LED matrix, set its shape with
`omaneon layout shape <id> --zone ch1 ring [--reverse]`,
`omaneon layout shape <id> --zone ch2 frame [--reverse]`, or
`omaneon layout shape <id> --zone ch3 matrix --columns 4 [--zigzag] [--reverse]`,
and clear it back to the default line with `line` or `--clear` (omit `--zone`
for a device without zones). Choosing `ring` also adjusts the placement around
its center so it is round on the 320 × 200 canvas. Shapes describe hardware and
stay separate from lighting profiles.
Daemon commands normally exit 0 on success, 3 when unavailable, 1 on request
failure; invalid CLI syntax exits 2. Doctor has its own 0/1 result.

Save a setup with `omaneon profile save "Evening light"`. Use
`omaneon profile apply "Evening light"` in a keybinding to return to it.
A profile captures the current effect, its parameters and theme links,
output correction, device placements, split zones, stacking order, hidden
canvas items and groups. Hardware settings such as LED counts, custom zone
names and remembered values of other effects stay separate. Devices added
later keep their own placements, visibility and correction overrides.

`omaneon profile` marks the active profile with `*`. Edits persist as the
current setup across restarts. To keep them in the profile, run
`omaneon profile update "Evening light"`. Names match in full, ignoring case.
Quote names with spaces and use `--` before names beginning with `--`.

To locate a physical device or channel, run `omaneon identify <device>` or
`omaneon identify <device> <zone>` (zones work even when the controller is not
split). In the window, right-click any device, zone or group on the canvas or
in the Devices/Groups list to blink it without changing the selection (right-click
again to stop, or right-click something else to switch), or press `L` / click
**Identify** in the inspector to blink the current selection (including hidden
items). Blinking items are steadily highlighted on the canvas and marked in the
list, including blinks started from the CLI. The target alternates between
half-intensity white and off once per second for 5 seconds while other lights
keep showing the active effect, even when global or device brightness is 0. Run
`omaneon identify --stop` to end it early. Identifying never modifies layout,
output correction, saved state or profiles.

In the window, the **Lights** view centers the canvas between the Effects/Devices
sidebar and a contextual inspector (effect parameters and global brightness when
nothing is selected; placement, device brightness and a **Set up device** jump
when a device is selected). Select a device on the canvas or in the list, drag or
resize it, or edit its placement numerically. Hover for the full device name.
For a controller with zones, choose **Split into zones** in the inspector or
press `S` on the canvas. Zones fold under their device in the list so the
sidebar stays short; splitting in the window unfolds them, and selecting a zone
on the canvas or with `Tab` unfolds its device and scrolls to the row. Click the
arrow on a split device row or press `Right` / `Left` while focused to unfold
or fold its zones (mirrored in right-to-left layouts); a folded row shows its
zone count and whether any zone inside is selected. Select a zone under the
device name or drag its box
to the fan or strip's position. In the inspector next to **Placement**, choose
the zone's LED **Shape** (**Line**, **Ring**, **Frame** or **Matrix**) and the
options for that shape (**Reversed**, **Columns**, **Zigzag**); devices without
zones can choose a shape directly, while an unsplit zoned device notes that
shapes are set per zone after splitting. While an item is selected on the
canvas, LED 1 is marked with a larger ringed dot and an arrow pointing toward
LED 2 so you can match position and direction to the physical part without
relying on color. Choosing **Ring** rounds the placement into a circle and
rotating a ring moves LED 1 around it without distorting the outline; each
shape change, including that rounding, is a single undo step. Click **Zone name** in the inspector or press
`F2` on the canvas. Enter up to 64 characters and press Enter to save, or clear
the field and press Enter to restore the plugin name. Placement resets and
profile changes keep these names. Empty zones appear only in the list. Select
the parent device for brightness and setup or choose **Rejoin** to return to
its whole placement. **Reset device** also clears saved zone placements on a
connected controller. Undo restores them together.

Shift+click devices or zones to add or remove them, or drag a rectangle from
empty canvas. Drag any selected item to move the selection. Use a corner to
scale it uniformly or the round handle above or below to rotate it. Choose
**Group** to keep the selection together and edit its name in the inspector.
Selecting a member selects the group. Tab visits it once. Edit the group's
position, size and rotation in the inspector. Changing either dimension scales
the group proportionally. The outline turns with the group and keeps its angle
across restarts and profile changes.

Shift+click ungrouped items with a group selected, then choose **Add to group**
or press `Ctrl+G`. Selecting several groups and pressing `Ctrl+G` combines
them into a new group. Ctrl+click a member or press `I` to edit it alone.
Choose **Remove from group** or press `Ctrl+Shift+G` to detach it. With the
whole group selected, **Ungroup** or `Ctrl+Shift+G` separates all members.
Membership changes leave colors and placements unchanged. Resetting group
placements clears the angle and keeps membership. Splitting removes
the whole device from its group, and rejoining removes its zones. Groups with
fewer than two members disappear. Switch the sidebar list between **Devices**
and **Groups** from its header or by pressing `G` (the choice is kept while the
window is open without changing the selection). The **Groups** view lists groups
first with their member counts and members folded under them (showing each
zone's controller, such as `Channel 2 · Nollie 8 v2`), followed by ungrouped
items under **Not grouped**. Clicking a group row selects the whole group;
clicking a member row selects only that member.

Click the same spot again to select an item underneath. Use **Bring to front**,
**Bring forward**, **Send backward** and **Send to back** in the inspector (or
`Ctrl+]` / `Ctrl+[` and `Ctrl+Shift+]` / `Ctrl+Shift+[` on the canvas) to
reorder overlapping devices, zones, groups or multiple selections without
changing sampled colors. Double-click to reset the selection.

Press `V` to hide the selection on the canvas. Press it again to show the
selection. The eye button in the list toggles a device, zone, group or single
member. For multiple items, use **Hide** or **Show** in the inspector.
Hidden items stay lit and move with their group. Press `Shift+V` or click
**Show all** to bring everything back. Zoom and pan affect only the window.
**Fit** includes the canvas and visible overhanging devices. Press `?` for shortcuts.

Click **Arrange** or press `A` on the canvas to put devices and zones in rows.
Select two or more objects to arrange just those around their current center.
Hidden items count toward the selection but stay in place unless they move
with a visible group. A group counts as one object and moves together.
Arrange preserves rotations, names and splits, keeps zones of the same
controller in one row when possible and shrinks everything it moves by the
same factor only when needed to fit. If the current order cannot fit, a later
item can fill a gap in an earlier row. Press `Ctrl+Z` to undo the whole
arrangement.

Select a single device or zone (including a group member isolated with `I` or
`Ctrl+Click`) and press `Super+C` (`Ctrl+C`) or click **Copy size** in the
inspector to capture its width, height, rotation and shape as shown. Select one
or more items or a group and press `Super+V` (`Ctrl+V`) or click **Paste size**
to apply the copied size and rotation while keeping each item's center, or press
`Super+Shift+V` (`Ctrl+Shift+V`) or click **Paste size and shape** to apply the
shape and its options as well to items that can have one. The copy lives inside
the window without touching the system clipboard, keeps exact dimensions (also
for rings), applies atomically in one undo step, and leaves `Super+C`/`Super+V`
and `Ctrl+C`/`Ctrl+V` working normally inside text fields.

Open **Profiles** in the header to save the current setup, rename, duplicate
or delete a profile. Use the arrow keys to select a profile and Enter to apply
it. When the header shows **Unsaved**, choose **Update** to keep changes in
the active profile. Applying any profile discards those changes.

| Section | Shortcut | Action |
|---|---|---|
| Selection | Tab | Cycle to next item or group on canvas |
| Selection | Shift+Tab | Cycle to previous item or group on canvas |
| Selection | Shift+Click | Toggle item or group in selection |
| Selection | Drag empty canvas | Select items in area |
| Selection | N | Add next item or group |
| Selection | Shift+N | Replace last item or group with next |
| Selection | I | Select current group member |
| Selection | Ctrl+Click | Select clicked group member |
| Selection | Ctrl+G | Group items or add to selected group |
| Selection | Ctrl+Shift+G | Ungroup or remove isolated member |
| Selection | Right | Unfold zones or groups in list |
| Selection | Left | Fold zones or groups in list |
| Selection | G | Switch between Devices and Groups list |
| Selection | Escape | Deselect |
| View | Ctrl++ | Zoom in |
| View | Ctrl+- | Zoom out |
| View | Wheel | Zoom around pointer |
| View | Ctrl+Arrows | Pan view |
| View | Middle drag | Pan view |
| View | Space+Drag | Pan view |
| View | F | Fit all |
| View | V | Hide or show selection on canvas |
| View | Shift+V | Show all on canvas |
| View | L | Identify selection on hardware |
| View | Right-click | Identify item or group on hardware |
| Arrange | Arrows | Move selection |
| Arrange | Shift+Arrows | Move selection 5× faster |
| Arrange | Alt+Arrows | Move selection finely |
| Arrange | + | Scale up |
| Arrange | - | Scale down |
| Arrange | Ctrl+Wheel | Scale selection |
| Arrange | Shift+Wheel | Rotate selection 15° |
| Arrange | [ | Rotate counter-clockwise 15° |
| Arrange | ] | Rotate clockwise 15° |
| Arrange | Alt+[ | Rotate counter-clockwise 1° |
| Arrange | Alt+] | Rotate clockwise 1° |
| Arrange | Ctrl+] | Bring forward |
| Arrange | Ctrl+[ | Send backward |
| Arrange | Ctrl+Shift+] | Bring to front |
| Arrange | Ctrl+Shift+[ | Send to back |
| Arrange | W | Shrink width |
| Arrange | Shift+W | Grow width |
| Arrange | H | Shrink height |
| Arrange | Shift+H | Grow height |
| Arrange | Drag handles | Resize or rotate selection |
| Arrange | Alt | Disable snapping |
| Arrange | Shift | Lock aspect ratio |
| Arrange | S | Split into zones or rejoin |
| Arrange | F2 | Rename selected zone |
| Arrange | A | Arrange canvas or selection |
| Arrange | Super+C / Ctrl+C | Copy size, rotation and shape |
| Arrange | Super+V / Ctrl+V | Paste size and rotation |
| Arrange | Super+Shift+V / Ctrl+Shift+V | Paste size, rotation and shape |
| Arrange | 0 | Reset selected placements |
| Arrange | Double-click | Reset selected placements |
| Arrange | Ctrl+Z | Undo |
| Arrange | Ctrl+Shift+Z | Redo |
| Effects | J | Next effect |
| Effects | K | Previous effect |
| Effects | Enter | Apply effect |
| General | Ctrl+Tab | Leave canvas for controls |
| General | Ctrl+P | Open profiles |
| General | ? | Show shortcuts |
| General | Q | Quit |

The offline window's
Start daemon button starts the user service asynchronously and displays failures.

## Configuration

The directory is `$XDG_CONFIG_HOME/omaneon` (default `~/.config/omaneon`),
overridden by `OMANEON_CONFIG_DIR`.

| File | Contents |
|---|---|
| `state.json` | Saved effect selection, per-effect values, device parameters and output correction |
| `layout.json` | Remembered device and zone placements, custom zone names, split state, stacking order, hidden canvas items and groups |
| `profiles/<id>.json` | One named lighting setup per file |
| `config.json` | Optional host configuration; settings below apply on daemon restart |

| Host setting | Default | Values |
|---|---|---|
| `smbus` | `true` | `false` disables SMBus |
| `fps` | `30` | Integer frame-rate target, 1–60; invalid values use 30 and log a warning |

For example, `{"smbus":false,"fps":24}` disables SMBus and targets 24 fps.
`omaneon status` shows both target and measured frames per second. On a static
effect the daemon stops its frame loop once the devices show it, and `status`
reports it as idle; it refreshes the devices once a minute.

State and layout save atomically and survive restarts. Corrupt state files are
preserved with a `.bad` suffix. Restart the daemon after changing `config.json`.
User plugins live in `~/.config/omaneon/plugins`; bundled plugins are in
`/usr/share/omaneon/plugins`. `OMANEON_PLUGIN_PATH` overrides these search paths.
Effects use `effects/` under the configuration directory (default
`~/.config/omaneon/effects`) and `/usr/share/omaneon/effects`; `OMANEON_EFFECT_PATH`
overrides those search paths, with its first entry acting as the user effects
directory.

To share an effect, export it with `omaneon effects export <id> <file>` (pass
`--replace` to overwrite an existing file) and import it with
`omaneon effects import <file> [--as <id>] [--replace] [--trust]`. Effect files
must be valid UTF-8 and at most 256 KiB; comments and formatting are preserved
unchanged, and current parameter values are not included. An effect is a QML
program that runs with your user permissions, so only import effects from an
author you trust: interactive imports show a warning and ask for confirmation
before any code runs, and non-interactive or `--json` imports require `--trust`.
Imports never shadow bundled effects (use `--as` to pick another ID), and
`omaneon effects delete <id>` removes only files in the user effects directory
(the active effect cannot be deleted until you select another one). See the
[effect API](docs/EFFECT-API.md) for ID and validation rules.

## Safety and troubleshooting

Never run the daemon as root. Stop SignalRGB, OpenRGB and Hypercolor before
starting Omaneon: concurrent writers corrupt each other's packets. Omaneon reports
conflicts at startup and every 30 seconds; it never stops other programs.

SMBus enumeration permits only GPU display adapters with readable PCI identity;
chipset SMBus and RAM SPD buses are excluded. A plugin must positively identify its
fixed slave address before any write. The ASUS plugin supports specific firmware
identities rather than arbitrary GPUs. Disable SMBus with `{"smbus":false}` in
`config.json`, or `OMANEON_SMBUS=0` in the daemon environment, then restart.

**Colors look pale?** LED output uses gamma 2.2 by default to keep mid-tones and
pastels from washing out. On the **Devices** page under **All devices**, adjust
gamma (1–3), saturation (0–2) and brightness (0–1); **Reset output defaults**
restores 2.2, 1 and 1. Gamma 1 disables the transfer curve.
Saturation boosts or softens chroma, and brightness scales the final LED intensity.
Each device can inherit global values or override individual controls. The canvas
preview and LED dots show effect colors before correction. For example:
`omaneon output gamma=2.2 saturation=1.2 brightness=0.8`,
`omaneon output --device virtual:0 gamma=2.0`, then
`omaneon output --device virtual:0 gamma=inherit` to follow global gamma again.

**Devices show different tones?** Open the **Devices** page, choose a device (or
click **Set up device →** from the inspector), and adjust **White balance** (red,
green and blue, 0–1). Lower the channel that looks too strong to match the other
devices; **Inherit all** clears every per-device override. Plugin parameters
(such as LED counts and idle color) stay at the top of the device's setup view,
while global output defaults and global white balance live under **All devices**.
For example:
`omaneon output --device virtual:0 red=0.85 green=1 blue=0.9`.
Use `red=inherit` with `--device` to follow the global red gain again.

Run `omaneon doctor` first. For logs:

```sh
journalctl --user -u omaneon
```

Permission errors usually mean udev rules have not taken effect or the user lacks
an active local session. Reconnect the device after installing the rules. Missing
GPU adapters may mean `i2c-dev` has not loaded. Software rendering usually means
the daemon did not inherit the graphical session environment. Conflicts must be
resolved by closing the other lighting application yourself.

## Writing plugins and effects

Read [PLUGIN-API.md](docs/PLUGIN-API.md), [EFFECT-API.md](docs/EFFECT-API.md) and
[CLEAN-ROOM.md](docs/CLEAN-ROOM.md) before contributing, and
[CONTRIBUTING.md](CONTRIBUTING.md) for the workflow. The
[architecture](docs/ARCHITECTURE.md), [decisions](docs/DECISIONS.md) and
[roadmap](docs/ROADMAP.md) describe the implementation and remaining work.
The [changelog](CHANGELOG.md) lists features and known issues for each version,
and [RELEASING.md](docs/RELEASING.md) has the release steps.

Plugin and effect authors must add every visible English name, description,
parameter label, combo-box label and fixed thrown error to `src/i18n/en.json`.
The window translates these exact source strings when displayed, following the
current language even while the daemon keeps running. Keep fixed errors separate
from dynamic file/line context; computed messages fall back to their source text.
The catalog completeness test prints the exact missing keys for a mechanical refresh.


## License

[MIT](LICENSE). Third-party attribution is in [THIRD_PARTY_LICENSES.md](THIRD_PARTY_LICENSES.md).
Omaneon is independent of SignalRGB, OpenRGB, Hypercolor and hardware vendors.
