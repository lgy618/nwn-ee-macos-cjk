#!/usr/bin/env python3
"""On-disk binary patcher for NWN:EE nwmain (arm64, 8193.37-17).

Replaces 4 function prologues with a data-slot dispatch stub:
    ADRP X17, page(slot) ; ADD X17,X17,#lo12 ; LDR X17,[X17] ; CBNZ X17,+8 ; B trampoline ; BR X17
The slot (in __DATA segment tail) is filled at runtime by nwn_cht.dylib with the
hook address. With no dylib loaded the slot is 0 and the cave trampoline runs
the original code (game works unchanged).
"""
import struct, sys, shutil, os

# unslid addresses — build 89.8193.37-17 (arm64)
TARGETS = [
    # (name,             function,     slot,          trampoline cave)
    ("TextOut",         0x1000A2798, 0x10144FF80, 0x1010B7D00),
    ("CalcVis",         0x1000A2B70, 0x10144FF88, 0x1010B7D20),
    ("UpdateCaret",     0x1000A2E40, 0x10144FF90, 0x1010B7D40),
    ("LoadFromTTF",     0x1000AB8F4, 0x10144FF98, 0x1010B7D60),
    ("ToUTF8",          0x10023D1C0, 0x10144FFA0, 0x1010B7D80),
    ("NkAtlasAdd",      0x100B3DC98, 0x10144FFA8, 0x1010B7DA0),
    ("FromUTF8",        0x10023D478, 0x10144FFB0, 0x1010B7DC0),
]
PATCH_LEN = 24  # 6 instructions
TEXT_VM = 0x100000000          # __TEXT segment vmaddr
TEXT_FILEOFF = 0x0             # __TEXT fileoff
DATA_VM = 0x101148000          # __DATA segment vmaddr
DATA_FILEOFF = 0x1148000


def va2off(va, base=0):
    # only __TEXT and __DATA file-backed ranges needed (thin-slice offsets)
    if TEXT_VM <= va < TEXT_VM + 0x10B8000:
        return base + TEXT_FILEOFF + (va - TEXT_VM)
    if DATA_VM <= va < DATA_VM + 0x14000:
        return base + DATA_FILEOFF + (va - DATA_VM)
    raise ValueError(f"VA 0x{va:x} not file-backed")


def fat_arm64_base(d):
    """Return (slice_base, slice_size) for the arm64 slice of a FAT Mach-O."""
    magic = struct.unpack('>I', d[:4])[0]
    if magic in (0xCAFEBABE, 0xCAFEBABF):
        nfat = struct.unpack('>I', d[4:8])[0]
        for i in range(nfat):
            o = 8 + i * 20
            cputype, cpusub, off, size, align = struct.unpack('>IIIII', d[o:o+20])
            if cputype == 0x0100000C:  # CPU_TYPE_ARM64
                return off, size
        raise SystemExit("no arm64 slice in FAT binary")
    return 0, len(d)


def enc_adrp(rd, pc, target):
    page_delta = ((target & ~0xFFF) - (pc & ~0xFFF)) >> 12
    immlo = page_delta & 3
    immhi = (page_delta >> 2) & 0x7FFFF
    return 0x90000000 | (immlo << 29) | (immhi << 5) | rd


def enc_add_imm(rd, rn, imm12):
    return 0x91000000 | ((imm12 & 0xFFF) << 10) | (rn << 5) | rd


def enc_ldr(rt, rn):
    return 0xF9400000 | (0 << 10) | (rn << 5) | rt


def enc_cbnz(rt, offset_bytes):
    imm19 = (offset_bytes >> 2) & 0x7FFFF
    return 0xB5000000 | (imm19 << 5) | rt


def enc_b(offset_bytes):
    imm26 = (offset_bytes >> 2) & 0x3FFFFFF
    return 0x14000000 | imm26


def is_pc_relative(w):
    """Reject ADR/ADRP/B/BL/B.cond/CBZ/CBNZ/TBZ/TBNZ/LDR-literal."""
    if (w & 0x9F000000) == 0x10000000:   # ADR
        return True
    if (w & 0x9F000000) == 0x90000000:   # ADRP
        return True
    if (w & 0x7C000000) == 0x14000000:   # B / BL
        return True
    if (w & 0xFF000010) == 0x54000000:   # B.cond
        return True
    if (w & 0x7E000000) == 0x34000000:   # CBZ / CBNZ
        return True
    if (w & 0x7E000000) == 0x36000000:   # TBZ / TBNZ
        return True
    if (w & 0x3B000000) == 0x18000000:   # LDR literal
        return True
    return False


def patch(path, apply=True):
    d = bytearray(open(path, 'rb').read())
    base, slicesz = fat_arm64_base(d)
    print(f"arm64 slice base=0x{base:x} size=0x{slicesz:x}")
    for name, fn, slot, cave in TARGETS:
        fo = va2off(fn, base)
        orig = d[fo:fo + PATCH_LEN]
        words = list(struct.unpack('<6I', orig))
        for w in words:
            if is_pc_relative(w):
                raise SystemExit(f"{name}: prologue at 0x{fn:x} has PC-relative insn {w:08x}; "
                                 f"patch length needs adjusting")
        # trampoline: original 6 insns + B back to fn+24
        cf = va2off(cave, base)
        tri = list(words)
        tri.append(enc_b((fn + PATCH_LEN) - (cave + PATCH_LEN)))
        # dispatch stub at the function entry
        stub = [
            enc_adrp(17, fn + 0, slot),
            enc_add_imm(17, 17, slot & 0xFFF),
            enc_ldr(17, 17),
            enc_cbnz(17, 8),                       # if hook set, skip the B
            enc_b((cave) - (fn + 16)),             # else run original
            enc_br(17),
        ]
        if apply:
            d[cf:cf + 4 * len(tri)] = struct.pack(f'<{len(tri)}I', *tri)
            d[fo:fo + PATCH_LEN] = struct.pack('<6I', *stub[:6])
        print(f"{name:12s} fn=0x{fn:x} slot=0x{slot:x} cave=0x{cave:x}")
        print(f"    orig:  {' '.join(f'{w:08x}' for w in words)}")
        print(f"    stub:  {' '.join(f'{w:08x}' for w in stub)}")
        print(f"    tri:   {' '.join(f'{w:08x}' for w in tri)}")
    if apply:
        open(path, 'wb').write(d)
        print("patched:", path, "size", len(d))


def enc_br(rn):
    return 0xD61F0000 | (rn << 5)


if __name__ == '__main__':
    mode = sys.argv[1] if len(sys.argv) > 1 else 'patch'
    src = sys.argv[2]
    if mode == 'check':
        patch(src, apply=False)
    else:
        patch(src, apply=True)
