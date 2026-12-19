#!/system/bin/sh
# Runs automatically on every cold boot via /system/bin/phh-on-boot.sh
# Lives on /data/adb/tboss_boot.sh so it can be edited live without reflashing /system.

# 1. Calibrate 1024x600 touchscreen (un-mirror X axis)
/data/adb/touch_cal 1024 -1 0 0 0 1 1 0

# 2. Signal camerahalserver that ARM2 RTOS handoff is complete
setprop runtime.arm2.finish y

# 3. Enable Wi-Fi / local TCP ADB on port 5555
setprop service.adb.tcp.port 5555

# 4. Start T-Boss CAN telemetry & camera-unlock daemon (serves :8080)
setsid /data/adb/dash/tboss_dashd </dev/null >/dev/null 2>&1 &

# 5. Auto-start Bluetooth SPP OBD2 daemon (tboss_obdd) in shell context once adbd + BT are up
(
  sleep 12
  for i in 1 2 3 4 5; do
    if ! pidof tboss_obdd >/dev/null 2>&1; then
      /data/adb/dash/adb_exec "setsid /data/local/tmp/tboss_obdd 66:1E:87:04:34:D2 </dev/null >/dev/null 2>&1 & sleep 1"
    fi
    pidof tboss_obdd >/dev/null 2>&1 && break
    sleep 5
  done
) </dev/null >/dev/null 2>&1 &
