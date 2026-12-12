#!/usr/bin/env python3
"""
Patches the stock AC8257 vendor image's /etc/audio_policy_volumes.xml to strip
7 proprietary AutoChips AUDIO_STREAM_* tags that cause Android 10 audioserver
to crash with SIGSEGV.

Usage:
  python3 scripts/patch_vendor_audio.py <stock_vendor.bin> <vendor_patched.bin>
"""

import os
import re
import shutil
import subprocess
import sys
import tempfile

AUTOCHIPS_STREAMS = (
    "AUDIO_STREAM_ALTERNATE",
    "AUDIO_STREAM_AUXIN",
    "AUDIO_STREAM_BACKCAR",
    "AUDIO_STREAM_BOOT",
    "AUDIO_STREAM_GIS",
    "AUDIO_STREAM_VIBSPK",
    "AUDIO_STREAM_VOICE_ASSISTANT",
)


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
    raise FileNotFoundError(f"'{name}' not found. Install e2fsprogs.")


def strip_autochips_streams(xml_text: str) -> str:
    for stream in AUTOCHIPS_STREAMS:
        # Remove <volume stream="AUDIO_STREAM_..." ...>...</volume> or self-closing tags
        xml_text = re.sub(
            rf'\s*<volume\b[^>]*stream="{stream}"[^>]*>.*?</volume>',
            "",
            xml_text,
            flags=re.DOTALL,
        )
        xml_text = re.sub(
            rf'\s*<volume\b[^>]*stream="{stream}"[^>]*/>',
            "",
            xml_text,
        )
    return xml_text


def main() -> None:
    if len(sys.argv) != 3:
        print(f"Usage: {sys.argv[0]} <stock_vendor.bin> <vendor_patched.bin>", file=sys.stderr)
        sys.exit(1)

    src_img, dst_img = sys.argv[1], sys.argv[2]
    debugfs = find_e2fs_tool("debugfs")
    e2fsck = find_e2fs_tool("e2fsck")

    shutil.copyfile(src_img, dst_img)

    with tempfile.TemporaryDirectory() as tmp:
        xml_path = os.path.join(tmp, "audio_policy_volumes.xml")
        subprocess.run(
            [debugfs, "-R", f"dump /etc/audio_policy_volumes.xml {xml_path}", dst_img],
            check=True,
        )
        orig = open(xml_path, "r", encoding="utf-8", errors="ignore").read()
        patched = strip_autochips_streams(orig)
        print(f"Stripped {len(orig) - len(patched)} bytes of proprietary AutoChips audio stream tags.")
        open(xml_path, "w", encoding="utf-8").write(patched)

        for cmd in (
            "rm /etc/audio_policy_volumes.xml",
            f"write {xml_path} /etc/audio_policy_volumes.xml",
            "set_inode_field /etc/audio_policy_volumes.xml mode 0100644",
            "ea_set /etc/audio_policy_volumes.xml security.selinux u:object_r:vendor_configs_file:s0\\000",
        ):
            subprocess.run([debugfs, "-w", "-R", cmd, dst_img], check=True)

    subprocess.run([e2fsck, "-fn", dst_img], check=True)
    print(f"Success! Patched vendor image ready at: {dst_img}")


if __name__ == "__main__":
    main()
