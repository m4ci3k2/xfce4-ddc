# xfce4-ddc

XFCE 4.20 panel plugin to easily adjust monitor brightness using `ddcutil`.

## Features

- **Brightness Slider**: Click the panel icon for a quick horizontal slider.
- **Scroll to Adjust**: Hover over the panel icon and use your mouse scroll wheel to change brightness instantly.

## Dependencies

- `gtk+-3.0`
- `libxfce4panel-2.0`
- `libxfce4ui-2`
- `ddcutil`
- `meson`
- `ninja`

## Build & Install

### 1. Install Dependencies

**Debian / Ubuntu:**
```bash
sudo apt-get update
sudo apt-get install -y build-essential meson ninja-build pkg-config \
  libxfce4panel-2.0-dev libxfce4ui-2-dev libgtk-3-dev ddcutil
```

**Arch Linux / Manjaro:**
```bash
sudo pacman -S base-devel meson ninja pkgconf xfce4-panel ddcutil
```

### 2. Compile and Install

```bash
meson setup build --prefix=/usr
meson compile -C build
sudo meson install -C build
```

### 3. Restart the Panel
```bash
xfce4-panel -r
```

## Permissions

`ddcutil` requires permission to access your monitor's I2C devices (`/dev/i2c-*`). 

You must add your user to the `i2c` group to use this plugin without `root`:

```bash
sudo usermod -aG i2c $USER
```
*Note: You need to log out and log back in (or reboot) for this change to take effect.*
