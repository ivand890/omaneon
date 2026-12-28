# Omaneon for agents

Omaneon is an RGB lighting engine for Omarchy: a daemon renders effects to a
canvas, samples it at each LED's position, and drives hardware through
JavaScript device plugins; a Qt Quick window is the interface.

Read [docs/DECISIONS.md](docs/DECISIONS.md) before proposing a design change,
and [docs/CLEAN-ROOM.md](docs/CLEAN-ROOM.md) before writing any driver or
effect. Both are binding.

## Development

```sh
bin/build
bin/test
```

- C++17 and Qt Quick with qmake6. No CMake. `src/` stays flat until it
  clearly needs folders.
- C++ owns logic and anything that can fail; QML owns layout and keys.
- Every visible string goes through `qsTr()` / `tr()`.
- Interface, docs, code and comments in English. Comments explain why.
- Commits use `feat:` / `fix:` / `docs:` / `test:` / `chore:` in English.

## Standing limits for delegates

These hold for every delegated task, whatever the brief says.

- Tests use virtual devices and temp directories. No test may write to real
  hardware; hardware checks are manual and listed in the PR.
- Never write to an SMBus address a plugin has not positively identified.
- The daemon never runs as root; device access comes from udev rules.
- Do not add OpenRGB, Hypercolor or SignalRGB as a dependency.
- Hardware attached to the owner's machine: Nollie 8 v2, MSI Mystic Light
  (`1462:7d30`), ASUS Aura GPU (SMBus `0x67`), Aula F75 (`258a:010c`),
  Logitech G502 HERO (`046d:c08b`), Logitech G733 (`046d:0ab5`).
- Stop SignalRGB, OpenRGB and Hypercolor before testing: two programs driving
  one device corrupt each other's packets.

<!-- BEGIN:t3-orchestration -->
# Orchestration in T3

- Follow the runtime role first, then the explicit brief. A child, reviewer or subagent follows its brief and standing limits, never delegates and skips the orchestration protocol. If unsure, do not delegate.
- Only the main thread (interactive or scheduled) reads `.agents/orchestration.md` before implementation. The active model coordinates the work. Respect the runtime’s tool and permission limits.
- Everyone must keep secrets, keys and `.env*` out of reads, copies, prompts and logs. Never weaken tests, validation or security rules. Push or open a PR only with user authorization.
- Children may use the network only to install authorized dependencies or as explicitly authorized in their brief.
<!-- END:t3-orchestration sha=37f4cc196d4f -->
