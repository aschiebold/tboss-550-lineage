#!/usr/bin/env python3
"""
Patches a stock LineageOS 17.1 ARM64 A/B (bvS) Treble GSI image for the
Massimo T-Boss 550 (AutoChips AC8257V/WAB, Linux 4.9.117, VNDK 28, 2.0 GB system).

Requires:
  - clang (for building the minimal freestanding AArch64 /init shim)
  - e2fsprogs (debugfs, resize2fs, e2fsck)

Usage:
  python3 scripts/patch_lineage17_gsi.py <input_lineage17.img> <output_tboss.img>
"""

import json
import os
import shutil
import subprocess
import sys
import tempfile

SYSTEM_SIZE_BYTES = 2147483648  # Exact 2.0 GiB system partition on AC8257
REPO_ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))


def find_e2fs_tool(name: str) -> str:
    for p in (
        shutil.which(name),
        f"/opt/homebrew/opt/e2fsprogs/sbin/{name}",
        f"/usr/local/opt/e2fsprogs/sbin/{name}",
        f"/sbin/{name}",
        f"/usr/sbin/{name}",
    ):
        if p and os.path.exists(p):
            return p
    raise FileNotFoundError(
        f"'{name}' not found. Install e2fsprogs (macOS: brew install e2fsprogs, Debian/Ubuntu: sudo apt install e2fsprogs)."
    )


def debugfs_cmd(debugfs: str, img: str, cmd: str, write: bool = False) -> str:
    args = [debugfs] + (["-w"] if write else []) + ["-R", cmd, img]
    res = subprocess.run(args, capture_output=True, text=True)
    if res.returncode != 0:
        raise RuntimeError(f"debugfs '{cmd}' failed:\n{res.stderr}")
    return res.stdout


def replace_file(debugfs: str, img: str, remote_path: str, local_path: str, mode: str, selinux: str) -> None:
    debugfs_cmd(debugfs, img, f"rm {remote_path}", write=True)
    debugfs_cmd(debugfs, img, f"write {local_path} {remote_path}", write=True)
    debugfs_cmd(debugfs, img, f"set_inode_field {remote_path} mode {mode}", write=True)
    debugfs_cmd(debugfs, img, f"ea_set {remote_path} security.selinux {selinux}\\000", write=True)


def main() -> None:
    if len(sys.argv) != 3:
        print(f"Usage: {sys.argv[0]} <input_lineage17.img> <output_tboss.img>", file=sys.stderr)
        sys.exit(1)

    src_img, dst_img = sys.argv[1], sys.argv[2]
    debugfs = find_e2fs_tool("debugfs")
    resize2fs = find_e2fs_tool("resize2fs")
    e2fsck = find_e2fs_tool("e2fsck")

    with tempfile.TemporaryDirectory() as tmp:
        # 1. Build freestanding AArch64 /init shim
        pid1_bin = os.path.join(tmp, "pid1")
        subprocess.run(
            [
                sys.executable,
                os.path.join(REPO_ROOT, "scripts", "build_elf.py"),
                os.path.join(REPO_ROOT, "src", "pid1", "pid1.c"),
                pid1_bin,
            ],
            check=True,
        )

        # 2. Copy and resize image to exact 2.0 GiB
        print(f"Copying {src_img} -> {dst_img}...")
        shutil.copyfile(src_img, dst_img)
        subprocess.run([e2fsck, "-fy", dst_img], check=False)
        subprocess.run([resize2fs, dst_img, "524288"], check=True)  # 524288 * 4K = 2 GiB
        with open(dst_img, "r+b") as f:
            f.truncate(SYSTEM_SIZE_BYTES)

        # 3. Replace /init with our PID 1 shim
        print("Installing /init PID 1 shim...")
        replace_file(debugfs, dst_img, "/init", pid1_bin, "0100755", "u:object_r:init_exec:s0")

        # 4. Create /avm mountpoint expected by stock vendor fstab
        print("Creating /avm mountpoint...")
        try:
            debugfs_cmd(debugfs, dst_img, "mkdir /avm", write=True)
        except RuntimeError:
            pass
        debugfs_cmd(debugfs, dst_img, "set_inode_field /avm mode 040755", write=True)
        debugfs_cmd(debugfs, dst_img, "ea_set /avm security.selinux u:object_r:rootfs:s0\\000", write=True)

        # 5. Strip unsupported cgroups (blkio, memory) from /system/etc/cgroups.json
        print("Patching /system/etc/cgroups.json...")
        cg_path = os.path.join(tmp, "cgroups.json")
        debugfs_cmd(debugfs, dst_img, f"dump /system/etc/cgroups.json {cg_path}")
        cg = json.load(open(cg_path))
        cg["Cgroups"] = [c for c in cg.get("Cgroups", []) if c.get("Controller") not in ("blkio", "memory")]
        with open(cg_path, "w") as f:
            json.dump(cg, f, indent=2)
            f.write("\n")
        replace_file(debugfs, dst_img, "/system/etc/cgroups.json", cg_path, "0100644", "u:object_r:system_file:s0")

        # 6. Disable reboot_on_failure in /system/etc/init/bpfloader.rc
        print("Patching /system/etc/init/bpfloader.rc...")
        bpf_path = os.path.join(tmp, "bpfloader.rc")
        debugfs_cmd(debugfs, dst_img, f"dump /system/etc/init/bpfloader.rc {bpf_path}")
        bpf_txt = open(bpf_path).read().replace("reboot_on_failure", "# reboot_on_failure")
        open(bpf_path, "w").write(bpf_txt)
        replace_file(debugfs, dst_img, "/system/etc/init/bpfloader.rc", bpf_path, "0100644", "u:object_r:system_file:s0")

        # 7. Patch /system/etc/init/vndk.rc for VNDK 28 + USB gadget role
        print("Patching /system/etc/init/vndk.rc...")
        vndk_path = os.path.join(tmp, "vndk.rc")
        debugfs_cmd(debugfs, dst_img, f"dump /system/etc/init/vndk.rc {vndk_path}")
        vndk_txt = open(vndk_path).read()
        addon = (
            "\n# Massimo T-Boss 550 (AC8257) overrides\n"
            "on early-init\n"
            "    setprop persist.sys.vndk 28\n"
            "    setprop sys.usb.controller musb-hdrc\n"
            "    write /sys/class/dual_role_usb/dual-role-usb20/data_role device\n"
        )
        if "musb-hdrc" not in vndk_txt:
            vndk_txt += addon
        open(vndk_path, "w").write(vndk_txt)
        replace_file(debugfs, dst_img, "/system/etc/init/vndk.rc", vndk_path, "0100644", "u:object_r:system_file:s0")

        # 8. Patch /system/build.prop for ADB + software OMX fallback
        print("Patching /system/build.prop...")
        bprop_path = os.path.join(tmp, "build.prop")
        debugfs_cmd(debugfs, dst_img, f"dump /system/build.prop {bprop_path}")
        bprop_txt = open(bprop_path).read()
        for line in (
            "persist.sys.usb.config=adb",
            "ro.adb.secure=0",
            "debug.stagefright.ccodec=0",
            "debug.stagefright.omx_default_rank=0",
        ):
            if line not in bprop_txt:
                bprop_txt += f"\n{line}"
        bprop_txt += "\n"
        open(bprop_path, "w").write(bprop_txt)
        replace_file(debugfs, dst_img, "/system/build.prop", bprop_path, "0100600", "u:object_r:system_file:s0")

        # 9. Hook /data/adb/tboss_boot.sh into /system/bin/phh-on-boot.sh
        print("Hooking /data/adb/tboss_boot.sh into /system/bin/phh-on-boot.sh...")
        phh_path = os.path.join(tmp, "phh-on-boot.sh")
        debugfs_cmd(debugfs, dst_img, f"dump /system/bin/phh-on-boot.sh {phh_path}")
        phh_txt = open(phh_path).read()
        hook = "sh /data/adb/tboss_boot.sh &\n"
        if "tboss_boot.sh" not in phh_txt:
            lines = phh_txt.splitlines(keepends=True)
            lines.insert(1, hook)
            phh_txt = "".join(lines)
        open(phh_path, "w").write(phh_txt)
        replace_file(debugfs, dst_img, "/system/bin/phh-on-boot.sh", phh_path, "0100755", "u:object_r:phhsu_exec:s0")

        # 10. Final filesystem consistency check
        print("Running e2fsck -fn...")
        subprocess.run([e2fsck, "-fn", dst_img], check=True)
        print(f"\nSuccess! Patched 2.0 GiB LineageOS 17.1 image ready at: {dst_img}")


if __name__ == "__main__":
    main()
