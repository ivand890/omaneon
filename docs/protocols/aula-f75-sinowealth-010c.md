# Aula F75 (Sinowealth `258a:010c`): direct-color protocol notes

Research date: **2026-11-18**. Target: **Aula F75, wired, USB `258a:010c`**.

These are protocol facts written in prose and byte tables for an implementer
who has not seen the sources. **No source code was copied, translated or
adapted into this document.** Nothing was sent to the keyboard for the
original research; the checks of section 8 ran on the owner's keyboard on
2026-11-24 and 2026-11-30. No serial number is recorded.

Scope set by the owner for the plugin that follows (issue #14): direct per-key
color only, nothing written to the keyboard's flash, and the lighting lasts
only while the keyboard is connected and Omaneon is running.

## 1. Sources

| Ref | Source | License | What was taken |
|---|---|---|---|
| O | [OpenRGB](https://gitlab.com/CalcProgrammer1/OpenRGB), `Controllers/SinowealthController/`: `SinowealthControllerDetect.cpp` and the four `SinowealthKeyboard10cController/` sources, as of commit `5bcfa9ae` (2026-11-16) | GPL-2.0-or-later | Identification exchange, frame layout, keepalive behavior, model table, F75 key indices. Read to learn the protocol, as [CLEAN-ROOM.md](../CLEAN-ROOM.md) allows; no code used. |
| K | The HID report descriptors of the owner's own F75 as cached by the Linux kernel in sysfs | Own observation | Interface and report sizes. Reading sysfs performs no device I/O. |

**Evidence labels.** "Source fact (O)" or "(K)" is what that source shows. "Derived" is arithmetic or interpretation from source facts.
"Recommendation" is a conservative policy for Omaneon, not something a source
guarantees. "Unknown" is something no source settles.

**Offsets** are zero-based and include the report ID at offset 0. All fields
are single bytes unless stated. Colors are red, green, blue, one byte each.

## 2. Why this device needs care

- Source fact (O): `258a:010c` is shared by several unrelated keyboards. The
  model table for this protocol lists the Aula F75, F99 and F87 Pro, the
  Leobog Hi75C Pro, the Kreo Swarm and two Redragon K686 variants.
- Source fact (O): two older OpenRGB controllers for other Sinowealth keyboard
  IDs (`258a:0049` and `258a:0016`) are disabled, with a comment that the IDs
  were reused by Redragon keyboards and that those boards were bricked. Those
  controllers are a different protocol from the one here. No source reports a
  board damaged by the `010c` exchange below.
- Derived: USB identity alone must never be taken as "this is an F75".

## 3. Endpoint

Source facts (K), from the owner's keyboard:

- The device exposes two HID interfaces. Interface 0 is the boot keyboard.
- Interface 1 carries seven top-level collections. The sixth is vendor-defined
  (usage page `0xFF00`) and declares report ID `0x06` twice: a 7-byte input
  report and a **519-byte feature report**, which is 520 bytes with its ID.
- Linux gives interface 1 a single hidraw node for all its collections.

Source fact (O): O uses interface 1, usage page `0xFF00`, usage `0x01`. On
Windows each collection is a separate HID path, which is why O expects three
vendor paths; that does not apply to Linux hidraw.

Derived, for Omaneon: `Validate` sees `interface` 1 but, as
[PLUGIN-API.md](../PLUGIN-API.md) says, `usage` and `usagePage` describe only
the *first* top-level collection of the interface (generic desktop on this
board) and `collection` is zero. The plugin can therefore select interface 1,
but it cannot confirm the vendor collection or the 520-byte feature report
from `Validate` alone. See open point 1.

## 4. Identification

Source facts (O):

1. Send a **520-byte feature report** (SET_FEATURE):

   | Offset | Value |
   |---|---|
   | 0 | `0x06` (report ID) |
   | 1 | `0x82` |
   | 2 | `0x01` |
   | 3 | `0x00` |
   | 4 | `0x01` |
   | 5 | `0x00` |
   | 6 | `0x06` |
   | 7–519 | `0x00` |

2. Request a feature report with report ID `0x06` (GET_FEATURE) using a
   **520-byte buffer**.
3. The byte at **offset 13** of the reply is the model ID. The Aula F75 is
   **`0xCD`** (205).

Other model IDs in O's table, listed only so that the plugin refuses them:
`0xBE` Kreo Swarm, `0xA4` Aula F99, `0x0B` Aula F87 Pro, `0xA3` Leobog Hi75C
Pro, `0x20` and `0x05` Redragon K686 Eisa Pro.

Source fact (O): an unknown model ID closes the device without sending
anything else.

**Important: identification is not read-only.** The request in step 1 is a
feature *write*. O offers no way to learn the model without it.

Source fact (H, the owner's keyboard, see section 8): the successful reads
returned 14 bytes. Offset 0 was `0x06`, offsets 1–6 echoed the request, and
offset 13 was `0xCD`.

Unknown: the meaning of reply offsets 7–12, the meaning of the request bytes
at offsets 1–6, and what a board with different firmware on the same USB ID
does with this request. Derived, unconfirmed: `0x82` looks like a read
variant of a command family in which frames use `0x08`.

Recommendation:

- Before any write, require everything that can be checked passively: vendor
  and product ID, interface 1, and (once the host can report it, open point 1)
  a 520-byte feature report with ID `0x06`.
- Latch the identification attempt before any I/O and send the request once
  per session. Wait 50 ms before the first read. On a read error or an empty
  reply, wait another 100 ms and try one more read. These are Omaneon’s
  chosen delays, totaling at most 150 ms of pauses within the 1000 ms
  initialization budget. The device’s minimum delay is unknown.
- Request 521 bytes so an oversized reply can be detected. Accept 14–520
  bytes with `0x06` at offset 0 and `0xCD` at offset 13. A malformed
  reply or two unsuccessful reads ends the session without further writes.

## 5. Direct color frame

Source facts (O): one **520-byte
feature report** (SET_FEATURE) carries the whole keyboard.

| Offset | Value | Meaning |
|---|---|---|
| 0 | `0x06` | Report ID |
| 1 | `0x08` | Frame command |
| 2–3 | `0x00 0x00` | |
| 4 | `0x01` | |
| 5 | `0x00` | |
| 6 | `0x7A` | See below |
| 7 | `0x01` | See below |
| 8 + 3·*i* | red | Color of LED index *i* |
| 9 + 3·*i* | green | |
| 10 + 3·*i* | blue | |
| rest | `0x00` | Unused LED indices and padding stay zero |

- Derived: offsets 6–7 read as a little-endian 16-bit value give `0x017A` =
  378 = 126 × 3, which matches a color payload for 126 LED slots (21 columns
  of 6). O sends the same constant for every board, whatever its size. Unknown whether the firmware checks it; keep it as it is.
- Source fact (O): O waits 1 ms after each frame.
- Source fact (O): there is no separate "enter direct mode" command and no
  save or commit command. The first frame is the mode switch. Nothing in O
  writes a profile or persistent setting through this exchange.
- Unknown: the highest frame rate the board accepts, and whether brightness
  set from the keyboard's own keys still scales direct colors.

## 6. Keepalive and leaving direct mode

- Source fact (O): the keyboard needs a steady stream of frames or it leaves
  direct mode by itself. O re-sends the last frame whenever more than one
  second has passed without an update, checking every 500 ms.
- Source fact (O): O sends no command to leave direct mode. It simply stops.
- Derived: stopping the stream is the way out, and the keyboard goes back to
  its own stored effect. That matches the scope the owner set.
- Source fact (H, 2026-11-30): the keyboard reverts 1 to 2 seconds after
  the last frame (section 8, step 3), so a 500 ms refresh keeps it in direct mode.

**Consequence for Omaneon (design point, not settled here).** The daemon's
frame loop stops on a static effect and then wakes only every 60 seconds
(see [ARCHITECTURE.md](../ARCHITECTURE.md)); plugins use `Render` calls as
their only clock. With this keyboard that would let it fall back to its
firmware effect about a second after the daemon goes idle. The plugin needs
frames, or a host-provided timer, at least every second or so while idle.
See open point 2.

## 7. LED indices of the F75

Source fact (O): LED indices are sparse and run column by column, six rows
per column: **index = column × 6 + row**, with row 0 the function row. The
F75 uses 80 indices between 0 and 89; the frame still has room for 126.

| Column | Row 0 | Row 1 | Row 2 | Row 3 | Row 4 | Row 5 |
|---|---|---|---|---|---|---|
| 0 | Esc 0 | `` ` `` 1 | Tab 2 | Caps Lock 3 | Left Shift 4 | Left Ctrl 5 |
| 1 | – | 1 → 7 | Q 8 | A 9 | Z 10 | Left Win 11 |
| 2 | F1 12 | 2 → 13 | W 14 | S 15 | X 16 | Left Alt 17 |
| 3 | F2 18 | 3 → 19 | E 20 | D 21 | C 22 | – |
| 4 | F3 24 | 4 → 25 | R 26 | F 27 | V 28 | – |
| 5 | F4 30 | 5 → 31 | T 32 | G 33 | B 34 | Space 35 |
| 6 | F5 36 | 6 → 37 | Y 38 | H 39 | N 40 | – |
| 7 | F6 42 | 7 → 43 | U 44 | J 45 | M 46 | – |
| 8 | F7 48 | 8 → 49 | I 50 | K 51 | , 52 | Fn 53 |
| 9 | F8 54 | 9 → 55 | O 56 | L 57 | . 58 | Right Ctrl 59 |
| 10 | F9 60 | 0 → 61 | P 62 | ; 63 | / 64 | – |
| 11 | F10 66 | - → 67 | [ 68 | ' 69 | Right Shift 70 | – |
| 12 | F11 72 | = → 73 | ] 74 | – | – | Left 77 |
| 13 | F12 78 | Backspace 79 | \ 80 | Enter 81 | Up 82 | Down 83 |
| 14 | – | Delete 85 | Page Up 86 | Page Down 87 | End 88 | Right 89 |

"*key* → *n*" in row 1 means the digit key has index *n*. A dash is an index
the F75 does not use (6, 23, 29, 41, 47, 65, 71, 75, 76, 84).

- Source fact (H, 2026-11-30): every index in the table is verified on the
  owner's F75 (section 8, step 4).
- Source fact (H, 2026-11-30): white on every unused index (the ten dashes
  and 90–125), with the keys dark, lit nothing on the owner's F75, so the
  knob and the case have no LED reachable through this frame.

## 8. Hardware checks, in order

Each step is manual, needs the owner's approval before it runs and the
owner's eyes on the keyboard, as for the three MVP devices. SignalRGB, OpenRGB
and Hypercolor must be stopped first.

1. **Passive.** Confirm interface 1 and the 520-byte feature report `0x06`
   from the report descriptor. (Done for these notes from sysfs: section 3.)
2. **Identification only.** Source fact (H, hardware observation on the
   owner's Aula F75, **2026-11-24**, after the initial research): the
   520-byte SET_FEATURE from section 4 returned 520. A GET_FEATURE for
   report `0x06` issued immediately afterward without a pause, with a
   capacity of 521 bytes, failed with `EPIPE` (stalled control transfer).
   A read a few seconds later succeeded. Reads succeeded repeatedly with
   capacities of both 520 and 521 bytes and each returned these 14 bytes:
   `06 82 01 00 01 00 06 00 03 00 00 00 00 cd`. The minimum delay
   between the write and the read is unknown. The owner confirmed by eye
   that the lighting (the stock rainbow effect) did not change.
3. **One frame, one color.** With the stream kept alive, send a single color
   to every index for at least six seconds; then stop and time how long the
   keyboard takes to return to its own effect.
   Source fact (H, hardware observation on the owner's Aula F75,
   **2026-11-30**): the plugin from issue #14 (identification with its
   50 ms + 100 ms read waits, then a 500 ms refresh interval) identified
   model `0xCD` and drove 80 LEDs with the static solid effect at `#7aa2f7`
   for about 40 seconds, with the frame loop idle after the effect settled.
   The owner confirmed by eye that every key stayed steady blue, with no
   flicker and no dark or wrong-colored key. After the daemon stopped, the
   owner timed the return to the stock rainbow effect at 1 to 2 seconds.
4. **Index map.** Light the indices one column at a time and compare with
   section 7.
   Source fact (H, 2026-11-30): with temporary copies of the plugin that
   replaced only the frame colors, the owner checked two patterns by eye.
   Coloring each index by its row (index mod 6) gave one uniform color per
   physical row, the right-hand column and arrows included. Coloring each
   index by its column (index / 6, cycling red, green, blue) matched the
   expected color on every key, including the gaps around Enter, Up, the
   function row and the bottom row. No key stayed dark. See section 7 for
   the unused indices.
5. **After stopping.** Unplug and replug: the keyboard must show the effect it
   had before, proving nothing was stored.
   Source fact (H, 2026-11-30): after the tests above, the owner unplugged
   and replugged the keyboard and it came back with its stock rainbow.

## 9. Open points for the plugin issue

1. **Passive check of the feature report.** Should discovery give `Validate`
   the interface's feature report sizes (or all top-level collections), so
   the plugin can require report `0x06` of 520 bytes before its first write?
   Today it can only match interface 1.
2. **Keepalive while the daemon is idle.** The host needs a way for a plugin
   to ask for frames, or a timer callback, at a fixed interval while the frame
   loop is stopped. The interval depends on the timeout measured in section 8,
   step 3.
3. **Other boards on the same ID.** The plugin is for model `0xCD` only. The
   other model IDs stay refused until someone with that board asks.
4. **Wireless.** The 2.4 GHz dongle and Bluetooth modes use other USB
   identities and are not covered by any source read here.
