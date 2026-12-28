# Logitech G502 HERO (HID++ 2.0, `046d:c08b`): direct-color protocol notes

Research date: **2026-11-20**. Target: **Logitech G502 HERO, wired, USB
`046d:c08b`**.

These are protocol facts written in prose and byte tables for an implementer
who has not seen the sources. **No source code was copied, translated or
adapted into this document.** Nothing was sent to the mouse for the
original research; the checks of section 8 ran on the owner's mouse on
2026-12-28. No serial number or unit ID is recorded.

Scope set by the owner for the plugin that follows (issue #15): direct color
for the zones the mouse reports, nothing written to its onboard profiles or
flash, and the mouse handed back to its onboard lighting when the daemon
stops.

## 1. Sources

| Ref | Source | License | What was taken |
|---|---|---|---|
| L | Logitech's public HID++ 2.0 feature documents (public Google Drive folder `0BxbRzx7vEV7eWmgwazJ3NUFfQ28`): `x0000` Root v2, `x0003` Device Information v4, `x0005` Device Name and Type v2, `x8070` Color LED Effects v7, and "HID++ vendor collection usages"; plus the HID++ 2.0 draft specification of 2012-06-04 mirrored at lekensteyn.nl. Fetched 2026-11-19. | Public vendor documentation | Framing, error replies, the functions and byte layouts of every feature used here, the persistence values. |
| R | [libratbag](https://github.com/libratbag/libratbag) at commit `8235b5bb` (2026-09-17): `src/hidpp-generic.h`, `src/hidpp20.c`, `src/hidpp20.h`, `src/driver-hidpp20.c`, `data/devices/logitech-g502-hero.device` | MIT | Device index for wired devices, reply matching, which 0x8100 functions write flash, the device quirk. No code ported. |
| S | [Solaar](https://github.com/pwr-Solaar/Solaar) at commit `e7304c4c` (2026-08-18): `lib/logitech_receiver/` and `docs/`, including the published feature dump of a `C08B` mouse and the debug logs in issues #1766, #2313 and #2389 | GPL-2.0 | The c08b feature table, name string and model ID, zone names, behavior of temporary LED changes. Read only, no code used. |
| O | [OpenRGB](https://gitlab.com/CalcProgrammer1/OpenRGB) at commit `6b681e3c` (2026-11-19): `Controllers/LogitechController/` (the wired detector and the generic HID++ 2.0 controller), issues #5920 and #6013 | GPL-2.0-or-later | How a zone-only 0x8070 mouse is taken over and released, and that this works on c08b by a user's report. Read to learn the protocol, as [CLEAN-ROOM.md](../CLEAN-ROOM.md) allows; no code used. |
| K | The HID report descriptors of the owner's own mouse as cached by the Linux kernel in sysfs | Own observation | Interfaces and report sizes. Reading sysfs performs no device I/O. |

The Linux kernel's `hid-logitech-hidpp.c` (GPL) was read only to confirm the
framing and error layout; c08b is not in its device table.

**Evidence labels.** "Source fact (X)" is what that source shows. "Derived" is
arithmetic or interpretation from source facts. "Recommendation" is a
conservative policy for Omaneon, not something a source guarantees.
"Unknown" is something no source settles.

**Offsets.** `B[n]` counts from the start of the HID report, so `B[0]` is the
report ID. `P[n]` counts parameter bytes, so `P[0]` is `B[4]`. Multi-byte
values are big-endian.

## 2. Endpoint

Source facts (K), from the owner's mouse:

- Interface 0 is the mouse itself (buttons, X/Y, wheel).
- Interface 1 carries five top-level collections in this order: a keyboard
  (report `0x01`), consumer control (`0x03`), system control (`0x04`), and
  two vendor collections on usage page `0xFF00`: usage `0x01` with report
  `0x10` (6 data bytes, as input and as output) and usage `0x02` with report
  `0x11` (19 data bytes, as input and as output). There is no report `0x12`
  and there are no feature reports.
- Linux gives interface 1 a single hidraw node for all its collections.

Source facts (L, O, S): `0x10` is the HID++ *short* report (7 bytes with its
ID) and `0x11` the *long* report (20 bytes with its ID); the device answers
on interface 1, and OpenRGB matches it by interface 1, page `0xFF00`.

Derived, for Omaneon:

- `Validate` sees `interface` 1, but `usage` and `usagePage` describe the
  first collection, the keyboard (`0x0001`/`0x0006`), as
  [PLUGIN-API.md](../PLUGIN-API.md) says. The plugin selects the endpoint by
  vendor, product and interface 1 only, and identifies the device over HID++
  before any lighting write (section 4).
- Reads on this node also return the keyboard, consumer and system reports
  (the mouse's programmable buttons can send keys). A reader must skip every
  report whose ID is not `0x10` or `0x11`.
- **Privacy consequence.** The udev rule that lets the daemon drive the
  lighting gives the logged-in user's programs read access to interface 1,
  and therefore to any key reports the mouse's buttons send through it.

## 3. Framing

Source facts (L; confirmed by R, S and O):

| Offset | Meaning |
|---|---|
| `B[0]` | Report ID: `0x10` short or `0x11` long |
| `B[1]` | Device index. A directly connected wired device answers on **`0xFF`** (L; R, S, O all send `0xFF` to wired devices) |
| `B[2]` | Feature index (a per-device number, looked up through the root feature) |
| `B[3]` | High nibble: function number. Low nibble: software ID, `0x1`–`0xF` |
| `B[4]`… | Parameters: 3 bytes in a short report, 16 in a long one, zero padded |

- Source fact (L): a reply repeats `B[1]`, `B[2]` and `B[3]` of its request.
  Software ID 0 is reserved for notifications sent by the device on its own.
- Source fact (L): a short request may be answered with a long reply. A reader
  must accept a reply in either report.
- Source fact (S, R, kernel): other software on the same machine uses these
  software IDs: Linux kernel `0x1`, OpenRGB `0x1` and `0x7`, libratbag `0x8`,
  Solaar `0xB`, and per Solaar's comments G HUB `0xD`, firmware `0xF`.
  Recommendation: Omaneon uses **`0xA`**, so its replies can be told apart.

**HID++ 2.0 error reply** (L, R, S, kernel): `B[2]` = `0xFF`, `B[3]` = the
feature index that was sent, `B[4]` = the function and software ID byte that
was sent, `B[5]` = error code:

| Code | Meaning |
|---|---|
| 1 | Unknown |
| 2 | Invalid argument |
| 3 | Out of range |
| 4 | Hardware error |
| 5 | Not allowed |
| 6 | Invalid feature index |
| 7 | Invalid function |
| 8 | Busy |
| 9 | Unsupported |

**HID++ 1.0 error reply** (L, R, S): report `0x10`, `B[2]` = `0x8F`, `B[3]`
and `B[4]` = the `B[2]` and `B[3]` that were sent, `B[5]` = error code. A
device that speaks only HID++ 1.0 answers the protocol query of section 4
this way.

A reply matches a request when `B[1]` equals the device index, and either
`B[2]`/`B[3]` equal the request's, or it is a 2.0 error whose `B[3]`/`B[4]`
equal the request's `B[2]`/`B[3]`.

Recommendation: wait for each reply before sending the next request. Skip
non-HID++ reports and unmatched HID++ reports. Retry a "busy" error at most
3 times after a short pause (the kernel retries busy three times; R retries
once after 10 ms on a timeout). Treat a timeout or any other error as
failure.

## 4. Identification

### Root feature `0x0000`, always at index 0 (L)

| Function | Request | Reply |
|---|---|---|
| 0 `getFeature` | `P[0..1]` = feature ID | `P[0]` = feature index, `P[1]` = type flags, `P[2]` = feature version |
| 1 `getProtocolVersion` | `P[0]` = 0, `P[1]` = 0, `P[2]` = ping byte | `P[0]` = protocol major, `P[1]` = minor, `P[2]` = the ping byte echoed |

- Source fact (L): a feature the device lacks is answered with **feature
  index 0**, not with an error.
- Source fact (L): use a nonzero ping byte, and compare the echo.
- Source fact (S): c08b reports HID++ protocol 4.2.
- Recommendation: never hard-code feature indices. Look each one up.

### Feature table seen on c08b (S, three units, firmware U1 27.03.B0010)

| Index | Feature | Index | Feature |
|---|---|---|---|
| 0 | `0x0000` Root | 10 | `0x2201` Adjustable DPI |
| 1 | `0x0001` Feature set | 11 | `0x8060` Report rate |
| 2 | `0x8070` Color LED effects (v3) | 12 | `0x8100` Onboard profiles |
| 3 | `0x0003` Device information (v2) | 13 | `0x8110` Mouse button spy |
| 4 | `0x0005` Device name and type | 14 | `0x00C2` DFU control |
| 5 | `0x1300` LED control | 15–18 | internal/hidden, incl. `0x1802` device reset |
| 6–9 | internal/hidden | | |

The plugin must look indices up, so this table is for checking only.

### Device information `0x0003` (L)

Function 0 `getDeviceInfo`, no parameters. Reply:

| Param | Meaning |
|---|---|
| `P[0]` | Entity count |
| `P[1..4]` | Unit ID (random per unit: **never log it**) |
| `P[5..6]` | Transport bitmap: bit 0 Bluetooth, bit 1 BLE, bit 2 eQuad, bit 3 USB |
| `P[7..12]` | Model ID: one 16-bit product ID per transport bit set, from bit 0 up |
| `P[13]` | Extended model ID (version 2 and later) |

- Source fact (S): on c08b the model ID is `C08B00000000`. USB is its only
  transport.
- Derived: **`P[7]` = `0xC0`, `P[8]` = `0x8B`**, and the transport bitmap is
  `0x0008`.
- Unknown: the extended model ID value.

### Device name `0x0005` (L)

| Function | Request | Reply |
|---|---|---|
| 0 `getDeviceNameCount` | none | `P[0]` = name length in characters |
| 1 `getDeviceName` | `P[0]` = index of the first character | Up to 16 characters in a long reply |
| 2 `getDeviceType` | none | `P[0]` = type, 3 = mouse |

- Source fact (S, three units): the name is **`G502 HERO Gaming Mouse`**
  (22 characters, so two `getDeviceName` calls: from 0 and from 16).

### Recommendation: the gate

Before any lighting write, and stopping at the first mismatch:

1. `Validate`: vendor `046d`, product `c08b`, interface 1.
2. `getProtocolVersion` answers, with the ping echoed, and a major version
   of at least 2.
3. `0x0003` is present, and `getDeviceInfo` gives model ID `C08B` in
   `P[7..8]`.
4. `0x0005` is present, the name is exactly `G502 HERO Gaming Mouse`, and the
   type is 3.
5. `0x8070` is present, and its zone table matches section 5.

All of these are queries: a request is an output report, but no source
documents any state change from them. Anything else means "not this device":
send nothing more to that endpoint.

## 5. Lighting: Color LED Effects `0x8070`

Source fact (S, R): c08b has `0x8070` and not `0x8071`.

### Functions used (L)

| Fn | Name | Request | Reply |
|---|---|---|---|
| 0 | `getInfo` | none | `P[0]` = zone count, `P[1..2]` = NV capabilities, `P[3..4]` = extended capabilities |
| 1 | `getZoneInfo` | `P[0]` = zone index | `P[0]` = zone index, `P[1..2]` = location, `P[3]` = number of effects, `P[4]` = persistency capabilities |
| 2 | `getZoneEffectInfo` | `P[0]` = zone index, `P[1]` = effect index | `P[0]` zone, `P[1]` effect index, `P[2..3]` = effect ID, `P[4..5]` = effect capabilities, `P[6..7]` = default period in ms |
| 3 | `setZoneEffect` | see below, long report | |
| 8 | `setSwControl` | `P[0]` = owner, `P[1]` = sync events | |

- Source fact (L): the location is documented as 8-bit in the prose but
  takes two bytes in the table; R, S and O all read `P[1..2]` as one 16-bit
  value. Locations: **1 = primary** (on this mouse, the side/DPI LEDs),
  **2 = logo**.
- Source fact (R, S): c08b has **two zones**, shown as "Primary" and "Logo".
  Unknown: which zone index holds which location. Read it with
  `getZoneInfo`.
- Effect IDs (L): `0x0000` disabled, **`0x0001` fixed color**, `0x0002`
  breathing, `0x0003` color cycle, others. Unknown: the full list on c08b.
  Find the fixed-color effect index of each zone by calling
  `getZoneEffectInfo` for every effect index below the zone's effect count.
- Fixed-color capability bits (L): `0x0001` capabilities valid, `0x0002` ramp
  supported, `0x0004` "no effect" supported.

### `setZoneEffect` (function 3), long report (L)

| Offset | Value |
|---|---|
| `B[0]` | `0x11` |
| `B[1]` | `0xFF` |
| `B[2]` | Index of `0x8070` |
| `B[3]` | `0x30` + software ID |
| `B[4]` | Zone index |
| `B[5]` | **Zone effect index**: the position of fixed color in that zone's list, not the effect ID |
| `B[6..8]` | Red, green, blue |
| `B[9]` | Transition: 0 default, 1 ramp, 2 no effect. Send 2 when the "no effect" capability bit is set, else 0 |
| `B[10..15]` | `0x00` |
| `B[16]` | **Persistence: 0 = RAM only**, 1 = RAM and EEPROM, 2 = EEPROM only |
| `B[17..19]` | `0x00` |

- Source fact (L, S, O): `B[5]` is the effect *index*. R puts the effect ID
  there and persistence 1, but R calls this function only on devices
  without `0x8100`, so it never sends it to c08b.
- Recommendation: **persistence is always 0.**

### `setSwControl` (function 8) (L)

- `P[0]`: `0x01` software owns all LEDs, `0x00` firmware owns them. Source
  fact (L): "No memorization is done in EEPROM."
- `P[1]`: `0x01` makes the device send periodic synchronization events,
  `0x00` none. O labels this byte as "persist"; L contradicts that.
  Recommendation: send `0x00`.
- Unknown: L's change log does not say which feature version added functions
  7 and 8, and c08b reports version 3. O and S send them to zone-only
  `0x8070` devices, and an O user reports c08b lighting works that way (O
  issue #6013).

### Taking over and handing back

- Source fact (O): for a zone-only `0x8070` mouse, the current generic driver
  takes control with `setSwControl` (owner 1), writes `setZoneEffect` with
  persistence 0, and does not switch `0x8100` to host mode. On shutdown it
  sends `setSwControl` owner 0 (and also an onboard-mode write, see below).
- Source fact (S): while an onboard profile is active, LED changes are
  "likely to only be temporary": a profile switch or a reconnect brings the
  profile's colors back.
- Recommendation: Initialize sends `setSwControl(1, 0)` after the gate;
  Render sends `setZoneEffect` per zone, persistence 0; Shutdown sends
  `setSwControl(0, 0)` and nothing else.
- Unknown: whether the mouse shows its profile's lighting again at once after
  `setSwControl(0, 0)`, or keeps the last RAM color until a reconnect or
  profile switch. Either way nothing was stored. Hardware check, section 8.
- Unknown: whether the mouse drops software control by itself after a time
  without writes. O describes a 10-second watchdog on other, wireless
  `0x8071` devices, not this one. Hardware check, section 8.
- Unknown: the highest write rate the mouse accepts. Recommendation: write a
  zone only when its color changes, and rewrite both zones from time to time
  while frames keep coming, as Omaneon's render cadence requires of every
  plugin.

## 6. What the plugin must never send

Each of these either writes flash or changes state whose persistence no
source settles:

- `0x8100` Onboard profiles: **every function.** This includes the mode
  switch `setOnboardMode` (function 1; values 1 onboard, 2 host; R, S)
  whose persistence across power cycles is unknown, `setCurrentProfile`, the
  DPI index setter, and the memory-write sequence (functions 6, 7, 8), which
  writes profile sectors to flash (R). R notes that the Windows software's
  host mode marks every profile disabled.
- `0x8070` `setZoneEffect` with persistence 1 or 2, `setNvConfig` (fn 5),
  `clearEffectSettings` (fn 10), `setLedBinInfo` (fn 15, factory
  calibration).
- `0x2201` and `0x8060` setters, `0x1300`, `0x00C2` (DFU), `0x1802` (device
  reset), and every hidden or internal feature (L: host software should
  ignore hidden features).

Source facts on the risk: Logitech's support page says a G502 HERO firmware
update erases the onboard profiles; R's issue #1302 reports that a c08b could
not be reset to factory settings after its profiles were rewritten. No source
reports a RAM-only `0x8070` write damaging anything.

## 7. Packet examples

Assuming `0x8070` was found at index 2, software ID `0xA`, and zone 0 has
fixed color at effect index 1 with "no effect" supported:

| Request | Bytes, `B[0]` onwards |
|---|---|
| `getFeature(0x8070)` | `10 FF 00 0A 80 70 00` |
| `setSwControl(1, 0)` | `10 FF 02 8A 01 00 00` |
| Zone 0 red, RAM only | `11 FF 02 3A 00 01 FF 00 00 02 00 00 00 00 00 00 00 00 00 00` |
| `setSwControl(0, 0)` | `10 FF 02 8A 00 00 00` |

## 8. Hardware checks owed, in order

Each step is manual, needs the owner's approval before it runs and the
owner's eyes on the mouse, as for the MVP devices. SignalRGB, OpenRGB,
Solaar, piper/ratbagd and Hypercolor must be stopped first. Note the onboard
profile and its lighting before starting.

1. **Passive.** Confirm interface 1 and reports `0x10`/`0x11` from the report
   descriptor. (Done for these notes from sysfs: section 2.)
2. **Identification only.** Run the gate of section 4 and record the
   protocol version, the feature indices, the model ID bytes and the name,
   without the unit ID. The lighting must not change.
3. **Zones.** Record the zone count, each zone's location and effect list.
4. **One color.** Take control, set both zones to one color, confirm which
   LEDs are "primary" and which "logo", and leave it for at least a minute
   without writes to see whether the mouse drops control by itself.
5. **Hand back.** Stop the daemon and note whether the profile's lighting
   returns at once; then unplug and replug and confirm that the onboard
   profile and its lighting are exactly as noted before step 1.

**Results, 2026-12-28, on the owner's mouse.** Checks 2 to 5 passed:

- HID++ 4.2, `0x8070` at index 2 version 3, model ID, name and type as in
  section 4; 20 queries took 43 ms in total.
- Zone 0 is primary and zone 1 logo, each with four effects: `0000`, `0001`
  (index 1, capabilities `0005`), `000A` and `0003`.
- Both zones took RAM-only fixed colors on the expected LEDs and kept them for
  60 s without writes. `setSwControl(1, 0)` is answered with `00 00`, not an
  echo, so the reply must not be compared with the request.
- After `setSwControl(0, 0)` the usual lighting returned at once, and it was
  also there after unplugging and replugging.

## 9. Open points

1. (Check 4: it is accepted.) Whether `setSwControl` is needed at all on c08b, or answered "invalid
   function". Recommendation: treat any error from it as failure, so the
   plugin never drives LEDs it does not own; revisit after check 4.
2. (Settled by check 5: not needed.) The behavior after hand-back. If the RAM color stays until a
   reconnect, the plugin could read the zone's stored effect at startup
   (`getZoneEffect`, function 14, persistence 1, when extended capability
   bit `0x0001` is set) and write it back with persistence 0 at shutdown.
   Not done until the check shows it is needed.
3. A self-timeout (check 4) would need the host's idle refresh interval
   proposed in issue #14.
