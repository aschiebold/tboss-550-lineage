#!/system/bin/sh
# Runs automatically on every cold boot via /system/bin/phh-on-boot.sh
# Lives on /data/adb/tboss_boot.sh so it can be edited live without reflashing /system.

# 1. Calibrate 1024x600 touchscreen (un-mirror X axis)
/data/adb/touch_cal 1024 -1 0 0 0 1 1 0

# 2. Signal camerahalserver that ARM2 RTOS handoff is complete
setprop runtime.arm2.finish y

# 3. Enable Wi-Fi ADB on port 5555 for cable-free updates
setprop service.adb.tcp.port 5555

# 4. Start T-Boss telemetry & camera-unlock daemon (unlocks ARM2 -> /dev/camera-isp + serves :8080)
setsid /data/adb/dash/tboss_dashd </dev/null >/dev/null 2>&1 &
