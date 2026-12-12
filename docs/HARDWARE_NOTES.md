# Hardware & Bring-Up Technical Notes (`AC8257V/WAB` / `825X_Pro`)

## 1. Why LineageOS 17.1 (Android 10)?

We tested multiple Treble GSIs on the stock Android 9 binary kernel (`Linux 4.9.117`, VNDK `28`):

| GSI Tested | Result | Root Cause |
|---|---|---|
| **LineageOS 20 (Android 13)** | Booted to `boot_completed=1`, SystemUI, Launcher3, and cameras, **but soft-rebooted every ~30s** | Android 12+ `keystore2` requires Linux 4.14+ Binder `BINDER_TXN_SECURITY_CTX` (`calling_sid`), which does not exist in the stock 4.9.117 kernel → `LockSettingsService` `AssertionError: 4`. |
| **LineageOS 18.1 (Android 11)** | Passed `FirstStageMount` & SELinux load, stalled in early `SecondStageMain` / `apexd-bootstrap` | Android 11 `apexd` / `cgroup2` expectations vs. 4.9.117 kernel. |
| **LineageOS 17.1 (Android 10)** | **100% stable, hands-free cold boot** | Uses `keystore` v1, native `/system/bin/adbd`, no `cgroup2` freezer, fits comfortably in the `2.0 GiB` `system` partition with >200 MiB free. |

---

## 2. Minimal PID 1 (`/init`) Shim

The stock kernel boots system-as-root with no `/dev` mounted yet. Our 736-byte freestanding AArch64 `/init` shim ([src/pid1/pid1.c](../src/pid1/pid1.c)):
1. Mounts `tmpfs` on `/dev`
2. Creates `/dev/null`, `/dev/zero`, `/dev/random`, `/dev/urandom`
3. **Intentionally does NOT pre-create `/dev/kmsg`** and closes fds `3..15` — earlier prototypes leaked an open `/dev/kmsg` fd without `O_CLOEXEC`, which SELinux remapped to `/null` in child processes and broke `zygote`.
4. `execve("/system/bin/init", argv, envp)`

---

## 3. Front & Rear Cameras (`ARM2` RTOS → Linux ISP Handoff)

On AutoChips `AC8257`, a secondary RTOS core (**ARM2**) boots instantly to display the boot logo and fast backup camera. While ARM2 is alive:
- ARM2 holds ownership of the `CMDQ` hardware blitter, `ISP` (`/dev/camera-isp`), `kd_camera_hw`, and the `TP2854` 4-channel AHD-to-MIPI decoder.
- `camerahalserver` loops printing `runtime.arm2.finish is n` and refuses to register cameras with `cameraserver`.
- `camhal3lite` fails with `open /dev/camera-isp fail (ENOENT)`.

To hand the hardware over to Linux cleanly (reversing `/vendor/bin/hw/vendor.autochips.hardware.backcar@1.0-service`):
1. Open `/dev/backcardrv` (`O_RDWR`) and call:
   - `ioctl(fd, 0x80044d06, 0)` — `sendReadyToArm2`
   - `ioctl(fd, 0x80044d15, 0)` — `IOCTL_BC_FORCE_STOP_ARM2`
   - `ioctl(fd, 0x80044d01, &status)` — `waitArm2Exit` (triggers the kernel to exit ARM2 and probe `ISP_Init` → `/dev/camera-isp`, `/dev/kd_camera_hw`, and `TP2854` sensor ID `0x2854`!)
2. Set property `runtime.arm2.finish=y` so `camerahalserver` registers all 7 HAL camera devices.
3. The two wired UTV AHD cameras are **Camera ID 9** and **Camera ID 11** (displayed side-by-side / switchable in `/vendor/priv-app/zkCamera`, `com.ts.zkcamera/.CameraActivity`).

`tboss_dashd` executes these 3 ioctls automatically at startup, and `tboss_boot.sh` sets `runtime.arm2.finish=y`.

---

## 4. Touchscreen Calibration (`/proc/forfan_touch_ctrl`)

The Forfan touch driver exposes `ioctl` command `0x752` on `/proc/forfan_touch_ctrl`, taking a 40-byte struct:

```c
struct touch_cal {
    uint16_t w, h;        // 1024, 600
    int32_t  cal[7];      // x' = (c0 + c1*x + c2*y) / c6
                          // y' = (c3 + c4*x + c5*y) / c6
    uint16_t vx, vy;      // 1024, 600
    int32_t  swap;        // 0 = no X/Y swap
};
```

On the Massimo T-Boss 550, the raw X axis is horizontally mirrored. Passing `1024 -1 0 0 0 1 1 0` applies `x' = 1024 - x`, `y' = y`, giving exact 1:1 touch alignment across the entire `1024×600` landscape panel.

---

## 5. Vendor Audio Fix

Stock `/vendor/etc/audio_policy_volumes.xml` contains 7 proprietary AutoChips stream types that Android 10's `audioserver` rejects with `SIGSEGV`:
- `AUDIO_STREAM_ALTERNATE`
- `AUDIO_STREAM_AUXIN`
- `AUDIO_STREAM_BACKCAR`
- `AUDIO_STREAM_BOOT`
- `AUDIO_STREAM_GIS`
- `AUDIO_STREAM_VIBSPK`
- `AUDIO_STREAM_VOICE_ASSISTANT`

[scripts/patch_vendor_audio.py](../scripts/patch_vendor_audio.py) strips these 7 tags cleanly while preserving the rest of the vendor partition.

---

## 6. Hardware eMMC Write Protection & `phh-on-boot.sh`

`system` (`mmcblk0p31`) and `vendor` (`mmcblk0p30`) reject runtime writes from Linux (`EIO -5`). All persistent changes to `system`/`vendor` must be flashed via `mtkclient` in Preloader mode.

To avoid ever needing to re-flash `system` for boot tweaks, we hook `sh /data/adb/tboss_boot.sh &` into `/system/bin/phh-on-boot.sh` once. Because `phh-on-boot.sh` runs in `u:r:phhsu_daemon:s0` and `/data` (`mmcblk0p40`) is fully writable at runtime, all future startup and dashboard edits happen live over ADB.
