# Contributing

Bug reports, device plugins, effects and fixes are welcome. For a larger change,
open an issue first so the design can be agreed before you build it.

By taking part you agree to the [code of conduct](CODE_OF_CONDUCT.md). Report
security problems as described in [SECURITY.md](SECURITY.md).

## Read first

- [CLEAN-ROOM.md](docs/CLEAN-ROOM.md) says which sources a driver or an effect
  may use. A contribution that breaks it cannot be merged. In particular, do not
  copy GPL code or anything from SignalRGB.
- [DECISIONS.md](docs/DECISIONS.md) lists settled design choices.
- [PLUGIN-API.md](docs/PLUGIN-API.md) and [EFFECT-API.md](docs/EFFECT-API.md)
  describe how to write plugins and effects.

## Build and test

On Arch Linux or Omarchy:

```sh
sudo pacman -S --needed base-devel git qt6-base qt6-declarative qt6-wayland libpipewire
bin/build
bin/test
```

- C++17 and Qt Quick, built with qmake6. C++ holds the logic, QML the layout
  and keys.
- Wrap visible text in `qsTr()` or `tr()` and add it to `src/i18n/en.json`.
- Write the interface, documentation, code and comments in English.
- Tests use virtual devices and temporary directories. A test must never write
  to real hardware.

## Working with hardware

- Never write to an SMBus address that the plugin has not positively
  identified. A wrong write can affect other components.
- Never run the daemon as root.
- Stop SignalRGB, OpenRGB and Hypercolor before testing.
- Say in the pull request which devices you tested. "Not tested on hardware" is
  a fine answer.

## Pull requests

Work on a branch or a fork and open a pull request against `main`. Start commit
messages with `feat:`, `fix:`, `docs:`, `test:` or `chore:`. The build and the
tests must pass before merging. Contributions are published under the
[MIT license](LICENSE).
