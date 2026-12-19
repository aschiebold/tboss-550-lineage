#!/usr/bin/env bash
# One-shot post-boot setup script for Massimo T-Boss 550 running LineageOS 17.1.
# Run with USB ADB connected after first boot into LineageOS 17.1.
#
# Usage:
#   TIMEZONE=America/Chicago BT_OBD_MAC=66:1E:87:04:34:D2 ./scripts/deploy_device.sh [path/to/OsmAnd.apk]

set -euo pipefail

REPO_ROOT="$(cd "$(dirname "$0")/.." && pwd)"
TIMEZONE="${TIMEZONE:-America/Chicago}"
BT_OBD_MAC="${BT_OBD_MAC:-}"
OSMAND_APK="${1:-}"
BUILD_DIR="$REPO_ROOT/build"

mkdir -p "$BUILD_DIR"

echo "==> [1/5] Building freestanding AArch64 binaries (touch_cal, tboss_dashd, tboss_obdd, adb_exec)..."
python3 "$REPO_ROOT/scripts/build_elf.py" "$REPO_ROOT/src/touch_cal/touch_cal.c" "$BUILD_DIR/touch_cal"
python3 "$REPO_ROOT/scripts/build_elf.py" "$REPO_ROOT/src/dashd/tboss_dashd.c"   "$BUILD_DIR/tboss_dashd"
python3 "$REPO_ROOT/scripts/build_elf.py" "$REPO_ROOT/src/obdd/tboss_obdd.c"     "$BUILD_DIR/tboss_obdd"
python3 "$REPO_ROOT/scripts/build_elf.py" "$REPO_ROOT/src/obdd/adb_exec.c"       "$BUILD_DIR/adb_exec"

echo "==> [2/5] Waiting for ADB device..."
adb wait-for-device

echo "==> [3/5] Pushing binaries, index.html, and tboss_boot.sh..."
adb shell "su 0 mkdir -p /data/adb/dash"
adb push "$BUILD_DIR/touch_cal"             /data/local/tmp/touch_cal
adb push "$BUILD_DIR/tboss_dashd"           /data/local/tmp/tboss_dashd
adb push "$BUILD_DIR/tboss_obdd"            /data/local/tmp/tboss_obdd
adb push "$BUILD_DIR/adb_exec"              /data/local/tmp/adb_exec
adb push "$REPO_ROOT/src/dashd/index.html"  /data/local/tmp/index.html
adb push "$REPO_ROOT/scripts/tboss_boot.sh" /data/local/tmp/tboss_boot.sh

adb shell "su 0 sh -c '
  killall tboss_dashd tboss_obdd 2>/dev/null || true
  mv /data/local/tmp/touch_cal     /data/adb/touch_cal
  mv /data/local/tmp/tboss_dashd   /data/adb/dash/tboss_dashd
  mv /data/local/tmp/adb_exec      /data/adb/dash/adb_exec
  mv /data/local/tmp/index.html    /data/adb/dash/index.html
  mv /data/local/tmp/tboss_boot.sh /data/adb/tboss_boot.sh
  if [ -n \"$BT_OBD_MAC\" ]; then
    sed -i \"s/66:1E:87:04:34:D2/$BT_OBD_MAC/g\" /data/adb/tboss_boot.sh
  fi
  chmod 755 /data/adb/touch_cal /data/adb/dash/tboss_dashd /data/adb/dash/adb_exec /data/adb/tboss_boot.sh /data/local/tmp/tboss_obdd
  chmod 644 /data/adb/dash/index.html
'"

echo "==> [4/5] Configuring display, power, lockscreen, timezone ($TIMEZONE), NTP, and RTC..."
UTC_NOW="$(date -u +%m%d%H%M%Y.%S)"
adb shell "su 0 sh -c '
  wm density 160
  settings put system accelerometer_rotation 0
  settings put system user_rotation 0
  settings put system screen_off_timeout 2147483647
  settings put global stay_on_while_plugged_in 7
  settings put global adb_enabled 1
  settings put global device_provisioned 1
  settings put secure user_setup_complete 1
  locksettings set-disabled true 2>/dev/null || true
  setprop persist.sys.timezone $TIMEZONE
  settings put global auto_time 1
  settings put global auto_time_zone 0
  settings put global ntp_server pool.ntp.org
  date -u $UTC_NOW
  hwclock -w 2>/dev/null || true
'"

echo "==> [5/5] Running tboss_boot.sh live..."
adb shell "su 0 sh /data/adb/tboss_boot.sh"
sleep 2

if [[ -n "$OSMAND_APK" && -f "$OSMAND_APK" ]]; then
  echo "==> Installing OsmAnd~ from $OSMAND_APK..."
  adb install -r "$OSMAND_APK"
fi

echo "==> Launching dashboard on display..."
adb shell "am start -a android.intent.action.VIEW -d http://127.0.0.1:8080"

echo ""
echo "Done! Dashboard is live at http://127.0.0.1:8080 (and on your LAN at port 8080)."
