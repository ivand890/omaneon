# Omaneon

RGB lighting engine for [Omarchy](https://omarchy.org): one effect painted
across every device you own, a layout editor to place them, and device
plugins that make new hardware easy to add.

> Status: early scaffold. Nothing drives hardware yet. See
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
