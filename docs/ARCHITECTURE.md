# Architecture

Draft. The process split is decided (see [DECISIONS.md](DECISIONS.md)); the
details below are working assumptions until the first milestone lands.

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
specified in `docs/PLUGIN-API.md` (to be written in milestone 2).

## Theme

Effects receive the Omarchy theme colors as inputs and re-render when the
theme changes. The window follows the accent and Hyprland's rounding through
`src/theme.cpp`.
