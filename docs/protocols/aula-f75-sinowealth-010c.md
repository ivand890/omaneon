# Aula F75 (Sinowealth `258a:010c`): direct-color protocol notes

Research date: **2026-11-18**. Target: **Aula F75, wired, USB `258a:010c`**.

These are protocol facts written in prose and byte tables for an implementer
who has not seen the sources. **No source code was copied, translated or
adapted into this document.** Nothing was sent to the keyboard for this
research, and **nothing here has been tested on hardware**. No serial number
is recorded.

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

2. Read a **520-byte feature report** with report ID `0x06` (GET_FEATURE).
3. The byte at **offset 13** of the reply is the model ID. The Aula F75 is
   **`0xCD`** (205).

Other model IDs in O's table, listed only so that the plugin refuses them:
`0xBE` Kreo Swarm, `0xA4` Aula F99, `0x0B` Aula F87 Pro, `0xA3` Leobog Hi75C
Pro, `0x20` and `0x05` Redragon K686 Eisa Pro.

Source fact (O): an unknown model ID closes the device without sending
anything else.

**Important: identification is not read-only.** The request in step 1 is a
feature *write*. O offers no way to learn the model without it.

Unknown: the meaning of every reply byte other than offset 13, the meaning of
the request bytes at offsets 1–6, and what a board with different firmware on
the same USB ID does with this request. Derived, unconfirmed: `0x82` looks
like a read variant of a command family in which frames use `0x08`.

Recommendation:

- Before any write, require everything that can be checked passively: vendor
  and product ID, interface 1, and (once the host can report it, open point 1)
  a 520-byte feature report with ID `0x06`.
- Then send the identification request once, and treat anything other than a
  full 520-byte reply with `0xCD` at offset 13 as "not this device": send
  nothing more, ever, to that endpoint.
- The first time this request is sent to the owner's keyboard is a manual,
  owner-approved hardware step, and the reply is recorded (see section 8).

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
- Unknown: the exact timeout before the keyboard reverts.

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

- Not verified: a web search summary of the OpenRGB merge request that added
  F75 support says it had not been tested on an F75 when it was filed; the
  merge request itself was not read. Treat every index as unverified until
  section 8, step 4.
- Unknown: whether the knob, or any LED not under a key, has an index.

## 8. Hardware checks owed, in order

Each step is manual, needs the owner's approval before it runs and the
owner's eyes on the keyboard, as for the three MVP devices. SignalRGB, OpenRGB
and Hypercolor must be stopped first.

1. **Passive.** Confirm interface 1 and the 520-byte feature report `0x06`
   from the report descriptor. (Done for these notes from sysfs: section 3.)
2. **Identification only.** Send the request of section 4 once and read the
   reply. Expected: 520 bytes with `0xCD` at offset 13. Record the reply here
   with anything that looks like a serial number removed, and note whether the
   lighting changed (it should not).
3. **One frame, one color.** With the stream kept alive, send a single color
   to every index for at least six seconds; then stop and time how long the
   keyboard takes to return to its own effect.
4. **Index map.** Light the indices one column at a time and compare with
   section 7.
5. **After stopping.** Unplug and replug: the keyboard must show the effect it
   had before, proving nothing was stored.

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
