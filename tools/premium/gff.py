"""GFF V3.2 reader/writer for NWN1 (layout per nwn-lib-d gff.d / BioWare spec).
Internal value repr (bytes-exact):
  ('num', t, int|float)  t in 0..9   ('str', bytes)  ('resref', bytes)
  ('loc', strref, [(id, bytes),...])  ('void', bytes)
  ('struct', [(label, value), ...])   ('list', [value, ...])
"""
import struct

class GffError(Exception): pass

def parse(d):
    ft, fv = d[:4], d[4:8]
    (so, sc, fo, fc, lo, lc, fdo, fdc, fio, fic, lio, lic) = struct.unpack_from('<12I', d, 8)
    structs = [struct.unpack_from('<III', d, so+i*12) for i in range(sc)]
    fields  = [struct.unpack_from('<III', d, fo+i*12) for i in range(fc)]
    labels  = [d[lo+i*16:lo+i*16+16].split(b'\0')[0].decode('latin1') for i in range(lc)]
    fd = fdo; fi = fio; li = lio
    def fdata(off): return d[fd+off:fd+fdc] if off < fdc else b''
    def u32(b, o=0): return struct.unpack_from('<I', b, o)[0]
    def build_struct(si):
        _id, dodo, fcount = structs[si]
        out = []
        if fcount == 1:
            t, lbi, dd = fields[dodo]
            out.append((labels[lbi], build_value(t, dd)))
        elif fcount > 1:
            for i in range(fcount):
                fidx = u32(d, fio + dodo + i*4)  # dodo is a byte offset into the indices blob
                t, lbi, dd = fields[fidx]
                out.append((labels[lbi], build_value(t, dd)))
        return ('struct', _id, out), _id
    def build_value(t, dd):
        if t == 0:  return ('num', t, struct.unpack_from('<b', struct.pack('<I', dd))[0])
        if t == 1:  return ('num', t, dd & 0xFF)
        if t == 2:  return ('num', t, struct.unpack_from('<h', struct.pack('<I', dd))[0])
        if t == 3:  return ('num', t, dd & 0xFFFF)
        if t == 4:  return ('num', t, struct.unpack_from('<i', struct.pack('<I', dd))[0])
        if t == 5:  return ('num', t, dd)
        if t == 6:  return ('num', t, struct.unpack_from('<q', fdata(dd))[0])
        if t == 7:  return ('num', t, struct.unpack_from('<Q', fdata(dd))[0])
        if t == 8:  return ('num', t, struct.unpack_from('<f', struct.pack('<I', dd))[0])
        if t == 9:  return ('num', t, struct.unpack_from('<d', fdata(dd))[0])
        if t == 10:
            b = fdata(dd); n = u32(b); return ('str', b[4:4+n])
        if t == 11:
            b = fdata(dd); n = b[0]; return ('resref', b[1:1+n])
        if t == 12:
            b = fdata(dd); strref = u32(b, 4); cnt = u32(b, 8); p = 12; ents = []
            for _ in range(cnt):
                i32, ln = struct.unpack_from('<ii', b, p); p += 8
                ents.append((i32, b[p:p+ln])); p += ln
            return ('loc', strref, ents)
        if t == 13:
            b = fdata(dd); n = u32(b); return ('void', b[4:4+n])
        if t == 14:
            return build_struct(dd)[0]
        if t == 15:
            ln = u32(d, li+dd); els = []
            for i in range(ln):
                si = u32(d, li+dd+4+i*4)
                els.append(build_struct(si)[0])
            return ('list', els)
        raise GffError(f'bad type {t}')
    root, _ = build_struct(0)
    return {'file_type': ft, 'file_version': fv, 'root': root}

def serialize(g):
    structs, fields, labels, known = [], [], [], {}
    fdata, fidx, lidx = bytearray(), bytearray(), bytearray()
    def w(b, fmt, *v): b += struct.pack(fmt, *v)
    def reg_struct(s):
        si = len(structs); structs.append([0, 0, 0])
        assert s[0] == 'struct'
        structs[si][0] = s[1]
        pairs = s[2]; structs[si][2] = len(pairs)
        if len(pairs) == 1:
            fid = reg_field(*pairs[0]); structs[si][1] = fid
        elif len(pairs) > 1:
            base = len(fidx); structs[si][1] = base
            fidx.extend(b'\0' * (4*len(pairs)))  # reserve slots before nested registration
            for i, (label, val) in enumerate(pairs):
                fid = reg_field(label, val)
                struct.pack_into('<I', fidx, base + i*4, fid)
        else:
            structs[si][1] = 0xFFFFFFFF
        return si
    def reg_field(label, val):
        fi = len(fields); fields.append([0, 0, 0])
        if label in known: fields[fi][1] = known[label]
        else:
            known[label] = len(labels); labels.append(label); fields[fi][1] = known[label]
        k = val[0]
        if k == 'num':
            t, v = val[1], val[2]
            if t == 8: fields[fi][0] = t; fields[fi][2] = struct.unpack('<I', struct.pack('<f', v))[0]
            elif t == 9:
                fields[fi][0] = t; fields[fi][2] = len(fdata); w(fdata, '<d', v)
            else:
                fields[fi][0] = t; fields[fi][2] = int(v) & 0xFFFFFFFF
        elif k == 'str':
            fields[fi][0] = 10; fields[fi][2] = len(fdata)
            w(fdata, '<I', len(val[1])); fdata.extend(val[1])
        elif k == 'resref':
            fields[fi][0] = 11; fields[fi][2] = len(fdata)
            fdata.extend(bytes([len(val[1])])); fdata.extend(val[1])
        elif k == 'loc':
            fields[fi][0] = 12; base = len(fdata); fields[fi][2] = base
            w(fdata, '<I', 0); w(fdata, '<I', val[1]); w(fdata, '<I', len(val[2]))
            for i32, bs in sorted(val[2]):
                w(fdata, '<ii', i32, len(bs)); fdata.extend(bs)
            struct.pack_into('<I', fdata, base, len(fdata)-base-4)
        elif k == 'void':
            fields[fi][0] = 13; fields[fi][2] = len(fdata)
            w(fdata, '<I', len(val[1])); fdata.extend(val[1])
        elif k == 'struct':
            fields[fi][0] = 14; fields[fi][2] = reg_struct(val)
        elif k == 'list':
            fields[fi][0] = 15; base = len(lidx); fields[fi][2] = base
            w(lidx, '<I', len(val[1]))
            lidx.extend(b'\0' * (4*len(val[1])))
            for i, el in enumerate(val[1]):
                assert el[0] == 'struct', 'list elements must be structs'
                struct.pack_into('<I', lidx, base+4+i*4, reg_struct(el))
        else: raise GffError(k)
        return fi
    reg_struct(g['root'])
    ft = g['file_type'][:4].ljust(4); fv = g['file_version'][:4].ljust(4)
    hdr = ft + fv
    off = 56
    so, sc = off, len(structs); off += 12*sc
    fo, fc = off, len(fields);   off += 12*fc
    lo, lc = off, len(labels);   off += 16*lc
    fdo, fdc = off, len(fdata);  off += len(fdata)
    fio, fic = off, len(fidx);   off += len(fidx)
    lio, lic = off, len(lidx);   off += len(lidx)
    hdr += struct.pack('<12I', so, sc, fo, fc, lo, lc, fdo, fdc, fio, fic, lio, lic)
    out = bytearray(hdr)
    for s in structs: out += struct.pack('<III', *s)
    for f in fields:  out += struct.pack('<III', *f)
    for l in labels:  out += l.encode('latin1').ljust(16, b'\0')
    out += fdata; out += fidx; out += lidx
    return bytes(out)

def walk(node, path='', label=''):
    """Yield (path, label, value) for every leaf field."""
    if node[0] == 'struct':
        for l, v in node[2]:
            yield from walk(v, f'{path}.{l}' if path else l, l)
    elif node[0] == 'list':
        for i, v in enumerate(node[1]):
            yield from walk(v, f'{path}[{i}]', label)
    else:
        yield (path, label, node)
