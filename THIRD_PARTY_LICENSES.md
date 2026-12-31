# Third-party references

## Omacut and Monologue

[Omacut](https://github.com/omacom/omacut) and
[Monologue](https://github.com/omacom/monologue), MIT,
Copyright (c) 2026 David Heinemeier Hansson. Source of the project layout and
of the theme and language following in `src/theme.cpp` and
`src/translator.cpp`. The MIT permission notice is in [LICENSE](LICENSE).

## Hypercolor

[Hypercolor](https://github.com/hyperb1iss/hypercolor), Apache-2.0.
Protocol documentation and driver behavior used as references for
[docs/protocols/nollie-gen1.md](docs/protocols/nollie-gen1.md) and
[docs/protocols/asus-aura-gpu-ene.md](docs/protocols/asus-aura-gpu-ene.md).
No code ported.

## Protocol references (no code used)

OpenRGB (GPL-2.0-or-later): source for the separate research pass's
[MSI protocol notes](docs/protocols/msi-mystic-light-185.md); no code used.

mystic-why (license unrecorded): credited by the OpenRGB source headers for
direct-mode knowledge in the
[MSI protocol notes](docs/protocols/msi-mystic-light-185.md). Omaneon's
research used OpenRGB as its direct source.

Linux UAPI headers (`GPL-2.0+ WITH Linux-syscall-note`, as recorded in the
notes): `linux/i2c-dev.h` and `linux/i2c.h` were consulted for interface facts
in the [ASUS Aura GPU protocol notes](docs/protocols/asus-aura-gpu-ene.md).
The notes reproduce no header code.

OpenRGB (GPL-2.0-or-later): also the source for the
[Aula F75 protocol notes](docs/protocols/aula-f75-sinowealth-010c.md); no code used.

Logitech G502 HERO: the
[HID++ 2.0 protocol notes](docs/protocols/logitech-g502-hero-hidpp20.md) were
written from Logitech's public HID++ 2.0 feature documents, libratbag (MIT),
Solaar (GPL-2.0) and OpenRGB (GPL-2.0-or-later). libratbag was used as a
reference only; no code was ported from any of them.

OpenRGB (GPL-2.0-or-later), HeadsetControl (GPL-3.0), libratbag (MIT) and the
public USB captures attached to
[OpenRGB issue #1235](https://gitlab.com/CalcProgrammer1/OpenRGB/-/issues/1235)
by its reporter (GitLab user `martinklaus`): sources for the
[Logitech G733 protocol notes](docs/protocols/logitech-g733-hidpp20.md); no
code used and no capture committed. The captures have no stated license in
the notes and are cited for observations of device behavior.
