#!/bin/bash
# Install PagerOS on a CardputerZero and make it the launcher.
#
#   sudo bash install-device.sh [--user NAME] [--no-switch]
#
# Files: /usr/local/lib/pageros/{pageros,pageros-store}, /usr/local/bin/pageros-switch,
# /etc/systemd/user/{pageros,pageros-fallback}.service, and
# /etc/systemd/system/pageros-release-splash.{path,service} (stops M5's boot
# logo, which otherwise keeps the LCD until the stock launcher starts),
# /usr/local/bin/pageros-hdmi(-tile), the HDMI Desktop tile and
# /etc/sudoers.d/pageros-hdmi (systemctl enable|disable --now lightdm), the USB
# Keyboard / Keyring / Updates tiles and /etc/sudoers.d/pageros-updates (only:
# /usr/local/bin/pager-update-apply). The stock M5 launcher
# (APPLaunch) is left installed; it is masked for the user so it doesn't start.
# Undo: pageros-switch stock (as the user), or Settings > Stock M5 launcher.
set -euo pipefail
APP_USER="${SUDO_USER:-pi}"; [ "$APP_USER" = root ] && APP_USER=pi
SWITCH=1
while [ $# -gt 0 ]; do
  case "$1" in
    --user) APP_USER="$2"; shift 2 ;;
    --no-switch) SWITCH=0; shift ;;
    *) echo "unknown option: $1"; exit 2 ;;
  esac
done
[ "$(id -u)" -eq 0 ] || { echo "Run with sudo"; exit 1; }
SRC="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
for f in pageros pageros-store pageros-switch pageros.service pageros-fallback.service \
         pageros-release-splash.path pageros-release-splash.service \
         pageros-hdmi pageros-hdmi-tile hdmi-desktop.desktop \
         pager-usbkbd pager-keyring pager-updates pager-update-apply \
         pager-netctl pager-btctl pager-timectl pager-camera \
         usb-keyboard.desktop keyring.desktop updates.desktop camera_app.desktop; do
  [ -f "$SRC/$f" ] || { echo "missing $SRC/$f"; exit 1; }
done

echo "[1/3] Files"
install -d /usr/local/lib/pageros
install -m 0755 "$SRC/pageros" /usr/local/lib/pageros/pageros.new
mv /usr/local/lib/pageros/pageros.new /usr/local/lib/pageros/pageros
install -m 0755 "$SRC/pageros-store" /usr/local/lib/pageros/pageros-store
install -m 0755 "$SRC/pageros-switch" /usr/local/bin/pageros-switch
install -m 0644 "$SRC/pageros.service" "$SRC/pageros-fallback.service" /etc/systemd/user/
# The boot logo holds the LCD until the stock launcher starts: let PagerOS ask
# for it (system units, filled in with the user's id).
UIDN="$(id -u "$APP_USER")"
for f in pageros-release-splash.path pageros-release-splash.service; do
  sed "s/@UID@/$UIDN/g" "$SRC/$f" > "/etc/systemd/system/$f"
  chmod 0644 "/etc/systemd/system/$f"
done
systemctl daemon-reload
systemctl enable --now pageros-release-splash.path

# HDMI desktop on/off (tile + command). sudo is allowed for exactly these two commands.
install -m 0755 "$SRC/pageros-hdmi" "$SRC/pageros-hdmi-tile" /usr/local/bin/
install -d /usr/share/pageros/applications
install -m 0644 "$SRC/hdmi-desktop.desktop" /usr/share/pageros/applications/
TMP="$(mktemp)"
cat > "$TMP" <<RULE
$APP_USER ALL=(root) NOPASSWD: /usr/bin/systemctl enable --now lightdm.service, /usr/bin/systemctl disable --now lightdm.service
RULE
if visudo -cqf "$TMP"; then install -m 0440 "$TMP" /etc/sudoers.d/pageros-hdmi; else echo "    sudoers rule failed validation; skipped"; fi
rm -f "$TMP"

# Tiles: USB Keyboard (live HID typing), Keyring (secrets vault), Updates.
install -m 0755 "$SRC/pager-usbkbd" "$SRC/pager-keyring" "$SRC/pager-updates" /usr/local/bin/
install -m 0755 "$SRC/pager-update-apply" /usr/local/bin/
install -m 0644 "$SRC/usb-keyboard.desktop" "$SRC/keyring.desktop" "$SRC/updates.desktop" /usr/share/pageros/applications/
# The Updates tile runs its privileged steps through one root helper only.
TMP="$(mktemp)"
echo "$APP_USER ALL=(root) NOPASSWD: /usr/local/bin/pager-update-apply" > "$TMP"
if visudo -cqf "$TMP"; then install -m 0440 "$TMP" /etc/sudoers.d/pageros-updates; else echo "    updates sudoers rule failed validation; skipped"; fi
rm -f "$TMP"

# Settings pages: Network (nmcli), Bluetooth (bluetoothctl), Date & time
# (timedatectl). These run in the terminal from Settings and use sudo for the
# system tools only. Paths are resolved so the rule matches what the helpers run.
install -m 0755 "$SRC/pager-netctl" "$SRC/pager-btctl" "$SRC/pager-timectl" /usr/local/bin/
# Camera tile (the stock camera_app needs a libcamera version this OS dropped).
install -m 0755 "$SRC/pager-camera" /usr/local/bin/
install -m 0644 "$SRC/camera_app.desktop" /usr/share/pageros/applications/
NMCLI="$(command -v nmcli || echo /usr/bin/nmcli)"
BTCTL="$(command -v bluetoothctl || echo /usr/bin/bluetoothctl)"
TIMECTL="$(command -v timedatectl || echo /usr/bin/timedatectl)"
TMP="$(mktemp)"
cat > "$TMP" <<RULE
$APP_USER ALL=(root) NOPASSWD: $NMCLI, $BTCTL, $TIMECTL
RULE
if visudo -cqf "$TMP"; then install -m 0440 "$TMP" /etc/sudoers.d/pageros-settings; else echo "    settings sudoers rule failed validation; skipped"; fi
rm -f "$TMP"

echo "[2/3] Linger for $APP_USER (launcher runs from boot)"
loginctl enable-linger "$APP_USER"

if [ "$SWITCH" = 1 ]; then
  echo "[3/3] Making PagerOS the launcher"
  sudo -u "$APP_USER" XDG_RUNTIME_DIR="/run/user/$UIDN" systemctl --user daemon-reload
  # a test run started with systemd-run uses the same name: stop it first
  sudo -u "$APP_USER" XDG_RUNTIME_DIR="/run/user/$UIDN" systemctl --user stop pageros.service 2>/dev/null || true
  sudo -u "$APP_USER" XDG_RUNTIME_DIR="/run/user/$UIDN" /usr/local/bin/pageros-switch pageros
else
  echo "[3/3] Skipped switching (--no-switch)"
fi
echo "Done."
