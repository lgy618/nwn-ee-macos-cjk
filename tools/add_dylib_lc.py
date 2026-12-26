#!/usr/bin/env python3
"""Insert an LC_LOAD_WEAK_DYLIB command into the arm64 slice of nwmain.

usage: add_dylib_lc.py <nwmain> <dylib-path> [--check]
Writes into the zero padding right after the load commands (before the first
section), so no existing bytes move except the 16-byte LC_CODE_SIGNATURE
command, which is shifted to stay last. Re-sign afterwards with codesign.
"""
import struct
import sys

LC_LOAD_DYLIB = 0xC
LC_LOAD_WEAK_DYLIB = 0x80000018
LC_CODE_SIGNATURE = 0x1D
LC_REEXPORT_DYLIB = 0x8000001F
LC_LOAD_UPWARD_DYLIB = 0x80000023
LC_LAZY_LOAD_DYLIB = 0x20


def parse_fat(d):
    magic = struct.unpack('>I', d[:4])[0]
    assert magic == 0xCAFEBABE, hex(magic)
    nfat = struct.unpack('>I', d[4:8])[0]
    for i in range(nfat):
        o = 8 + i * 20
        ct, cs, off, size, align = struct.unpack('>IIIII', d[o:o + 20])
        if ct == 0x0100000C:
            return off, size
    raise SystemExit('no arm64 slice')


def main():
    path, dylib = sys.argv[1], sys.argv[2]
    check = '--check' in sys.argv
    d = bytearray(open(path, 'rb').read())
    off, size = parse_fat(d)
    assert struct.unpack_from('<I', d, off)[0] == 0xFEEDFACF
    ncmds, sizeofcmds = struct.unpack_from('<II', d, off + 16)
    p = 32
    cmds = []
    for j in range(ncmds):
        cmd, cmdsize = struct.unpack_from('<II', d, off + p)
        cmds.append((p, cmd, cmdsize))
        if cmd in (LC_LOAD_DYLIB, LC_LOAD_WEAK_DYLIB, LC_REEXPORT_DYLIB, LC_LOAD_UPWARD_DYLIB, LC_LAZY_LOAD_DYLIB):
            no = struct.unpack_from('<I', d, off + p + 8)[0]
            nm = bytes(d[off + p + no: off + p + cmdsize]).split(b'\0')[0].decode()
            print(f'  existing load: {nm}')
            if nm == dylib:
                print('already present, nothing to do')
                return
        p += cmdsize
    assert p == 32 + sizeofcmds, (p, 32 + sizeofcmds)
    if check:
        print('check only')
        return
    # first section file offset (absolute within slice) -> room limit for load commands
    limit = None
    p = 32
    for j in range(ncmds):
        cmd, cmdsize = struct.unpack_from('<II', d, off + p)
        if cmd == 0x19:  # LC_SEGMENT_64
            nsects = struct.unpack_from('<I', d, off + p + 64)[0]
            q = p + 72
            for k in range(nsects):
                soff = struct.unpack_from('<I', d, off + q + 48)[0]
                if soff and (limit is None or soff < limit):
                    limit = soff
                q += 80
        p += cmdsize
    name_b = dylib.encode()
    cmdsize = (24 + len(name_b) + 1 + 7) & ~7
    cmd_blob = bytearray(cmdsize)
    struct.pack_into('<IIIIII', cmd_blob, 0, LC_LOAD_WEAK_DYLIB, cmdsize, 24, 2, 0x10000, 0x10000)
    cmd_blob[24:24 + len(name_b)] = name_b
    end = 32 + sizeofcmds
    # insert before LC_CODE_SIGNATURE if it is the last command, else append at end
    insert_at = end
    if cmds and cmds[-1][1] == LC_CODE_SIGNATURE:
        sig_off, sig_cmd, sig_size = cmds[-1]
        assert sig_size == 16
        assert all(b == 0 for b in d[off + end: off + end + cmdsize]), 'padding not zero'
        if limit is not None:
            assert end + cmdsize <= limit, 'no room for load command'
        sig_bytes = bytes(d[off + sig_off: off + sig_off + 16])
        d[off + sig_off: off + sig_off + cmdsize + 16] = cmd_blob + sig_bytes
        insert_at = sig_off
    else:
        assert all(b == 0 for b in d[off + end: off + end + cmdsize]), 'padding not zero'
        if limit is not None:
            assert end + cmdsize <= limit, 'no room for load command'
        d[off + end: off + end + cmdsize] = cmd_blob
    struct.pack_into('<II', d, off + 16, ncmds + 1, sizeofcmds + cmdsize)
    open(path, 'wb').write(d)
    print(f'added LC_LOAD_WEAK_DYLIB ({cmdsize} bytes) at slice offset {insert_at}; ncmds {ncmds}->{ncmds+1}, sizeofcmds {sizeofcmds}->{sizeofcmds+cmdsize}')


if __name__ == '__main__':
    main()
