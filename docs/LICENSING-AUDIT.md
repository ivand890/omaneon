# Licensing audit

Audited on **2026-11-22** against `main` at
`a263a2888e473f3c6e63993ea3f0b2a020107c07` for issue #47, using
[CLEAN-ROOM.md](CLEAN-ROOM.md) and [DECISIONS.md](DECISIONS.md).
The inventory covers the 15 tracked files returned by
`git ls-files plugins effects docs/protocols`. License names below describe
the recorded sources. Original Omaneon code and notes are covered by the
repository's [MIT license](../LICENSE). The owner's device observations
describe hardware behavior and have no separate third-party license.

## Plugins

| File | Recorded sources and licenses | Verdict |
| --- | --- | --- |
| [asus-aura-gpu.js](../plugins/asus-aura-gpu.js) | Omaneon ENE notes, based on Hypercolor documentation and driver behavior (Apache-2.0), and observations on the owner's GPU. Commits `15d59b4` and `b51f9b7` identify these sources. | **Fixed in this pull request.** Added the hardware observations to the header. |
| [msi-mystic-light.js](../plugins/msi-mystic-light.js) | Omaneon Mystic Light notes from a separate research pass using OpenRGB (GPL-2.0-or-later). The header and `948383d` identify the notes as the implementation source. | **Conforms.** |
| [nollie8.js](../plugins/nollie8.js) | Omaneon Nollie Gen-1 notes, based on Hypercolor protocol documentation and driver behavior (Apache-2.0) and observations on the owner's controller. Commits `fd4f0d7` and `66f3b99` identify these sources. | **Fixed in this pull request.** Completed the header with the sources recorded in the notes. |
| [virtual.js](../plugins/virtual.js) | Original work for Omaneon (MIT). Uses a virtual device with no external protocol. | **Conforms.** |

## Bundled effects

| File | Recorded sources and licenses | Verdict |
| --- | --- | --- |
| [aurora.qml](../effects/aurora.qml) | Original work for Omaneon (MIT). Drifting sinusoidal bands and linear color interpolation. | **Conforms.** |
| [breathe.qml](../effects/breathe.qml) | Original work for Omaneon (MIT). Cosine interpolation from elementary trigonometry. | **Conforms.** |
| [gradient.qml](../effects/gradient.qml) | Original work for Omaneon (MIT). Projection and a triangular wave from elementary geometry. | **Conforms.** |
| [rainbow.qml](../effects/rainbow.qml) | Original work for Omaneon (MIT). An HSV hue cycle and plane projection from elementary color geometry. | **Conforms.** |
| [solid.qml](../effects/solid.qml) | Original work for Omaneon (MIT). No external effect source. | **Conforms.** |
| [spectrum.qml](../effects/spectrum.qml) | Original work for Omaneon (MIT). Normalized spectral bars in theme palette order. | **Conforms.** |

Each effect starts with a comment identifying its origin. The rules require
source attribution for drivers, and neither the rules nor the tests prescribe
a literal `Source:` prefix. Standardizing the effect headers would be an
editorial choice.

## Protocol notes

| File | Recorded sources and licenses | Verdict |
| --- | --- | --- |
| [asus-aura-gpu-ene.md](protocols/asus-aura-gpu-ene.md) | Hypercolor documentation, driver and tests (Apache-2.0, copyright 2025 Hyperbliss Technologies), Linux UAPI headers (recorded as `GPL-2.0+ WITH Linux-syscall-note`), machine details supplied by the owner, and later observations on the owner's GPU. | **Fixed in this pull request.** Added the Linux UAPI entry to the third-party list. |
| [aula-f75-sinowealth-010c.md](protocols/aula-f75-sinowealth-010c.md) | OpenRGB at `5bcfa9ae` (GPL-2.0-or-later) and the owner's keyboard's HID descriptors cached in sysfs. | **Conforms.** |
| [logitech-g733-hidpp20.md](protocols/logitech-g733-hidpp20.md) | OpenRGB at `6b681e3c` (GPL-2.0-or-later), HeadsetControl including PR #515 (GPL-3.0 as recorded in the notes), libratbag at `8235b5bb` (MIT), the owner's receiver descriptors cached in sysfs, and public USB captures by `martinklaus` on OpenRGB issue #1235 (no license stated). | **Needs the owner** for the unrecorded capture license. The notes credit the author, link the source, and use the captures as observations of device behavior, which conforms to CLEAN-ROOM.md. |
| [msi-mystic-light-185.md](protocols/msi-mystic-light-185.md) | OpenRGB MSI Mystic Light controller files (GPL-2.0-or-later) and later observations on the owner's board. The OpenRGB headers credit mystic-why for direct-mode knowledge. The research pass consulted OpenRGB directly. | **Needs the owner** for the unrecorded license of the indirectly credited mystic-why project. Added that credit to the third-party list. |
| [nollie-gen1.md](protocols/nollie-gen1.md) | Hypercolor protocol documentation and Gen-1 driver (Apache-2.0) and observations on the owner's controller. Hypercolor reports that some of its knowledge came from a vendor source tree. | **Needs the owner** for the identity and license of the vendor tree mentioned indirectly. |

The [third-party list](../THIRD_PARTY_LICENSES.md) maps Hypercolor, OpenRGB,
Linux UAPI, mystic-why, HeadsetControl, libratbag and the published G733
captures to their protocol notes. Every entry has a corresponding reference.
The Aula and G733 notes are part of the inventory because they are on the
audited commit. Their device plugins are absent from that commit. Hypercolor's
`i2cdev` dependency and the references to G HUB and USBPcap describe the
environments in which the protocol facts were observed.

## Ported code and copyright notices

The headers, notes and file histories identified no file in the audited
inventory as containing ported code. There were therefore no ported-code
copyright notices to verify in those files. The Hypercolor references describe
protocol facts and driver behavior. The OpenRGB, HeadsetControl and libratbag
references document protocol research. The keyword search also found the names
of other RGB tools in `src/conflictdetector.cpp`, where they identify
processes to detect, and PipeWire/SPA public API references in the audio host.
The search and file histories test recorded provenance and cannot establish
whether an uncredited passage matches an upstream file.

The search also surfaced template ancestry outside the inventory. The root
`LICENSE` credits Omacut and Monologue (MIT, copyright David Heinemeier
Hansson) for theme and language following and project layout. Commit
`48ef442` introduced the scaffold, including `src/theme.cpp` and
`src/translator.cpp`. The former names Omacut, and the latter cites
Omarchy's plural rules. The repository does not identify which files or
passages were ported verbatim or record an upstream notice for each such
file. File-by-file verification of those notices **needs the owner**.

## Update for v0.1.0

On 2026-12-31 the owner accepted the three sources marked "Needs the owner" in
the protocol notes table: the G733 captures, mystic-why and the vendor tree
behind Hypercolor's Nollie knowledge. They are used only as facts about the
devices, and no code or capture file from them is included.

Reviewed on **2026-12-28** against `main` at `bfa8cba`. This covers the files
added since the audited commit.

| File | Recorded sources and licenses | Verdict |
| --- | --- | --- |
| [aula-f75.js](../plugins/aula-f75.js) | Omaneon Aula F75 notes (OpenRGB, GPL-2.0-or-later, read only) and observations on the owner's keyboard. | **Conforms.** |
| [logitech-g502-hero.js](../plugins/logitech-g502-hero.js) | Omaneon G502 HERO notes. | **Conforms.** |
| [logitech-g733.js](../plugins/logitech-g733.js) | Omaneon G733 notes. | **Conforms**, subject to the capture license noted above. |
| [ambilight.qml](../effects/ambilight.qml) | Original work for Omaneon (MIT). | **Conforms.** |
| [logitech-g502-hero-hidpp20.md](protocols/logitech-g502-hero-hidpp20.md) | Logitech's public HID++ 2.0 documents, libratbag (MIT), Solaar (GPL-2.0), OpenRGB (GPL-2.0-or-later) and the owner's mouse. | **Conforms.** |

These verdicts test recorded provenance, like the ones above.

Omacut and Monologue both publish an MIT license with the line "Copyright (c)
2026 David Heinemeier Hansson". The third-party list now carries that line.
Which passages came from them is still not recorded file by file.

The [SignalRGB terms of service](https://signalrgb.com/terms), effective
2025-11-10, prohibit reverse engineering, decompiling and extracting source
code from its platform (5.1) and claim its software, effects and trademarks
(6.1). No clause about the plugin API, its format or competing products was
found in that document. The developer documentation pages were not checked for
separate terms. This is a reading of the text, not legal advice.

## Reproducing the searches

Run from the repository root with the audited commit checked out for the
inventory. The other searches explicitly select that commit.

```sh
base=a263a2888e473f3c6e63993ea3f0b2a020107c07
git ls-files plugins effects docs/protocols
git grep -n -i -E 'copyright|licen[cs]e|SPDX|\b(ported|porting|copied|adapted|borrowed)\b|hypercolor|openrgb|signalrgb|omacut|monologue|Plural\.js' "$base" -- plugins effects src LICENSE
git grep -n -i -E 'source:|original work|clean.room|copyright|spdx|third_party_licenses' "$base" -- bin/test tests
git grep -n -i -E 'mystic-why|vendor source tree|martinklaus' "$base" -- docs/protocols THIRD_PARTY_LICENSES.md
git log --format='%h %s%n%b' --fixed-strings --grep=mystic-why --grep='vendor source tree' --grep=martinklaus "$base" -- docs/protocols plugins effects THIRD_PARTY_LICENSES.md
for path in $(git ls-files plugins effects docs/protocols) THIRD_PARTY_LICENSES.md LICENSE src/theme.cpp src/translator.cpp; do
  git log --follow --format='%h %s%n%b' "$base" -- "$path"
done
git ls-tree -r --name-only "$base" | rg -i '\.(pcapng|pcap|cap|zip)(\.|$)'
```

- The code search matched the three hardware plugin headers, the root license,
  the process names in `src/conflictdetector.cpp`, the public API references
  in `src/pipewireaudiosource.{cpp,h}`, the Omacut and plural-rules comments,
  and incidental uses of “unsupported.”
- The test search found fixture comments, audio class names and the packaging
  check for the third-party list. Reading `bin/test` and the tests found no
  check for a particular source-header wording.
- The indirect-source search found the MSI and Nollie references in their
  notes and `martinklaus` in the G733 note and third-party list. The matching
  commit-message search returned no additional source or license information.
  The per-file histories confirmed the notes-based implementations and the
  hardware observations listed above. Commit `db110a8` records the owner's
  decision on crediting published captures.
- The tracked filename search found no capture files under the searched
  extensions.

## Scanning the history

Before making the repository public, refresh the local tracking refs and
tags, then run the read-only scan from the repository root.

```sh
git fetch --prune --tags origin '+refs/heads/*:refs/remotes/origin/*'
bin/scan-history
```

The scan runs offline and checks tracked file contents and names, full
commit messages including trailers, and author and committer names in
commits reachable from local `refs/remotes/origin/*` and `refs/tags/*`.
It also checks annotated tag messages reachable from `refs/tags/*`.
An optional repository path selects a different repository. Supply private
values as comma-separated `SCAN_HISTORY_HOSTNAMES`, `SCAN_HISTORY_USERNAMES`, and
`SCAN_HISTORY_SERIALS` environment variables, or put one `hostname=`,
`username=`, or `serial=` entry per line in the ignored
`.scan-history.local` at the repository root. The scan matches these values
as case-insensitive literal substrings. The scan checks author and
committer names only for supplied values. It excludes commit author and
committer addresses from email findings, including in trailers.

Each metadata location produces one row per kind. Each tab-separated row
has five columns.

| Column | Meaning |
| --- | --- |
| Commit | First 12 characters of the commit ID, or of the tag object ID for a tag message. File findings use the first occurrence of that kind at that path in the parent-before-child walk. |
| Path | Repository-relative path, with Git quoting for special characters or redaction when the name contains a detected private value. Metadata uses `(commit message)`, `(commit identity)` for author or committer names, or `(tag message)`. |
| Kind | Category of the finding. Binary blobs and firmware-like extensions are flagged for manual review. |
| `in-tree` | `yes` if the same kind occurs at the same path in `origin/HEAD`, or `origin/main` if `origin/HEAD` is unavailable. Metadata always uses `no`. With neither ref, every finding is `no`. |
| `rewrite` | `yes` for every finding. Removing committed data from reachable history requires rewriting that history. |

The scan does not cover pull request refs or commits replaced by a force push.
GitHub keeps serving those, and pull request and issue edit histories, when a
repository becomes public.

The summary count goes to stderr. Keep findings and private values out of
the repository. The owner decides whether to rewrite history in issue #16.
