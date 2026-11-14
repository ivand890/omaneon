# Nollie Gen-1 HID protocol (Nollie 8 v2)

Notes for `plugins/nollie8.js`. The plugin is written from these notes.

## Sources

- Hypercolor (Apache-2.0), `docs/specs/20-prismrgb-protocol-driver.md`,
  `docs/specs/45-nollie-protocol-driver.md` and
  `crates/hypercolor-hal/src/drivers/nollie/gen1.rs`, read on 2026-11-13.
  Hypercolor's own notes say part of its Nollie knowledge was refreshed from
  a vendor source tree; only protocol facts are taken here, no code.
- The owner's device: `16d2:1f01`, HID name `nollie.cn Nollie8`, queried
  with the three `FC` commands on 2026-11-14. Replies read through hidraw
  are 64 bytes with no report id byte.

Items marked *observed* were confirmed on that device and override
Hypercolor's documentation where they differ. Items marked *unverified* are
what Hypercolor documents but does not itself parse.

## Device

| Property | Value |
|---|---|
| USB id | `16d2:1f01` |
| Transport | HID, interface 0, interrupt transfers |
| Channels | 8 |
| LEDs per channel | up to 126 |
| Color order | G, R, B |
| Brightness | sent as is; no host-side scaling |

`16d5:1f01` is the PrismRGB Prism 8: same protocol, but Hypercolor scales
brightness to 0.75 for it. Out of scope until someone owns one.

## Report format

Every write is 65 bytes: byte 0 is the report id `0x00`, bytes 1..64 are the
payload. Unused bytes are zero.

## Commands (payload byte 1 is the command)

| Bytes 1.. | Direction | Meaning |
|---|---|---|
| `FC 01` | write, then read | Firmware version. *observed* reply `00 0D 08 00...`; which byte is the version is not established. |
| `FC 03` | write, then read | LED count per channel. Reply: 8 little-endian `uint16`, starting at byte 0. *observed*: `00 00 06 00 06 00 06 00 00 00 08 00 08 00 08 00` (Hypercolor documents big-endian). |
| `FC 1A` | write, then read | Voltages: three little-endian `uint16` millivolt values starting at byte 0 (USB, then two SATA inputs per Hypercolor). *observed*: about 5000, 4967, 5072. |
| `FE 01 00` | write | Switch to hardware mode (the controller plays its stored effect). |
| `FE 02 00 R G B 64 0A 00 01` | write | Stored static effect: color at bytes 4-6, brightness `0x64` at 7, speed `0x0A` at 8, enable `0x01` at 10. |
| `FE 03 ...` | write | Set LED counts, 8 little-endian `uint16` from byte 3. *unverified*; not used by the plugin. |
| `FF` | write | Commit: latch the color data sent since the last commit. |

## Color data

Each channel owns six packet ids: `packet_id = packet_index + channel * 6`,
so ids 0..47. Byte 1 is the packet id; bytes 2..64 carry up to 21 LEDs as
G, R, B triples. Packet `i` of a channel holds that channel's LEDs
`21*i .. 21*i+20`. Unused slots are zero.

A frame is: the data packets for every channel, then one commit (`FF`).
Hypercolor sends all 48 data packets every frame, with no delay between
packets.

## Lifecycle

- Initialize: `FC 01` (read reply), `FC 03` (read reply), then `FE 02` with
  the idle color.
- Render: data packets, then commit.
- Shutdown: `FE 02` with the idle color, then `FE 01 00`.

## Hardware check, 2026-11-14

On the owner's device a solid red, green and blue fill displayed correctly
on every channel at 30 fps (49 reports per frame), and the LEDs went dark
after Shutdown with a black idle color.

## Open questions

- Is it safe to send only the packets a channel needs (fewer than six) when
  its strip is shorter than 126 LEDs? Sending all 48 is the documented path.
- What the reported LED count means when nothing was configured on the
  controller (channels 1 and 5 report 0 on the owner's device).
