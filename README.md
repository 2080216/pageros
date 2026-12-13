# PagerOS

A launcher shell for the M5Stack CardputerZero (320x170 SPI LCD, keyboard),
built with LVGL 9.2. Runs on the stock CardputerZero OS in place of APPLaunch,
and in a preview window on a PC.

## What it does

- **Home screen** as a grid of icons or a list (Settings > Layout).
- **Folders** on the home screen. Tab on an icon: Move, Add to folder, New
  folder, Rename folder, Remove folder (its apps go back to the home screen),
  Move to main screen. The layout is saved in `~/.config/pageros/layout.conf`.
- **Apps** come from the same `.desktop` tiles APPLaunch and Gh0st use
  (`/usr/share/APPLaunch/applications`, `/usr/share/pageros/applications`,
  `~/.local/share/pageros/applications`). Gh0st named icons (`gh0st:globe`) map
  to built-in symbols. `Terminal=true` apps run on a pty that PagerOS types into.
- **Status bar** (title, Wi-Fi, battery, time) that hides after a few seconds
  idle and comes back on any key (Settings > Status bar; 0 = always shown).
- **Ticker** along the bottom: key hints, and short messages.
- **Hotkeys everywhere, even inside apps:** Ctrl+Up/Down volume, Ctrl+M mute,
  Alt+Up/Down brightness (also the media keys if the keyboard has them).
- **Wallpapers:** 4 built-ins, or any PNG/JPG/GIF in
  `~/.local/share/pageros/wallpapers` or `/usr/share/pageros/wallpapers`.

Keys: arrows (or `;` `.` `,` `/`) move, Enter opens, Esc goes back, Tab is the
options menu, a letter jumps to the next icon starting with it.

## Build

```
git submodule update --init
# PC preview (needs libsdl2-dev)
cmake -S . -B build-sdl -DPAGEROS_SDL=ON && cmake --build build-sdl -j
PAGEROS_APP_DIRS=$PWD/preview/APPLaunch/applications build-sdl/pageros --sdl
# CardputerZero (needs gcc-aarch64-linux-gnu)
cmake -S . -B build-arm -DCMAKE_TOOLCHAIN_FILE=toolchain-aarch64.cmake && cmake --build build-arm -j
```

`--script "wait:500,key:enter,shot:/tmp/a.ppm,quit"` drives it with scripted
keys and screenshots, for testing.

## Not done yet

Notification feed (`pageros-notify`), live wallpapers (effects, video, live
data), a built-in terminal view for text-only terminal apps, the `.deb`
package, and a flashable image.
