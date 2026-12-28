# Logitech G733 (HID++ 2.0 over the `046d:0ab5` receiver): lighting protocol notes

Research date: **2026-11-20**. Target: **Logitech G733 wireless headset,
through its USB receiver `046d:0ab5`**.

These are protocol facts written in prose and byte tables for an implementer
who has not seen the sources. **No source code was copied, translated or
adapted into this document.** Nothing was sent to the headset or its receiver
for the original research. On 2026-12-28 checks 2 to 7 of section 9 ran on the
owner's headset, marked "Seen (W)" below. No serial number or unit ID is recorded.

This is the notes step of issue #39. The plugin is a later step, after the
owner has read these notes.

## 1. Sources

| Ref | Source | License | What was taken |
|---|---|---|---|
| C | The public USB captures attached to [OpenRGB issue #1235](https://gitlab.com/CalcProgrammer1/OpenRGB/-/issues/1235) by its reporter, GitLab user `martinklaus`: `G733-rgb-usb.zip` of 2021-03-27, fourteen `.pcapng` files recorded with USBPcap on Windows while G HUB drove a G733 on `046d:0ab5` (init, off, fixed, red, green, blue, breathing, four cycle speeds, two audio modes, screen sampler) | None stated. Used as an observation of device behavior; no file from it is committed | Every exchange in sections 4–7: the feature table, the zone table, the bytes G HUB sends for each effect, round-trip times. Decoded for these notes by Claude with a throwaway parser. |
| O | [OpenRGB](https://gitlab.com/CalcProgrammer1/OpenRGB) at commit `6b681e3c` (2026-11-19): `Controllers/LogitechController/LogitechControllerDetect.cpp`, `LogitechProtocolCommon.h`/`.cpp`, `LogitechLightspeedController/`; the metadata of issue #1235 | GPL-2.0-or-later | The endpoint OpenRGB matches, that it drives the G733 through generic `0x8070` discovery, and how it takes and releases software control. Read to learn the protocol, as [CLEAN-ROOM.md](../CLEAN-ROOM.md) allows; no code used. |
| H | [HeadsetControl](https://github.com/Sapd/HeadsetControl) `master` as of 2026-11-20: `lib/devices/logitech_g633_g933_935.hpp` and `lib/devices/protocols/hidpp_protocol.hpp`; and its pull request #515 (closed, not merged) | GPL-3.0 | The product IDs of the G733 family, the endpoint, and the fixed bytes it sends for lights on and off. Read through a summarizing web fetch, so line numbers are not given. No code used. |
| R | [libratbag](https://github.com/libratbag/libratbag) at commit `8235b5bb`: `src/hidpp20.h`, `src/hidpp20.c`, `src/hidpp-generic.h` | MIT | Field layout of the `0x8070` replies, effect IDs, extended capability bits, the persistence byte, error codes. No code ported. |
| K | The receiver's USB and HID descriptors on the owner's machine, as cached by the Linux kernel in sysfs | Own observation | Interfaces, endpoints, report IDs and sizes. Reading sysfs performs no device I/O. |
| W | HID++ queries and RAM-only color writes to the owner's headset, 2026-12-28, with the owner watching the LEDs | Own observation | Results of checks 2 to 7 of section 9. |

The Linux kernel thread proposing `0x8070` support in `hid-logitech-hidpp`
(2022) was found but could not be fetched; nothing here comes from it.

**Evidence labels.** "Seen (C)" is a byte sequence present in the captures.
"Source fact (X)" is what another source states or does. "Derived" is
arithmetic or interpretation from those. "Recommendation" is a conservative
policy for Omaneon, not something a source guarantees. "Unknown" is something
no source settles. The captures come from someone else's headset in 2021: the
owner's unit may run other firmware, so every index and table below is
checked again on hardware (section 9) before the plugin relies on it.

**Offsets.** `B[n]` counts from the start of the HID report, so `B[0]` is the
report ID. `P[n]` counts parameter bytes, so `P[0]` is `B[4]`. Multi-byte
values are big-endian. Bytes are hex.

## 2. Product identity

- Source fact (O, H): three USB product IDs belong to the G733 family:
  `0ab5`, `0afe` and `0b1f`. H's only hardware report for its color work is
  from a `0afe` unit.
- Source fact (K): the owner's receiver is `046d:0ab5`, named
  `G733 Gaming Headset`, `bcdDevice` `0100`.
- Source fact (O, issue metadata): issue #1235 was closed on 2021-12-31; the
  G733 is now driven by OpenRGB's generic Lightspeed controller, not by a
  headset-specific one.
- Recommendation: these notes and the first plugin cover `0ab5` only.

## 3. Endpoint

Source facts (K), from the owner's receiver:

- Interfaces 0–2 are USB audio. **Interface 3** is HID, with a single
  endpoint: **interrupt IN `0x83`**, 32-byte packets, 1 ms interval. There is
  **no interrupt OUT endpoint**, so output reports travel as SET_REPORT
  control transfers.
- Interface 3 declares four top-level collections, in this order:

  | # | Usage page / usage | Reports |
  |---|---|---|
  | 1 | `000C`/`0001` consumer control | input `01`: volume up and down |
  | 2 | `000B`/`0001` telephony | input `08`: two one-bit controls (`2F` phone mute and `20` hook switch) |
  | 3 | **`FF43`/`0202` vendor** | **report `11`: 19 data bytes as input and as output** |
  | 4 | `FF00`/`0001` vendor | inputs `FF`, `90`, `C4`, `E2`; outputs `90`, `C4`; feature `FF` |

- There is **no report `10`** (the HID++ short report) and no report `12`.
- Linux gives interface 3 one hidraw node for all four collections.

Source facts (O, H): both use interface 3, usage page `FF43`, usage `0202`.
O notes that these "wired" Lightspeed devices do not use the short message.

Seen (C): G HUB sends every request as a 20-byte report `11` through control
endpoint 0, and the receiver answers on IN endpoint `0x83`.

Derived, for Omaneon:

- `Validate` sees `interface` 3, but `usage` and `usagePage` describe the
  first collection, consumer control (`0x000C`/`0x0001`), as
  [PLUGIN-API.md](../PLUGIN-API.md) says. The plugin selects the endpoint by
  vendor, product and interface 3, then identifies the headset over HID++
  before any lighting write (section 5).
- Every request is a 20-byte `device.write` starting with `11`. Requests in
  short form do not exist on this device.
- Reads on this node also return volume, mute and hook reports, and the
  fourth collection's reports. A reader must skip every report whose ID is
  not `11`.
- Collection 4 is undocumented. The plugin never writes reports `90`, `C4`
  or feature `FF`.
- **Privacy consequence.** The udev rule that lets the daemon drive the
  lighting gives the logged-in user's programs read access to interface 3,
  and so to the headset's volume and mute button presses.

## 4. Framing

Source facts (O, R; seen in C):

| Offset | Meaning |
|---|---|
| `B[0]` | `11`, the long report |
| `B[1]` | Device index: **`FF`**. Seen (C): G HUB addresses the headset through the receiver with `FF`; O and H do the same |
| `B[2]` | Feature index, looked up through the root feature |
| `B[3]` | High nibble: function number. Low nibble: software ID, `1`–`F` |
| `B[4..19]` | 16 parameter bytes, zero padded |

- Seen (C): every reply repeats `B[1]`, `B[2]` and `B[3]` of its request.
  G HUB uses software ID `B`; H uses `C` for lights and `A` for battery.
  Recommendation: Omaneon uses software ID **`A`** for every request and
  matches replies on `B[1..3]`.
- Seen (C): the headset also sends **unsolicited reports with software ID 0**
  on this node. Two kinds appear: `11 FF 08 00 0E 94 01 …` from the battery
  feature (index 8; `0E94` = 3732, plausibly millivolts), and
  `11 FF 04 00 zz 09 C4 …` from the lighting feature, once during init and
  repeatedly while breathing or color cycle runs (`zz` is the zone; the last
  two bytes are `09C4` or `09C5`; meaning unknown). A reader must skip them
  while it waits for a reply.
- **HID++ 2.0 error reply** (O, R; seen in C): `B[2]` = `FF`, `B[3]` = the
  feature index that was sent, `B[4]` = the function and software ID byte that
  was sent, `B[5]` = error code. Seen (C): `11 FF FF 08 0B 05`, error 5, when
  G HUB first read the battery. Codes, per R: 1 unknown, 2 invalid argument,
  3 out of range, 4 hardware error, 5 "Logitech internal", 6 invalid feature
  index, 7 invalid function, 8 busy, 9 unsupported.
- **Round trip.** Seen (C): the reply to a lighting write arrives **45–86 ms**
  after the request, median about **61 ms** (audio-fixed capture, 212 writes;
  screen sampler, 76 writes). G HUB waits for each reply before the next
  request, so it updates both zones about every 140 ms.
- **Headset switched off.** Seen (W), the same in three runs: the receiver
  itself still answers the protocol ping, the feature lookups, the model ID,
  the name and the device type, each within about 7 ms. `getInfo` of `0x8070`
  gets an HID++ error reply with code 5. So a ping does **not** show that the
  headset is there; a lighting query does. H treats `B[2]` = `FF` in a reply
  as "offline", which agrees.
- Unknown: whether out of range or asleep looks the same as switched off, and
  what a `setZoneEffect` gets while the headset is off.

## 5. Identification

### Exchange seen in the init capture (C)

| Request | Reply | Meaning |
|---|---|---|
| `11 FF 00 1B 00 00 39` | `11 FF 00 1B 04 02 39` | Root fn 1 `getProtocolVersion`, ping `39` echoed: **HID++ 4.2** |
| `11 FF 00 0B 00 03` | `11 FF 00 0B 02 00 02` | Root fn 0 `getFeature(0x0003)`: index 2, version 2 |
| `11 FF 02 0B` | `11 FF 02 0B 01 FF FF FF FF 00 08 0A B5 00` | `getDeviceInfo`: 1 entity, unit ID `FFFFFFFF` in this capture, transport `0008` (USB), **model ID `0AB5`** |
| `11 FF 00 0B 00 05` | `11 FF 00 0B 03 00 00` | `getFeature(0x0005)`: index 3 |
| `11 FF 03 2B` | `11 FF 03 2B 08` | `getDeviceType`: **8, headset** |
| `11 FF 03 0B` | `11 FF 03 0B 13` | `getDeviceNameCount`: 19 characters |
| `11 FF 03 1B 00`, then `… 1B 10` | `G733 Gaming Head`, then `set` | `getDeviceName`: **`G733 Gaming Headset`** |
| `11 FF 00 0B 80 70` | `11 FF 00 0B 04 00 03` | `getFeature(0x8070)`: **index 4, version 3** |

- Source fact (R): the root feature is always at index 0, and a feature the
  device lacks is answered with index 0, not with an error. Seen (C): G HUB's
  queries for absent features are answered with index 0.
- Source fact (O): OpenRGB accepts a device only when it has a readable
  name, a device type, and `0x8070` or `0x8071` with at least one zone.

### Feature table seen (C)

`0x0001` (index 1) reports 8 features after the root, indices 1–8:

| Index | Feature | Notes |
|---|---|---|
| 0 | `0x0000` Root | |
| 1 | `0x0001` Feature set | |
| 2 | `0x0003` Device information, v2 | |
| 3 | `0x0005` Device name and type | |
| 4 | **`0x8070` Color LED effects, v3** | Lighting, section 6 |
| 5 | `0x8010` | G HUB reads a count of 2 and sends one write (fn 2, `P[0]` = `01`). Meaning on a headset unknown |
| 6 | `0x8310`, v1 | Meaning not settled by any source read |
| 7 | `0x8300` | H uses index 7 for sidetone |
| 8 | `0x1F20`, v4 | H uses index 8 for battery |

Absent (answered with index 0), among others: `0x8071` RGB effects, `0x8100`
onboard profiles, `0x1300` LED control, `0x00C1`/`0x00C2`/`0x00D0` firmware
update, `0x1000`/`0x1001`/`0x1004` battery, `0x8060`, `0x8080`, `0x8081`.

Derived: the headset has **no onboard-profile feature**; the only lighting
control any source shows is `0x8070`.

Source fact (H): H sends its lighting bytes to feature index `04` without
looking it up, which matches this table. Recommendation: never hard-code an
index. Look each one up, as G HUB and O do.

### Recommendation: the gate

Before any lighting write, and stopping at the first mismatch:

1. `Validate`: vendor `046d`, product `0ab5`, interface 3.
2. `getProtocolVersion` answers with the ping echoed and a major version of
   at least 2.
3. `0x0003` is present and `getDeviceInfo` gives model ID `0AB5` in
   `P[7..8]`. The unit ID in `P[1..4]` is never logged.
4. `0x0005` is present, the device type is 8 and the name is exactly
   `G733 Gaming Headset`.
5. `0x8070` is present and its zone table matches section 6.

All of these are queries. Anything else means "not this device": send nothing
more to that endpoint.

## 6. Lighting: Color LED Effects `0x8070`

### Functions G HUB uses (C; names from R and O)

| Fn | `B[3]` (software ID `B`) | Name | Seen |
|---|---|---|---|
| 0 | `0B` | `getInfo` | Reply `02 00 01 00 03` |
| 1 | `1B` | `getZoneInfo` | Per zone, below |
| 2 | `2B` | `getZoneEffectInfo` | Per zone and effect, below |
| 3 | `3B` | `setZoneEffect` | Every color change, below |
| 4 | `4B` | Unknown (O calls `40` a config setter) | Once at init: request `00 01`, reply `01 00` |
| 7 | `7B` | `getSwControl` (O) | Once at init: reply `00 00` |
| 8 | `8B` | `setSwControl` (O) | Once at init: request and reply `01 01` |
| 12 | `CB` | Unknown | Per zone before writes: request `zz`, reply `zz` and zeros |
| 13 | `DB` | Unknown (O calls `D0` sync config) | Per zone after breathing or cycle starts: `zz 02 28`, `zz FE B1` and similar |

### `getInfo` (fn 0)

`P[0]` = zone count **2**; `P[1..2]` = non-volatile capabilities `0001`;
`P[3..4]` = extended capabilities `0003`. Source fact (R): extended bit
`0001` means the zone-effect functions exist, bit `0002` means the device has
no "get effect settings".

### Zones (fn 1, C)

| Zone | Reply | Location (R names) | Effects |
|---|---|---|---|
| 0 | `00 00 02 04 00` | `0002` **logo** | 4 |
| 1 | `01 00 01 04 00` | `0001` **primary** | 4 |

`P[4]`, the persistency capabilities, is `00` on both zones. Source fact (H):
zone 0 is the logo and zone 1 the strips on the earcups. Seen (W): the
owner's headset has **no lit logo**. Zone 0 lights the **bottom** of the strips
and zone 1 the **top**.

### Effects (fn 2, C), the same list on both zones

| Effect index | Effect ID (R) | Capabilities | Period field |
|---|---|---|---|
| 0 | `0000` disabled | `0000` | `0000` |
| 1 | **`0001` fixed color** | `0000` | `0000` |
| 2 | `000A` breathing | `C115` | `0004` |
| 3 | `0003` color cycle | `C005` | `0006` |

Reply layout (R): `P[0]` zone, `P[1]` effect index, `P[2..3]` effect ID,
`P[4..5]` capabilities, `P[6..7]` period. Unknown: the unit of the period
field here, and the meaning of the capability bits.

Source fact (R, O, C): `setZoneEffect` takes the **effect index**, not the
effect ID. Here they happen to coincide for fixed color (both 1), but the
plugin finds the fixed-color index from this table.

### `setZoneEffect` (fn 3), as G HUB sends it (C)

| Offset | Fixed color | Breathing | Color cycle | Off |
|---|---|---|---|---|
| `B[0..3]` | `11 FF 04 3B` | `11 FF 04 3B` | `11 FF 04 3B` | `11 FF 04 3B` |
| `B[4]` zone | `00` or `01` | zone | zone | zone |
| `B[5]` effect index | `01` | `02` | `03` | `00` |
| `B[6..8]` | R, G, B | R, G, B | `00 00 00` | `00 00 00` |
| `B[9]` | **`02`** | period high | `00` | `00` |
| `B[10]` | `00` | period low | `00` | `00` |
| `B[11]` | `00` | `00` | period high | `00` |
| `B[12]` | `00` | intensity | period low | `00` |
| `B[13]` | `00` | `00` | intensity | `00` |
| `B[14..19]` | `00` | `00` | `00` | `00` |

- Seen (C): breathing at G HUB's defaults is period `1388` (5000 ms) and
  intensity `64` (100). The cycle captures differ only in `B[13]`: `01`,
  `20`, `33` and `64`.
- Seen (C): G HUB writes zone 1 then zone 0 (or the reverse) for every change,
  one request per zone.
- Seen (C): **`P[12]` (`B[16]`) is always `00`.** Source fact (R): that byte
  is the persistence, and `01` means "write to RAM and flash".
  Recommendation: **persistence is always `00`**.
- Seen (C): `B[9]` is `02` in every fixed-color write. Derived: a transition
  mode ("no fade"), not confirmed by any source for this headset. O sends
  `00` there. Recommendation: send `02`, as G HUB does.
- Seen (C): the screen-sampler and audio modes are G HUB sending fixed-color
  writes in a loop, 136 to 212 per capture, at the round-trip rate of section
  4. Derived: **direct color on this headset is a stream of fixed-color
  writes**, and its practical rate is limited by the ~61 ms round trip.
- Source fact (H): H sends breathing as
  `11 FF 04 3C 01 02 00 B6 FF 0F A0 00 64`, then the same for zone `00`,
  1 ms apart, and "off" as the same frames with effect index `00`: period
  4000 ms, intensity 100, persistence `00`. H never calls `setSwControl` and
  reads no reply to these writes.

## 7. Taking over and handing back

- Seen (C): during init G HUB reads `getSwControl` (`00 00`), then sends
  `setSwControl` with **`P[0]` = `01`, `P[1]` = `01`**, and only then any
  `setZoneEffect`.
- Source fact (O): entering its Direct mode, O sends `setSwControl` with both
  bytes `01`; leaving Direct mode for another of its modes, both bytes `00`.
  It writes `setZoneEffect` with persistence `00` for `0x8070` devices.
- Derived: `P[0]` is the owner (1 software, 0 firmware). The meaning of
  `P[1]` is not settled by any source read here; the lighting events of
  section 4 appear after G HUB set it to 1, which suggests it enables them.
  Recommendation: send `P[1]` = `00`, and treat a reply that does not echo
  the request as failure.
- **Unknown: how the lighting returns to the headset's own mode.** None of
  the captures show G HUB releasing control; they end with G HUB still
  driving the zones. The candidates are `setSwControl(0, 0)`, which O uses,
  and a power cycle of the headset. Since the headset has no onboard
  profiles and persistence stays `00`, nothing a plugin sends should survive
  a power cycle, but no source says so for this headset. Hardware check,
  section 9.
- Seen (W): `setSwControl(1, 0)` is echoed as `01 00`. Fixed colors stayed for
  60 s without writes and later writes still showed, although `getSwControl`
  answered `00 00` after that minute. Do not use `getSwControl` to decide
  whether the plugin still drives the LEDs.
- Seen (W): after `setSwControl(0, 0)` the headset **keeps the last color**; it
  does not return to its own lighting at once.
- Seen (W): switching the headset off and on brings its own lighting back.
- Unknown: what it shows after sleep or coming back into range.
- Recommendation for the plugin: Initialize runs the gate and sends
  `setSwControl(1, 0)`; Render sends `setZoneEffect` with the fixed-color
  index, persistence `00`, only for zones whose color changed (and rewrites
  both from time to time, as the render cadence of PLUGIN-API.md requires);
  Shutdown sends `setSwControl(0, 0)` and nothing else.

## 8. What the plugin must never send

- `setZoneEffect` with a nonzero persistence byte.
- `0x8070` functions 4, 12 and 13, and any function not in the recommended
  list above: their effect on this headset is unknown.
- Any request to features `0x8010`, `0x8300`, `0x8310`, `0x1F20` or a
  feature not in the table of section 5. Sidetone, battery and the
  unidentified features are not lighting.
- Any report other than `11` on interface 3, and anything to interfaces 0–2
  (audio).

## 9. Hardware checks owed, in order

Each step is manual, needs the owner's approval before it runs and the
owner's eyes on the headset, as for the MVP devices. SignalRGB, OpenRGB,
Hypercolor and HeadsetControl (which also polls this endpoint) must be
stopped first. Note the headset's current lighting before starting.

1. **Passive.** Confirm interface 3, collection `FF43`/`0202` and the 20-byte
   report `11` from the report descriptor. (Done for these notes from sysfs:
   section 3.)
2. **Identification only, headset on. Done 2026-12-28 (W).** HID++ 4.2,
   indices, model ID, type and name as in section 5; round trips 3 to 81 ms,
   median 45 ms over 21 requests (checks 2 and 4 together). Run the gate of section 5 and record
   the protocol version, the feature table, the model ID and the name,
   without the unit ID. Record each round-trip time. The lighting must not
   change.
3. **Identification, headset off. Done 2026-12-28 (W).** Result in section 4.
   Repeat step 2 with the headset switched
   off, and record what the receiver answers (an error code, `B[2]` = `FF`,
   or nothing).
4. **Zones and control state. Done 2026-12-28 (W).** Everything matches
   section 6, and `getSwControl` answered `00 00`. Record `getInfo`, both `getZoneInfo`, all
   `getZoneEffectInfo` replies and `getSwControl`. Compare with section 6.
5. **One color. Done 2026-12-28 (W).** Results in sections 6 and 7. Send `setSwControl(1, 0)`, then one fixed color to both
   zones, persistence `00`. Confirm which LEDs are zone 0 and which zone 1.
   Leave it a minute without writes to see whether the headset drops control.
6. **Hand back. Done 2026-12-28 (W).** Results in section 7.
   Send `setSwControl(0, 0)` and note what the headset shows.
   Then switch the headset off and on, and confirm it shows the lighting
   noted before step 1.
7. **Rate. Done 2026-12-28 (W).** 478 writes in 30 s without errors; round
   trips 49 to 82 ms, median 63 ms; the owner saw smooth changes. Stream fixed colors to both zones for 30 seconds, waiting for
   each reply, and record the round-trip times and any error.

## 10. Open points for the plugin issue

1. **Watchdog budget.** The gate is about 10 requests and the zone table
   another 10. At ~61 ms each, Initialize could take more than the 1000 ms
   lifecycle budget of PLUGIN-API.md. Either the plugin checks the zone
   table only partly in Initialize, or the host gives this plugin a larger
   budget; that is a host design choice, not settled by the docs.
2. **A device behind a receiver.** The receiver stays present while the
   headset sleeps, is switched off or is out of range. How a plugin reports
   "temporarily absent" without failing its host is settled by
   `device.setAbsent` in PLUGIN-API.md. After check 3, the plugin decides
   presence with `getInfo` of `0x8070`, never with a ping.
3. **Render rate.** Two zones at ~61 ms per write take ~120 ms, longer than a
   30 fps frame. The plugin writes only changed zones and relies on the
   mailbox dropping frames; check 7 decides whether that is enough.
4. **Other product IDs.** `0afe` and `0b1f` stay refused until someone with
   that headset asks.
