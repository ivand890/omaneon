# Security policy

## Supported versions

Fixes go into the latest release only.

## Reporting a vulnerability

Report it [privately on GitHub](https://github.com/ivand890/omaneon/security/advisories/new),
not in a public issue. Include the version, the steps to reproduce it and the
impact. This is a project maintained in spare time, so there is no guaranteed
response time.

## What to know

- Plugins and effects are programs that run with your user's permissions,
  without a sandbox. Install only those you trust. A plugin or effect that can
  act as your user is expected behavior, not a vulnerability.
- The daemon runs as your user, never as root. Device access comes from the udev
  rules in the package.
- A plugin that can write to a device or an SMBus address it has not identified
  is a safety problem. Please report it.
