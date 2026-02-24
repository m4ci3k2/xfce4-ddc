# xfce4-ddc

XFCE 4.20 panel plugin that adjusts monitor brightness over I2C using `ddcutil`.

## Features

- Compact brightness icon in the panel.
- Clicking the icon opens a small popup panel with a horizontal slider (volume-plugin style).
- Automatically reads current brightness (`getvcp 10`) when opening the popup panel.
- Debounced writes to reduce repeated calls while dragging the slider.

## Dependencies

- `gtk+-3.0`
- `libxfce4panel-2.0`
- `libxfce4ui-2`
- `ddcutil`
- `meson` and `ninja`
- `ccache` (optional, to speed up builds)

## Dependencies (Ubuntu/Debian)

```bash
sudo apt-get update
sudo apt-get install -y build-essential cmake meson ninja-build ccache \
  libxfce4panel-2.0-dev libxfce4ui-2-dev libgtk-3-dev pkg-config ddcutil
```

## Build

```bash
meson setup build --prefix=/usr
meson compile -C build
```

## Install

```bash
sudo meson install -C build
```

The plugin library is installed to:

`$libdir/xfce4/panel/plugins/libxfce4-dheddc.so`

It also installs the plugin menu entry to:

`$datadir/xfce4/panel/plugins/xfce4-dheddc.desktop`

## Notes

- `ddcutil` must have permission to access I2C devices.
- On some systems, you may need to add your user to the `i2c` group and/or configure `udev` rules.

## Panel registration

The `xfce4-dheddc.desktop` file uses the `[Xfce Panel]` header, which is the format expected by XFCE to list plugins in the **Add New Items** dialog.
