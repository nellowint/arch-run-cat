# arch-run-cat

[![AUR](https://img.shields.io/aur/version/arch-run-cat)](https://aur.archlinux.org/packages/arch-run-cat)
[![AUR votes](https://img.shields.io/aur/votes/arch-run-cat)](https://aur.archlinux.org/packages/arch-run-cat)
[![License: MIT](https://img.shields.io/badge/license-MIT-yellow.svg)](LICENSE)

A cute animated cat running on your Arch Linux XFCE taskbar via native panel plugin! 🐾

![demo](resources/demo.gif)

Native XFCE panel plugin animates an adorable cat (5 frames × 2 themes) directly in `xfce4-panel`. Animation speed follows CPU usage (10-20 FPS). The tooltip shows CPU, GPU, memory and disk usage.

## Requirements

- Arch Linux + XFCE (`xfce4-panel >=4.18`)
- `gtk3`, `xfconf`, `gdk-pixbuf2`
- Build: `base-devel`, `meson`, `pkgconf`

## Install (AUR — recommended)

```bash
yay -S arch-run-cat      # or paru -S arch-run-cat
xfce4-panel -r
# Then: Panel → Add New Items → Run Cat → Add
```

## Install from source

```bash
git clone https://github.com/nellowint/arch-run-cat.git
cd arch-run-cat
meson setup build --prefix=/usr
meson compile -C build
sudo meson install -C build
xfce4-panel -r
# Then: Panel → Add New Items → Run Cat
```

> To update: `git pull && meson compile -C build && sudo meson install -C build && xfce4-panel -r`

## Add to XFCE Panel

1. Right-click the panel → **Panel** → **Add New Items…**
2. Search **Run Cat** → **Add** → **Close**.
3. The cat appears immediately, animating at CPU-proportional speed.

No `Command` or `Period` configuration needed (handled internally via `g_timeout_add`).

## Theme

Auto-detected from XFCE: `xfconf-query -c xsettings -p /Net/ThemeName` (`*dark*` → `dark_cat`, otherwise `light_cat`). The plugin also reacts to live theme changes via `GtkSettings` `notify::gtk-theme-name` and the periodic xfconf theme check.

Force a theme if needed:

```bash
RUN_CAT_THEME=dark xfce4-panel -r
RUN_CAT_THEME=light xfce4-panel -r
```

Frames are `resources/cat/dark_cat_0..4.png` and `light_cat_0..4.png` (32×32 PNG) installed to `/usr/share/arch-run-cat/cat/`.

## How it works

- **CPU**: reads `/proc/stat` delta (`Idle = idle+iowait`, `NonIdle = user+nice+system+irq+softirq+steal`) every 1s, `CPU% = (totald-idled)*100/totald` clamped 0–100.
- **Animation**: `g_timeout_add(50-100ms)` drives `GtkImage` with scaled `GdkPixbuf` (16-48px bilinear). Delay is CPU-proportional: `CPU<20→100ms` (10 FPS), `20-40→90ms`, `40-60→80ms`, `60-80→70ms`, `80-90→60ms`, `>=90→50ms` (20 FPS).
- **Resources**: `DATADIR=/usr/share/arch-run-cat/cat` (meson `prefix/datadir`), fallback `XDG_DATA_HOME`, `GtkSettings` for theme and relative `resources/cat` for dev.
- **Tooltip**: multi-line on hover:
  ```
  CPU Usage: 35%
  GPU Usage: 65% (5488/8188 MB)
  Memory: 11.5/15.5 GB
  Disk I/O: 67%
  ```
  Label ` XX%` (CPU) beside the cat. GPU is queried asynchronously (non-blocking) every 2s: NVIDIA via `nvidia-smi` (usage + VRAM, aggregated across GPUs), AMD via `/sys/class/drm/card*/device/gpu_busy_percent` (usage only, no VRAM), Intel → `N/A`. Memory via `/proc/meminfo`, disk I/O via `/proc/diskstats` (`io_ticks` delta / elapsed time for the root device, same idea as `iostat` `%util`).

## Troubleshooting

- **Plugin not in list**: check `ls /usr/lib/xfce4/panel/plugins/libruncat.so && ls /usr/share/xfce4/panel/plugins/runcat.desktop` and rebuild with `meson compile -C build && sudo meson install -C build && xfce4-panel -r`.
- **No image / wrong theme**: check `xfconf-query -c xsettings -p /Net/ThemeName` and `RUN_CAT_THEME` env, verify `ls /usr/share/arch-run-cat/cat/`.
- **Build fails**: ensure `base-devel`, `meson`, `pkgconf`, `xfce4-panel` dev headers are installed.

## Uninstall

```bash
# AUR
sudo pacman -R arch-run-cat
# Source build
sudo ninja -C build uninstall  # or: sudo rm /usr/lib/xfce4/panel/plugins/libruncat.so /usr/share/xfce4/panel/plugins/runcat.desktop
sudo rm -rf /usr/share/arch-run-cat
xfce4-panel -r
```

## License

MIT — see [LICENSE](LICENSE).
