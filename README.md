# Omaneon

RGB lighting engine for [Omarchy](https://omarchy.org): one effect painted
across every device you own, a layout editor to place them, and device
plugins that make new hardware easy to add.

> Status: daemon, plugin workers, Linux hidraw access and the Nollie 8 v2 plugin
> implemented; hardware check pending. See [docs/ROADMAP.md](docs/ROADMAP.md).

## What it will do

- Render effects to a canvas and sample it at each LED's physical position.
- Place devices on a 2D layout.
- Drive hardware through device plugins written in JavaScript.
- Follow the Omarchy theme live.
- Keep the lights running from a user service, with the window closed.

## Supported devices

- Nollie 8 v2: solid colors verified on hardware (2026-11-14).
- MSI MPG Z690 CARBON WIFI (MS-7D30, `1462:7d30`): solid colors verified on hardware (2026-11-14), onboard LEDs and JRAINBOW headers.
- ASUS Aura GPU (NVIDIA, ENE at 0x67): verified on hardware (2026-11-14): ASUS RTX 3060,
  firmware AUMA0-E6K5-0107, 19 LEDs.
- Omaneon Virtual Strip: hardware-free testing.

## Build

```sh
bin/build     # qmake6 + make into build/omaneon
bin/test      # Qt Test, offscreen
bin/install   # makepkg -fsi; adds Omaneon to the app launcher
```

Needs `qmake6`, `make`, a C++17 compiler and Qt 6 (base, declarative,
wayland), all part of Omarchy.

## Usage

```sh
omaneon daemon               # Run in the foreground without a display
omaneon status               # Human-readable status
omaneon status --json        # Machine-readable status
omaneon devices              # Device names, states and LED counts
omaneon devices --json       # Full layouts and parameter values
omaneon device virtual:0     # Device details, parameter values and ranges
omaneon device virtual:0 --json
omaneon device virtual:0 ledCount=7 enabled=false # Set typed device parameters
omaneon color '#ff0000'      # Set the shared fill color (also accepts --json)
omaneon color               # Read the fill color
omaneon                      # Open the device and color window
systemctl --user enable --now omaneon.service
```

To add two virtual devices alongside matching attached hardware from the source tree,
start the daemon with
`OMANEON_VIRTUAL_DEVICES=2 OMANEON_PLUGIN_PATH=$PWD/plugins build/omaneon daemon`.
The frame loop fills virtual LEDs at 30 fps. It starts with the Omarchy accent
(or white when unavailable); color changes last until the daemon restarts.
Plugins are loaded from `OMANEON_PLUGIN_PATH` if set, otherwise the user plugin
directory followed by `/usr/share/omaneon/plugins`.

The installed user unit follows the graphical session. CLI requests exit 0 when
running, 3 when absent, and 1 on protocol or timeout errors. Invalid command
arguments exit 2. The daemon refuses to run as root.

`device` accepts an exact device ID or an unambiguous prefix, as `layout` does.
Unknown or ambiguous IDs and invalid parameter values exit 1. Parameter assignments
use the declared type: numbers, `true`/`false`, `#RRGGBB` colors or a listed combobox
choice. All assignments are validated before updates are sent. Both reads and
updates accept `--json` and return the device with its current parameter values.

## Device permissions

The package ships per-device udev rules granting hidraw access to the active
local session. The daemon runs as your user, never as root. From a source build,
install the rules manually:

```sh
sudo install -Dm644 pkgbuild/60-omaneon.rules /usr/lib/udev/rules.d/60-omaneon.rules
```

Reboot, then reconnect the device so the rules take effect. Currently the file
covers Nollie 8 v2 and MSI MPG Z690 CARBON WIFI; the daemon opens only endpoints
accepted by a matching plugin.

SMBus host support permits only GPU display-controller adapters with readable
PCI identity; motherboard SMBus/RAM SPD buses are excluded. Plugins must pass a
bounded read-only identity probe before the host permits any writes, and each
slave address is fixed for its session. The ASUS Aura GPU plugin supports only
ASUS NVIDIA display adapters and six exact GPU firmware identities at 0x67.
The package supplies an NVIDIA GPU adapter uaccess rule and an i2c-dev module-load
snippet; the daemon always runs unprivileged. To disable SMBus entirely, set
`OMANEON_SMBUS=0` for the daemon or put `{"smbus": false}` in
`~/.config/omaneon/config.json`, then restart it. The config directory follows
`XDG_CONFIG_HOME` and can be overridden by `OMANEON_CONFIG_DIR`. Disabling it
prevents SMBus enumeration and all I2C device-node opens.

## Shortcuts

| Key | Action |
|---|---|
| `?` | Show shortcuts |
| `Q` | Quit |

## Documentation

- [docs/DECISIONS.md](docs/DECISIONS.md): what was decided and why.
- [docs/ARCHITECTURE.md](docs/ARCHITECTURE.md): how the pieces fit.
- [docs/ROADMAP.md](docs/ROADMAP.md): milestones.
- [docs/CLEAN-ROOM.md](docs/CLEAN-ROOM.md): licensing rules for drivers and effects.

## License

MIT. Omaneon is an independent project, not affiliated with or endorsed by
WhirlwindFX (SignalRGB), OpenRGB, Hypercolor or any hardware vendor.

The daemon renders QML effects offscreen with OpenGL, or software when headless.
Bundled effects are Solid, Gradient and Rainbow wave. See [EFFECT-API.md](docs/EFFECT-API.md)
for effect authoring and the minimal effect socket API. `omaneon status --json`
reports the selected effect, render backend and recent render/readback average `renderMs`. Effect UI, CLI and persistence
are planned for a later task.

### Choosing effects

```sh
omaneon effects
omaneon effect rainbow speed=2
omaneon effect
omaneon effect brightness=0.5
omaneon effect --json
omaneon color '#ff8800'
```

Effect selection, each effect's last parameter values and device plugin parameters
survive restarts. State is atomically stored at `$XDG_CONFIG_HOME/omaneon/state.json`
(or `~/.config/omaneon/state.json`); `OMANEON_CONFIG_DIR` overrides that directory.
The window shows effects, live canvas and device placement outlines, and controls
for effect and plugin parameters. Press `?` for keyboard shortcuts.


### Layout editor

Select a device on the canvas, drag it to move, or use the edge, corner and
rotation handles. Alt disables snapping; Shift locks the aspect ratio when
resizing. The side panel edits X, Y, width, height and rotation directly.
Double-click or Reset restores automatic placement; Reset all also clears
remembered placements for disconnected devices.

With canvas focus, Tab / Shift+Tab cycles devices, arrows move by 1/40
(Shift: five steps; Alt: fine), + / - scales, [ / ] rotates by 15°
(Alt: 1°), W / H shrinks width / height (Shift: grows), 0 resets and Escape
deselects. Ctrl+Tab leaves the canvas for the other controls. The surrounding interface mirrors for right-to-left languages;
canvas X always grows rightwards.

```sh
omaneon layout
omaneon layout --json
omaneon layout virtual:0 x=0.1 y=0.1 width=0.3 height=0.2 rotation=45
omaneon layout reset virtual:0
omaneon layout reset
```

Device IDs accept unique prefixes. Assignments merge into the current effective
placement. Layout persists in layout.json alongside state.json and takes effect
on the next rendered frame.


Effects follow the Omarchy theme live, including directory and symlink switches.
Solid defaults to the accent; gradient and Theme breathe blend linked theme
colors, and Aurora uses the named palette. Untouched color parameters follow the
theme. Choose a color to keep it fixed, or use the window's Theme toggle or
`omaneon effect color=accent` to link it again. `omaneon theme [--json]` prints
the palette and `omaneon status` shows the theme name. `OMANEON_THEME_DIR` can
point at an alternate current-theme directory for isolated testing.
