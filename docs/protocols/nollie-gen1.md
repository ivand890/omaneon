# Nollie Gen-1 HID protocol (Nollie 8 v2)

Notes for `plugins/nollie8.js`. The plugin is written from these notes.

## Sources

- Hypercolor (Apache-2.0), `docs/specs/20-prismrgb-protocol-driver.md`,
  `docs/specs/45-nollie-protocol-driver.md` and
  `crates/hypercolor-hal/src/drivers/nollie/gen1.rs`, read on 2026-11-13.
  Hypercolor's own notes say part of its Nollie knowledge was refreshed from
  a vendor source tree; only protocol facts are taken here, no code.
- The owner's device: `16d2:1f01`, HID name `nollie.cn Nollie8`.

Nothing here was verified against a capture yet. Items marked *unverified*
are what Hypercolor documents but does not itself parse.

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
| `FC 01` | write, then read | Firmware version. Reply: version in byte 2. *unverified* |
| `FC 03` | write, then read | LED count per channel. Reply: 8 big-endian `uint16`, starting at byte 0. *unverified* |
| `FC 1A` | write, then read | Voltages (firmware 2+): little-endian millivolts at bytes 1-2 (USB), 3-4, 5-6 (SATA). *unverified* |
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

## Open questions for the hardware check

- Do the `FC` replies match the layout above on this firmware?
- Is it safe to send only the packets a channel needs (fewer than six) when
  its strip is shorter than 126 LEDs? Sending all 48 is the documented path.
- 49 reports per frame at 30 fps is about 1470 reports per second; confirm
  the device keeps up, or lower the rate for this device.
