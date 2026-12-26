#!/usr/bin/env python3
"""Patch all NWN:EE premium modules (.mod) and their resource packs (.hak) with
Simplified Chinese text.

Usage:
    python3 translate_premium.py <map.json> <game dir> [--restore]

<game dir> is the NWN:EE install root (the folder containing bin/ data/ lang/).
Original files are backed up to <game dir>/backup_premium_zh/ on first run.
With --restore, copies the backup back into place and exits.
"""
import os
import shutil
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from apply_premium import main as apply_one
from erf import Erf
import gff

GFFMAGIC = (b'DLG ', b'UTC ', b'UTI ', b'GIT ', b'JRL ', b'IFO ', b'ARE ',
            b'UTP ', b'UTE ', b'UTD ', b'UTM ', b'UTW ')

MOD_DIR = "data/mod"
HAK_DIR = "data/hk"
BACKUP = "backup_premium_zh"
HAK_NAMES = ("km_resources.hak", "sg_resources.hak", "ww_resources.hak")


def targets(game):
    out = []
    md = os.path.join(game, MOD_DIR)
    if os.path.isdir(md):
        for fn in sorted(os.listdir(md)):
            if fn.endswith(".mod"):
                out.append((os.path.join(md, fn), os.path.join(game, BACKUP, fn)))
    hd = os.path.join(game, HAK_DIR)
    for fn in HAK_NAMES:
        p = os.path.join(hd, fn)
        if os.path.exists(p):
            out.append((p, os.path.join(game, BACKUP, fn)))
    return out


def verify(orig_path, new_path):
    eo = Erf(open(orig_path, 'rb').read())
    en = Erf(open(new_path, 'rb').read())
    if eo.keys != en.keys or len(eo.res) != len(en.res):
        raise SystemExit(f"structure mismatch: {new_path}")
    bad = 0
    for i, (rr, rid, rt) in enumerate(en.keys):
        d = en.get(i)
        if d[:4] in GFFMAGIC:
            try:
                gff.parse(d)
            except Exception:
                bad += 1
    if bad:
        raise SystemExit(f"{bad} unparsable GFF resources in {new_path}")


def main():
    args = [a for a in sys.argv[1:] if not a.startswith("--")]
    restore = "--restore" in sys.argv
    if restore:
        if len(args) != 1:
            sys.exit(__doc__)
        game = args[0]
        b = os.path.join(game, BACKUP)
        for dst, bak in targets(game):
            if os.path.exists(bak):
                shutil.copy2(bak, dst)
                print("restored", os.path.basename(dst))
        return
    if len(args) != 2:
        sys.exit(__doc__)
    map_path, game = args
    bdir = os.path.join(game, BACKUP)
    os.makedirs(bdir, exist_ok=True)

    # 1) back up originals (only once — never overwrite an existing backup)
    for dst, bak in targets(game):
        if not os.path.exists(bak):
            shutil.copy2(dst, bak)

    # 2) translate from the pristine backup, install to the live path
    for dst, bak in targets(game):
        tmp = dst + ".zh"
        apply_one(map_path, bak, tmp)
        verify(bak, tmp)
        shutil.copy2(tmp, dst)
        os.remove(tmp)
    print("done — restart the game; all 8 premium modules + 3 haks are now Chinese.")


if __name__ == "__main__":
    main()