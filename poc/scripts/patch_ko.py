#!/usr/bin/env python3
"""Rewrite a kernel module's undefined symbols as absolute addresses.

The KernelSU module is linked against a symbol table that the loader would
otherwise resolve through the kernel's export table, which also means passing
the modversion CRC check.  Both are avoided by turning every undefined symbol
we know the offset of into SHN_ABS at kbase + offset, so the loader writes the
final address into the relocation directly.

This is the offline equivalent of app/.../ElfPatch.java.

    patch_ko.py kernelsu.ko out.ko ksu_syms.tsv 0xffffffae4a080000
"""
import struct
import sys

SHT_SYMTAB = 2
SHN_ABS = 0xFFF1
SYM_ENT = 24


def load_syms(path):
    syms = {}
    with open(path, "r", errors="replace") as f:
        for line in f:
            line = line.strip()
            if not line or line.startswith("#"):
                continue
            parts = line.split()
            if len(parts) < 2:
                continue
            try:
                syms[parts[0]] = int(parts[1], 16)
            except ValueError:
                pass
    return syms


def patch(src, dst, syms, kbase):
    data = bytearray(open(src, "rb").read())
    if data[:4] != b"\x7fELF" or data[4] != 2 or data[5] != 1:
        raise SystemExit("not a little-endian ELF64")

    shoff = struct.unpack_from("<Q", data, 0x28)[0]
    shentsize = struct.unpack_from("<H", data, 0x3A)[0]
    shnum = struct.unpack_from("<H", data, 0x3C)[0]

    patched = 0
    for i in range(shnum):
        sh = shoff + i * shentsize
        if struct.unpack_from("<I", data, sh + 4)[0] != SHT_SYMTAB:
            continue
        sym_off = struct.unpack_from("<Q", data, sh + 0x18)[0]
        sym_size = struct.unpack_from("<Q", data, sh + 0x20)[0]
        link = struct.unpack_from("<I", data, sh + 0x28)[0]
        str_off = struct.unpack_from("<Q", data, shoff + link * shentsize + 0x18)[0]

        for k in range(sym_size // SYM_ENT):
            off = sym_off + k * SYM_ENT
            st_name = struct.unpack_from("<I", data, off)[0]
            st_shndx = struct.unpack_from("<H", data, off + 6)[0]
            if st_shndx != 0 or st_name == 0:
                continue
            start = str_off + st_name
            end = data.index(b"\0", start)
            name = data[start:end].decode("ascii", "replace")
            rel = syms.get(name)
            if rel is None:
                continue
            struct.pack_into("<H", data, off + 6, SHN_ABS)
            struct.pack_into("<Q", data, off + 8, kbase + rel)
            patched += 1

    open(dst, "wb").write(data)
    return patched


def main():
    if len(sys.argv) != 5:
        raise SystemExit(__doc__.strip().splitlines()[-1].strip())
    src, dst, tsv, kbase = sys.argv[1], sys.argv[2], sys.argv[3], int(sys.argv[4], 0)
    n = patch(src, dst, load_syms(tsv), kbase)
    print(f"patched {n} symbols at kbase={kbase:#x} -> {dst}")
    if n == 0:
        raise SystemExit("no symbol matched; the table does not belong to this module")


if __name__ == "__main__":
    main()
