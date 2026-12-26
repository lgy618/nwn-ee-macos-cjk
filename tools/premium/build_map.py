#!/usr/bin/env python3
"""Build the EN -> Simplified Chinese map for NWN:EE premium modules from the
kaizouken (改造研) Traditional Chinese patch TSV tables.

Usage:
    pip install opencc-python-reimplemented
    python3 build_map.py <kaizouken nwn_cjk dir> <out map.json>

The kaizouken package (Windows, https://kaizouken.com/games/neverwinter-nights-ee/)
ships `bin/win32/nwn_cjk/{text,var,ui}.tsv`: two-column EN<TAB>ZH(繁) tables with
literal backslash escapes (\\n etc.). This script unescapes both columns, converts
to Simplified with OpenCC t2s, and merges them into one JSON map.
"""
import json
import sys

try:
    from opencc import OpenCC
except ImportError:
    sys.exit("missing dependency: pip install opencc-python-reimplemented")

FILES = ("text.tsv", "var.tsv", "ui.tsv")


def unesc(s: str) -> str:
    out = []
    i = 0
    while i < len(s):
        if s[i] == "\\" and i + 1 < len(s):
            c = s[i + 1]
            if c == "n":
                out.append("\n"); i += 2; continue
            if c == "t":
                out.append("\t"); i += 2; continue
            if c == "r":
                out.append("\r"); i += 2; continue
            if c == "\\":
                out.append("\\"); i += 2; continue
        out.append(s[i]); i += 1
    return "".join(out)


def main(src_dir, out_path):
    cc = OpenCC("t2s")
    kmap = {}
    for fn in FILES:
        path = f"{src_dir.rstrip('/')}/{fn}"
        with open(path, encoding="utf-8") as f:
            for ln in f:
                ln = ln.rstrip("\n")
                if "\t" not in ln:
                    continue
                en, zh = ln.split("\t", 1)
                en = unesc(en)
                zh = cc.convert(unesc(zh))
                if en and en not in kmap:
                    kmap[en] = zh
    # one known source typo in the kaizouken table
    for k, v in list(kmap.items()):
        if "目棜" in v:
            kmap[k] = v.replace("目棜", "目前")
    with open(out_path, "w", encoding="utf-8") as f:
        json.dump(kmap, f, ensure_ascii=False)
    print(f"{len(kmap)} entries -> {out_path}")


if __name__ == "__main__":
    if len(sys.argv) != 3:
        sys.exit(__doc__)
    main(sys.argv[1], sys.argv[2])