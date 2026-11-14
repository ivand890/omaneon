# Roadmap

## MVP

1. **Daemon skeleton (done).** `omaneon daemon`, the local socket, `omaneon status`,
   the systemd user unit.
2. **Plugin host.** `docs/PLUGIN-API.md`, the JS host, a virtual device plugin
   used by tests, hidraw/libusb/i2c access with udev rules. Part A implements the
   API, in-process host, transport abstraction and virtual transport/plugin.
   Discovery, device management, worker integration, control methods and real
   hardware access remain pending.
3. **Nollie 8 v2 plugin.** First real hardware.
4. **Effect engine.** Offscreen canvas, sampler, three native effects (solid,
   gradient, rainbow wave).
5. **Layout editor.** Place, move, rotate and resize devices in the window.
6. **Omarchy theme sync.** Theme colors as effect inputs, live.
7. **MSI Mystic Light plugin.**
8. **ASUS Aura GPU plugin (SMBus).**
9. **Package.** PKGBUILD with the service and udev rules, README screenshot.

## After the MVP

- HTML/canvas effect runtime.
- Audio-reactive effects (PipeWire).
- Screen ambilight (Wayland capture).
- Aula F75, Logitech G502 HERO and G733 plugins.
- Fan control and sensors.
- Licensing review, then make the repository public.
