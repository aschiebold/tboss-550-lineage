# Massimo T-Boss 550 — LineageOS 17.1 + Live CAN Dashboard + Cameras

Open-source, zero-bloatware Android 10 (**LineageOS 17.1**) conversion for the **Massimo T-Boss 550 UTV** Android head unit (`825X_Pro` / AutoChips-MediaTek `AC8257V/WAB`), complete with:

- **Clean LineageOS 17.1 (Android 10)** — 100% hands-free cold boot, no stock bloatware, no Google services required
- **Live CAN / MCU Vehicle Telemetry Dashboard** — freestanding ~30 KB AArch64 daemon (`tboss_dashd`) + local web UI (`http://127.0.0.1:8080`) reading live RPM, Speed, Gear, 2WD/4WD/Diff Mode, Coolant Temp, Fuel %, Battery Voltage, Odometer, Lamps, and J1939 Fault Codes straight from the UTV's MCU UART (`/dev/ttyS2` @ `38400` baud)
- **Front & Rear AHD Cameras Working** — unlocks the secondary `ARM2` RTOS core so the `TP2854` 4-channel AHD-to-MIPI decoder (`Camera ID 9` & `Camera ID 11`) works natively, with a **1-tap `CAMERAS` button** on the dashboard
- **1:1 Touchscreen Calibration** — fixes the X-axis mirror via `/proc/forfan_touch_ctrl` (`ioctl 0x752`) automatically on every boot
- **Fixed Audio** — strips proprietary AutoChips XML stream tags so Android 10 `audioserver` runs cleanly
- **OsmAnd~ Offline Maps** — FOSS navigation via F-Droid

> **Note:** No copyrighted stock firmware images or LineageOS GSI binaries are hosted in this repository. All scripts patch images you back up from your own unit and download from upstream open-source releases.

---

## Hardware Target

| Component | Details |
|---|---|
| Vehicle | Massimo T-Boss 550 UTV |
| Head Unit Model | `825X_Pro` (AutoChips / MediaTek `AC8257V/WAB`, `MT6761`/`AC8257` family) |
| Stock Kernel | Linux `4.9.117` (Android 9 / VNDK `28`, `arm64-v8a`) |
| Display | `1024×600` landscape (`160` DPI) |
| `system` Partition | Exact `2.0 GiB` (`2,147,483,648` bytes, `mmcblk0p31`) |
| `vendor` Partition | `mmcblk0p30` (hardware write-protected from Linux; flashed via MediaTek Preloader) |
| MCU / CAN UART | `/dev/ttyS2` @ `38400` baud (MCU firmware `STCG5.231024`, protocol `CCanJnzqStcTS` / `Jnzq_Ts_Sub_lh_Massimo`) |
| Cameras | `TP2854` 4-ch AHD-to-MIPI (`Camera ID 9` & `11`), gated by `ARM2` RTOS (`/dev/backcardrv`) |

> Why LineageOS 17.1 (Android 10) instead of Android 11/13? See [docs/HARDWARE_NOTES.md](docs/HARDWARE_NOTES.md) for the full technical breakdown (Android 12+ `keystore2` requires Linux 4.14+ `BINDER_TXN_SECURITY_CTX` which is absent in the stock 4.9.117 binary kernel).

---

## Prerequisites (Host Machine: macOS or Linux)

1. **Tools:**
   - `python3` (3.9+)
   - `clang` (macOS Xcode Command Line Tools or Linux `clang` — no Android NDK needed!)
   - `adb` (`android-platform-tools`)
   - `e2fsprogs` (`debugfs`, `resize2fs`, `e2fsck`)
     - macOS: `brew install e2fsprogs android-platform-tools`
     - Ubuntu/Debian: `sudo apt install clang e2fsprogs adb`
   - [mtkclient](https://github.com/bkerler/mtkclient) (for MediaTek Preloader backup & flashing)
2. **Upstream Open-Source Downloads (not included in repo):**
   - **LineageOS 17.1 ARM64 A/B (`bvS`) Treble GSI:** `lineage-17.1-20210808-UNOFFICIAL-treble_arm64_bvS.img.xz` (AndyYan's LineageOS 17.1 Treble GSI; decompress with `xz -dk` to get the `.img`)
   - **OsmAnd~ (optional, for offline maps):** Download the latest FOSS APK from [F-Droid](https://f-droid.org/packages/net.osmand.plus/)

---

## Step 1: Full Stock Backup (DO NOT SKIP)

Because `system` and `vendor` are hardware write-protected at runtime, all flashing and full backups are done in MediaTek **Preloader** mode using `mtkclient`.

1. Connect a USB-A to USB-A data cable from your laptop to the head unit's USB port (the one wired to the SoC OTG port).
2. Arm `mtkclient` to dump all critical partitions (and keep them untouched in a `backups/` folder):
   ```bash
   python3 mtk.py r boot,vbmeta,vendor,system,para,metazone,nvdata,nvram \
     backups/boot.bin,backups/vbmeta.bin,backups/vendor.bin,backups/system.bin,backups/para.bin,backups/metazone.bin,backups/nvdata.bin,backups/nvram.bin
   ```
3. To enter Preloader mode:
   - **If ADB is currently available:** run `adb reboot` while `mtk.py` is waiting.
   - **If booting cold:** make sure the UTV key is **OFF**, disconnect the UTV battery for 5 seconds, reconnect the battery, plug in USB, and turn the key **ON** while `mtk.py` is waiting.
4. Save `backups/` somewhere safe — you can always restore 100% to stock by flashing `backups/system.bin` and `backups/vendor.bin` back.

---

## Step 2: Patch LineageOS 17.1 GSI & Stock Vendor Image

Run both automated patchers from the root of this repository:

```bash
# 1. Patch LineageOS 17.1 GSI -> exact 2.0 GiB T-Boss image
python3 scripts/patch_lineage17_gsi.py \
  /path/to/lineage-17.1-20210808-UNOFFICIAL-treble_arm64_bvS.img \
  build/lineage17_tboss.img

# 2. Patch stock vendor.bin audio XML (fixes Android 10 audioserver crash)
python3 scripts/patch_vendor_audio.py \
  backups/vendor.bin \
  build/vendor_patched.bin
```

What `patch_lineage17_gsi.py` does automatically:
- Compiles [src/pid1/pid1.c](src/pid1/pid1.c) into a 736-byte static AArch64 `/init` shim (mounts `tmpfs` on `/dev`, creates base nodes without leaking `/dev/kmsg`, closes fds 3..15, execs `/system/bin/init`)
- Resizes the ext4 filesystem to exact `2.0 GiB` (`524,288` 4K blocks)
- Creates `/avm` mountpoint required by the stock vendor fstab
- Strips unsupported `blkio` and `memory` cgroups from `/system/etc/cgroups.json`
- Disables `reboot_on_failure` in `/system/etc/init/bpfloader.rc`
- Configures `persist.sys.vndk=28` and `musb-hdrc` USB device role in `/system/etc/init/vndk.rc`
- Enables ADB and software OMX fallback in `/system/build.prop`
- Hooks `sh /data/adb/tboss_boot.sh &` into `/system/bin/phh-on-boot.sh` so future boot tweaks live on writable `/data` (never needing another `/system` flash!)

---

## Step 3: Flash `system` & `vendor` via `mtkclient`

1. Flash both patched images in Preloader mode:
   ```bash
   python3 mtk.py w system,vendor build/lineage17_tboss.img,build/vendor_patched.bin
   ```
2. **Important (First Boot Only):** Wipe `userdata` so LineageOS 17.1 starts cleanly without leftover stock Android 9 app data:
   ```bash
   python3 mtk.py e userdata
   ```
3. **Power-cycle out of DA mode:**
   Because `mtkclient` disables the hardware watchdog while in DA mode, a simple key off/on only drops ACC (constant +12V B+ keeps the SoC in DA mode).
   - Unplug USB, turn UTV key **OFF**.
   - Press the bezel **RST** pinhole (if present) or disconnect the UTV battery for 5 seconds and reconnect it.
   - Turn key **ON** — the unit will boot straight into LineageOS 17.1!

---

## Step 4: Post-Boot Device Setup (Touch, Clock, Cameras, Live CAN Dashboard)

Once LineageOS 17.1 reaches the home screen, plug the USB cable back in and run the one-shot deploy script:

```bash
TIMEZONE=America/Chicago ./scripts/deploy_device.sh /path/to/OsmAnd.apk
```

*(Omit the OsmAnd APK argument if you want to install it later.)*

This script will:
1. Compile `touch_cal` and `tboss_dashd` (freestanding AArch64 ELFs, no NDK needed)
2. Push `touch_cal`, `tboss_dashd`, `index.html`, and `tboss_boot.sh` to `/data/adb/`
3. Lock display to `1024×600` landscape (`160` DPI), disable lockscreen & screen sleep, and skip SetupWizard
4. Set timezone, `pool.ntp.org`, sync current UTC time, and write it to the hardware RTC (`hwclock -w`)
5. Run `/data/adb/tboss_boot.sh` live — immediately calibrating the touchscreen, unlocking `ARM2` so both cameras (`Camera ID 9` & `11`) come online, starting `tboss_dashd`, and popping open `http://127.0.0.1:8080` on the screen!

### Pinning the Dashboard to the Home Screen
1. On the display, open the **Browser** app and navigate to `http://127.0.0.1:8080` (already opened by `deploy_device.sh`).
2. Tap the **3-dot menu → Add to Home screen** to create a **T-Boss Dash** icon next to OsmAnd~.
3. Tap the blue **`CAMERAS`** button in the top-right of the dashboard anytime to launch the front/rear camera view (`com.ts.zkcamera/.CameraActivity`).

---

## Updating the Dashboard Later (No Reflashing Required!)

Because `/data/adb/dash/index.html`, `/data/adb/dash/tboss_dashd`, and `/data/adb/tboss_boot.sh` all live on `/data`, you can customize the dashboard UI (`src/dashd/index.html`) anytime and re-run `./scripts/deploy_device.sh` over USB (or Wi-Fi ADB on `:5555`). Changes take effect immediately with zero reboot!

---

## Troubleshooting

- **Stuck on blank screen after `mtkclient` flash:** `mtkclient` disables the watchdog in DA mode; key off/on only cuts ACC. Unplug USB, turn key OFF, pull battery for 5s (or hit bezel RST pinhole), reconnect, and turn key ON.
- **Touchscreen is mirrored left/right:** Run `adb shell "su 0 /data/adb/touch_cal 1024 -1 0 0 0 1 1 0"` (already included in `tboss_boot.sh`).
- **Cameras fail with `open /dev/camera-isp fail`:** `ARM2` hasn't been released yet. Ensure `tboss_dashd` ran (it calls the `/dev/backcardrv` exit ioctls) and `getprop runtime.arm2.finish` returns `y`.
- **Dashboard shows voltage (`13.x V`) but `RPM`/`Speed`/`Odo` are `--` / `0xFF`:** Ensure the UTV key is in **RUN** (not just ACC) and `tboss_dashd` sent the Massimo CAN start command (`2E 83 01 01 7A`).
- **Restore 100% to Stock:** Boot into Preloader and run `python3 mtk.py w system,vendor backups/system.bin,backups/vendor.bin && python3 mtk.py e userdata`.

---

## Documentation

- [docs/CAN_PROTOCOL.md](docs/CAN_PROTOCOL.md) — Full reverse-engineered MCU (`23 xx`) & Massimo CAN (`2E 09 11`) protocol specification
- [docs/HARDWARE_NOTES.md](docs/HARDWARE_NOTES.md) — Kernel/VNDK analysis, `ARM2` camera handoff, Forfan touch calibration math, and vendor audio XML fix

## License

MIT — see [LICENSE](LICENSE).
