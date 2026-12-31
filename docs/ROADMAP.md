# Roadmap

## MVP

1. **Daemon skeleton (done).** `omaneon daemon`, the local socket, `omaneon status`,
   the systemd user unit.
2. **Plugin host (done).** JS API and host, virtual transport/plugin, discovery,
   per-device workers, control methods, Linux hidraw with hotplug and udev rules.
   Libusb and i2c-dev transports are added by the first milestone needing them;
   i2c-dev arrives with the ASUS Aura GPU plugin.
3. **Nollie 8 v2 plugin (done).** First real device plugin; solid colors verified on the
   owner's controller.
4. **Effect engine (done).** Offscreen canvas with OpenGL/software fallback, sampler,
   three native effects (solid, gradient, rainbow wave), discovery, live preview,
   effect and device parameter controls, CLI commands and persistent state.
5. **Layout editor (done).** Place, move, rotate and resize devices in the window.
6. **Omarchy theme sync (done).** Live palette inputs, linked color defaults, Theme breathe and Aurora.
7. **MSI Mystic Light plugin (done).**
8. **ASUS Aura GPU plugin (SMBus; done).**
9. **Package (done).** PKGBUILD with the service and udev rules, README screenshot.

## After the MVP

- HTML/canvas effect runtime.
- Audio-reactive effects (PipeWire; done).
- Screen ambilight (Wayland capture; done).
- Aula F75, Logitech G502 HERO and G733 plugins (done).
- Fan control and sensors.
- Licensing review, then make the repository public.

- Device hot-swap tests on real hardware.
- Per-zone naming for motherboard zones (done).
- Effect speed sync across restarts.
- Crash recovery for devices left in direct mode.
