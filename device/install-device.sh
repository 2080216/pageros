#!/bin/bash
# Install PagerOS on a CardputerZero and make it the launcher.
#
#   sudo bash install-device.sh [--user NAME] [--no-switch]
#
# Files: /usr/local/lib/pageros/{pageros,pageros-store}, /usr/local/bin/pageros-switch,
# /etc/systemd/user/{pageros,pageros-fallback}.service, and
# /etc/systemd/system/pageros-release-splash.{path,service} (stops M5's boot
# logo, which otherwise keeps the LCD until the stock launcher starts). The stock M5 launcher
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
         pageros-release-splash.path pageros-release-splash.service; do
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
