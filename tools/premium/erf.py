"""ERF v1 reader/writer per BioWare spec (archived nwn.bioware.com/developers/erf1-5.html)."""
import struct

class Erf:
    def __init__(self, data):
        self.d = data
        assert data[:4] in (b'MOD ', b'HAK ', b'ERF ', b'SAV '), data[:4]
        assert data[4:8] == b'V1.0'
        (self.lang_count, self.str_size, self.entry_count,
         self.str_off, self.key_off, self.res_off) = struct.unpack_from('<6I', data, 8)
        self.build_year, self.build_day = struct.unpack_from('<2I', data, 32)
        self.desc_strref = struct.unpack_from('<I', data, 40)[0]
        # localized strings
        self.strings = []
        off = self.str_off
        for _ in range(self.lang_count):
            lang, size = struct.unpack_from('<II', data, off)
            self.strings.append((lang, data[off+8:off+8+size]))
            off += 8 + size
        # key list: ResRef[16] ResID u32 ResType u16 unused u16 = 24 bytes
        self.keys = []
        for i in range(self.entry_count):
            off = self.key_off + i*24
            resref = data[off:off+16].split(b'\0')[0].decode('latin1')
            res_id, = struct.unpack_from('<I', data, off+16)
            res_type, = struct.unpack_from('<H', data, off+20)
            self.keys.append((resref, res_id, res_type))
        # resource list: Offset u32 Size u32 = 8 bytes
        self.res = []
        for i in range(self.entry_count):
            off = self.res_off + i*8
            o, s = struct.unpack_from('<II', data, off)
            self.res.append((o, s))

    def get(self, idx):
        o, s = self.res[idx]
        return self.d[o:o+s]

    def find(self, resref=None, res_type=None):
        return [i for i, (rr, rid, rt) in enumerate(self.keys)
                if (resref is None or rr == resref) and (res_type is None or rt == res_type)]

    def rebuild(self, replacements):
        """replacements: {entry_index: new_bytes}. Everything before the resource
        list (header, string list, key list, padding) is copied byte-for-byte;
        only the resource list and data section are rebuilt."""
        import struct as _s
        res_list = bytearray()
        data = bytearray()
        for i in range(self.entry_count):
            rr, rid, rt = self.keys[i]
            o, sz = self.res[i]
            blob = replacements.get(i)
            if blob is None:
                blob = self.d[o:o+sz]
            res_list += _s.pack('<II', self.res_off + self.entry_count*8 + len(data), len(blob))
            data += blob
        return self.d[:self.res_off] + bytes(res_list) + bytes(data)
