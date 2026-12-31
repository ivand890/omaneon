# Decisions

Settled with the owner on 2026-11-13. Change one only by asking the owner.

| # | Topic | Decision |
|---|---|---|
| 1 | Kind of project | A new app for Omarchy. SignalRGB is the functional reference for feature parity; none of its code, plugins, effects or assets are copied. |
| 2 | Stack | C++17 and Qt Quick, built with qmake6, following the Omarchy app conventions. |
| 3 | Process model | A daemon (systemd user service) renders effects and drives devices; the Qt Quick window is only an interface and can be closed. |
| 4 | Hardware access | Omaneon's own device plugins only. No OpenRGB dependency. |
| 5 | Device plugins | JavaScript, with an API shaped like SignalRGB's (`Name()`, `VendorId()`, `ProductId()`, `Size()`, `ControllableParameters()`, ...). Omaneon loads only plugins written for it; it does not load plugins from a SignalRGB installation. |
| 6 | Effects | Native QML/shader effects in the MVP. An HTML/canvas effect runtime comes in a second phase. |
| 7 | MVP scope | Effects engine, layout editor, plugin system, Omarchy theme sync. Audio-reactive effects and screen ambilight come later. |
| 8 | MVP devices | Nollie 8 v2 (USB, 8 channels), MSI Mystic Light motherboard (USB `1462:7d30`), ASUS Aura GPU (SMBus). Aula F75 (`258a:010c`), Logitech G502 HERO and G733 come later. |
| 9 | License | MIT. |
| 10 | Language | Interface, docs, code and commits in English. |
| 11 | Repository | Private on GitHub until an MVP exists and the licensing review is done, then public. The public repository is a new one that keeps the history of `main`; earlier issues and pull requests stay in a private archive, so older commit messages and documents may cite numbers that do not match the public ones. Decided with the owner on 2026-12-31. |
| 12 | Name | `omaneon`: binary, package, `.desktop` file, icon and Wayland app id. |
| 13 | Binary | One binary. `omaneon daemon` runs the service, `omaneon` opens the window, and other subcommands (`omaneon status`, `omaneon effect set ...`) drive the daemon without a display, each with `--json`. |
| 14 | Control channel | The window and the CLI talk to the daemon over a local socket in `$XDG_RUNTIME_DIR`. |
| 15 | Plugin runtime | Plugins run in `QJSEngine`, one engine per device, off the render thread. |
| 16 | Device access | `hidraw`, `libusb` and `i2c-dev`, granted by udev rules shipped in the package. The daemon never runs as root. SMBus writes go only to addresses a plugin has positively identified; a wrong write on that bus can affect other components. |
| 17 | Effect rendering | The daemon renders QML/shader effects offscreen on the GPU with `QQuickRenderControl`, so it starts inside the graphical session. |
| 18 | Protocol sources | Port from Hypercolor (Apache-2.0/MIT, attribution kept) where it covers a device; otherwise read OpenRGB, write notes in `docs/protocols/`, and code from the notes. See [CLEAN-ROOM.md](CLEAN-ROOM.md). |
| 19 | Delivery | One branch and one pull request per roadmap milestone, pushed once build, tests and review pass. |
| 20 | Temporarily absent devices | A plugin may report that its device is temporarily absent, for example when a receiver is connected and the device is off. The host keeps it listed in its own `absent` state with no frame delivery or error. The plugin identifies the device again before writing when it returns. Decided with the owner on 2026-12-02. |
