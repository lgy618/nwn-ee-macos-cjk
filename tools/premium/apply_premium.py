#!/usr/bin/env python3
"""Apply an EN -> ZH (Simplified) map to an NWN:EE premium module .mod / .hak.

Usage:
    python3 apply_premium.py <map.json> <in.mod> <out.mod>

Walks every GFF resource in the ERF and rewrites player-visible text fields
(Text / LocalizedName / LocName / FirstName / LastName / DescIdentified /
Description / MapNote / Mod_Name / Mod_Description / Name) with the translated
UTF-8 string. Developer comments (Comment) and script variable names (Quest)
are left alone. `Erf.rebuild()` copies everything before the resource list
byte-for-byte, so the ERF structure and key list stay identical.
"""
import json
import os
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from erf import Erf
import gff

GFFMAGIC = (b'DLG ', b'UTC ', b'UTI ', b'GIT ', b'JRL ', b'IFO ', b'ARE ',
            b'UTP ', b'UTE ', b'UTD ', b'UTM ', b'UTW ')
TEXT_LABELS = {'Text', 'LocalizedName', 'LocName', 'FirstName', 'LastName',
               'DescIdentified', 'Description', 'MapNote', 'Mod_Name',
               'Mod_Description', 'Name'}
SKIP_LABELS = {'Comment', 'Quest'}   # developer comments / script variables


def norm(s):
    """Normalize smart quotes/dashes so 0x92-style cp1252 bytes match Unicode
    punctuation in the translation table."""
    for a, b in (('\u2018', "'"), ('\u2019', "'"), ('\u201c', '"'),
                 ('\u201d', '"'), ('\u2013', '-'), ('\u2014', '-'),
                 ('\u2026', '...')):
        s = s.replace(a, b)
    return (s.replace('\x91', "'").replace('\x92', "'").replace('\x93', '"')
             .replace('\x94', '"').replace('\x96', '-').replace('\x97', '-')
             .replace('\x85', '...'))


def build_tables(kmap):
    kn = {}
    for k, v in kmap.items():
        kn.setdefault(norm(k), v)
    return kn


def lookup(bs, kmap, kn):
    try:
        s = bs.decode('latin1')
    except Exception:
        return None
    if s in kmap:
        return kmap[s]
    n = norm(s)
    if n in kn:
        return kn[n]
    try:
        s2 = bs.decode('utf-8')
        if s2 in kmap:
            return kmap[s2]
    except Exception:
        pass
    return None


def main(map_path, inp, outp):
    kmap = json.load(open(map_path, encoding='utf-8'))
    kn = build_tables(kmap)
    e = Erf(open(inp, 'rb').read())
    repl = {}
    nres = 0
    nstr = 0
    for i, (rr, rid, rt) in enumerate(e.keys):
        d = e.get(i)
        if d[:4] not in GFFMAGIC:
            continue
        try:
            g = gff.parse(d)
        except Exception:
            continue
        hit = [0]

        def sub(v, label=None):
            if v[0] == 'str':
                zh = lookup(v[1], kmap, kn) if label not in SKIP_LABELS and label in TEXT_LABELS else None
                if zh is not None:
                    hit[0] += 1
                    return ('str', zh.encode('utf-8'))
                return v
            if v[0] == 'loc':
                ents = []
                ch = False
                for lid, bs in v[2]:
                    zh = lookup(bs, kmap, kn) if label not in SKIP_LABELS and label in TEXT_LABELS else None
                    if zh is not None:
                        ents.append((lid, zh.encode('utf-8')))
                        ch = True
                        hit[0] += 1
                    else:
                        ents.append((lid, bs))
                return ('loc', v[1], ents) if ch else v
            if v[0] == 'struct':
                return ('struct', v[1], [(l, sub(x, l)) for l, x in v[2]])
            if v[0] == 'list':
                return ('list', [sub(x, label) for x in v[1]])
            return v

        g2 = sub(g['root'])
        if hit[0]:
            repl[i] = gff.serialize({'file_type': g['file_type'],
                                     'file_version': g['file_version'],
                                     'root': g2})
            nres += 1
            nstr += hit[0]
    rb = e.rebuild(repl)
    open(outp, 'wb').write(rb)
    print(f"{os.path.basename(inp):34s} resources_translated={nres:4d} strings={nstr:5d}")


if __name__ == '__main__':
    if len(sys.argv) != 4:
        sys.exit(__doc__)
    main(sys.argv[1], sys.argv[2], sys.argv[3])