# Changelog

Versions follow [Semantic Versioning](https://semver.org). Before 1.0, a minor
version may change the plugin API, the effect API or the CLI.

## Unreleased

### Fixed

- Keep full ASUS Aura GPU frames in one `Render` call on a fast bus. On a slow
  bus, finish the current LED after about 250 ms and continue on the next call.
  The daemon waits for pending writes before going idle.
- Recover SMBus devices that completed initialization and later failed at
  runtime through bounded retries at increasing delays (re-identifying with
  `MatchAdapter`, `Probe`, and `Initialize`, keeping the device visible as
  `failed` during failed retries, and restoring saved parameters and current
  colors once recovered, including from idle). A timed-out transfer must retire
  before a new probe can use its adapter. Other devices keep their sessions
  when the failed backend is replaced.
- Log plugin budget expirations to the journal with device, lifecycle call,
  elapsed time, bus operation count, and slowest operation kind and duration
  (without register contents), log ordinary runtime plugin failures, and
  distinguish host-refused SMBus cleanup (`error.code === "host_refused"`) from
  real bus errors.

## 0.1.0 (2026-12-31)

First public release.

### Features

- A user daemon paints effects on a shared canvas, samples it at each LED and
  drives the devices. Lighting keeps running with the window closed.
- Seven effects: Solid, Gradient, Rainbow wave, Theme breathe, Aurora, Spectrum
  (reacts to audio through PipeWire) and Ambilight (follows the screen through
  the desktop portal).
- Colors and the window follow the active Omarchy theme.
- A canvas editor to place, rotate, group, stack, hide and arrange devices, with
  undo. Controllers split into zones with their own name and LED shape: line,
  ring, frame or matrix.
- Lighting profiles, and gamma, saturation, brightness and white balance for
  all devices or for each one.
- A CLI for the daemon with `--json` output, and `omaneon doctor` to diagnose an
  installation.
- JavaScript device plugins and QML effects that users can add.
- An Arch package with a systemd user service and udev rules. The daemon never
  runs as root.

### Supported devices

- Nollie 8 v2
- MSI MPG Z690 CARBON WIFI (`1462:7d30`): onboard LEDs and JRAINBOW
- ASUS NVIDIA Aura GPU with an ENE controller at `0x67`, tested on an RTX 3060
- Logitech G502 HERO (`046d:c08b`)
- Logitech G733 (`046d:0ab5` receiver)
- Aula F75 (`258a:010c`), wired

Each device was checked on one unit. The README lists what was verified.

### Known issues

- After suspend, the MSI controller can stay on its firmware effect and the ASUS
  GPU can disappear. A fix is included but has not been confirmed over repeated
  suspend cycles on real hardware. If it happens, run
  `systemctl --user restart omaneon`.
- The ASUS GPU can stop with "plugin exceeded 1000 ms execution budget" when its
  bus is slow, for example at login. It stays in that state until you run
  `systemctl --user restart omaneon`. Other devices are not affected.
- The Logitech G733 keeps the last color after Omaneon stops, until it is
  switched off and on.
- Animated effects on the ASUS GPU use noticeable CPU, so it updates twice per
  second by default.
