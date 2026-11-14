# Omaneon

RGB lighting engine for [Omarchy](https://omarchy.org): one effect painted
across every device you own, a layout editor to place them, and device
plugins that make new hardware easy to add.

> Status: daemon, plugin workers and Linux hidraw access implemented. Real device plugins come next. See
> [docs/ROADMAP.md](docs/ROADMAP.md).

## What it will do

- Render effects to a canvas and sample it at each LED's physical position.
- Place devices on a 2D layout.
- Drive hardware through device plugins written in JavaScript.
- Follow the Omarchy theme live.
- Keep the lights running from a user service, with the window closed.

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
omaneon color '#ff0000'      # Set the shared fill color (also accepts --json)
omaneon color               # Read the fill color
omaneon                      # Open the device and color window
systemctl --user enable --now omaneon.service
```

For a hardware-free demo from the source tree, start the daemon with
`OMANEON_VIRTUAL_DEVICES=2 OMANEON_PLUGIN_PATH=$PWD/plugins build/omaneon daemon`.
The frame loop fills virtual LEDs at 30 fps. It starts with the Omarchy accent
(or white when unavailable); color changes last until the daemon restarts.
Plugins are loaded from `OMANEON_PLUGIN_PATH` if set, otherwise the user plugin
directory followed by `/usr/share/omaneon/plugins`.

The installed user unit follows the graphical session. CLI requests exit 0 when
running, 3 when absent, and 1 on protocol or timeout errors. Invalid command
arguments exit 2. The daemon refuses to run as root.

## Device permissions

The package ships per-device udev rules granting hidraw access to the active
local session. The daemon runs as your user, never as root. From a source build,
install the rules manually:

```sh
sudo install -Dm644 pkgbuild/60-omaneon.rules /usr/lib/udev/rules.d/60-omaneon.rules
```

Reboot, then reconnect the device so the rules take effect. Currently the file
covers Nollie 8 v2 in preparation for its plugin; no real HID plugin is bundled
and the daemon opens only endpoints accepted by a matching plugin.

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
