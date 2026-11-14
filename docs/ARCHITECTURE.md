# Architecture

The daemon skeleton and control socket are implemented. Rendering and device
components below remain planned (see [DECISIONS.md](DECISIONS.md)).

```text
            omaneon (window, CLI)
                    |  local socket
                    v
  +-------------- omaneon daemon ---------------+
  |                                             |
  |  Effect renderer  ->  Canvas  ->  Sampler   |
  |  (QML / shaders)     (RGBA)     (layout)    |
  |                                    |        |
  |                             Device manager  |
  |                                    |        |
  |                        Plugin host (JS)     |
  +------------------------------------|--------+
                                       v
                          hidraw / libusb / i2c-dev
```

## Frame loop

1. The effect renderer draws the active effect to an offscreen RGBA canvas at
   a fixed rate.
2. The sampler reads the canvas at each LED's position, taken from the layout.
3. The device manager hands each device its colors.
4. The plugin for that device turns colors into packets and writes them.

Effects use normalized coordinates, so they do not depend on canvas size.

## Layout

A layout places devices on a 2D plane: position, size, rotation. Each device
plugin declares its LED grid and where each LED sits inside it. The layout is
a JSON file in `~/.config/omaneon/`, saved atomically.

## Device plugins

One JavaScript file per device or device family, in `plugins/` (bundled) or
`~/.config/omaneon/plugins/` (user). A plugin exports metadata functions and
lifecycle functions (`Initialize`, `Render`, `Shutdown`), and writes to the
device through a small `device` object the host provides. The full API is
specified in [PLUGIN-API.md](PLUGIN-API.md).

The in-process host, transport interface, and bundled virtual device are
implemented. Each host owns a QJSEngine; metadata probing requires no transport.
A native watchdog interrupts runaway JavaScript without relying on the host
thread's event loop. VirtualTransport records packets and supplies scripted
replies for tests. Discovery, device management, worker-thread integration,
real hardware transports, and daemon/CLI integration remain planned.

## Theme

Effects receive the Omarchy theme colors as inputs and re-render when the
theme changes. The window follows the accent and Hyprland's rounding through
`src/theme.cpp`.

## Control socket

The daemon listens at `$XDG_RUNTIME_DIR/omaneon/daemon.sock`. The directory
is owned by the user with mode 0700; the socket allows only that user.
A lock file serializes startup. An existing listener is preserved; a stale
socket is removed. The daemon removes its socket on graceful shutdown.

Messages are newline-delimited UTF-8 JSON objects, with at most 1 MiB before
the newline. Connections support multiple requests and concurrent clients.
Requests have `{"id": <any JSON value>, "method": "<name>", "params": {}}`;
`params` is optional and currently unused. Responses echo `id` with either
`"result": { ... }` or `"error": {"code": "<snake_case>", "message": "<English>"}`.
Missing IDs and unparseable requests use a null response ID.

| Method | Result |
|---|---|
| `ping` | `{}` |
| `status` | `{"version":"0.1.0","protocol":1,"pid":123,"uptimeSeconds":0}` |

Uptime is monotonic whole seconds since listening started.

| Error code | Meaning |
|---|---|
| `malformed_json` | Invalid JSON or more than one JSON value |
| `non_object` | Valid JSON that is not an object |
| `missing_method` | Absent, empty or non-string method |
| `unknown_method` | Unrecognized method name |
| `line_too_long` | Line exceeds 1 MiB; that client is closed after the error |

Other request errors keep the connection open. The shared async client has
per-request timeouts; the window retries connections and refreshes status
once per second. CLI status emits a single object containing `running: true`
and the status fields, or `{"running":false}` when no daemon is listening.
