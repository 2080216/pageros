# PagerOS

A launcher shell for the M5Stack CardputerZero (320x170 SPI LCD, keyboard),
built with LVGL 9.2. Runs on the stock CardputerZero OS in place of APPLaunch,
and in a preview window on a PC.

## What it does

- **Home screen** as a grid of large icons or a list (Settings > Layout).
- **Folders** on the home screen. Tab on an icon: Move, Add to folder, New
  folder, Rename folder, Remove folder (its apps go back to the home screen),
  Move to main screen. The layout is saved in `~/.config/pageros/layout.conf`.
- **Apps** come from the same `.desktop` tiles APPLaunch and Gh0st use
  (`/usr/share/APPLaunch/applications`, `/usr/share/pageros/applications`,
  `~/.local/share/pageros/applications`). Gh0st named icons (`gh0st:globe`) map
  to built-in symbols. `Terminal=true` apps run on a pty that PagerOS types
  into; an app that draws on the panel itself (framebuffer or DRM) is handed the
  screen and gets it back when it exits.
- **Long-press gestures:** hold **Esc** to jump home, hold **Tab** to open
  notifications; while an app is running, hold **Q** to quit it or hold **S** to
  freeze/resume it. A quick tap of those keys still does the normal thing.
- **Notifications:** a bell and count in the status bar; hold Tab to open the
  panel, pick one to open its app, or clear them. Fed by system events (an app
  crashing, low battery) and by any program that runs `pager-notify`
  (it drops a file in `$PAGER_NOTIFY_DIR`, which PagerOS watches).
- **Settings:** layout, wallpaper, status bar, accent colour, terminal text
  size, **screen sleep** (blank the backlight after an idle timeout),
  **Network** (Wi-Fi scan / connect), **Bluetooth** (scan / pair / connect) and
  **Date & time**, rescan apps, and hand back to the stock launcher.
- **Status bar** (title, Wi-Fi, battery, time) that hides after a few seconds
  idle and comes back on any key (Settings > Status bar; 0 = always shown).
- **Ticker** along the bottom: key hints and short messages; fades when idle.
- **Hotkeys everywhere, even inside apps:** Ctrl+Up/Down volume, Ctrl+M mute,
  Alt+Up/Down brightness (also the media keys if the keyboard has them).
- **Wallpapers:** built-ins, or any PNG/JPG/GIF in
  `~/.local/share/pageros/wallpapers` or `/usr/share/pageros/wallpapers`.

Keys: arrows (or `;` `.` `,` `/`) move, Enter opens, Esc goes back, Tab is the
options menu, a letter jumps to the next icon starting with it. On the
CardputerZero the arrow keys send F/X/Z/C (up/down/left/right) and Fn sends
`KEY_DVD`; PagerOS maps those.

## Build

```sh
git submodule update --init          # pulls LVGL (lib/lvgl)

# PC preview (needs libsdl2-dev)
cmake -S . -B build-sdl -DPAGEROS_SDL=ON && cmake --build build-sdl -j
PAGEROS_APP_DIRS=$PWD/preview/APPLaunch/applications build-sdl/pageros --sdl

# CardputerZero build (needs gcc-aarch64-linux-gnu)
cmake -S . -B build-arm -DCMAKE_TOOLCHAIN_FILE=toolchain-aarch64.cmake \
  && cmake --build build-arm -j
```

`--script "wait:500,key:enter,shot:/tmp/a.ppm,quit"` drives it with scripted
keys and screenshots, for testing (with `SDL_VIDEODRIVER=offscreen`).

## Install on the CardputerZero

`device/install-device.sh` installs the binary, the user systemd units and the
bundled tiles, and (unless you pass `--no-switch`) makes PagerOS the launcher.
Copy the built `build-arm/pageros` next to the `device/` folder's files, then on
the device:

```sh
sudo bash install-device.sh --user pi      # --no-switch to keep the stock launcher
```

It sets up a `pageros.service` user unit (which falls back to the stock launcher
after repeated crashes), masks APPLaunch for the user, and adds narrowly scoped
`sudoers.d` rules only for the specific system tools the tiles use (LightDM
toggle, `nmcli`, `bluetoothctl`, `timedatectl`, the update helper). Switch back
any time with `pageros-switch stock` or Settings > Stock M5 launcher.

The `device/` folder also carries the companion tiles: HDMI desktop toggle, USB
keyboard, a keyring (encrypted secrets vault), an updater, a camera
(`rpicam`-based preview and capture), and the network / Bluetooth / date-time
settings helpers.

## Not done yet

Live wallpapers (effects, video, live data), the `.deb` package that replaces
APPLaunch cleanly, and a flashable image.

---

PagerOS is an original design. It is inspired by Gh0st OS but shares none of its
code.
