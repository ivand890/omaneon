# ASUS Aura GPU ENE over SMBus: implementation research notes

Research date: **2026-11-14**. Target: an ASUS GeForce RTX 3060, NVIDIA GA106, using the proprietary NVIDIA Linux driver, with an ENE lighting controller expected at **7-bit address 0x67** on a GPU-owned I2C adapter.

These are protocol notes, not driver code. **No code was copied.** No network requests, bus transactions, hardware inspection, or hardware tests were performed. Machine characteristics in these notes come from the task description, not an independent measurement.

Labels used throughout:

- **Source fact — implementation:** behavior actually present in the inspected Hypercolor implementation or its tests. This is evidence about software, not proof that every card behaves that way.
- **Source fact — spec:** a statement in Hypercolor's protocol specification. Where implementation differs, both are recorded.
- **Source fact — Linux ABI:** Linux userspace interface definitions, checked against the installed UAPI headers; ordinary SMBus wire semantics are identified separately where relevant.
- **Derived:** a conclusion, calculation, or plausible interpretation of those facts.
- **Recommendation:** proposed Omaneon behavior; not a claim that Hypercolor already does it.
- **Unresolved:** not established by the inspected sources and requiring a policy decision or authorized hardware validation.

## 1. Sources and provenance

**Source fact:** Hypercolor is licensed **Apache-2.0**. Its `LICENSE` and `NOTICE` identify copyright 2025 Hyperbliss Technologies. Its `NOTICE` describes clean-room protocol implementations based on published documentation, community research, and captures. These notes use the supplied local snapshot, without obtaining a git revision or running git. Hypercolor's ASUS spec has original date 2026-03-08 and an implementation-status correction dated 2026-08-25; those dates do not turn its unimplemented details into tested behavior.

Hypercolor files read, with their paths **inside Hypercolor**:

| File | Relevant material examined |
| --- | --- |
| `LICENSE`, `NOTICE` | License and protocol provenance |
| `AGENTS.md` | Project context; no development was performed there |
| `docs/specs/24-asus-aura-protocol-driver.md` | Particularly sections 1, 2.4–2.5, 3, 6.1–6.11, 8, 9.3, 10, and Phase 2 |
| `crates/hypercolor-hal/src/drivers/asus/smbus.rs` | Indirect access, firmware dispatch, configuration, init, frames, state tracking, empty shutdown |
| `crates/hypercolor-hal/src/drivers/asus/smbus_probe.rs` | Linux adapter eligibility, addresses, probe ordering, rejection conditions; DRAM path examined to distinguish it from GPU probing |
| `crates/hypercolor-hal/src/drivers/asus/types.rs` | Shared constants; distinction between USB commands and SMBus protocol |
| `crates/hypercolor-hal/src/drivers/asus/devices.rs` | USB HID registry; no GPU PCI product/subsystem table here |
| `crates/hypercolor-hal/src/drivers/asus/protocol.rs` | USB protocol identity, relevant init/shutdown behavior; its USB commands do not define ENE SMBus operations |
| `crates/hypercolor-hal/tests/asus_smbus_tests.rs` | Register byte order, RBG order, three-byte blocks, firmware dispatch, init, frame cost, confirmation/delta behavior, DRAM distinctions |
| `crates/hypercolor-hal/tests/asus_smbus_probe_tests.rs` | Parent-PCI traversal, fake-root behavior, controller kinds, chipset allowlist |
| `crates/hypercolor-hal/src/transport/smbus.rs` | Linux transport operations, presence helpers, locking, errors, timeout behavior |
| `crates/hypercolor-hal/src/protocol.rs` | Default response timeout |
| `crates/hypercolor-hal/Cargo.toml` | Linux dependency on `i2cdev` 0.6.2 |
| `udev/99-hypercolor.rules` | I2C permission rule and rationale |
| `packaging/modules-load/i2c-dev.conf` | Persistent loading of i2c-dev |
| `packaging/aur/PKGBUILD`, `packaging/aur/hypercolor.install` | Packaging, module loading, permission installation/refresh details |
| `nix/module.nix` | SMBus option, i2c-dev module loading and packaged udev rules |

**Source fact — Linux ABI:** additionally read UAPI headers `linux/i2c-dev.h` and `linux/i2c.h`. These are Linux ABI sources, not Hypercolor files. Their SPDX identifier is GPL-2.0+ WITH Linux-syscall-note. Only interface facts are described here; header code is not reproduced. No cached source for the `i2cdev` dependency was available in the searched local location, so its internal ioctl choices were not independently audited.

**Source fact — project constraint:** Omaneon's `docs/CLEAN-ROOM.md` and `docs/DECISIONS.md` were read. Apache-2.0 protocol study is allowed; every eventual driver must record its sources. Any later code port, as opposed to an independent implementation from these notes, must preserve the required attribution and follow Omaneon's third-party license process. Hypercolor's spec cites other projects, but their source was not opened for this research. No SignalRGB material was consulted.

## 2. Adapter selection entirely before bus transactions

### What Hypercolor actually does

**Source fact — implementation (`smbus_probe.rs`):** the Linux enumerator lists entries whose names begin with `i2c-`, sorts them, resolves each adapter's sysfs `device` link, and walks upward until it finds readable hexadecimal PCI `vendor` and `device` attributes. Missing or unresolvable PCI ancestry makes the adapter ineligible. It does not assume the immediate parent is the PCI device; a test exercises an intermediate platform-device directory.

**Source fact — implementation:** the GPU branch accepts a parent PCI vendor of **0x10DE (NVIDIA)** or **0x1002 (AMD graphics)**, irrespective of PCI device ID. It then tries GPU addresses **0x29, 0x2A, 0x67**, in that order, on every eligible adapter. It does **not** check the adapter's `name`, PCI subsystem vendor, PCI subsystem device, ASUS board branding, or NVIDIA GPU generation. No RTX 3060/GA106 PCI ID is established by this source. The spec proposes GPU PCI vendor/device/subsystem matching as integration work, but the implemented eligibility check is weaker.

**Source fact — implementation:** Hypercolor separately permits motherboard and DRAM discovery on a list of Intel/AMD chipset SMBus PCI IDs. That path includes DRAM address remapping and must not be transplanted into a GPU-only driver. GPU addresses can overlap DRAM addresses, including 0x67: the address alone does not identify the device class.

### Recommended GPU-only sysfs rules

**Recommendation:** apply all of the following before opening an adapter for protocol traffic. Enumeration itself only reads sysfs metadata. Standard Linux ABI names below describe interfaces, not checkout locations.

1. Enumerate the `i2c-dev` adapter class and resolve each adapter's `device` link. Read the adapter `name`; ascend to its nearest real PCI ancestor with `vendor`, `device`, `subsystem_vendor`, and `subsystem_device` attributes. Parse hexadecimal values without inferring identity from a bus number. Fail closed on missing, unreadable, or malformed identity data.
2. For this NVIDIA-specific target, require PCI vendor **0x10DE**, the expected GPU PCI function, and **ASUS PCI subsystem vendor 0x1043**. ASUS's PCI subsystem vendor must not be confused with its **USB** VID 0x0B05 in `types.rs`. The ASUS PCI value is conventional PCI identification knowledge, not a check implemented by the inspected Hypercolor driver; verify it against the actual card's sysfs metadata before relying on this recommendation.
3. Require a name in the supplied proprietary-driver family **`NVIDIA i2c adapter N at BDF`**, with decimal adapter index N and a PCI location corresponding to that same ancestor. The described card exposes names ending in `at 1:00.0`; PCI sysfs normally includes the zero-padded domain/function form. Normalize those representations for comparison. The pattern is supplied machine context, not a pattern implemented or documented in the Hypercolor probe.
4. Select the intended GPU by its PCI identity, not by current adapter numbers. The reported `i2c-0` through `i2c-5` are candidates only if the metadata checks pass. They may be renumbered at boot. If several eligible adapters belong to the same GPU, sysfs does not tell which one wires the ENE controller: retain a bounded candidate set and test them sequentially with the read-only signature below. Do not open a noncandidate merely because it is numbered nearby.
5. Exclude **all Intel i915 gmbus and AUX adapters**, **all I801/PCH/chipset SMBus adapters**, and any adapter whose ancestry/name is inconsistent with the target GPU. In particular the supplied **`SMBus I801 adapter at 0000:00:1f.4` is never probed or written**, even if 0x67 might answer there. Exclude unknown platform adapters and non-ASUS GPU boards by default. Supporting AMD 0x1002 later needs its own validated adapter-name/PCI rules; do not invent an AMD name pattern from these sources.
6. For the RTX 3060 task, restrict the candidate slave to **0x67**. Legacy addresses 0x29/0x2A belong to an explicitly separate compatibility path, not a reason to scan additional addresses on this card. Never scan an entire address range.

**Unresolved:** the actual GA106 PCI device ID, ASUS subsystem-device ID, and which of the six GPU adapters hosts the controller are not available from the supplied source. A future sysfs-only inspection can establish the IDs without bus transactions. Name, GPU ancestry, and ASUS branding establish a plausible wiring context, not a positive identity of the slave at 0x67.

## 3. Detection and the pre-identification write boundary

### Address families

**Source fact — spec, sections 2.4 and 6.10:**

| 7-bit slave address | Documented association | Protocol distinction |
| --- | --- | --- |
| 0x67 | RTX 30/40/50-series; AMD RX 6000+ | ENE indirect 16-bit register protocol discussed here |
| 0x29 | GTX 10-series, RTX 20-series, RX 400/500/5000 | Spec separately documents the older simple Aura GPU protocol |
| 0x2A | “Newer variants,” without a precise generation boundary | Spec also includes it in the simple GPU detection/map section |

**Recommendation:** use generation associations only to narrow candidates, never as proof of slave identity or a substitute for runtime firmware dispatch.

### The spec's read-only ENE signature gate

**Source fact — spec, section 6.8:** perform **16 SMBus Read Byte Data** operations directly at SMBus command bytes **0xA0 through 0xAF**, in ascending order. Expected responses are respectively **0x00 through 0x0F**. The spec describes this as validating the ENE register-indirection mechanism. These are 8-bit SMBus command bytes, **not** indirect registers 0x80A0 through 0x80AF. Do not add pointer writes to this test.

| Transaction number | Operation at candidate slave | Command byte | Expected returned byte | Classification |
| --- | --- | --- | --- | --- |
| 1 through 16, in increasing order | Read Byte Data | 0xA0 + j, for j = 0 through 15 | j | Read-only logical register access; no payload write |

**Recommendation:** stop that candidate immediately on the first NACK, timeout, other I/O error, or mismatched value. Do not continue through the remaining signature bytes after a mismatch. Stop before any ENE pointer or control write. Read Byte Data includes an SMBus command-selection write phase on the wire followed by a read phase; “read-only” here means no register-data write, not that every wire bit uses read direction.

### What Hypercolor's implemented GPU probe actually sends

**Source fact — implementation:** `probe_bus_address` opens a transport, and `probe_with_transport` sends only the first two commands of the protocol init sequence. It does **not** perform the 0xA0–0xAF signature, a quick transaction, a receive-byte presence test, or the Micron check. Its very first bus operation is an indirect-address **write** for the firmware read.

For an address that succeeds throughout, the actual transaction order is:

1. **Firmware: 16 iterations, k = 0 through 15.** For each k, SMBus **Write Word Data**, command **0x00**, value the byte-swap of **0x1000 + k**; wait **1 ms**; SMBus **Read Byte Data**, command **0x81**; append its one-byte response. This is **32 bus transactions**, comprising **16 pointer writes and 16 reads**. Word values proceed **0x0010, 0x0110, …, 0x0F10**. ENE addresses being read proceed **0x1000–0x100F**.
2. Parse the resulting **16 bytes** as firmware identity; look up a supported register-layout variant. If parsing fails, response status is unsuccessful, or no variant exists, reject the candidate and do not read configuration or enable direct mode.
3. **Configuration: 64 iterations, k = 0 through 63.** SMBus **Write Word Data**, command **0x00**, value byte-swap of **0x1C00 + k**; wait **1 ms**; SMBus **Read Byte Data**, command **0x81**; append its response. This is **128 bus transactions**, comprising **64 pointer writes and 64 reads**. Word values proceed **0x001C, 0x011C, …, 0x3F1C**, reading **0x1C00–0x1C3F**.
4. Parse the 64 bytes using the known variant. Reject on transport/parser error, unsuccessful response status, or **LED count zero**. Otherwise report a discovered controller. The discovery helper then closes its transport and ignores close errors. It does **not** execute the third init command that enables direct mode.

**Source fact — implementation:** there are no Read Byte, Quick, Write Byte Data, block-read, or block-write operations in that implemented successful GPU discovery sequence. Its total is **160 bus transactions**, **80 actual writes** plus **80 reads**, and **80 explicit 1 ms waits**. Opening a transport/selecting a slave is not itself an SMBus identity transaction.

**Source fact — implementation:** when the full `AuraSmBusProtocol` init sequence is executed by an output backend, it requests the same firmware read, the same config read, and then direct-mode enable. Do not blindly execute all three commands before validating the first two responses. The command list itself is not a safety gate.

### Firmware acceptance and Micron ambiguity

**Source fact — implementation:** firmware decoding stops at the first NUL, removes bytes other than ASCII letters/digits, hyphen, underscore, period, or space, then trims whitespace. Empty normalized identities fail. Dispatch is an exact match against the known strings in section 4, after this normalization. A test deliberately accepts a noisy non-UTF-8 response that normalizes to a known string. Therefore Hypercolor's “exact match” is not an exact match of the original bytes. A known prefix alone is insufficient. Names in the GPU table occupy 15 ASCII bytes, normally leaving one byte for NUL in the 16-byte read.

**Recommendation:** retain the original 16-byte response and use stricter, explicit parsing for safety-critical identification: accept an exact known GPU identity with permitted NUL/space padding, reject other bytes instead of deleting noise, and reject an unknown suffix. An unknown `AUMA0-E6K5-xxxx` member is unsupported, even if its family prefix looks familiar. Do not try a guessed layout.

**Source fact — spec:** the register map names **0x1030–0x103F** as a 16-byte manufacturer/Micron-check string, to reject values beginning with **`Micron`**. However section 6.8 says to check whether the “name” starts with Micron after reading the device name at 0x1000, without explicitly scheduling a separate 0x1030 read. This is an ambiguity in the spec, not two established interchangeable locations. The implementation reads neither manufacturer string nor explicit Micron test; a firmware string beginning with Micron simply has no supported variant.

**Recommendation:** reject a Micron-prefixed identity at 0x1000 immediately. If adding the spec's dedicated manufacturer check after successful known-GPU firmware identification and before config, read **16 bytes at 0x1030–0x103F** by the same indirect pairs: command 0x00 Write Word Data values **0x3010 through 0x3F10**, 1 ms wait, then command 0x81 Read Byte Data. That adds **16 pointer writes + 16 reads**. Reject Micron, a failed read, or an invalid response; do not use a non-Micron string as positive identification. This extra step is not required by Hypercolor's implemented probe and is not demonstrated by its tests.

### What “never write before positively identified” means here

**Derived:** every firmware-byte read requires changing the slave's pointer. On a genuine ENE controller, command 0x00 with a swapped word only selects an internal address; it does not write a color/effect byte or save flash. The minimum successful firmware read nevertheless needs **16 actual Write Word Data transactions**. A delay does not change their classification into reads. There is no demonstrated read-only shortcut that returns all 16 firmware bytes without setting the pointer.

**Derived:** on an unknown slave, those same bytes could be real control/data writes. ASUS PCI ancestry, a 0x67 ACK, a successful Quick, or a single matching signature byte does not prove they are harmless. Hypercolor's implemented first-pointer-write probe does not satisfy a literal ban on writes before identification.

**Recommendation:** separate identity gates explicitly:

1. Before any pointer writes, require the narrowed sysfs/PCI context **and all 16 read-only signature bytes**. This is the strongest protocol-specific read-only ENE identification described by the supplied source.
2. A policy must explicitly determine whether that complete signature on an allowed GPU bus is sufficient **positive ENE identification** to authorize pointer-only reads of firmware. The source says the signature validates indirection; it does not prove a unique ASUS firmware or establish absolute safety against every unrelated slave.
3. Only after that prerequisite is satisfied may a bounded identity-read operation write **command 0x00 only**, with addresses restricted to **0x1000–0x100F**. No data port 0x01, block port 0x03, direct enable, apply, save, or remapping is authorized at this stage.
4. After an exact supported GPU firmware is obtained, the controller is identified for its specific layout. Configuration and optional manufacturer reads still use pointer writes, but all functional writes remain disabled until valid configuration is available.

**Unresolved / implementation blocker under the strictest interpretation:** if Omaneon's policy requires the firmware string itself before *any* SMBus payload write, the supplied protocol cannot bootstrap that requirement. Do not silently exempt pointer writes or claim a PCI vendor check resolves it. The driver must remain inactive until the complete read-only signature is accepted as sufficient protocol identification, or other trusted evidence establishes the exact slave. This research does not grant a safety-policy exception.

### Legacy simple GPU probe: separate protocol

**Source fact — spec:** at 0x29 or 0x2A, the simple GPU identity sequence is **Read Byte Data command 0x20 → 0x15**, then **Read Byte Data command 0x21 → 0x89**. Combined in big-endian order, that is **0x1589**. Both are read-only logical accesses. Stop on error or either mismatch; there is no ENE pointer step.

**Source fact — implementation/tests:** `AURA_GPU_MAGIC` and a helper assembling the two bytes exist and are tested, but the inspected discovery path does not use them. It attempts the ENE firmware/config sequence even at its 0x29/0x2A GPU candidates. No separate working simple-GPU driver is established by these files.

**Recommendation:** do not send ENE pointer writes to a controller identified only by legacy magic. The legacy map is **red 0x04, green 0x05, blue 0x06, mode 0x07, sync 0x0C, apply 0x0E (value 0x01)**, one zone, ordinary RGB order. Its modes 0–4 are off/static/breathing/flash/spectrum. The spec does not fully establish a safe streaming/shutdown sequence for that map; it is outside this RTX 3060 driver.

## 4. Register addressing, firmware layouts, configuration and modes

### Indirect port mechanics

**Source fact — implementation and spec:** there are two address spaces: an **8-bit SMBus command** and a **16-bit ENE register address**. Do not substitute one for the other.

| Purpose | First physical transaction | Delay | Second physical transaction |
| --- | --- | --- | --- |
| Read ENE byte at X | Write Word Data, command 0x00, byte-swap(X) | 1 ms | Read Byte Data, command 0x81 |
| Write ENE byte at X | Write Word Data, command 0x00, byte-swap(X) | 1 ms | Write Byte Data, command 0x01, desired byte |
| Write up to three bytes at X | Write Word Data, command 0x00, byte-swap(X) | 1 ms | SMBus Write Block Data, command 0x03, length 1–3, payload |

**Source fact — ordinary SMBus semantics / derived byte order:** Write Word Data transmits its 16-bit value low byte first. Swapping the logical ENE address therefore puts the **ENE high address byte first on the wire**. For X = 0x8100, the host word is 0x0081, and the command/data bytes are **00 81 00**. For X = 0x1001, the host word is 0x0110, command/data **00 10 01**. For X = 0x8020, host word **0x2080**, command/data **00 80 20**. Swap the address once, not twice; color bytes are not 16-bit values and are not byte-swapped.

### GPU variant dispatch table

**Source fact — spec section 2.5 and implementation `lookup_ene_firmware_variant`:** all GPU rows below use **RBG** colors, have **no per-frame apply register**, and do **not** advertise mode 14. Offsets are zero-based within the 64-byte configuration table starting at 0x1C00.

| Exact firmware string | Spec classification/example | Direct base | Effect base | Channel-list offset | LED-count offset | Frame latch |
| --- | --- | --- | --- | --- | --- | --- |
| AUMA0-E6K5-0107 | GPU V2, unspecified GPU cards | 0x8100 | 0x8160 | 0x1B | 0x03 | None |
| AUMA0-E6K5-0008 | GPU V2 hybrid; Strix RTX 4070 Super | 0x8100 | 0x8160 | **0x13** | 0x03 | None |
| AUMA0-E6K5-1107 | GPU V2; TUF RTX 4070 Ti | 0x8100 | 0x8160 | 0x1B | 0x03 | None |
| AUMA0-E6K5-1110 | GPU V3; RTX 4080+ | 0x8100 | 0x8160 | 0x1B | 0x03 | None |
| AUMA0-E6K5-1111 | GPU V4; RTX 4090 | 0x8100 | 0x8160 | 0x1B | 0x03 | None |
| AUMA0-E6K5-1113 | GPU V5; RTX 5080 | 0x8100 | 0x8160 | 0x1B | 0x03 | None |

**Derived:** **AUMA0-E6K5-0107** is the most plausible listed row for an RTX 3060-era ENE GPU, because it is the generic GPU V2 row and the other named examples are newer. This is **not a confirmed RTX 3060 mapping**. Choose the row from the **actual full 16-byte firmware read**, never from generation, PCI device ID, or slave address. In particular, do not overlook the 0008 hybrid's different channel-list offset.

**Source fact — implementation:** the same helper also accepts non-GPU firmware. For completeness, these are the additional layouts; they are **not automatic GPU authorization**:

| Firmware | Spec family | Direct/effect bases | Channel/count offsets | Frame apply / mode 14 |
| --- | --- | --- | --- | --- |
| LED-0116; AUMA0-E8K4-0101 | Motherboard V1 | 0x8000 / 0x8010 | 0x13 / 0x02 | None / no |
| AUMA0-E6K5-0104; AUMA0-E6K5-0105; AUMA0-E6K5-0106 | Motherboard V2 | 0x8100 / 0x8160 | 0x1B / 0x02 | None / no |
| DIMM_LED-0102 | DRAM V1 | 0x8000 / 0x8010 | 0x13 / 0x02 | 0x802F / no |
| AUDA0-E6K5-0101 | DRAM V2 | 0x8100 / 0x8160 | 0x13 / 0x02 | 0x802F / only if channel 0x0E present |

**Recommendation:** an unexpected motherboard or DIMM firmware on a GPU candidate is a reject-and-report condition. The common parser's ability to recognize it should not expand the GPU driver's scope.

### Registers relevant to the GPU path

**Source fact — spec unless noted:**

| ENE register/range | Meaning | Semantics and limits |
| --- | --- | --- |
| 0x1000–0x100F | Firmware/device name | 16 bytes, ASCII identity |
| 0x1030–0x103F | Manufacturer/Micron check | 16 bytes; spec-only check, ambiguity described above |
| 0x1C00–0x1C3F | Configuration | 64 bytes |
| 0x8100 onward | V2+ direct-color bank | Spec describes 30 bytes, ten RBG LED triplets |
| 0x8160 onward | V2+ hardware-effect color bank | Spec describes 30 bytes, ten RBG LED triplets; untouched by direct-frame encoder |
| 0x8000 / 0x8010 | V1 direct/effect banks | Spec describes 15 bytes each, five triplets; not the GPU rows above |
| 0x8020 | Direct enable | Write 0x01 to enable; disabling semantics are not implemented/tested in the source |
| 0x8021 | Hardware-effect mode | Separate from direct enable; mode IDs below |
| 0x8022 | Hardware-effect speed | 0 fastest, 1 fast, 2 normal, 3 slow, 4 slowest |
| 0x8023 | Hardware-effect direction | 0 forward, 1 reverse |
| 0x80A0 | Apply/save | **0x01 transient apply**, **0xAA persistent save to nonvolatile storage** |
| 0x802F | DRAM frame latch | Write 0x01 only for the DRAM layouts that require it; **not a GPU frame commit** |
| 0x80F8 / 0x80F9 | DRAM slot/address remapping | Out of scope; never write these in the GPU driver |

**Source fact — implementation:** steady GPU frames use only the direct-color bank, without 0x80A0 or 0x802F. Init enables 0x8020 with value 0x01 without a following apply. Mode, speed, direction, persistent save, and brightness setters are not provided by this SMBus protocol implementation. Its capabilities explicitly say **supports_brightness = false**. No separate ENE GPU brightness register is identified in the supplied sources.

**Recommendation:** if the app needs brightness, scale RGB channels before transmission rather than writing an invented hardware register. Do not alter effect speed/mode or save anything for normal direct output.

### LED count and zone metadata

**Source fact — implementation:** after reading all 64 config bytes and resolving the variant, the parser takes **one unsigned byte** at `led_count_offset`. For every GPU row above this is config byte **0x03**, ENE address **0x1C03**. It reports that byte as the total LED count; discovery rejects zero. The implemented zone model is **one strip named “Lighting” containing that many LEDs**. It does not decode physical GPU zone names or the channel list into multiple segments.

**Source fact — spec:** the channel-ID list starts at config offset **0x1B** (ENE **0x1C1B**) on ordinary GPU rows, or **0x13** (ENE **0x1C13**) on the 0008 hybrid. The spec does not fully specify a GPU channel-list length, terminator, grouping algorithm, per-zone LED counts, or physical spatial positions. The implementation only searches the suffix from the channel offset for 0x0E when checking DRAM mode 14; GPU rows are never eligible for that feature.

The spec's channel-name vocabulary is:

| ID | Name | ID | Name |
| --- | --- | --- | --- |
| 0x05 | DRAM 2 | 0x0E | DRAM 3 |
| 0x82 | Center Start | 0x83 | Center |
| 0x84 | Audio | 0x85 | Back I/O |
| 0x86 | RGB Header 1 | 0x87 | RGB Header 2 |
| 0x88 | Backplate | 0x8A | DRAM |
| 0x8B | PCIe | 0x91 | RGB Header 3 |
| 0x95 | QLED | 0x98 | Power/Reset |
| 0x99 | Chipset Top | 0x9A | Chipset Middle |
| 0x9B | Chipset Bottom | 0x9C | Chipset Bottom 2 |
| 0xA0 | I/O Shield | 0xA2 | M.2 Cover |
| 0xA3 | M.2 Cover 2 | — | — |

**Recommendation:** initially expose the implemented single Lighting segment, preserving raw configuration for later interpretation. Do not assume all vocabulary entries can appear on a GPU or that a channel ID denotes an independently addressable strip. Do not confuse a “Backplate” identifier with proof of a particular ASUS card layout.

**Derived / recommendation:** Hypercolor accepts any nonzero count byte and its encoder iterates the caller's frame length, without clamping it to that count. That is too weak as a safety boundary. Validate frame length against the established count and restrict writes to the documented direct bank. The GPU bank documented here is **ten LEDs / 30 bytes**, so counts above ten require new evidence; reject them for this limited implementation rather than spilling toward other registers. Reject zero, all-0xFF/implausible configuration, truncated responses, or incompatible offsets. Do not substitute an arbitrary default LED count. A ten-LED cap is a conservative bound from this spec, not a claim that all future ENE GPUs have at most ten LEDs.

### Hardware-effect IDs

**Source fact — spec:** mode register 0x8021 uses the following ENE table, not USB's 0xFF direct-mode command:

| ID | Effect | Speed | Direction |
| --- | --- | --- | --- |
| 0 | Off | No | No |
| 1 | Static | No | No |
| 2 | Breathing | Yes | No |
| 3 | Flashing | Yes | No |
| 4 | Spectrum Cycle | Yes | No |
| 5 | Rainbow | Yes | Yes |
| 6 | Spectrum Breathing | Yes | No |
| 7 | Chase Fade | Yes | Yes |
| 8 | Spectrum Chase Fade | Yes | Yes |
| 9 | Chase | Yes | Yes |
| 10 | Spectrum Chase | Yes | Yes |
| 11 | Spectrum Wave | Yes | Yes |
| 12 | Chase Rainbow Pulse | Yes | Yes |
| 13 | Random Flicker | Yes | No |
| 14 | Double Fade | Yes | No; DRAM-only, not GPU |

**Recommendation:** documenting these mode IDs does not authorize changing the device's saved effect. Preserve its effect bank and mode registers during a direct-output session.

## 5. Direct-color frame procedure, delays and cost

### Exact full-frame sequence

**Source fact — implementation:** after successful identification/configuration and direct enable, an N-LED GPU frame is sent in increasing LED-index order. For each LED index i from 0 through N−1:

1. Compute ENE address **direct_base + 3i**. For the GPU rows, direct_base = **0x8100**.
2. Issue **SMBus Write Word Data**, command **0x00**, word **byte-swap(0x8100 + 3i)**. This is an actual pointer write.
3. Wait **1 ms**.
4. Issue **SMBus Write Block Data**, command **0x03**, **length 3**, payload **red, blue, green** for LED i. This is an actual color-data write.
5. Continue with the next LED's pointer write. After the last LED, the GPU frame has **no apply/latch transaction**.

**Source fact — implementation:** color components are eight-bit values. RGB [0x12, 0x34, 0x56] is transmitted **12 56 34**. Subsequent LEDs use consecutive triplets. No USB HID header, USB commit flag, USB chunk size, effect-color write, speed write, or flash save belongs in this sequence.

**Source fact — ordinary SMBus semantics:** SMBus Block Write includes a **count byte** on the wire. For one full LED, after the slave write address the command/payload bytes are **03 03 R B G**: command 0x03, count 3, then three color bytes. This is **not** an I2C-block write with the count omitted. The count belongs in the SMBus block buffer length field, not in the RGB payload supplied to a helper that already adds the count.

**Source fact — implementation/tests:** **ENE's block payload limit is three bytes**, although Linux's general SMBus block maximum is **32 bytes**. Generic block helper input is divided into chunks of at most three, each with its own pointer write and 1 ms wait; a remainder chunk of one or two bytes is supported. Complete frames have exactly one three-byte block per LED. Do not coalesce ten LEDs into one 30-byte block merely because the adapter supports 32 bytes.

### Worked two-LED frame, once direct mode is enabled

**Derived from the encoder and SMBus word order:**

| Order | Physical SMBus transaction or local wait | Meaning |
| --- | --- | --- |
| 1 | Write Word Data, command 0x00, host word 0x0081; data bytes 81 00 | Pointer = 0x8100 |
| 2 | Wait 1 ms | Local delay, no bus transaction |
| 3 | Write Block Data, command 0x03, length 3, payload 10 30 20 | LED 0 logical RGB = 10 20 30 |
| 4 | Write Word Data, command 0x00, host word 0x0381; data bytes 81 03 | Pointer = 0x8103 |
| 5 | Wait 1 ms | Local delay |
| 6 | Write Block Data, command 0x03, length 3, payload AA CC BB | LED 1 logical RGB = AA BB CC |

All four physical transactions target the same selected **7-bit 0x67** slave. Do not pass shifted 0xCE/0xCF to the slave-selection ioctl. Those are on-wire address bytes, not userspace slave numbers.

### Timing: implemented delays versus specification wording

**Source fact — implementation/tests:** there is one explicit 1 ms wait **between each pointer write and its data operation**. There is no explicit extra wait after the data operation before the next pointer, and the command-level response/post delays are zero. A GPU frame has N such waits. A firmware-plus-config-plus-direct-enable init has **81 waits**, as tested. The protocol advertises **60 FPS** and a **16 ms frame interval**; that is a software target, not a measured guarantee on the proprietary NVIDIA adapters.

**Source fact — spec:** section 6.11 more broadly says **1 ms between SMBus operations** and **1 ms between ENE block writes**. Its frame diagram also says to wait **1 ms for recovery after a frame**. Those stronger spacings are not all emitted by the implementation. The **30 ms per-byte delay** elsewhere in that table concerns DRAM hub free-bus reads and is not part of this GPU sequence.

**Recommendation:** preserve the proven pointer-to-data delay. Record explicitly whether hardware validation also requires the broader inter-operation or frame-end spacing; do not silently claim the implementation has it. If adopting the stricter spec spacing for first hardware validation, document that as a separate timing policy with its actual cost. Never overlap a pointer/data pair to hide its delay. No source establishes a mandatory long GPU startup, mode-switch, or shutdown delay beyond these general timings.

### Physical transaction counts and frame budget

**Derived:** a full steady GPU frame costs **2N physical SMBus transactions**, **N explicit milliseconds** in Hypercolor's implementation, and 3N color bytes. One logical Hypercolor command/batch is **not one bus transaction**. Approximate wall time is **N ms + ioctl/wire/scheduler overhead**, plus any chosen additional spacing and bus contention. Mode enable adds **two transactions + 1 ms**, once at session initialization, not once per GPU frame.

| LEDs changed | Physical transactions | Implemented explicit wait total |
| --- | --- | --- |
| 1 | 2 | 1 ms |
| 5 | 10 | 5 ms |
| 10 | 20 | 10 ms |

**Derived:** with the stricter policy of a 1 ms wait after every physical operation, the delay budget approaches **2N ms** per full frame. A ten-LED frame would then already consume about 20 ms before overhead. At the implemented N-ms policy, ten LEDs leave roughly 6 ms in a 16-ms interval for overhead/contention. Neither calculation proves 60 FPS is attainable. Choose output pacing from measured transaction latency and DDC coexistence, not from the declared capability alone; retain the desired ceiling when headroom permits.

**Source fact — implementation/tests:** frames can send only changed LEDs relative to the last **confirmed successfully written** frame. M changed LEDs cost **2M transactions + M one-ms waits**; unchanged frames can cost zero. Failed, unreported, or superseded frames invalidate the baseline. Init and changed frame length also force a full rewrite. A full refresh is forced after **60 encoded-frame intervals** since the previous full write. Without write-completion confirmation, every nonempty frame is effectively a full write. DRAM additionally reasserts direct mode and latches on relevant frames, but the GPU layouts do not do either automatically.

**Recommendation:** begin with full frames; delta updates are optional and must be confirmed only after the entire batch succeeds. On a partial failure, no visual atomicity or rollback is guaranteed: some LEDs may already have changed. Do not count a staged frame as displayed or retry only its last data write.

## 6. Entering direct mode, restoration and flash

### Entering

**Source fact — implementation:** the third init command writes **0x01 to ENE register 0x8020**:

1. SMBus **Write Word Data**, command **0x00**, word **0x2080** (wire address bytes 80 20).
2. Wait **1 ms**.
3. SMBus **Write Byte Data**, command **0x01**, value **0x01**.

It does not overwrite 0x8021, 0x8022, 0x8023, or the effect-color bank and does not write 0x80A0 afterward. GPU frames do not periodically reassert direct mode; a reset or another tool changing mode may therefore need a fresh initialization, rather than only a color refresh.

### Leaving and returning to the card's effect: evidence limit

**Source fact — implementation:** **`shutdown_sequence()` is empty.** Hypercolor provides no ENE GPU exit-direct, restore-previous-effect, restore-from-flash, or watchdog protocol in the inspected implementation. Closing the file descriptor is not shown to change controller mode. The spec documents enabling direct mode with 1, and transient/persistent apply values, but does not supply a complete tested GPU shutdown sequence or a read-from-flash command.

**Derived:** because direct output changes a separate color bank and leaves effect mode/colors untouched, disabling its override is a plausible way to expose the pre-existing hardware effect. It is not proof that disabling reloads nonvolatile state, or that a power cycle and a disable operation are equivalent.

**Recommendation — unverified restore candidate, not established protocol:** after exact identity/config validation and **before entering direct mode**, read/snapshot the original **0x8020**, plus **0x8021–0x8023** if restoration diagnostics need them. Each byte requires the pointer-write/read pair above. If the initial direct value is already 1 or is an unfamiliar value, do not assume the card is showing its stored effect; reject takeover by default until ownership is understood. Preserve the effect bank by never changing it. For the ordinary initial-direct-disabled case, validate this candidate shutdown on the actual firmware before shipping a claim of restoration:

1. Stop scheduling frames and wait until all in-flight SMBus work has actually ended.
2. Write the original disabled value (plausibly **0x00**) back to **0x8020**, using command 0x00 / word **0x2080**, wait 1 ms, then command 0x01 / that byte. This costs **two transactions**, but **0x00 disabling is an inference**, not implemented/tested behavior in the supplied source.
3. Determine whether it resumes the pre-session effect immediately. If the firmware requires a transient state apply, the documented apply operation is command 0x00 / word **0xA080**, wait 1 ms, then Write Byte Data command 0x01 / **0x01**. This is a **separate unverified shutdown candidate**, adding two transactions. Do not insert it blindly or treat it as a demonstrated requirement.
4. Verify the hardware effect resumes and its saved behavior remains unchanged across an independently authorized power-cycle check. Do not replace a failed restore with an invented reset, forced static color, arbitrary effect, or flash save.

**Recommendation:** once the correct disable/apply behavior is validated, restore the original direct state on normal shutdown and recoverable startup failure after takeover. Limit any best-effort restore to the same still-valid device session; do not send stale restoration writes to a bus that was removed/rebound. A failure must be reported without claiming the card was restored. Process death cannot be assumed to run shutdown, and no crash-resilient automatic restoration mechanism is evidenced here.

### Persistent state

**Source fact — spec:** writing **0xAA to 0x80A0** saves to nonvolatile storage; writing **0x01 to 0x80A0** is transient. Normal init and direct frames do neither persistent saves nor effect-bank writes. No erase, flash-unlock, or reload-from-flash command is established by the inspected sources.

**Recommendation:** do not expose persistent save in the initial GPU plugin. Forbid the specific persistent-save operation **0x80A0 = 0xAA**. A color component equal to 0xAA in the direct bank is ordinary color data, not itself a save. Do not use “save” as a commit operation, and do not repeatedly apply at 0x80A0 in steady frames.

## 7. Errors, serialization, coexistence and explicit prohibitions

### Source error behavior

**Source fact — implementation:** the Linux transport executes the operation list sequentially and stops at the **first operation error**, propagating it. Prior operations are not rolled back. Permission errors map to `PermissionDenied`, missing resources to `NotFound`, and other Linux errors—including ordinary NACK/timeout failures—to generic `IoError` with bus/address context. It has **no explicit retry/backoff loop** in the inspected Linux operation executor or GPU probe.

**Source fact — implementation:** the generic protocol timeout defaults to **one second**, but Linux SMBus `send_receive` **ignores its timeout argument** and performs blocking kernel transfers on a blocking worker. Thus it does not enforce a one-second batch deadline. The standalone `receive` method reports Timeout because SMBus reads are encoded operations rather than unsolicited receives. Kernel/adapter timeout behavior remains relevant; no ioctl timeout/retry tuning is shown in this transport. Do not confuse the immediate Timeout from standalone receive with real bus-timeout handling.

**Source fact — implementation:** firmware/config open, transfer, or parse failures cause that candidate to be skipped, with trace-level diagnostics; the enumerator can continue to another candidate. A bad root-directory enumeration is a top-level error. Presence helpers swallow probe errors into false at their call sites, but they are not used in GPU firmware detection.

### Locking actually present

**Source fact — implementation (`transport/smbus.rs`):**

- Each transport serializes its own operations with an async lock and protects the native I2C handle with a mutex.
- A process-wide arbiter is shared by bus-path string. Discovery/register-read batches claim the **entire bus**. On Linux, connected-device write-only batches can instead claim the bus shared plus an **exclusive lock for their slave address**, allowing different addresses to interleave while preserving each ENE pointer/data sequence.
- Claims include the delays and live in the blocking worker. Cancelling its async waiter does not release ownership while physical I/O is still running. Close marks the transport closed and acquires a whole-bus claim to wait out active claimed work.

**Derived:** these locks protect cooperating operations **inside Hypercolor**. They do not lock out a separate process, NVIDIA kernel traffic, another RGB tool, or another independently numbered adapter aliasing the same physical wires. The kernel serializes individual transfers; it does not make a user-space pointer-write / wait / data transaction pair globally atomic. Never release Omaneon's same-slave ownership between the two operations or while waiting.

### Shared GPU DDC hazards

**Supplied context / derived:** GPU adapters also service displays. The task specifically identifies **EDID/DDC at 0x50** and **DDC/CI at 0x37**, and the proprietary NVIDIA driver may issue its own traffic. These device-address hazards and NVIDIA-specific coexistence behavior are **not discussed or tested** in the inspected ASUS files. They are operating constraints, not new conclusions from a hardware probe.

**Derived:** traffic at a different slave normally does not change the ENE slave's internal pointer, but it can consume bus time, cause contention/latency, or expose adapter/driver limitations. An in-process lighting lock cannot suppress that kernel traffic. Different logical NVIDIA adapters may or may not represent independent wires; the source does not establish this topology.

**Recommendation:** use bounded per-GPU candidate probing, never concurrent probes across its six adapters. Treat duplicate responders as ambiguous until physical-controller uniqueness is established; do not stream twice to a likely aliased controller. Stop other RGB programs before manual validation: SignalRGB, OpenRGB and Hypercolor must not drive the device concurrently. A process-ownership convention can coordinate Omaneon instances but is no guarantee against arbitrary software.

### Explicit do-not rules

**Recommendation:**

1. **Never probe or write the I801/PCH motherboard SMBus, RAM SPD, i915 gmbus, or i915 AUX through this driver.** Do not reuse Hypercolor's motherboard/DRAM scanner, address pool or remapping code.
2. **Never perform a blanket address scan, quick-write scan, general call, arbitrary raw-I2C transaction, or an identity-guessing control write.** Do not touch 0x50, 0x37, hub 0x77, or any slave beyond the selected GPU candidate.
3. **Never issue pointer writes before the documented positive-identification prerequisite is resolved.** A Quick ACK, vendor name, bus name or address is insufficient by itself.
4. **Never enable direct mode on an unknown/noisy firmware, unsupported layout, bad config or unvalidated count.** Do not turn unknown suffixes into known variants by filtering bytes.
5. **Never use `I2C_SLAVE_FORCE` to override a bound kernel client.** A busy address is a reason to stop, not a reason to seize it. Never run the daemon as root to evade permission errors.
6. **Never send a data-port write if its pointer operation failed.** Do not retry a lone data transfer with an uncertain pointer. On retry, if explicitly allowed, restart the entire pair under the same lock; keep retry count bounded and do not retry detection mismatches as though they were ordinary NACKs.
7. **Never write more than three color bytes per ENE block, outside the validated direct bank, beyond the discovered/validated LED count, or across a 16-bit address overflow.** Check the end of each range, not only its first address. Do not trust caller frame length as authorization.
8. **Never save to flash, program remapping registers, invent brightness registers, use the DRAM latch on a GPU, or use legacy simple-GPU/USB packets on ENE.**
9. **Never continue streaming after repeated I/O errors, loss of identity, removal, or resume/rebind uncertainty.** Invalidate the color baseline, stop, and re-enumerate/re-identify before restoring write authority. Do not hammer other adapters as an automatic recovery strategy.
10. **Never claim restoration or timeout enforcement that the implementation cannot verify.** Do not release locks on cancellation before blocking work actually terminates, or continue issuing writes after a deadline without control of the worker.

**Recommendation:** handle one frame failure as potentially partial output: mark all shown colors unknown, stop or schedule a bounded full-frame recovery only while session identity remains valid. Maintain clear diagnostics for permission denial, incompatible adapter functions, rejected signature, unknown firmware, invalid config, NACK, and timeout. Any retry policy beyond immediate abort is an Omaneon design choice; it is not inherited from this Hypercolor implementation.

## 8. Linux i2c-dev access mechanics and permissions

**Source fact — implementation:** Hypercolor uses the `i2cdev` Rust crate's `LinuxI2CDevice` on Linux and the helpers corresponding to Write Word Data, Write Byte Data, Read Byte Data and SMBus Write Block Data. The protocol's serialized operation-list bytes are internal transport framing, **not bytes to dump directly onto the I2C bus**. Windows PawnIO support exists but is not relevant to the Linux transport.

### Ioctls and operation sizes

**Source fact — Linux ABI / recommendation:** an independent transport should open only the already-eligible **i2c-dev character node `i2c-N`** with read/write access, select the **7-bit** slave using **`I2C_SLAVE` (0x0703)**, and query **`I2C_FUNCS` (0x0705)** before any SMBus protocol traffic. Both ioctls are local adapter/file setup, not a slave identity exchange. Function query takes a pointer to an unsigned-long mask; slave selection takes the address value. Checking functions before slave selection is also valid. Fail on errors instead of falling back to a broader access method.

**Source fact — Linux ABI:** execute SMBus requests via **`I2C_SMBUS` (0x0720)** with the direction, command byte, size selector, and SMBus data union. Required sizes and fields are:

| Operation | Direction | Size selector | Command / data |
| --- | --- | --- | --- |
| Write Word Data pointer | WRITE = 0 | `I2C_SMBUS_WORD_DATA` = 3 | command 0x00; union word = swapped ENE address |
| Read Byte Data | READ = 1 | `I2C_SMBUS_BYTE_DATA` = 2 | command 0x81, or signature 0xA0–0xAF; returned union byte |
| Write Byte Data | WRITE = 0 | `I2C_SMBUS_BYTE_DATA` = 2 | command 0x01; union byte = selected register's value |
| SMBus Write Block Data | WRITE = 0 | `I2C_SMBUS_BLOCK_DATA` = 5 | command 0x03; block[0] = length 1–3, followed by payload |

**Source fact — Linux ABI:** the kernel SMBus union reserves 32 bytes of payload plus length/compatibility space; allocate the ABI structure correctly even though this controller only uses three payload bytes. `I2C_SMBUS_I2C_BLOCK_DATA` = 8 has different wire semantics and is not a drop-in replacement for size 5. No SMBus block read or read-word operation is required by the ENE path described here.

**Source fact — implementation, optional presence helpers:** the transport has a generic presence routine that tries **Quick write**, then on failure **Read Byte** (receive byte, no register command), then on failure **Read Byte Data command 0x00**. It returns on the first success. It also has a Quick-only helper. These are used by DRAM/hub discovery, **not the implemented GPU firmware probe** and **not recommended additions** to it. In ABI terms Quick uses size **0**, WRITE direction and no payload; Read Byte uses size **1**, READ direction with returned byte. ACK only establishes presence, not ENE identity.

**Source fact — Linux ABI:** `I2C_PEC` = 0x0708 controls packet error checking; no ENE PEC requirement is established, so leave PEC disabled. Ten-bit addressing is not used. `I2C_RDWR` is not required by this SMBus-helper path. `I2C_RETRIES` = 0x0701 and `I2C_TIMEOUT` = 0x0702 exist; timeout units are **10 ms**. Hypercolor does not tune them here. Treat such adapter settings as potentially affecting other clients, not a safe universal fix for a slow bus.

### Required functionality mask

**Source fact — Linux ABI / derived requirements:** for complete ENE GPU detection, direct mode and frames, require the adapter to advertise these **direction-specific** operations:

| Function bit | Value | Needed for |
| --- | --- | --- |
| `I2C_FUNC_SMBUS_READ_BYTE_DATA` | 0x00080000 | Signature and indirect byte reads |
| `I2C_FUNC_SMBUS_WRITE_WORD_DATA` | 0x00400000 | ENE pointer setting |
| `I2C_FUNC_SMBUS_WRITE_BYTE_DATA` | 0x00100000 | Direct enable and any validated restore/apply |
| `I2C_FUNC_SMBUS_WRITE_BLOCK_DATA` | 0x02000000 | Counted three-byte color blocks |

**Derived:** the combined required mask is **0x02580000**. The read-only signature gate alone needs only Read Byte Data, but lack of the full mask means this driver cannot complete its operating sequence and should stop before takeover. `I2C_FUNC_I2C` by itself is not the precise contract for this implementation; query the actual SMBus capabilities, including kernel-emulated ones if advertised. Do not assume the proprietary NVIDIA adapters expose every operation simply because i2c-dev nodes exist.

**Source fact — Linux ABI:** Quick, if used in a separate authorized path, additionally needs **`I2C_FUNC_SMBUS_QUICK` = 0x00010000**; Receive Byte needs **`I2C_FUNC_SMBUS_READ_BYTE` = 0x00020000**. Neither is required for the recommended ENE GPU sequence. No requirement for generic SMBus read-block, read-word, PEC, or ten-bit support follows from these notes.

**Source fact — implementation limit:** the inspected Hypercolor transport does not explicitly query/check this functionality mask itself. Its dependency may perform internal setup, but that source was not audited here. The explicit mask check above is a recommendation for Omaneon's transport, not proof of an existing Hypercolor guard.

### Permission delivery

**Source fact — Hypercolor packaging:** its generic I2C udev rule matches subsystem **i2c-dev** and kernel name **i2c-[0-9]***, grants **mode 0660**, fallback group **users**, and tag **uaccess**. The rules explain that adapter nodes represent host controllers, not individual vendor-scoped endpoints. The Nix module installs the package's rules and loads i2c-dev when its SMBus option is enabled. A module-load configuration names **i2c-dev**; AUR packaging installs it and the udev files. The AUR post-install script reloads rules and triggers HID/USB, but does **not explicitly trigger existing i2c-dev nodes**, so immediate access on an already-present adapter is not guaranteed by that script.

**Source fact — spec:** Linux prerequisites mention i2c-dev, optional i2c-tools, chipset drivers i2c-i801/i2c-piix4, and generic root-or-udev access. The chipset drivers concern chipset buses; they are **not a reason to select I801 for a GPU**, whose adapter is supplied by the NVIDIA driver. Omaneon's binding policy explicitly rules out running its daemon as root.

**Recommendation:** ship an appropriate device-node permission rule/group for the intended GPU adapter, run the daemon unprivileged, and verify actual read/write access for its user service. A dedicated hardware-access group or correctly delivered session ACL is preferable to world-writable nodes. The specific fallback group is packaging policy, not an ENE requirement. Do not assume membership in a group named `i2c` unless the chosen rule uses it.

**Derived / recommendation:** udev permission is adapter-wide and cannot restrict SMBus writes to 0x67. Even a narrowly scoped GPU-adapter rule grants potential access to its display/DDC slaves. Keep the plugin/transport address and operation guards regardless of filesystem permissions. Ensure any uaccess rule is processed early enough for logind ACL application and test access after device events; Hypercolor's SMBus rule lives in a late-numbered file, so the tag alone is not proof of a usable ACL. Permission changes belong to installation/setup, not automatic privilege escalation in the daemon.

## 9. Minimal safe operating sequence

This sequence is a **recommendation**, conditional on resolving the identification-policy and restore-behavior questions above. It is not a claim that the supplied implementation already guarantees the complete lifecycle.

1. **Select without bus access.** Read only sysfs adapter names and nearest parent PCI IDs, including ASUS subsystem vendor and intended GPU function. Exclude chipset and Intel display adapters. Retain only the bounded NVIDIA GPU candidate set; choose only 0x67 for this target. Arrange exclusive RGB-tool ownership before authorized manual testing.
2. **Prepare transport.** Open only a selected i2c-dev node, query required functions, select 7-bit 0x67 without FORCE, and acquire the relevant bus/slave serialization. Abort on permission/capability/busy errors. Do not send a Quick or a scan.
3. **Identify ENE read-only.** Read command bytes 0xA0–0xAF in order; require 00–0F. Abort this candidate at the first failure. Candidate enumeration may then move sequentially to another metadata-eligible adapter without widening the address set.
4. **Resolve write authority, then identify firmware.** Only if the complete signature is an accepted positive protocol identification, perform the 16 bounded pointer/read pairs for 0x1000–0x100F. Require an exact supported GPU string. If policy instead requires firmware before all writes, stop here with an explicit inability to identify safely. Never bypass this boundary.
5. **Validate configuration.** Optionally perform the explicitly selected manufacturer check, then read 64 bytes at 0x1C00. Require the selected row's valid nonzero LED count, safe bank bounds and supported configuration. Store the actual firmware/layout/count; expose one Lighting segment initially. Reject an unknown variant or unexpected count rather than experimenting.
6. **Establish restoration state before takeover.** Read the original direct flag and any selected diagnostic mode/speed/direction bytes using the same indirect protocol, after identity is trusted. Require a supported initial state. A validated exit-direct method is necessary before promising restoration to the card's own effect; without one, the desired full lifecycle remains unproven.
7. **Enter direct.** Pointer word 0x2080 to command 0x00, wait 1 ms, then Write Byte Data command 0x01 value 0x01. Stop on any failure. Do not write save, effect colors, or a speculative apply.
8. **Send one complete frame.** For each validated LED, pointer to 0x8100 + 3i, wait 1 ms, counted three-byte block at command 0x03 in RBG order. No GPU per-frame latch. Mark the frame displayed only after all operations succeed; account for any additional validated recovery delay.
9. **Restore on shutdown.** Stop frames, drain actual workers, execute only the firmware's validated restore of the original direct state and any proven-needed transient apply. Preserve the effect bank and flash. Report restore failure plainly. Close only after in-flight transfers finish. Do not assume closing alone restores the effect.

**Derived transaction accounting:** signature + firmware + configuration = **16 + 32 + 128 = 176 physical transactions** before functional writes, of which **80 are pointer writes**. The optional manufacturer read adds **32**; snapshotting four control bytes adds **8**. Direct enable adds **2**, an N-LED full frame adds **2N**, and the proposed-but-unverified disable adds **2**, or **4** if a validated transient apply is needed. Hypercolor's actual discovery omits the signature and manufacturer/snapshot reads, and its shutdown adds zero transactions because it is empty. These counts exclude failed candidates, setup ioctls, delays, and retries.

## 10. Questions for separately authorized hardware validation

The following are **unresolved**; no bus access was performed to answer them.

1. What are the actual GPU PCI device and ASUS subsystem-device IDs, and do all candidate adapter names resolve to that same ASUS GPU function? Can sysfs metadata narrow candidates further without transactions?
2. Which GPU adapter actually exposes ENE at 0x67? Do more than one answer, and are they aliases of one physical controller? Do not use simultaneous output as a test of aliasing.
3. Does the read-only 0xA0–0xAF signature return precisely 00–0F on this firmware? Is that complete signature accepted by Omaneon's policy as positive ENE identification sufficient for bounded pointer-only firmware reads?
4. Which SMBus functions does the proprietary NVIDIA adapter actually advertise? In particular, do Write Word Data and **counted SMBus Write Block Data** work as specified? If not, additional research is required; do not guess a raw-I2C substitute.
5. What are the exact original 16 firmware bytes? Is this card really AUMA0-E6K5-0107 or another known GPU row? Are padding and identity stable across reads, cold boots and resume? Reject noisy reads rather than normalizing them into a known identity.
6. Is a separate 0x1030 manufacturer read meaningful and reliable on this GPU? What does it return, and does the spec's Micron exclusion apply to this device family in practice?
7. What is config byte 0x03, what bytes appear at the row's channel offset, and do observed LED count/physical zones agree? Are independently controllable logical LEDs fewer than the apparent physical LED emitters? Record unknown channel IDs instead of assigning names by guesswork.
8. Does enabling 0x8020 = 1 alone take effect? Does every color block self-apply without 0x80A0, as the GPU implementation assumes? Are there visible partially updated frames?
9. Does a simple red/green/blue manual check confirm **RBG** ordering and increasing LED-index mapping? No test should touch a register outside the validated bank.
10. Are pointer-to-data waits sufficient, or are inter-operation/frame-end recovery waits also needed? What are actual latency, timeout/error rate and sustainable FPS under display activity? Does DDC/EDID or DDC/CI traffic affect these results? Monitor observable display stability without issuing exploratory monitor commands from the RGB driver.
11. What is the initial direct-enable value, and does restoring it alone resume the pre-session effect? If not, is a transient 0x80A0 = 1 required? This is the key missing shutdown proof. Does any documented method reload stored state without a save? Do not invent one.
12. Does a clean shutdown leave the stored effect unchanged after a later authorized power cycle? What happens after daemon crash, sleep/resume, driver reload or GPU reset, and how can the next session detect/recover without blindly writing stale state?
13. Do the delivered udev permissions actually grant the unprivileged daemon access after boot and login? Are session ACL timing, group membership and adapter-wide privileges appropriate? No daemon-root workaround is acceptable.

**Recommendation:** retain manual findings with firmware and PCI identifiers, transaction descriptions, latency/error observations and restoration outcomes, without user names, serial numbers or private captures. Keep automated tests on virtual transports and temporary metadata trees; they must never reach a real bus. The source tests establish encoder/probe-helper behavior, not proof of this card's wiring, identity-read safety, timing or shutdown semantics.

## 11. Hardware check on the owner's card, 2026-11-14

ASUS GeForce RTX 3060, PCI `10de:2504`, subsystem `1043:8818`, proprietary
nvidia driver, no other RGB software running. These observations override
the sections above where they differ, for firmware AUMA0-E6K5-0107.

- Six adapters named `NVIDIA i2c adapter N at 1:00.0` were eligible. The
  read-only 0xA0..0xAF signature matched only on `NVIDIA i2c adapter 1`, at
  0x67 (questions 2 and 3).
- Firmware bytes at 0x1000: `AUMA0-E6K5-0107`, NUL padded (question 5).
- Configuration bytes 0x00..0x03 read `04 01 01 13`; byte 0x13 read `05`;
  byte 0x23 read `53`; bytes 0x24..0x3A read `ff`; the rest `00`. The LED
  count at offset 0x03 is therefore **19**, above the ten LEDs section 4
  documents for the direct bank (question 7).
- Write Word Data, Write Byte Data and counted three-byte Write Block Data
  all work on this adapter (question 4).
- **Enabling 0x8020 = 1 alone has no visible effect.** Colors written to the
  direct bank were stored (readback of 0x8020, 0x8100 and 0x8103 returned the
  written values) but the card kept showing its previous output. After one
  transient apply, **0x80A0 = 0x01**, the direct bank became live, and later
  color writes showed immediately with no further apply (question 8). This
  contradicts the Hypercolor implementation, which sends no apply on GPUs.
- **Leaving needs the same apply.** Writing the original 0x8020 value (0x00)
  back without an apply left the card frozen on the last direct colors.
  Writing 0x8020 = 0x00 and then 0x80A0 = 0x01 returned the card to its own
  effect (question 11). The persistent-save value 0xAA was never written.
- Color order R, B, G confirmed with solid red, green and blue (question 9).
- All 19 LEDs are addressable at 0x8100 + 3i. The direct bank therefore
  extends to 0x8138 on this card; the effect bank at 0x8160 leaves room for
  32 LEDs, which is the limit the plugin enforces.
- A moving rainbow at the daemon's 30 fps looked smooth to the owner with the
  1 ms pointer-to-data pause and changed-LED-only updates (question 10, by
  eye only; no latency measurements were taken).

Not checked: suspend and resume, behavior after a daemon crash in direct
mode (expected: frozen on the last colors until the next apply or power
cycle), other firmware variants, and whether the stored effect survives a
power cycle unchanged (nothing was saved to flash).

### CPU cost, measured 2026-11-14

On this card with the proprietary nvidia driver, bus transactions cost CPU
time in the kernel: a full update of 19 LEDs (38 transactions) took about
54 ms of CPU. With a moving effect, two other devices attached and the plugin
limited to N color passes per second, the daemon used 25% of one core at
N = 2, 40% at 5, 54% at 10 and 77% at 30 (where the bus saturates at roughly
11 passes per second), against 13% with SMBus disabled. The plugin therefore
defaults to 2 passes per second and normally writes only LEDs that changed.
On a fast bus one `Render` call writes the whole pass. A slow pass yields
after about 250 ms, always completing the current pointer/data pair before
continuing on the next call. This leaves room for two transfers of up to
250 ms each and the 1 ms pause within the host's 1000 ms call budget.
Whether the pointer auto-increments after a block write, which would halve
the traffic, was not tested.

### Recovery limit after a failed session

When a session fails at runtime, the host refuses further bus I/O during
`Shutdown`, so the plugin cannot write back `0x8020` and the card can remain in
direct mode (`0x8020 = 1`). When bounded runtime recovery starts a fresh
session, `Initialize` reads the live register value (`0x8020 = 1`) as its
original value and restores that observed value on clean shutdown rather than
guessing `0x00`.

