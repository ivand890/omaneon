# MSI MPG Z690 CARBON WIFI: Mystic Light 185-byte protocol notes

Research date: **2026-11-14**. Target: **MSI MPG Z690 CARBON WIFI (MS-7D30), USB 1462:7D30**.

These are protocol facts expressed independently in prose and byte tables for a separate clean-room implementer. **No source code was copied, translated, or adapted into this document.** There are no driver implementations, source structure definitions, or source function bodies here. Hardware labels and numeric protocol values are factual descriptions. No network or hardware access was performed, and no hardware serial number is recorded. This document is not evidence that any proposed Omaneon implementation has been tested on the board.

## 1. Sources and interpretation

The following local OpenRGB files were read. Each identifies its license as **GPL-2.0-or-later** in its SPDX header. Short references below identify the file and source line numbers in this supplied checkout; they are references, not copied code.

| Reference | File read | Relevant material |
|---|---|---|
| D | [MSIMotherboardControllerDetect.cpp](https://gitlab.com/CalcProgrammer1/OpenRGB/-/blob/master/Controllers/MSIMotherboardController/MSIMotherboardControllerDetect.cpp) | Detection order, allow-list, historical warning |
| C | [MSIMotherboardCommon.h](https://gitlab.com/CalcProgrammer1/OpenRGB/-/blob/master/Controllers/MSIMotherboardController/MSIMotherboardCommon.h) | Report layouts, colors, effects, bit fields |
| L | [MSIMotherboard185Controller.cpp](https://gitlab.com/CalcProgrammer1/OpenRGB/-/blob/master/Controllers/MSIMotherboardController/MSIMotherboard185Controller/MSIMotherboard185Controller.cpp) | Board row, mapping, startup reads, configuration writes, direct transport |
| H | [MSIMotherboard185Controller.h](https://gitlab.com/CalcProgrammer1/OpenRGB/-/blob/master/Controllers/MSIMotherboardController/MSIMotherboard185Controller/MSIMotherboard185Controller.h) | Capabilities and separate configuration/frame buffers |
| R | [RGBController_MSIMotherboard185.cpp](https://gitlab.com/CalcProgrammer1/OpenRGB/-/blob/master/Controllers/MSIMotherboardController/MSIMotherboard185Controller/RGBController_MSIMotherboard185.cpp) | Exposed zone names, user LED counts, mode selection and saves |
| RH | [RGBController_MSIMotherboard185.h](https://gitlab.com/CalcProgrammer1/OpenRGB/-/blob/master/Controllers/MSIMotherboardController/MSIMotherboard185Controller/RGBController_MSIMotherboard185.h) | Wrapper interface and ownership |

Also read the repository's binding [CLEAN-ROOM.md](../CLEAN-ROOM.md) and [DECISIONS.md](../DECISIONS.md). The notes were written outside the repository by a research pass that had the OpenRGB sources open; the plugin is written from these notes alone. The source headers credit the mystic-why project for direct-mode knowledge; that project was **not** independently consulted.

**Evidence labels:** “Source fact” means behavior or a comment in these files. “Derived” means arithmetic or interpretation directly from that behavior. “Recommendation” means an additional conservative policy for the new implementer, not an OpenRGB guarantee. Unresolved hardware behavior is explicitly identified.

**Offset convention:** All offsets below are zero-based, **including the report ID at offset 0**. Ranges are inclusive. Sizes passed to the source HID API include that ID: configuration 185 bytes (184 after ID), per-LED frame 725 bytes (724 after ID), firmware query 64 bytes (63 after ID). Do not prepend another report ID or split these logical feature reports into arbitrary 64-byte output packets. All configuration fields and color channels described here are individual octets, so there is no multibyte integer byte order to choose. Colors are **red, green, blue** in that order, one unsigned byte per channel, 0–255.

## 2. Identification and every startup transaction

### 2.1 Candidate HID selection

Source fact (D:186): this board is registered for **VID 0x1462, PID 0x7D30, HID usage page 0x0001, usage 0x00**. The registration does not specify an interface number. Do not assume interface 0 from this evidence. The board is in the normally enabled registration list, outside the optional untested-board block.

The descriptor information supplied with the task starts with that page/usage and report IDs 0x01, 0x02, 0xD0, 0xFA and 0xFC, each with 63-byte input/output payloads, then a vendor-page 0xFF00 collection containing 0x52 and further reports. This is supplied context, not a descriptor read performed for this research. A descriptor may contain multiple collections: the vendor-page location of report 0x52 does not itself justify selecting a different interface. The source's matching page/usage for **this PID** is 0x0001/0x00, not 0xFF00/0x01. The latter belongs to a different common-PID registration. Confirm the actual enumerable path/interface and feature report capabilities later without guessing from collection names.

### 2.2 Ordered normal 185-byte detection/startup path

Source facts (D:37–68; L:369–602, 743–749, 1150–1232; R:67–97, 122–252):

1. Match the allow-listed USB identity and page/usage above, then open the matching HID path.
2. **GET_FEATURE report 0x52**, with capacity **200 bytes**. The first buffer byte is initialized to 0x52; the detector does not initialize the other bytes. This is a read request, not a 200-byte configuration write. No device write occurs before this read on the successful 185-byte path.
3. Obtain the host DMI mainboard name and prefix it with the vendor name for presentation. This is host metadata, not another HID transaction, and the source does not validate a returned motherboard model string against the USB PID.
4. Classify as the 185-byte variant if the reported read length is **185 or 186 inclusive**. The detector explicitly permits one byte more than the nominal layout and comments on the unexplained tolerance. It does not compare report contents to a known signature. This length decision precedes both firmware queries below.
5. In the selected controller constructor, query **application firmware** using the output/input exchange in §2.3: write the 64-byte 0x01/0xB0 request, then read up to 64 input bytes.
6. Query **loader firmware**: write the 64-byte 0x01/0xB6 request, then read up to 64 input bytes. These are the only normal output-report writes during construction, and they are queries, not lighting configuration writes.
7. For this PID, do not query a serial number to discover a different PID. The source's serial-derived identity handling applies only to PID 0x0076, not 0x7D30. Compute mixed-mode support as described in §3. Match the board row and check the application firmware minimum.
8. **GET_FEATURE report 0x52, exactly 185 bytes**, into the active settings buffer. The source's settings-read helper reports success only for a return length of exactly 185. This is a second read, independent of the 200-byte-capacity detection probe.
9. Build all switching and frame buffers in memory. No lighting feature report is sent by the constructor. Initial frame RGB storage is black. Direct mode initially starts false; it is not entered merely by discovering this board.
10. After the firmware-invalid flag is checked by the detector, the UI wrapper requests a HID serial string for display. This is not necessary to identify 0x7D30 and should be omitted by an implementation that does not need it. Do not log it or put it in captures/notes. The wrapper builds its zones and reads mode information from the cached settings; those mode reads are not new device transactions.
11. Initial UI zone setup defaults the three resizable header zones to **zero user-configured LEDs**, not an automatically measured strip size. For JRAINBOW1 and JRAINBOW2, this writes zero into the cached count fields and reevaluates the direct transport selection **in memory**. JCORSAIR sizing does not update the analogous count field through that setter. No direct-entry feature write occurs at that point because direct mode is still false. See §5.1 for the resulting subtlety.

The successful board-specific path has **no lighting-setting write before positive length classification, board-row lookup, and state read**. However, its firmware queries are output writes. A new driver can complete allow-list and 0x52 identification/state reads before making even those query writes. That reordered state-read policy is a recommendation, not the precise source order.

**Important source weakness:** construction ignores the success booleans from both the firmware reader and the settings reader. The detector checks only the firmware-invalid flag. Do not treat a successful constructor as evidence that either read succeeded.

### 2.3 Firmware requests and version parsing

Both requests are **64-byte output reports**, followed by an ordinary input-report read of capacity 64. These are not feature-report operations.

| Output offset | Size | Application query | Loader query | Meaning |
|---|---:|---|---|---|
| 0 | 1 | 0x01 | 0x01 | Output report ID |
| 1 | 1 | 0xB0 | 0xB6 | Version query command |
| 2–63 | 62 | Every byte 0xCC | Every byte 0xCC | Request filler retained for both queries |

The source reads response **offset 2** as the version octet. The high nibble is the major version, the low nibble the minor version; both are formatted as decimal integers separated by a dot. Thus 0x12 displays as 1.2. The raw application-version octet is compared numerically, as an unsigned byte, to the per-board minimum. The minimum for 0x7D30 is **0**, explicitly meaning all versions are acceptable. There is no loader-version minimum for this board.

The source does not check the returned report ID, command echo, response signature, or per-transfer exact length. Its aggregate return accounting is a bitwise combination of transfer results and does not establish sound validation; its caller ignores that result anyway. The response is initially zeroed, but is reused for the loader query without another clear. A new driver should check each operation separately and not parse stale or short data. The response's other fields and any command echo remain unspecified by these files.

Comments mention firmware checksums obtainable at decimal report IDs **180 (0xB4)** for application and **184 (0xB8)** for loader, with checksum MSB at offset 8 and LSB at offset 9. **Neither checksum query is issued by this startup path.** No request format beyond that comment is established here; do not add these transactions.

### 2.4 What happens if the length does not match

This is crucial to distinguish from identification of the target (D:69–125): the generic detector first considers 162/163-byte and 112/113-byte responses for other controllers. If none of its old lengths match, it attempts a different family by reading feature **0x50 with length 290** (remaining buffer bytes zeroed), then sending a **761-byte feature report, ID 0x51 with all remaining 760 bytes zero**, and taking a positive send return as grounds to try that family. A comment says the 0x50 read enables later reads, without explaining why.

**Recommendation: do not reproduce that fallback in the 0x7D30 driver.** An unexpected/failed 0x52 read must lead to refusal, not a speculative 0x51 write. No 0x50 or 761-byte 0x51 operation belongs to the successful target path.

## 3. Exact board configuration and exposed zones

Source facts (L:39–49, 88–96, 306, 391–458): the 0x7D30 row contains these eight fields, in this order. The final zero is a firmware minimum, **not an unexplained extra hardware flag**.

| Field meaning | Value for 0x7D30 | Consequence |
|---|---|---|
| Product ID | 0x7D30 | MPG Z690 CARBON WIFI |
| Number of individually addressable onboard LEDs | 6 | Six onboard RGB triplets in the combined frame |
| Number of PIPE1 LEDs, used for per-LED mode | 6 | Six PIPE1 triplets |
| Number of PIPE2 LEDs, used for per-LED mode | 0 | No PIPE2 triplets reserved |
| Number of JRGB header slots, used for per-LED mode | 2 | Two triplets reserved even though the supported zone list exposes only JRGB1 |
| Supported zone set | Set numbered 3 in the source | The six zones in the next table |
| Direct capability | Per-LED (software capability value 1) | Uses 0x53 per-LED frames after a 0x52 switch; not the zone-based alternative |
| Minimum application firmware octet | 0 | No board-specific minimum version restriction |

Separately, a PID at or above 0x7D03 enables the source's **mixed-mode mapping**. Consequently it is true for 0x7D30. This is a computed rule, not another board-row field.

The referenced zone set, **in its exact order**, is:

| Order | Exposed source UI name | Configuration block start | Combined 0x53 LED slots (zero-based) | Capacity / meaning |
|---:|---|---:|---|---|
| 1 | JRGB1 | 1 | 12 | One color for an entire non-addressable RGB header |
| 2 | JRAINBOW1 | 31 | 14–53 in synchronized transport; separate frame otherwise | 40 synchronized; up to 200 separate |
| 3 | JRAINBOW2 | 42 | 54–93 in synchronized transport; separate frame otherwise | 40 synchronized; up to 240 separate |
| 4 | JCORSAIR | 53 | 94–213 in synchronized transport; separate frame otherwise | 120 synchronized; up to 240 separate |
| 5 | PIPE1 | 11 | 6–11 | Six LEDs |
| 6 | ONBOARD | 74, the onboard master | 0–5 | Six LEDs; normal static updates also use the physical onboard blocks described below |

**What this establishes physically:** the source exposes one named JRGB control zone, two named JRAINBOW/ARGB control zones, one JCORSAIR zone, PIPE1, and one aggregate ONBOARD zone containing six controllable LEDs. It reserves two JRGB direct triplets, six PIPE1 LEDs, zero PIPE2 LEDs, and six onboard LEDs. It does **not** establish connector voltages, exact board locations, or that PIPE1 is an external connector rather than an internal lighting group. Do not claim that every source label is a separately accessible physical header without board/manual or capture verification.

**Do not silently repair the row/list discrepancy.** Although the row says two JRGB slots, JRGB2 is absent from this board's exposed zone set. Its reserved direct triplet at slot 13 still shifts all subsequent header colors. Its generic normal-configuration mapping on this mixed-mode board would be offset **134**, not the legacy JRGB2 block at 174. Do not expose or drive JRGB2 solely because the slot count is two.

On this mixed-mode board, the six physical onboard static-color positions 1–6 map to block starts **84, 94, 104, 114, 124, and 64**, respectively. Offset **74** is the master/control block, not an extra seventh direct LED. The sixth physical onboard LED reuses the legacy Corsair-outer block at 64; the block at 134 is instead the mixed-mode JRGB2 mapping. This distinction is required to avoid treating the legacy layout labels as physical truth (L:1012–1076).

## 4. Complete 185-byte feature report, ID 0x52

### 4.1 Full block map

Source fact (C, 185-byte layout; L:1012–1076). The table covers **every byte 0–184 with no gap**. “Standard” means the ten-byte layout in §4.2; “ARGB” means that layout plus one count byte; “Corsair” is the distinct eleven-byte layout in §4.3. Legacy storage labels are explained in prose rather than copied as code definitions.

| Offset | Size | Block / meaning | Interpretation on 0x7D30 |
|---:|---:|---|---|
| 0 | 1 | Report ID | 0x52 |
| 1–10 | 10 | JRGB1, standard | Exposed |
| 11–20 | 10 | PIPE1, standard | Exposed |
| 21–30 | 10 | PIPE2, standard | Not exposed; zero LEDs in board row |
| 31–41 | 11 | JRAINBOW1, ARGB | Exposed; count at 41 |
| 42–52 | 11 | JRAINBOW2, ARGB | Exposed; count at 52 |
| 53–63 | 11 | JCORSAIR, Corsair layout | Exposed; direct capacity at 63 |
| 64–73 | 10 | Legacy Corsair outer-ring block, standard | Also physical onboard position 6 on this mixed-mode board |
| 74–83 | 10 | Onboard master / position 0, standard | Sync master and direct-enable selector |
| 84–93 | 10 | Onboard position 1, standard | Physical onboard LED 1 in static writes |
| 94–103 | 10 | Onboard position 2, standard | Physical onboard LED 2 |
| 104–113 | 10 | Onboard position 3, standard | Physical onboard LED 3 |
| 114–123 | 10 | Onboard position 4, standard | Physical onboard LED 4 |
| 124–133 | 10 | Onboard position 5, standard | Physical onboard LED 5 |
| 134–143 | 10 | Legacy onboard position 6, standard | Generic mapping for JRGB2 on this board, but JRGB2 not exposed |
| 144–153 | 10 | Onboard position 7, standard | Not exposed by this row's six-LED count |
| 154–163 | 10 | Onboard position 8, standard | Not exposed |
| 164–173 | 10 | Onboard position 9, standard | Not exposed |
| 174–183 | 10 | Legacy JRGB2, standard | Not the mixed-mode JRGB2 mapping |
| 184 | 1 | Persistence request | 0 = volatile operation; 1 = save configuration to flash |

### 4.2 Standard and ARGB blocks

For a standard block starting at an offset called the “base” in this table:

| Relative offset | Size | Meaning | Static / direct-relevant values |
|---:|---:|---|---|
| 0 | 1 | Effect selector | 0x01 static; 0x00 disabled exists in common definitions; 0x25 direct in the direct-entry blocks |
| 1 | 1 | Primary red | 0–255 |
| 2 | 1 | Primary green | 0–255 |
| 3 | 1 | Primary blue | 0–255 |
| 4 | 1 | Speed, brightness, and JRGB sync bits | Detailed below |
| 5 | 1 | Secondary red | Static wrapper sends same color as primary |
| 6 | 1 | Secondary green | Same |
| 7 | 1 | Secondary blue | Same |
| 8 | 1 | Custom-color and synchronization flags | Detailed below |
| 9 | 1 | Padding / protocol-dependent field | Normally set to 0 in generic zone updates; third-ARGB alias on other boards uses 4 |
| 10 | 1, **ARGB blocks only** | Cycle/LED-count parameter | JRAINBOW1 absolute offset 41; JRAINBOW2 absolute offset 52. Direct values 40 in synchronized transport; 200/240 in separate transport |

The common ARGB default is decimal 100 (0x64), but the device read replaces defaults for normal settings. Do not assume that 100 is the attached strip's measured length. The source uses the same octet as a cycle-related setting in some contexts and an LED count in direct selection; these files do not fully distinguish the firmware semantics.

| Bits of relative offset 4 | Mask | Meaning | Enumerated input values |
|---|---|---|---|
| 0–1 | 0x03 | Speed | 0 slow, 1 medium, 2 fast; 3 is not enumerated |
| 2–6 | 0x7C | Brightness, encoded as the level number shifted left two bits | Level 0 = off; 1–10 = 10%–100% in 10% increments. Levels 11–31 are representable but not supported values |
| 7 | 0x80 | Synchronize JRGB settings | Used in onboard master; do not confuse with the custom-color bit in the other flag byte |

For example 0x28 is brightness 100%, speed 0, no JRGB sync; 0x29 is brightness 100%, speed 1; 0x2A is brightness 100%, speed 2; 0xA9 adds JRGB sync to 0x29. **0x08 in the JRGB1 direct-entry template is deliberate source behavior**, even though its ordinary bit-field interpretation would be brightness level 2. Do not normalize all switching bytes to the same brightness.

| Bit of relative offset 8 | Value | Meaning |
|---:|---|---|
| 0 | 0x01 | Synchronize onboard LEDs |
| 1 | 0x02 | Synchronize JRAINBOW1 |
| 2 | 0x04 | Synchronize JRAINBOW2 |
| 3 | 0x08 | Synchronize JCORSAIR |
| 4 | 0x10 | Synchronize PIPE1 |
| 5 | 0x20 | Synchronize PIPE2 |
| 6 | 0x40 | Not defined in these files; preserve outside an explicitly validated switching template |
| 7 | 0x80 | Use supplied custom color; clearing selects the alternative firmware color behavior |

The onboard master's direct flags are **0xBF** for fully synchronized header transport and **0xB1** for separate header transport. Both include onboard, PIPE1, PIPE2, and custom-color bits; 0xBF additionally includes both JRAINBOW bits and JCORSAIR. Sync control is split between **absolute offsets 78 and 82**. It is not one flag byte.

Relevant selectors: static is **0x01**; direct is **0x25 (decimal 37)** in the onboard master and, when applicable, independent header blocks. The source's software/UI sentinel for “Direct” is **decimal 100 / 0x64**, which is **not** the wire direct effect. The common effect list also assigns decimal 37 to a Corsair-named effect; its UI entry is disabled here. Context matters: use the explicit direct switching values rather than blindly serializing an enum or UI value.

### 4.3 JCORSAIR's distinct block and its overlays

Source fact (C, Corsair layout; L:520–560, 853–931, 1012–1076, 1131–1148, 1362–1445):

| Absolute offset | Relative offset | Size | Declared meaning / observed use |
|---:|---:|---:|---|
| 53 | 0 | 1 | Effect, static 0x01 or direct 0x25 |
| 54–56 | 1–3 | 3 | Primary RGB |
| 57 | 4 | 1 | Fan-related flags; default 0x28; direct-entry value 0x29 |
| 58 | 5 | 1 | Corsair quantity field; direct-entry value 0 |
| 59 | 6 | 1 | Padding/unknown; direct template 0 |
| 60 | 7 | 1 | Padding/unknown; direct template 0 |
| 61 | 8 | 1 | Padding/unknown by declared layout; direct template **0x82** |
| 62 | 9 | 1 | Padding/unknown; direct template 0 |
| 63 | 10 | 1 | Individual-control field by declared layout; **120 or 240 LED capacity** in direct entry |

The common definitions enumerate Corsair fan types SP=0, HD=1, LL=2, but these files do not establish how to pack them into the fan flags or quantity field for this board. Do not invent that encoding.

The generic zone accessor also treats these same first ten bytes like a standard block: 57 becomes speed/brightness, 58–60 secondary RGB, 61 color/sync flags, and 62 padding. Consequently a normal static color setter can overwrite the declared quantity/padding fields with secondary color and flags. The wrapper supplies identical primary and secondary RGB. This is **observed source behavior**, not proof that the declared Corsair field names describe all firmware modes correctly.

A third-ARGB accessor overlays this same eleven-byte block, making **63 its count**, even though this board's supported set names it JCORSAIR, not JRAINBOW3. The actual JCORSAIR count setter returns without changing it. This alias influences transport selection and must not be overlooked.

### 4.4 Normal static updates and the two-report convention

Source facts (L:614–713, 751–851, 853–931; R:393–420): static updates select 0x01 and use the first LED's color for each zone. They write both RGB triplets with that color, set custom color, encode valid speed/brightness, and set the standard padding byte to 0. Static setup uses speed 0 and default brightness 10, giving 0x28 before any separate synchronization adjustment. For effect selectors at or below 5, including static, the source clears the onboard master's JRGB-sync bit at 78 and PIPE1/PIPE2-sync bits at 82. It does not indiscriminately clear all remaining synchronization flags.

Setting the ONBOARD static color copies its color to the six mapped physical onboard blocks (84, 94, 104, 114, 124, 64). Setting its static mode similarly copies mode/speed/brightness/custom-color handling and zero padding to those six blocks. Preserve the distinction between those and the master at 74.

A normal non-direct update sends **two full 185-byte feature reports**:

1. Keep the desired modified settings in memory.
2. GET_FEATURE 0x52, length 185, to read the currently active settings.
3. Set persistence byte 184 to the requested save value, then SET_FEATURE that current settings image, length 185.
4. Set byte 184 in the desired image to the same save value, then SET_FEATURE the desired image, length 185.

A source comment attributes the two consecutive reports to the Windows Mystic Light application's behavior. There is no documented inter-report delay, commit acknowledgement, or explanation of why it is necessary. The source ignores the reread result and first-send result, then checks only the last send's exact length. A safer implementation must stop on a failed reread or first send rather than copying that error handling.

## 5. Per-LED direct mode for this board

### 5.1 Capability versus choice of transport

This board uses the **per-LED** capability, with **two transport forms inside that capability**. These are distinct from the older “zone-based direct” capability.

Source facts (L:1280–1445): transport selection examines three cached octets: **41, 52, and 63**. The last is obtained through the third-ARGB alias over JCORSAIR. Synchronized transport is selected when counts at 41 and 52 are each at most **40**, and the count at 63 is at most **120**. If any exceeds its threshold, separate header transport is selected. This decision uses cached configuration values, which may have been modified by user zone sizing; it is not a live measurement of connected LEDs.

In fresh UI setup, counts at 41 and 52 become zero until configured; the user JCORSAIR size does not update 63 through the count setter. Thus a JCORSAIR size above 120 by itself need not trigger separate transport; conversely, a device-read value at 63 above 120 can trigger it regardless of both JRAINBOW sizes. The source setter caps color writes for synchronized JCORSAIR at 120, so extra user colors may be ignored. A new implementation should validate transport against all requested zone sizes itself and explicitly resolve the JCORSAIR selection issue, rather than reproduce a silent mismatch.

The switch message advertises **fixed transport capacities**, not the chosen number of installed LEDs: 40/40/120 when synchronized, 200/240/240 when separate. Host-side actual zone lengths control how many colors are populated, not feature report length. Zero user-configured LEDs is explicitly allowed by the source UI; that is different from sending zero in the switch message's fixed capacity fields.

### 5.2 Exact source direct-entry message

Direct entry is **one SET_FEATURE report 0x52, length 185** before any 0x53 colors. No lighting output-report write is used. Selection is marked configured only after a 185-byte send succeeds; a first frame retries selection if necessary. Changing user JRAINBOW counts while direct mode is active can send a new switch message immediately.

**Important provenance:** OpenRGB constructs a separate switching template with defaults; it does **not** derive that template from the settings read from the device. The following table describes that actual template completely, so it is not confused with the recommended preservation policy in §8. It is a byte-layout fact, not a recommendation to send a fresh default image blindly.

For the standard blocks, the table lists effect, primary RGB, speed/brightness, secondary RGB, flags, and padding in wire order. “Black” is 00 00 00. Both transport columns share the listed bytes unless a difference is shown.

| Standard block start | Effect | Primary RGB | Speed/brightness byte | Secondary RGB | Color/sync flags | Padding |
|---:|---|---|---|---|---|---|
| 1 (JRGB1) | 0x01 | Black | **0x08** | Black | 0x80 | 0x00 |
| 11 (PIPE1) | 0x01 | Black | 0x2A | Black | 0x80 | 0x00 |
| 21 (PIPE2) | 0x01 | Black | 0x2A | Black | 0x80 | 0x00 |
| 64 (legacy outer / physical onboard 6) | 0x01 | Black | 0x28 | Black | 0x80 | 0x00 |
| 74 (onboard master) | **0x25** | Black | **0xA9** | Black | **0xBF synchronized; 0xB1 separate** | 0x00 |
| 84 (onboard 1) | 0x01 | Black | 0x28 | Black | 0x80 | 0x00 |
| 94 (onboard 2) | 0x01 | Black | 0x28 | Black | 0x80 | 0x00 |
| 104 (onboard 3) | 0x01 | Black | 0x28 | Black | 0x80 | 0x00 |
| 114 (onboard 4) | 0x01 | Black | 0x28 | Black | 0x80 | 0x00 |
| 124 (onboard 5) | 0x01 | Black | 0x28 | Black | 0x80 | 0x00 |
| 134 (legacy onboard 6 / mixed JRGB2) | 0x01 | Black | 0x28 | Black | 0x80 | 0x00 |
| 144 (onboard 7) | 0x01 | Black | 0x28 | Black | 0x80 | 0x00 |
| 154 (onboard 8) | 0x01 | Black | 0x28 | Black | 0x80 | 0x00 |
| 164 (onboard 9) | 0x01 | Black | 0x28 | Black | 0x80 | 0x00 |
| 174 (legacy JRGB2) | 0x01 | Black | 0x2A | Black | 0x80 | 0x00 |

| ARGB block start | Effect | Primary RGB | Speed/brightness | Secondary RGB | Flags | Padding | Count at relative 10 |
|---:|---|---|---|---|---|---|---|
| 31 (JRAINBOW1), synchronized | 0x01 | Black | 0x29 | Black | 0x80 | 0x00 | **0x28 = 40** |
| 42 (JRAINBOW2), synchronized | 0x01 | Black | 0x29 | Black | 0x80 | 0x00 | **0x28 = 40** |
| 31 (JRAINBOW1), separate | **0x25** | Black | 0x29 | Black | 0x80 | 0x00 | **0xC8 = 200** |
| 42 (JRAINBOW2), separate | **0x25** | Black | 0x29 | Black | 0x80 | 0x00 | **0xF0 = 240** |

| Corsair offsets | Synchronized | Separate | Meaning |
|---|---|---|---|
| 53 | 0x01 | **0x25** | Effect |
| 54–56 | Black | Black | Primary RGB |
| 57 | 0x29 | 0x29 | Fan/speed-related flags |
| 58–60 | Each 0x00 | Each 0x00 | Quantity and padding/overlaid secondary color |
| 61 | **0x82** | **0x82** | Special direct-template flag byte |
| 62 | 0x00 | 0x00 | Padding |
| 63 | **0x78 = 120** | **0xF0 = 240** | Direct capacity |

In addition, offset **0 is 0x52** and offset **184 is 0**. Those rows and the block tables cover the entire 185-byte switch message. On this board all three addressable header groups are present, so all separate-mode changes shown above apply.

Do not mistake the static effect in the synchronized header blocks for failure to enter direct: the **onboard master at 74 selects 0x25**, and its sync flags route the combined per-LED data to those groups. Separate mode selects 0x25 in the individual headers as well and removes their master sync bits.

### 5.3 Per-LED frame header and common format

Source facts (C, per-LED 185-family layout; L:468–483, 751–825): all frames are **725-byte feature reports**, sent by SET_FEATURE, not ordinary output reports. There is no variable length, explicit per-frame LED count, sequence number, checksum, trailer, or save flag in this layout.

| Offset | Size | Combined/onboard frame | Separate JRAINBOW1 frame | Separate JRAINBOW2 frame | Separate JCORSAIR frame |
|---:|---:|---|---|---|---|
| 0 | 1 | 0x53 | 0x53 | 0x53 | 0x53 |
| 1 | 1 | 0x25 | 0x25 | 0x25 | 0x25 |
| 2 | 1 | 0x06 | 0x04 | 0x04 | 0x05 |
| 3 | 1 | 0x00 | 0x00 | 0x01 | 0x00 |
| 4 | 1 | 0x00 | 0x00 | 0x00 | 0x00 |
| 5–724 | 720 | 240 RGB slots | 240 RGB slots | 240 RGB slots | 240 RGB slots |

Each RGB slot occupies three consecutive bytes. Slot 0 is red at 5, green at 6, blue at 7; slot 1 starts at 8, and slot 239 starts at 722. All color storage is initially zeroed in the source. Source names alone do not establish a deeper meaning for the header bytes: the exact selector values above are the supported facts.

### 5.4 Synchronized frame map, specific to 0x7D30

Derived from the board counts and pointer arithmetic in L:477–483. **This is packet order, not UI zone order.** A synchronized frame uses the combined selector (53 25 06 00 00) and carries all groups at once.

| LED slots | Byte offsets | Number of slots | Meaning |
|---|---|---:|---|
| 0–5 | 5–22 | 6 | Onboard LEDs 1–6, in source order |
| 6–11 | 23–40 | 6 | PIPE1 LEDs 1–6 |
| No slots | Boundary before slot 12 | 0 | PIPE2 has zero configured LEDs |
| 12 | 41–43 | 1 | JRGB1 whole-header color |
| 13 | 44–46 | 1 | Reserved JRGB2 whole-header color; not exposed by this board's zone set |
| 14–53 | 47–166 | 40 | JRAINBOW1 LEDs 1–40 |
| 54–93 | 167–286 | 40 | JRAINBOW2 LEDs 1–40 |
| 94–213 | 287–646 | 120 | JCORSAIR LEDs 1–120 |
| 214–239 | 647–724 | 26 | Unused trailing RGB slots, initially black |

The second JRGB slot **must still be reserved**. Removing it would shift every header color by one LED. The sum is 214 meaningful/reserved slots plus 26 trailing slots = 240. The nominal JCORSAIR maximum of 240 is not usable in this synchronized layout; its limit here is 120.

No attached-LED discovery is performed. Configure actual zone lengths explicitly within transport limits. Populate only configured positions and keep unused frame slots black as a conservative new-driver policy. The source's initial black buffers ensure initially unused positions are zero, but it does not clear every unused position on each subsequent update or transport switch.

### 5.5 Separate-header transport

The switch capacities become 200/240/240 and the master flags become 0xB1. A full update on this board is sent in this order:

1. JRAINBOW1 selector **53 25 04 00 00**, length 725; then wait **13 ms**.
2. JRAINBOW2 selector **53 25 04 01 00**, length 725; then wait **13 ms**.
3. JCORSAIR selector **53 25 05 00 00**, length 725; then wait **13 ms**.
4. Combined/onboard selector **53 25 06 00 00**, length 725, for onboard/PIPE1/JRGB colors.

| Report | Slots / bytes used | Padding / other slots |
|---|---|---|
| JRAINBOW1 | Slots 0–199; bytes 5–604; up to 200 RGB colors | Slots 200–239 / bytes 605–724 initially zero |
| JRAINBOW2 | Slots 0–239; bytes 5–724; up to 240 colors | No extra transport padding beyond any unconfigured LEDs |
| JCORSAIR | Slots 0–239; bytes 5–724; up to 240 colors | Same |
| Combined/onboard | Onboard 0–5, PIPE1 6–11, JRGB slots 12–13, exactly as §5.4 | Slots 14–239 are not supplied as independent-header colors in this mode. Initially zero, but the source can retain former synchronized colors there; whether firmware ignores them is inferred from removed sync bits, not validated here |

The source sends each supported header report regardless of its UI-configured size. On 0x7D30 all three are considered present. It sleeps 13 ms **after** each header send, including a failed one, and checks only the exact length of the final combined send. A new driver should validate every send and stop on failure.

### 5.6 Cadence, leaving direct, and the alternative capability

**Cadence:** synchronized updates send one 725-byte feature report with no sleep in this driver. There is no stated firmware maximum frame rate or required interval between synchronized frames. Separate updates have 39 ms of explicit sleep per full frame, plus USB transfer time; that is at most approximately **25.6 complete frames/second before transfer overhead**, not a hardware-supported-rate specification. No sleep is explicitly placed between the direct-entry switch and the first frame, or after the last combined report before the next cycle. Do not infer that arbitrarily fast synchronized writes are safe. A chosen render rate needs later capture/manual validation; preserve the demonstrated separate-report 13 ms gaps at minimum when reproducing that path.

**Leaving:** turning the source's internal direct flag off does **not** send an exit report by itself. The next normal update sends current state and then desired non-direct settings using the two-report sequence in §4.4. Thus selecting a static mode and writing its configuration leaves direct mode; there is no separate 0x53 exit command. Restoring a saved original 0x52 image is a proposed shutdown strategy, not behavior implemented by the reviewed controller destructor. The low-level destructor only closes the HID handle; the UI destructor invokes a base-class shutdown routine whose implementation was outside the specified sources. These files contain no explicit saved original-image restoration.

**Other capability:** zone-based direct, used by other 185-byte boards, sends a **185-byte 0x52 feature report per update**, using static-color blocks at full brightness rather than 0x53 RGB streams. It can address onboard positions individually, but the header/PIPE groups are effectively whole-zone colors, not independent addressable-strip LEDs. The source prepares a separate static zone buffer for that purpose. This is **not 0x7D30's configured capability**. Do not substitute zone-based direct simply because it is also called “Direct” in the UI.

## 6. Reading and preserving current state

Source facts:

- The initial 200-capacity GET_FEATURE 0x52 is used to select the family. Its returned bytes are not reused as the main settings image by the constructor.
- The subsequent exact-185 GET_FEATURE 0x52 reads the active configuration into the working normal-settings image, including all zone colors, effects, parameters, counts, padding, otherwise-unused blocks and byte 184 (L:460–463, 743–749).
- The constructor's prior in-memory zero save byte and onboard custom/onboard-sync flags are overwritten by that successful whole-report read. They are not post-read guaranteed corrections.
- Normal non-direct updates begin from the cached settings image, modify selected fields, and then perform a new exact-185 state read for the first of two writes. Untouched bytes of the desired normal image remain those of its cached state, not automatically the latest reread (L:832–849).
- The global direct-entry template and the separate zone-based-direct buffer do not inherit the device settings image. The 0x53 frame buffers are locally initialized black; no per-LED color-state read is implemented.
- Startup mode recognition tests master offset **74 for 0x25**. If it matches, the source considers direct active; otherwise its overall mode choice comes from JRAINBOW1 offset **31** (L:1234–1245). These are software observations, not additional device reads.

**Recommendation:** retain an immutable exact-185 startup snapshot, a separate mutable working copy, and independent frame buffers. Never allow a count setter, save flag, rendering path or reread to overwrite the immutable restore snapshot. Preserve fields whose semantics are unknown, especially bytes 58–63 and mixed-mode/unused blocks, unless a specifically validated direct-entry recipe requires a documented change. Do not treat the source's default template as device-owned state.

Do not reconstruct a restore image from the source's interpreted UI getters. In L:1273–1277, the brightness reader shifts the packed byte and then applies the still-shifted brightness mask; that is inconsistent with extracting the five-bit level in §4.2. The color-choice reader also reports the custom-color bit as a true rainbow/color-choice boolean, whereas the writer sets that bit for custom colors. These are source interpretation inconsistencies, not alternative wire encodings. Keep the raw image for restoration and decode directly from the documented bit positions.

The startup snapshot can restore the original configuration only. If the device was already in direct mode, the source offers no way to recover its former 0x53 pixel colors. Likewise, exact animation phase or transient firmware state is not preserved by these 185 bytes. Report that limitation instead of promising a visually exact restore.

## 7. Save-to-flash semantics

Source fact (L:401–410, 832–849; R:335–338, 340–351): **absolute byte 184** is the persistence request. The source comment says it is stored as **0 in data flash**, and a protocol-level **1** instructs firmware to save the active configuration to flash.

- For normal updates with saving false, the source explicitly places **0** in byte 184 of **both** outgoing 185-byte reports.
- An explicit manual save sets byte 184 to **1 in both reports**. The first is current state and the second desired state; these files do not establish whether firmware coalesces or physically writes flash once or twice.
- The per-LED switch template has byte 184 = **0**. A 725-byte 0x53 color frame has no persistence field.
- The source's normal effect modes expose manual saving; Direct exposes per-LED colors without a save flag. A save call while internal direct mode is active follows the direct frame branch rather than sending a persistent normal-settings report.

**Recommendation:** the render path must never set byte 184 to 1. Force it to 0 for direct entry, state echo, normal volatile updates, and shutdown restoration, even if a captured image contains a different value. Only an explicitly requested persistent configuration operation may use 1, outside rendering. Do not save direct-entry or per-frame state to flash. Flash endurance and behavior under repeated save requests are unspecified by the reviewed source.

## 8. SAFETY: source evidence, limitations, and do-not rules

### 8.1 What the historical warning actually establishes

D:28–35 states that these controllers had a bricking risk, says testing on a few boards fixed the issue, and leaves an optional untested-board enable switch commented out. D:253–267 gates a separate list of untested boards behind that switch. **0x7D30 is in the enabled list**, and has a dedicated row whose surrounding comment describes the row list as tested boards (L:249–255).

Those statements are the extent of the historical explanation in the specified files. They do **not** identify the old failure mechanism, a faulty byte, a repair procedure, the firmware revision tested on 0x7D30, or a proof that all malformed writes are safe. The source never says that a particular color, speed, LED count, quantity, or padding byte being zero bricks this board. **Do not invent a universal “all fields/counts must be nonzero” rule.** Many fields in the actual direct-entry template are deliberately zero, and zero user LED counts are allowed.

The source's default path for an unrecognized board row still supplies generic settings with direct disabled; that is not a suitable safety policy for a new board-specific driver. A matching 185/186-byte length alone is not a motherboard allow-list.

### 8.2 Actual safeguards and missing safeguards

| Area | Source fact | Consequence / additional recommendation |
|---|---|---|
| Identity | Explicit VID/PID/page/usage registrations; 0x7D30 enabled | Require the exact supported identity, not a generic MSI match |
| Variant | Initial 0x52 read length 185/186; settings helper expects exactly 185 | Validate the complete exact-185 snapshot before any lighting writes; the 186-byte tolerance is unexplained |
| Firmware | Board-specific raw application minimum; this board's minimum 0 | No documented minimum protects this board; query failure must not masquerade as a valid zero version |
| Settings read | Returns success only for exact size, but constructor and normal-update path ignore it | Never send a partially read or default-filled configuration after a failed read |
| Switching | Uses a populated fixed template, nonzero direct/sync/count constants, and save 0 | Keep the known mode/count/sync relationships intact; these are observed working values, not proven anti-brick bounds |
| Index bound | Per-LED color writes check index below the applicable maximum | The source does not reject a negative signed index. A new implementation must check both lower and upper bounds |
| Brightness/speed | Bit masks applied during normal mode setting; UI limits speed to 0–2 and brightness to 0–10 | Masking alone does not validate the numeric range. Reject unsupported user values, never rely on wraparound |
| Counts | Color capacity limits: onboard 6, PIPE1 6, JRGB 1 per slot, ARGB1 200, ARGB2/Corsair 240; sync limits 40/40/120 | Validate configuration sizes before one-byte conversion and before frame indexing. Capacity limits are protocol/software limits, not electrical power ratings |
| Header selection | 41/52/63 control synchronized versus separate mode; active switch writes fixed capacities | Never mix one transport's flag/count recipe with another transport's frame map |
| Transfer results | Switch exact-length check and final frame exact-length check; preliminary independent sends unchecked | Check every read/write, including each of four separate frame reports and both normal writes |
| Active data | Source skips per-LED update when no supported onboard/ARGB/Corsair groups exist | This is a presence check from supported zones, not a count sanity check or electrical detection; it is true on this board even if header UI counts are zero |
| Shutdown | No explicit original-image save/restore in the supplied files | Implement restore separately; do not claim source-proven restore behavior |
| Dangerous probing | Unsupported-length path sends a zero 761-byte report for a different family | Never take that fallback for a failed target identification |
| Profile parameters | R:450–459 initializes speed to zero even for modes without speed to avoid bad profile values corrupting brightness calculations | Treat absent speed as a defined zero, not uninitialized data. This comment concerns profile/brightness correctness, not an asserted bricking cause |

There is **no complete content validator, checksum verifier, firmware command allow-list, reserved-byte validator, or blanket “all zones/counts nonzero” check before a 185-byte send** in these files. The comments do not single out any additional field as inherently dangerous. Unknown bytes are not automatically safe to zero simply because they are called padding.

### 8.3 Nonzero/range requirements: distinguish facts from inference

For a message intended to reproduce **direct entry**, the known nonzero control values are those of §5.2: report ID 0x52, master effect 0x25, master speed/sync 0xA9, master flags 0xBF or 0xB1, header counts 40/40/120 or 200/240/240, and the other populated control bytes including Corsair 0x82 at 61. Replacing these with zero would no longer reproduce the documented protocol. **The source does not say which such replacement, if any, would brick hardware.**

Zero is valid for RGB black, speed 0, brightness off, padding in the documented template, quantity 0 in that template, no PIPE2 LEDs, no minimum firmware version, unconfigured user header counts, and the required volatile save byte. Valid non-direct input ranges are §4.2. A software count of zero must not accidentally be emitted as a zero direct-switch capacity, because those two meanings differ.

### 8.4 Explicit do-not rules for an Omaneon implementer

The following are **conservative recommendations**, except where their packet values are source facts:

1. **Never write to a board whose VID/PID is not explicitly supported.** For this work that means only 1462:7D30, with the correct HID page/usage and verified 185-byte settings access. Do not expand the allow-list based on similar names or report lengths.
2. **Never send a 185-byte report without a successful complete state read from this very device in the current ownership session.** For normal updates and restore, derive the report from that image. For direct entry, keep that same preservation discipline and modify only a validated set of fields; do not silently replace the full image with an invented zero/default packet.
3. **Recognize the conflict with actual source direct entry:** §5.2 is a separately initialized full template, not read-derived. A read-preserving direct-entry variant is a new safety choice and is **not hardware-validated by this research**. Validate its changed-byte policy by an authorized capture/manual test before deployment; do not label it source-equivalent merely because most control values match. Until validated, refusal to enter direct is safer than guessing. The exact source template remains documented for comparison, not as an exception to the previous policy.
4. **Never set persistence byte 184 in the render or restore path.** Always force it to zero on every 0x52 write there. Never infer save=1 from the old report or a general mode setting.
5. **Never continue after a short, failed, malformed, or wrong-ID state read; never continue sending a multi-report frame after a transfer failure.** Do not use defaults or stale response bytes to fill a failed read. A failed read is not permission to try another controller family.
6. **Never issue bootloader, firmware-update, checksum, 0x50/0x51 fallback, or undocumented commands** while implementing this lighting protocol. Only the explicitly described 0x01 version queries, 0x52 settings operations, and 0x53 color operations are established here.
7. **Never infer that fields named padding are dispensable.** Preserve unknown device-owned bytes unless an authorized, documented direct-entry recipe specifically changes them. In particular, retain and understand the Corsair overlays and mixed-mode remapping before making a static or direct write.
8. **Never use 0x64 as the direct effect, omit the second JRGB frame slot, use legacy offset 174 for mixed-mode JRGB2, or equate onboard master 74 with the first direct RGB triplet.** These cause concrete protocol/mapping errors.
9. **Never mix synchronized capacities 40/40/120 with separate-header routing or separate capacities 200/240/240 with the synchronized frame layout.** Master flags, header effects, counts, and packet selectors must describe the same transport. Do not let the JCORSAIR setter/alias mismatch silently truncate requested colors.
10. **Never allow negative or oversized indices, narrowing overflow, brightness above 10, or speed above 2 into generic normal setters.** Do not clamp or normalize the special direct-entry control constants as though they were ordinary user brightness choices.
11. **Never infer safe electrical load from a 200/240-LED transport capacity.** The source does not establish current limits, allowable strip topology, or connector voltage.
12. **Never drive concurrently with another lighting application.** Before later manual testing, ensure SignalRGB, OpenRGB, and Hypercolor are stopped, as required by the owner's repository instructions. Tests must use virtual devices; no automated real-hardware test follows from these notes.
13. **Never promise full restoration if startup was already direct.** The 185-byte snapshot does not contain the previous per-LED frame. Do not restore blindly after disconnect/reconnect, a changed identity, or another owner's intervening control.

## 9. Minimal conservative operating sequence for 0x7D30

This is an **implementation/test sequence proposed from the evidence**, not a hardware-tested guarantee. The direct-entry preservation decision in step 5 must be resolved under §8.4 before real writes. The fully specified source switch image is §5.2; no other switch sequence was found.

1. **Identify without lighting writes.** Match 1462:7D30 and usage 0x0001/0x00. GET_FEATURE 0x52 with capacity 200; require the source-recognized 185/186 result. Do not try other-family fallback commands. Confirm the chosen HID path actually supports the required feature sizes; never select an interface number by guess.
2. **Read and retain original state.** GET_FEATURE 0x52 with length 185; require exactly 185 bytes and ID 0x52. Retain an immutable copy of all 185 bytes. Keep a volatile restore copy differing only in byte 184 forced to zero. Record whether byte 74 is 0x25; if so, acknowledge that original pixel colors cannot be recovered from this snapshot. This early exact read is intentionally stricter and earlier than the source's constructor order.
3. **Optionally verify firmware through the known queries.** Send the 64-byte 0x01/0xB0 query then read 64 input bytes, followed by 0x01/0xB6 and another read (§2.3). Verify transfers individually. The board minimum is zero; no invented minimum is applied. If queries are required by the implementation's policy and fail, refuse rather than treating the version as zero. Do not issue loader-entry or firmware-changing commands.
4. **Choose a transport and prepare a frame in memory.** For a minimal first exercise, use synchronized transport only with JRAINBOW sizes at most 40 and JCORSAIR at most 120, onboard 6, PIPE1 6, and both reserved JRGB slots. Build one black-initialized 725-byte frame with header **53 25 06 00 00** and the map in §5.4. For a single test color, place its R/G/B at the selected mapped position, leaving unused positions black. Do not derive attached strip size from defaults or maxima.
5. **Enter direct with one validated volatile 0x52 switch.** Starting from a copy of the exact state read, apply the validated direct-entry policy. The source's synchronized control targets are: master **74=0x25, 78=0xA9, 82=0xBF**; JRAINBOW1 **31=0x01, 35=0x29, 39=0x80, 40=0, 41=0x28**; JRAINBOW2 **42=0x01, 46=0x29, 50=0x80, 51=0, 52=0x28**; JCORSAIR **53=0x01, 57=0x29, 58–60=0, 61=0x82, 62=0, 63=0x78**; persistence **184=0**, ID **0=0x52**. All other source template fields, including RGB black and remaining block control values, are fully specified in §5.2. **Which of those remaining bytes may be preserved rather than replaced is not established by source testing.** Do not assume that changing only the three master bytes, or only the abbreviated targets here, is sufficient. Require a tested patch set; otherwise stop before writing. With that condition met, SET_FEATURE exactly 185 bytes and require exact success before any frame.

   Omaneon adds a safeguard before rendering. Wait 50 ms after entry, then
   GET_FEATURE 0x52 and require a valid 185-byte state with master byte 74
   equal to 0x25. If the state is valid but the master differs, wait 250 ms,
   send the same volatile entry once more, and repeat the 50 ms wait and read.
   Fail initialization on an invalid read or a second master mismatch. Keep
   the startup restore snapshot from step 2.

6. **Send one frame.** SET_FEATURE the complete 725-byte report from step 4. Check exact success. For separate mode, use the changed 0x52 values in §5.2 and all four 725-byte reports plus 13 ms waits in §5.5; do not substitute a synchronized report with too many LEDs. Ongoing frame cadence is an explicit later validation item (§5.6), not an undocumented permission to flood the device.
7. **Restore on orderly shutdown.** Stop and drain frame writes first. Confirm the same connected device/ownership. GET_FEATURE 0x52, exactly 185 bytes, and validate it. Following the source's normal two-report convention, SET_FEATURE that freshly read current image with **184=0**, length 185, then SET_FEATURE the original restore image from step 2 with **184=0**, length 185. Check both sends; do not proceed past an invalid reread or failed first write. If the original master at 74 was not direct, the second write restores a non-direct effect and leaves direct mode. If original state was direct, this restores its configuration but not unknown original RGB stream data. Never replace the original snapshot with a newly synthesized static/off image and call that restoration.
8. **Close the handle only after the attempted restore is accounted for.** If disconnect or failure prevents restoration, report that outcome rather than sending blind retries, saving to flash, or probing other reports. Exact retry limits and delays need policy/validation; the reviewed sources provide none.

No hardware execution of these steps was performed for this document. The startup configuration snapshot and later manual captures must be kept free of identifying strings when shared.

## 10. Open questions for capture or authorized manual verification

1. **Historical risk:** what caused the former bricks, and which fix/firmware resolved them? The supplied files do not say. The enabled 0x7D30 row is evidence of intended support, not a tested firmware matrix.
2. **Read-preserving switch versus fixed template:** which bytes of the full §5.2 template are necessary on 0x7D30? Can RGB, unused blocks and unknown/padding fields remain as read? This is the main unresolved prerequisite for a preservation-first implementation; do not claim it has been demonstrated.
3. **HID path/interface and length tolerance:** why does the generic detector accept 186 bytes, while the actual settings reader requires 185? Does the real board return 185 on the chosen API/backend? What interface/path supplies the 0x52 and 0x53 feature reports when the descriptor has multiple collections? No interface number or special handling for an extra byte is established here.
4. **Actual report descriptor limits:** the provided descriptor prefix does not specify 0x53's full size. Verify that 725-byte feature transfer and 185-byte feature transfer are declared/accepted, without inferring size from the 63-byte ordinary reports.
5. **Firmware response validation:** which input report IDs, command echoes, exact lengths and response fields distinguish the two version replies? Are timeout or unrelated-input filtering rules needed? These are not validated by the source.
6. **Connector/zone truth:** why does the row reserve two JRGB slots but set 3 expose only JRGB1? Is JCORSAIR a physical Corsair connector, another addressable output, or a legacy representation? Which physical lighting group does PIPE1 represent? What are onboard and PIPE1 LED order/locations? The byte positions are known; geometry and electrical characteristics are not.
7. **Mixed-mode mapping:** verify the physical sixth onboard LED at configuration block 64 and reserved JRGB2 mapping at 134. Determine the role of legacy block 174 on this firmware; do not assume it is inert.
8. **Corsair overlays:** establish meanings of bytes 57–63, particularly 0x82 at 61, quantity/secondary color at 58–60, and 63's dual individual/count role. Determine whether generic static RGB overlays are appropriate for this board.
9. **Transport choice and JCORSAIR size:** confirm whether byte 63 really governs separate transport for the named JCORSAIR zone on this board, and how best to select separate transport for more than 120 Corsair LEDs without the source's setter mismatch. Confirm direct capacities versus actual installed LED counts and effects of zero-count UI zones.
10. **Ignored/unused frame slots:** does separate mode ignore the combined frame's old synchronized header color ranges, and does a zero/unexposed JRGB2 slot affect anything physical? Which unused positions must remain zero? Source initialization is not proof of firmware requirements.
11. **Cadence and transitions:** safe synchronized frame rate, required entry-to-frame delay, inter-cycle delay, and behavior if transport is changed while active. Only the three explicit 13 ms waits in separate mode are demonstrated by source timing.
12. **Two-report writes and restore:** why must current then desired be sent? Does restoring the original active 0x52 image using this pattern reliably leave direct without any flash operation? What happens to effects/animation phase and to direct mode after process death, unplug, reboot, suspend, or watchdog timeout? No timeout/keepalive is established here.
13. **Persistence:** is each save=1 report a flash write, are changes deduplicated, and is a saved value always read back as zero? No flash endurance or recovery guarantee is documented. This does not block volatile operation but prohibits assuming safe repeated saves.
14. **Read/write failure recovery:** does firmware need a settling interval or resynchronization after short/failed feature transfers? No safe retry or reset command is identified; avoid inventing one.

Until these questions are resolved, the document provides a precise source-based protocol model and a conservative refusal policy, not a claim of independently verified hardware safety.

## 11. Hardware check on the owner's board, 2026-11-14

Observed on an MPG Z690 CARBON WIFI (MS-7D30) with `plugins/msi-mystic-light.js`,
no other RGB software running. These observations override the open questions
above where they answer them.

- GET_FEATURE 0x52 with capacity 186 through hidraw returned exactly 185 bytes
  with report id 0x52 (question 3).
- Firmware replies: byte 2 was 0x02 for the application query and 0x15 for the
  loader query.
- Before the first write the board was already in direct mode (offset 74 =
  0x25), left by whichever program drove it last. Its stored image equalled the
  section 5.2 synchronized template except at two offsets: 62 read 0x04
  (template 0x00) and 82 read 0x9F (template 0xBF). Whether the firmware
  normalizes these or another program wrote them is not known.
- Direct entry with the section 5.2 template, then 725-byte synchronized frames
  at up to 30 per second (identical frames skipped, keepalive every 2 seconds):
  solid red, green and blue displayed correctly on the onboard LEDs, confirmed
  by the owner (questions 2 and 11, for solid colors).
- With the JRAINBOW1 and JRAINBOW2 counts set to 40, an MSI MPG AIO cooler's
  CPU-block LEDs followed the same colors, so that cooler is on one of the two
  JRAINBOW headers. Which one, and its exact LED count, were not determined.
- Shutdown restore (reread, current image, original image, save byte 0): a
  state read afterwards was identical in all 185 bytes to the state read
  before the test, and the controller stayed responsive (question 12).

Not checked: JCORSAIR, the JRGB1 header, per-LED order and positions of the
onboard and PIPE1 LEDs, animated content, suspend and resume.
