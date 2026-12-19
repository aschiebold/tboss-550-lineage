#!/usr/bin/env python3
"""
Minimal freestanding AArch64 ELF64 builder.

Compiles a single freestanding C file with clang (--target=aarch64-linux-gnu)
and links it into a static, zero-dependency Linux AArch64 ELF executable
without requiring the Android NDK or an AArch64 system linker.

Usage:
    python3 scripts/build_elf.py <input.c> <output_elf>
"""

import os
import shutil
import struct
import subprocess
import sys


def build_elf(c_path: str, out_path: str) -> None:
    clang = shutil.which("clang") or "/usr/bin/clang"
    os.makedirs(os.path.dirname(os.path.abspath(out_path)), exist_ok=True)
    obj_path = out_path + ".o"

    subprocess.run(
        [
            clang,
            "--target=aarch64-linux-gnu",
            "-Os",
            "-ffreestanding",
            "-fno-asynchronous-unwind-tables",
            "-fno-stack-protector",
            "-fno-ident",
            "-c",
            c_path,
            "-o",
            obj_path,
        ],
        check=True,
    )

    with open(obj_path, "rb") as f:
        obj = f.read()

    (e_shoff,) = struct.unpack_from("<Q", obj, 40)
    e_shentsize, e_shnum, e_shstrndx = struct.unpack_from("<HHH", obj, 58)
    secs = [
        struct.unpack_from("<IIQQQQIIQQ", obj, e_shoff + i * e_shentsize)
        for i in range(e_shnum)
    ]
    shstr_off = secs[e_shstrndx][4]

    def sec_name(s):
        return obj[shstr_off + s[0] : obj.find(b"\x00", shstr_off + s[0])].decode()

    sec_map = {sec_name(s): (idx, s) for idx, s in enumerate(secs)}

    BASE_VA = 0x400000
    cur_off = 0x100
    layout = {}
    image = bytearray(cur_off)

    for name, (idx, s) in sec_map.items():
        if name == ".text" or name.startswith(".rodata") or name.startswith(".data"):
            align = max(16, s[8])
            pad = (-cur_off) & (align - 1)
            image.extend(b"\x00" * pad)
            cur_off += pad
            layout[idx] = (name, BASE_VA + cur_off, cur_off)
            data = obj[s[4] : s[4] + s[5]]
            image.extend(data)
            cur_off += len(data)

    for name, (idx, s) in sec_map.items():
        if name == ".bss":
            align = max(16, s[8])
            pad = (-cur_off) & (align - 1)
            image.extend(b"\x00" * pad)
            cur_off += pad
            layout[idx] = (name, BASE_VA + cur_off, cur_off)
            image.extend(b"\x00" * s[5])
            cur_off += s[5]

    _, sym_s = sec_map[".symtab"]
    syms = [
        struct.unpack_from("<IBBHQQ", obj, off)
        for off in range(sym_s[4], sym_s[4] + sym_s[5], 24)
    ]
    _, str_s = sec_map[".strtab"]

    def sym_str(off):
        return obj[str_s[4] + off : obj.find(b"\x00", str_s[4] + off)].decode()

    for rsec_name, (_, rel_s) in sec_map.items():
        if not rsec_name.startswith(".rela."):
            continue
        target_sec_name = rsec_name[5:]
        if target_sec_name not in sec_map or sec_map[target_sec_name][0] not in layout:
            continue
        _, base_va, base_off = layout[sec_map[target_sec_name][0]]
        for off in range(rel_s[4], rel_s[4] + rel_s[5], 24):
            r_offset, r_info, r_addend = struct.unpack_from("<QQq", obj, off)
            r_sym, r_type = r_info >> 32, r_info & 0xFFFFFFFF
            st_name, _, _, st_shndx, st_val, _ = syms[r_sym]
            target_va = layout[st_shndx][1] + st_val + r_addend
            pc_off, pc_va = base_off + r_offset, base_va + r_offset
            if r_type == 257:  # R_AARCH64_ABS64
                struct.pack_into("<Q", image, pc_off, target_va)
                continue
            (insn,) = struct.unpack_from("<I", image, pc_off)
            if r_type == 275:  # R_AARCH64_ADR_PREL_PG_HI21
                page_diff = ((target_va & ~0xFFF) - (pc_va & ~0xFFF)) >> 12
                insn = (
                    (insn & 0x9F00001F)
                    | ((page_diff & 3) << 29)
                    | (((page_diff >> 2) & 0x7FFFF) << 5)
                )
                struct.pack_into("<I", image, pc_off, insn)
            elif r_type == 277:  # R_AARCH64_ADD_ABS_LO12_NC
                insn = (insn & 0xFFC003FF) | ((target_va & 0xFFF) << 10)
                struct.pack_into("<I", image, pc_off, insn)
            elif r_type in (282, 283):  # R_AARCH64_JUMP26 / CALL26
                disp = (target_va - pc_va) >> 2
                insn = (insn & 0xFC000000) | (disp & 0x03FFFFFF)
                struct.pack_into("<I", image, pc_off, insn)
            elif r_type in (278, 284, 285, 286, 299):  # LDST*_ABS_LO12_NC
                shift = {278: 0, 284: 1, 285: 2, 286: 3, 299: 4}[r_type]
                imm12 = (target_va & 0xFFF) >> shift
                insn = (insn & 0xFFC003FF) | (imm12 << 10)
                struct.pack_into("<I", image, pc_off, insn)
            else:
                raise RuntimeError(
                    f"Unsupported AArch64 relocation {r_type} for {sym_str(st_name)}"
                )

    entry_va = next(
        layout[st_shndx][1] + st_val
        for st_name, _, _, st_shndx, st_val, _ in syms
        if sym_str(st_name) == "_start"
    )
    ehdr = struct.pack(
        "<16sHHIQQQIHHHHHH",
        b"\x7fELF\x02\x01\x01" + b"\x00" * 9,
        2,
        183,
        1,
        entry_va,
        64,
        0,
        0,
        64,
        56,
        2,
        64,
        0,
        0,
    )
    phdr = struct.pack(
        "<IIQQQQQQ", 1, 7, 0, BASE_VA, BASE_VA, len(image), len(image), 0x1000
    )
    phdr_stack = struct.pack(
        "<IIQQQQQQ", 0x6474E551, 6, 0, 0, 0, 0, 0, 16
    )
    image[0:64] = ehdr
    image[64:120] = phdr
    image[120:176] = phdr_stack

    with open(out_path, "wb") as f:
        f.write(image)
    os.chmod(out_path, 0o755)
    os.remove(obj_path)
    print(f"Built {out_path}: {len(image)} bytes (entry {hex(entry_va)})")


if __name__ == "__main__":
    if len(sys.argv) != 3:
        print(f"Usage: {sys.argv[0]} <input.c> <output_elf>", file=sys.stderr)
        sys.exit(1)
    build_elf(sys.argv[1], sys.argv[2])
