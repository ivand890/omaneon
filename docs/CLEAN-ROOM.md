# Clean-room rules

Omaneon is MIT. These rules keep it that way. They apply to every
contributor, human or agent.

## Allowed

- Observing how hardware behaves: capturing USB traffic of devices you own,
  reading public protocol documentation.
- Reading observations of device behavior that someone else has published
  (for example USB captures attached to a public issue), as facts about the
  device. The protocol notes name the author and link the source; the
  capture files themselves are never committed.
- Porting code from Apache-2.0 or MIT projects (for example Hypercolor), with
  the original copyright notice kept in the file and the project listed in
  `THIRD_PARTY_LICENSES.md`.
- Reading GPL projects (for example OpenRGB) to learn a protocol, then
  writing the driver from notes. Write the notes in `docs/protocols/` first;
  write the code from the notes, not with the GPL source open.

## Not allowed

- Copying code from GPL projects, in whole or in part, including translated
  or lightly rewritten code.
- Copying anything from SignalRGB: its binaries, bundled plugins, effects,
  assets, or the plugins in its public GitLab/GitHub repositories that carry
  no license. Its plugin API shape is a reference; its files are not.
- Loading plugins or effects from a SignalRGB installation at run time.
- Committing vendor firmware, captures containing serial numbers, or any
  private data.

## Every driver records its sources

Each plugin starts with a comment naming where the protocol knowledge came
from (own capture, public docs, which project was read or ported).
