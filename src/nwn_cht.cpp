// nwn_cht.cpp — NWN:EE macOS native Chinese rendering hook (dylib)
// Injected via DYLD_INSERT_LIBRARIES. Hooks the runtime display path:
//   CAurTextureBasic::LoadFromTTF  — extend glyph atlas with CJK codepoints
//   CAurFont::TextOut / CalculateVisibleStringLengthAndWidth / UpdateCaret
//     — UTF-8 walk + CJK glyph quads
//   Encoding::ToUTF8 / FromUTF8    — passthrough for valid UTF-8 (no cp1252 mangling)
//   nk_font_atlas_add              — CJK glyph ranges for the Nuklear UI
// Mirrors the Windows version.dll patch strategy for build 89.8193.37-17.
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cstdint>
#include <cstdarg>
#include <malloc/malloc.h>
#include <mutex>
#include <algorithm>
#include <string>
#include <unordered_map>
#include <vector>
#include <mach/mach.h>
#include <mach/mach_vm.h>
#include <libkern/OSCacheControl.h>
#include <unistd.h>
#include <mach-o/dyld.h>

#include "cjk_cps.h"

// ---- unslid engine addresses (arm64, build 89.8193.37-17) ----
enum : uint64_t {
    A_LoadFromTTF      = 0x1000ab8f4,
    A_TextOut          = 0x1000a2798,
    A_CalcVisLenWidth  = 0x1000a2b70,
    A_UpdateCaret      = 0x1000a2e40,
    A_GetTTFTexture    = 0x1000bae64,
    A_SingleCharToUTF8 = 0x10023d7a0,
    A_GetGUIScale      = 0x10003452c,
    A_AlignGUIToPixel  = 0x100034580,
    A_ProcessTextMarkup= 0x1000a25f8,
    A_BuildAndStore    = 0x1000aa6ec,
    A_SetColor4f       = 0x10007b624,
    A_RenderVSD        = 0x10007b594,
    A_GetVSDToken      = 0x1000b4cf4,
    A_GetVertexData    = 0x1000b5704,
    A_CommitVertexData = 0x1000b5718,
    A_GetSymbolCoords  = 0x1000ab67c,
};

static uintptr_t g_slide;
static inline void* R(uint64_t unslid) { return (void*)(g_slide + unslid); }

struct V3 { float x, y, z; };

struct AurTTFData {         // 0x28 bytes (verified)
    void* pixels;           // +0x00
    int   dim_h;            // +0x08 (stbtt pack height)
    int   dim_w;            // +0x0c (stbtt pack width)
    V3*   uvmin;            // +0x10  (u_left, v_top, bearing_norm)
    V3*   uvmax;            // +0x18  (u_right, v_bottom, advance_norm)
    int   count;            // +0x20
    int   baseline;         // +0x24
};

using FnGetTTFTexture = void(*)(const char*, float, int*, int, float, float, float, AurTTFData*);
using FnSingleCharToUTF8 = int(*)(char, int);
using FnGetGUIScale = float(*)();
using FnAlignGUIToPixel = void(*)(float&);
using FnProcessTextMarkup = int(*)(void* font, const char* s, void** newfont, void* color4);
using FnBuildAndStore = void(*)(void* tex);
using FnSetColor4f = void(*)(float, float, float, float);
using FnRenderVSD = void(*)(void* token, int prim, unsigned, unsigned);
using FnGetVSDToken = void*(*)(unsigned, unsigned, unsigned);
using FnGetVertexData = void*(*)(void* token);
using FnCommitVertexData = void(*)(void* token, unsigned, unsigned);
using FnGetSymbolCoords = void(*)(void* fi, int sym, V3* a, V3* b);
using FnLoadFromTTF = void*(*)(void* self);

static FnGetTTFTexture     pGetTTFTexture;
static FnSingleCharToUTF8  pSingleCharToUTF8;
static FnGetGUIScale       pGetGUIScale;
static FnAlignGUIToPixel   pAlignGUIToPixel;
static FnProcessTextMarkup pProcessTextMarkup;
static FnBuildAndStore     pBuildAndStore;
static FnSetColor4f        pSetColor4f;
static FnRenderVSD         pRenderVSD;
static FnGetVSDToken       pGetVSDToken;
static FnGetVertexData     pGetVertexData;
static FnCommitVertexData  pCommitVertexData;
static FnGetSymbolCoords   pGetSymbolCoords;
static FnLoadFromTTF       orig_LoadFromTTF;

// ---- fontinfo / texture field offsets (verified from disasm) ----
enum : int {
    FI_size      = 0x04,
    FI_ascent    = 0x08,
    FI_scale     = 0x0c,
    FI_tracking  = 0x10,
    FI_linegap   = 0x14,
    FI_widthm    = 0x18,
    FI_tableA    = 0x20,
    FI_tabAcnt   = 0x28,
    FI_tabAcap   = 0x2c,
    FI_tableB    = 0x30,
    FI_tabBcnt   = 0x38,
    FI_tabBcap   = 0x3c,
    FI_hidden    = 0x40,
    FI_isTTF     = 0x68,
    FI_rebuild   = 0x69,
    FI_ttfpar0   = 0x6c,
    FI_ttfpar1   = 0x70,
    FI_ttfpar2   = 0x74,
    TEX_fontinfo = 0x40,
    TEX_w        = 0x74,
    TEX_h        = 0x78,
    TEX_name     = 0xa8,
    FONT_info    = 0x28,
    FONT_tex     = 0x30,
};

static inline float fi_f(void* fi, int off) { return *(float*)((char*)fi + off); }
static inline void* fi_p(void* fi, int off) { return *(void**)((char*)fi + off); }

// ---- per-font extension: codepoint -> glyph metrics ----
struct FontExt {
    std::unordered_map<uint32_t, int> cp2idx;
    std::vector<V3> vmin, vmax;
};
static std::mutex g_mtx;
static std::unordered_map<void*, FontExt*> g_fonts;   // keyed by fontinfo*

// ---- UTF-8 decode (the shipped TLK is UTF-8; legacy bytes fall back to cp1252) ----
struct Decoded { uint32_t cp; int nbytes; };
static inline Decoded decode1(const unsigned char* p, const unsigned char* end) {
    unsigned b = *p;
    if (b < 0x80) return { b, 1 };
    if (b >= 0xC2 && b <= 0xDF && p + 1 < end && (p[1] & 0xC0) == 0x80) {
        return { ((b & 0x1F) << 6) | (p[1] & 0x3F), 2 };
    }
    if (b >= 0xE0 && b <= 0xEF && p + 2 < end && (p[1] & 0xC0) == 0x80 && (p[2] & 0xC0) == 0x80) {
        return { ((b & 0x0F) << 12) | ((p[1] & 0x3F) << 6) | (p[2] & 0x3F), 3 };
    }
    if (b >= 0xF0 && b <= 0xF4 && p + 3 < end && (p[1] & 0xC0) == 0x80 && (p[2] & 0xC0) == 0x80 && (p[3] & 0xC0) == 0x80) {
        return { ((b & 0x07) << 18) | ((p[1] & 0x3F) << 12) | ((p[2] & 0x3F) << 6) | (p[3] & 0x3F), 4 };
    }
    // legacy single byte: cp1252 (mirrors Encoding::SingleCharToUTF8)
    unsigned cp = pSingleCharToUTF8 ? (unsigned)pSingleCharToUTF8((char)b, 0) : b;
    return { cp, 1 };
}

// ---- logging ----
static FILE* g_log;
static void logf(const char* fmt, ...) {
    if (!g_log) return;
    va_list ap; va_start(ap, fmt);
    vfprintf(g_log, fmt, ap);
    va_end(ap);
    fflush(g_log);
}

// ---- dispatch slots filled at runtime (on-disk binary patch target) ----
// The patched prologue of each hooked function loads the hook address from a
// writable slot in the main binary's __DATA tail; zero = run the original.
enum : uint64_t {
    S_TextOut      = 0x10144FF80,
    S_CalcVis      = 0x10144FF88,
    S_UpdateCaret  = 0x10144FF90,
    S_LoadFromTTF  = 0x10144FF98,
    S_ToUTF8       = 0x10144FFA0,
    S_NkAdd        = 0x10144FFA8,
    S_FromUTF8     = 0x10144FFB0,
    C_LoadFromTTF  = 0x1010B7D60,   // cave trampoline (original prologue + B back)
    C_NkAdd        = 0x1010B7DA0,
    C_FromUTF8     = 0x1010B7DC0,
    A_ToUTF8       = 0x10023D1C0,
    A_NkAdd        = 0x100B3DC98,
    A_FromUTF8     = 0x10023D478,
};

// =====================================================================
//  LoadFromTTF wrapper
// =====================================================================
static void* hook_LoadFromTTF(void* self);

static void* call_orig_LoadFromTTF(void* self) {
    return orig_LoadFromTTF(self);   // cave trampoline runs the original
}

static std::vector<int> build_codepoints() {
    std::vector<int> cps;
    cps.reserve(256 + CJK_CPS_COUNT);
    for (int b = 0; b < 256; b++)
        cps.push_back(pSingleCharToUTF8((char)b, 0));
    for (int i = 0; i < CJK_CPS_COUNT; i++)
        cps.push_back(cjk_cps[i]);
    return cps;
}

struct Merged {
    std::vector<unsigned char> pix;
    int W = 0, H = 0;
    std::vector<V3> vmin, vmax;
};

static void merge_chunks(const std::vector<int>& cps, float size, const char* name,
                         float f1, float f2, float f3, Merged& out) {
    // engine atlas: next_pow2(3N+3+N*size) wide x next_pow2(size+6) tall (one-row strip).
    // keep chunk width <= 16384 for GL.
    int cell = (int)size + 3;
    if (cell < 4) cell = 4;
    int nmax = (16384 - 3) / cell;
    if (nmax < 16) nmax = 16;

    int N = (int)cps.size();
    out.vmin.assign(N, V3{0, 0, 0});
    out.vmax.assign(N, V3{0, 0, 0});

    struct Chunk { int start, n, w, h; };
    std::vector<Chunk> chunks;
    for (int s = 0; s < N; s += nmax) {
        int n = N - s; if (n > nmax) n = nmax;
        chunks.push_back({s, n, 0, 0});
    }

    std::vector<std::vector<unsigned char>> rasters(chunks.size());
    std::vector<AurTTFData> outs(chunks.size());

    for (size_t ci = 0; ci < chunks.size(); ci++) {
        auto& c = chunks[ci];
        AurTTFData o{};
        pGetTTFTexture(name, size, (int*)cps.data() + c.start, c.n, f1, f2, f3, &o);
        outs[ci] = o;
        c.w = o.dim_w; c.h = o.dim_h;
        if (o.pixels) {
            // engine raster is 4 bytes/pixel (verified via malloc_size == w*h*4)
            size_t sz = (size_t)o.dim_w * o.dim_h * 4;
            rasters[ci].assign((unsigned char*)o.pixels, (unsigned char*)o.pixels + sz);
        }
        logf("[nwn_cht]   chunk %zu: n=%d -> %dx%d pix=%p count=%d malloc_size=%zu\n",
             ci, c.n, c.w, c.h, o.pixels, o.count, o.pixels ? malloc_size(o.pixels) : (size_t)0);
    }

    int W = 0, H = 0;
    for (auto& c : chunks) { if (c.w > W) W = c.w; H += c.h; }
    if (W <= 0 || H <= 0) { logf("[nwn_cht] merge: empty atlas\n"); return; }

    out.pix.assign((size_t)W * H * 4, 0);
    out.W = W; out.H = H;

    int yoff = 0;
    for (size_t ci = 0; ci < chunks.size(); ci++) {
        auto& c = chunks[ci];
        auto& o = outs[ci];
        if (!rasters[ci].empty()) {
            for (int y = 0; y < c.h; y++)
                memcpy(&out.pix[(size_t)(yoff + y) * W * 4], &rasters[ci][(size_t)y * c.w * 4], (size_t)c.w * 4);
        }
        float su = (c.w > 0) ? (float)c.w / (float)W : 1.0f;
        float sv = (c.h > 0) ? (float)c.h / (float)H : 1.0f;
        float vy = (float)yoff / (float)H;
        for (int g = 0; g < c.n; g++) {
            int idx = c.start + g;
            if (o.uvmin && o.uvmax) {
                V3 a = o.uvmin[g], b = o.uvmax[g];
                a.x *= su; b.x *= su;
                a.z *= su; b.z *= su;
                a.y = a.y * sv + vy; b.y = b.y * sv + vy;
                out.vmin[idx] = a;
                out.vmax[idx] = b;
            }
        }
        yoff += c.h;
    }

    for (auto& o : outs) {
        if (o.uvmin) free(o.uvmin);
        if (o.uvmax) free(o.uvmax);
        if (o.pixels) free(o.pixels);
    }
}

static void* hook_LoadFromTTF(void* self) {
    void* fi = *(void**)((char*)self + TEX_fontinfo);
    const char* name = (const char*)self + TEX_name;

    void* orig_pix = call_orig_LoadFromTTF(self);

    if (!fi || !*(uint8_t*)((char*)fi + FI_isTTF)) {
        logf("[nwn_cht] LoadFromTTF(%s): not TTF, passthrough\n", name);
        return orig_pix;
    }

    logf("[nwn_cht] LoadFromTTF self=%p name=%.32s fi=%p orig_pix=%p size=%.3f\n",
         self, name, fi, orig_pix, fi_f(fi, FI_size));

    static std::vector<int> cps = build_codepoints();
    float gscale = pGetGUIScale();
    float fsize = fi_f(fi, FI_size) * gscale / 0.01f;
    float f1 = fi_f(fi, FI_ttfpar0), f2 = fi_f(fi, FI_ttfpar1), f3 = fi_f(fi, FI_ttfpar2);
    logf("[nwn_cht]   bake size=%.2f gscale=%.3f cps=%zu ttfpar=%.3f/%.3f/%.3f\n",
         fsize, gscale, cps.size(), f1, f2, f3);

    Merged m;
    merge_chunks(cps, fsize, name, f1, f2, f3, m);
    if (m.pix.empty() || m.W <= 0) {
        logf("[nwn_cht] merge failed, keeping original raster\n");
        return orig_pix;
    }

    *(int*)((char*)self + TEX_w) = m.W;
    *(int*)((char*)self + TEX_h) = m.H;
    *(float*)((char*)fi + FI_scale) = (float)m.W * 0.01f / gscale;

    // rewrite the 256 base table entries for the merged atlas (engine quirk: entry 0 <- glyph 124)
    {
        V3* ta = (V3*)fi_p(fi, FI_tableA);
        V3* tb = (V3*)fi_p(fi, FI_tableB);
        int n = 256;
        *(int*)((char*)fi + FI_tabAcnt) = n;
        *(int*)((char*)fi + FI_tabBcnt) = n;
        if (ta && tb) {
            for (int i = 0; i < n; i++) {
                int src = (i == 0) ? 124 : i;
                if (src < (int)m.vmin.size()) {
                    ta[i] = m.vmin[src];
                    tb[i] = m.vmax[src];
                }
            }
        }
        if (ta && tb) {
            float u = tb[0].x - ta[0].x;
            *(float*)((char*)fi + FI_widthm) = u * -0.4678819f * fi_f(fi, FI_scale) + 0.01f;
        }
    }

    {
        std::lock_guard<std::mutex> lk(g_mtx);
        FontExt* ext = g_fonts[fi];
        if (!ext) { ext = new FontExt(); g_fonts[fi] = ext; }
        ext->vmin = std::move(m.vmin);
        ext->vmax = std::move(m.vmax);
        ext->cp2idx.clear();
        for (int i = 1; i < (int)cps.size(); i++) {
            uint32_t cp = (uint32_t)cps[i];
            if (cp && ext->cp2idx.find(cp) == ext->cp2idx.end())
                ext->cp2idx[cp] = i;
        }
    }

    logf("[nwn_cht] merged atlas %dx%d, %zu glyphs, scale=%.5f\n",
         m.W, m.H, cps.size(), fi_f(fi, FI_scale));

    // UV probes for known codepoints + atlas raster dump (debug)
    {
        std::lock_guard<std::mutex> lk(g_mtx);
        FontExt* ext = g_fonts[fi];
        if (ext) {
            for (uint32_t probe : {0x65B0u, 0x6E38u, 0x4E00u, 0x6F14u, 0x958Bu}) {
                auto k = ext->cp2idx.find(probe);
                if (k != ext->cp2idx.end()) {
                    int i = k->second;
                    logf("[nwn_cht]   probe U+%04X idx=%d vmin=(%.5f,%.5f,%.5f) vmax=(%.5f,%.5f,%.5f)\n",
                         probe, i, ext->vmin[i].x, ext->vmin[i].y, ext->vmin[i].z,
                         ext->vmax[i].x, ext->vmax[i].y, ext->vmax[i].z);
                } else {
                    logf("[nwn_cht]   probe U+%04X MISSING from cp2idx\n", probe);
                }
            }
        }
        static int dump_n = 0;
        const char* dumpdir = getenv("NWN_CHT_DUMP");   // debug: set to a directory to dump atlas rasters
        if (dumpdir && dump_n < 4 && !m.pix.empty()) {
            char path[256];
            snprintf(path, sizeof(path), "%s/atlas_dump_%d_%dx%d.raw", dumpdir, dump_n, m.W, m.H);
            FILE* f = fopen(path, "wb");
            if (f) { fwrite(m.pix.data(), 1, m.pix.size(), f); fclose(f);
                     logf("[nwn_cht]   atlas dumped: %s\n", path); }
            dump_n++;
        }
    }

    if (orig_pix) free(orig_pix);
    unsigned char* pix = (unsigned char*)malloc(m.pix.size());
    if (!pix) return nullptr;
    memcpy(pix, m.pix.data(), m.pix.size());
    return pix;
}

// =====================================================================
//  glyph lookup
// =====================================================================
static bool lookup_glyph(void* fi, uint32_t cp, V3& a, V3& b, bool& isTTFext) {
    isTTFext = false;
    {
        std::lock_guard<std::mutex> lk(g_mtx);
        auto it = g_fonts.find(fi);
        if (it != g_fonts.end()) {
            FontExt* e = it->second;
            auto k = e->cp2idx.find(cp);
            if (k != e->cp2idx.end()) {
                int i = k->second;
                if (i >= 0 && i < (int)e->vmin.size()) {
                    a = e->vmin[i]; b = e->vmax[i];
                    isTTFext = true;
                    return true;
                }
            }
        }
    }
    // fallback: original byte-indexed tables (ASCII / bitmap fonts)
    if (cp < 256) {
        pGetSymbolCoords(fi, (int)cp, &a, &b);
        return true;
    }
    return false;
}

static void ensure_texture(void* font) {
    void* tex = *(void**)((char*)font + FONT_tex);
    if (!tex) return;
    void** vtbl = *(void***)tex;
    int ok = ((int(*)(void*))vtbl[7])(tex);
    void* fi = *(void**)((char*)font + FONT_info);
    if (!ok || (fi && *(uint8_t*)((char*)fi + FI_isTTF) && *(uint8_t*)((char*)fi + FI_rebuild)))
        pBuildAndStore(tex);
}

// =====================================================================
//  TextOut replacement
// =====================================================================
static int g_to_calls = 0;
static int hook_TextOut(void* self, const char* s, int len) {
    if (g_to_calls < 8 && s && len > 0) {
        char hex[80] = {0};
        int n = len < 24 ? len : 24;
        for (int i = 0; i < n; i++) sprintf(hex + i * 2, "%02x", (unsigned char)s[i]);
        logf("[nwn_cht] TextOut(#%d, len=%d) bytes=%.48s\n", g_to_calls, len, hex);
        g_to_calls++;
    }
    void* fi = *(void**)((char*)self + FONT_info);
    if (!fi) return 0;
    if (*(int*)((char*)fi + FI_hidden)) return 0;
    void* tex = *(void**)((char*)self + FONT_tex);
    if (!tex) return 0;
    ensure_texture(self);
    if (!s || len <= 0) return 0;

    const unsigned char* p = (const unsigned char*)s;
    const unsigned char* end = p + len;

    float scale  = fi_f(fi, FI_scale);
    float f_size = fi_f(fi, FI_size);
    float f_asc  = fi_f(fi, FI_ascent);
    float f_lg   = fi_f(fi, FI_linegap);
    float f_trk  = fi_f(fi, FI_tracking);
    int   isTTF  = *(uint8_t*)((char*)fi + FI_isTTF);
    float y_top  = (f_asc - f_size) + f_lg;
    float y_bot  = f_asc + f_lg;

    static void* token = nullptr;
    static unsigned token_cap = 0;
    float cursor = 0.0f;
    int verts = 0;
    void* vdata = nullptr;

    auto flush = [&]() {
        if (verts > 0 && token) {
            pCommitVertexData(token, (unsigned)verts, 0);
            pRenderVSD(token, 3, (unsigned)verts, 0);
            verts = 0;
            vdata = nullptr;
        }
    };
    auto ensure_capacity = [&](unsigned vcount) {
        if (token_cap < vcount) {
            unsigned c = token_cap ? token_cap : 512;
            while (c < vcount) c *= 2;
            token = pGetVSDToken(c, 0, 0x804);
            token_cap = c;
            vdata = nullptr;
        }
    };

    while (p < end) {
        unsigned char ch = *p;

        if (ch == '<') {
            void* newfont = nullptr;
            float color[4] = {1, 1, 1, 1};
            int mlen = pProcessTextMarkup(self, (const char*)p, &newfont, color);
            if (mlen >= 2) {
                flush();
                pSetColor4f(color[0], color[1], color[2], color[3]);
                p += mlen;
                if (p > end) p = end;
                continue;
            }
        }

        Decoded d = decode1(p, end);
        V3 a{0, 0, 0}, bv{0, 0, 0};
        bool isTTFext = false;
        bool has = lookup_glyph(fi, d.cp, a, bv, isTTFext);
        if (g_to_calls <= 3) {
            logf("[nwn_cht]   ch U+%04X n=%d has=%d ext=%d uv=(%.5f,%.5f)-(%.5f,%.5f)\n",
                 d.cp, d.nbytes, (int)has, (int)isTTFext, a.x, a.y, bv.x, bv.y);
        }

        float left = cursor, right = cursor, next = cursor;
        if (has) {
            if (isTTF || isTTFext) {
                float bearing = a.z * scale;
                float advance = bv.z * scale;
                left  = cursor + bearing;
                right = left + (bv.x - a.x) * scale;
                next  = cursor + advance;
            } else {
                float w = (bv.x - a.x) * scale;
                left  = cursor;
                right = cursor + w;
                next  = right;
            }

            ensure_capacity((unsigned)verts + 6);
            if (!vdata && token) vdata = pGetVertexData(token);
            if (vdata) {
                char* vp = (char*)vdata + verts * 20;
                auto put = [&](int vi, float px, float py, float u, float v) {
                    char* q = vp + vi * 20;
                    *(float*)(q + 0)  = px;
                    *(float*)(q + 4)  = py;
                    *(float*)(q + 8)  = 0.0f;
                    *(float*)(q + 12) = u;
                    *(float*)(q + 16) = v;
                };
                put(0, left,  y_top, a.x,   bv.y);
                put(1, right, y_top, bv.x,  bv.y);
                put(2, left,  y_bot, a.x,   a.y);
                put(3, left,  y_bot, a.x,   a.y);
                put(4, right, y_top, bv.x,  bv.y);
                put(5, right, y_bot, bv.x,  a.y);
                verts += 6;
            }
        } else {
            logf("[nwn_cht] missing glyph U+%04X (font %p)\n", d.cp, fi);
        }

        cursor = next + f_trk;
        pAlignGUIToPixel(cursor);
        p += d.nbytes;
    }
    flush();
    return 0;
}

// =====================================================================
//  CalculateVisibleStringLengthAndWidth replacement
// =====================================================================
static int hook_CalcVis(void* self, void* itemv, float maxw, int wrap_flag) {
    void* fi = *(void**)((char*)self + FONT_info);
    if (!fi) return 0;
    void* tex = *(void**)((char*)self + FONT_tex);
    if (!tex) return 0;
    ensure_texture(self);

    char* base = (char*)itemv;
    char* text = *(char**)(base + 0x8);
    int&   result_len   = *(int*)(base + 0x14);
    float& result_width = *(float*)(base + 0x1c);
    float& box_w        = *(float*)(base + 0x20);
    float& box_h        = *(float*)(base + 0x24);

    float scale  = fi_f(fi, FI_scale);
    float f_size = fi_f(fi, FI_size);
    float f_asc  = fi_f(fi, FI_ascent);
    float f_lg   = fi_f(fi, FI_linegap);
    float f_trk  = fi_f(fi, FI_tracking);
    int   isTTF  = *(uint8_t*)((char*)fi + FI_isTTF);

    {
        float minh = f_asc + f_lg;
        if (box_h < minh) box_h = minh;
        float need = f_size - f_asc + f_lg;
        if (box_w - box_h < need) box_w = box_h + need;
    }

    float limit = maxw;
    if (limit != 0.0f) limit += 1e-5f;
    else limit = 1000000.0f;

    if (!text) return 0;
    int len = (int)strlen(text);

    result_len = 0;
    result_width = 0.0f;

    const unsigned char* p = (const unsigned char*)text;
    const unsigned char* pend = p + len;
    float x = 0.0f;
    int last_sp = 0;
    float last_sp_x = 0.0f;
    int i = 0;

    while (p < pend) {
        unsigned char ch = *p;

        if (ch == '<') {
            void* newfont = nullptr;
            float color[4] = {1, 1, 1, 1};
            int mlen = pProcessTextMarkup(self, (const char*)p, &newfont, color);
            if (mlen >= 2) {
                p += mlen; i += mlen;
                if (p > pend) p = pend;
                continue;
            }
        }

        if (ch == ' ') { last_sp = i; last_sp_x = x; }

        Decoded d = decode1(p, pend);
        V3 a{0, 0, 0}, bv{0, 0, 0};
        bool isTTFext = false;
        bool has = lookup_glyph(fi, d.cp, a, bv, isTTFext);
        float adv = 0.0f;
        if (has) {
            bool ttf = (isTTF || isTTFext);
            adv = (ttf ? bv.z : (bv.x - a.x)) * scale;
        }

        x += adv;
        if (ch == '\n' || x > limit) {
            result_len = i;
            if (last_sp && wrap_flag && x > limit) {
                result_len = last_sp;
                result_width = last_sp_x;
                return 0;
            }
            return (last_sp == 0 && ch != '\n') ? 1 : 0;
        }
        result_width = x;
        x += f_trk;
        pAlignGUIToPixel(x);
        p += d.nbytes;
        i += d.nbytes;
    }
    result_len = len;
    return 0;
}

// =====================================================================
//  UpdateCaret replacement
// =====================================================================
static void hook_UpdateCaret(void* self, void* caretv, const char* text, float maxw, int flag) {
    void* fi = *(void**)((char*)self + FONT_info);
    if (!fi || !text || !caretv) return;
    float scale  = fi_f(fi, FI_scale);
    float f_trk  = fi_f(fi, FI_tracking);
    int   isTTF  = *(uint8_t*)((char*)fi + FI_isTTF);

    int caret_idx = *(int*)((char*)caretv + 0xc);
    int len = (int)strlen(text);
    const unsigned char* p = (const unsigned char*)text;
    const unsigned char* pend = p + len;
    float x = 0.0f;
    int i = 0;

    while (p < pend) {
        Decoded d = decode1(p, pend);
        V3 a{0, 0, 0}, bv{0, 0, 0};
        bool isTTFext = false;
        bool has = lookup_glyph(fi, d.cp, a, bv, isTTFext);
        float w = 0.0f;
        if (has) {
            bool ttf = (isTTF || isTTFext);
            w = (ttf ? bv.z : (bv.x - a.x)) * scale;
        }
        if (x + w * 0.5f > maxw) break;
        if (i == caret_idx) break;
        x += w + f_trk;
        pAlignGUIToPixel(x);
        p += d.nbytes;
        i += d.nbytes;
    }
    *(int*)((char*)caretv + 0xc) = i;
    *(float*)((char*)caretv + 0x10) = x;
    (void)flag;
}

// =====================================================================
//  NUI path hooks: Encoding::ToUTF8 + nk_font_atlas_add
// =====================================================================
// std::string Encoding::ToUTF8(const char* s, Locale) — x8=sret, x0=s, x1=locale.
// Declared as returning std::string so the compiler emits the same sret ABI.
// The TLK ships UTF-8, so conversion is the identity; the engine's cp1252
// conversion would mangle multi-byte sequences.
static std::string hook_ToUTF8(const char* s, int locale) {
    (void)locale;
    return s ? std::string(s) : std::string();
}

// std::string Encoding::FromUTF8(const char* s, Locale) — x8=sret. The engine
// decodes UTF-8 and re-encodes to the game charset (cp1252), writing '?' for
// unmappable chars (repository.json names, attribute values). Valid UTF-8 is
// passed through unchanged; anything else runs the original (nwnee-zh U2 design).
using FnFromUTF8 = std::string(*)(const char*, int);
static FnFromUTF8 orig_FromUTF8;
static int g_fromutf8_calls = 0;

static bool is_valid_utf8(const char* s) {
    const unsigned char* p = (const unsigned char*)s;
    while (*p) {
        unsigned b = *p;
        int n;
        if (b < 0x80) n = 1;
        else if (b >= 0xC2 && b <= 0xDF) n = 2;
        else if (b >= 0xE0 && b <= 0xEF) n = 3;
        else if (b >= 0xF0 && b <= 0xF4) n = 4;
        else return false;
        for (int i = 1; i < n; i++)
            if ((p[i] & 0xC0) != 0x80) return false;
        p += n;
    }
    return true;
}

static std::string hook_FromUTF8(const char* s, int locale) {
    if (s && is_valid_utf8(s)) {
        if (g_fromutf8_calls < 12) {
            logf("[nwn_cht] FromUTF8 passthrough(#%d, loc=%d): %.48s\n", g_fromutf8_calls, locale, s);
            g_fromutf8_calls++;
        }
        return std::string(s);
    }
    return orig_FromUTF8(s, locale);
}

// nuklear glyph ranges: the engine's own CJK range list (from its default range
// table) — 5 contiguous pairs the shipped packer handles correctly. POD storage
// on purpose: a std::vector global would be re-zeroed by its own constructor
// running after __attribute__((constructor)).
static unsigned g_nk_ranges[] = {
    0x20,  0xFF,
    0x2000, 0x206F,   // general punctuation (em dash etc.)
    0x3000, 0x30FF,
    0x31F0, 0x31FF,
    0xFF00, 0xFFEF,
    0x4E00, 0x9FAF,
    0
};
static size_t g_nk_count = sizeof(g_nk_ranges) / sizeof(g_nk_ranges[0]);
static void build_nk_ranges() {}

// nk_font* nk_font_atlas_add(nk_font_atlas*, const nk_font_config*) — x0=atlas, x1=cfg
using FnNkAdd = void*(*)(void*, void*);
static FnNkAdd orig_nk_add;
static int g_nk_calls = 0;

static void* hook_nk_add(void* atlas, void* cfg) {
    build_nk_ranges();
    void* r30 = *(void**)((char*)cfg + 0x30);
    if (g_nk_calls < 6) {
        logf("[nwn_cht] nk_add(#%d) cfg=%p f30=%p ranges=%p (%zu words)\n",
             g_nk_calls, cfg, r30, (void*)g_nk_ranges, g_nk_count);
        g_nk_calls++;
    }
    // only replace the confirmed range field (+0x30)
    *(void**)((char*)cfg + 0x30) = g_nk_ranges;
    void* r = orig_nk_add(atlas, cfg);
    *(void**)((char*)cfg + 0x30) = r30;
    return r;
}

// =====================================================================
//  init
// =====================================================================
__attribute__((constructor)) static void init() {
    // log to $NWN_CHT_LOG, else ~/Documents/Neverwinter Nights/nwn_cht.log
    const char* lp = getenv("NWN_CHT_LOG");
    const char* home = getenv("HOME");
    char logpath[1024];
    if (lp && *lp) {
        snprintf(logpath, sizeof(logpath), "%s", lp);
    } else if (home) {
        snprintf(logpath, sizeof(logpath), "%s/Documents/Neverwinter Nights/nwn_cht.log", home);
    } else {
        snprintf(logpath, sizeof(logpath), "/tmp/nwn_cht.log");
    }
    g_log = fopen(logpath, "a");
    logf("[nwn_cht] init pid=%d\n", getpid());

    // find the main executable's slide by image name (image 0 is not reliable
    // when DYLD_INSERT_LIBRARIES inserts dylibs first)
    g_slide = 0;
    for (uint32_t i = 0; i < _dyld_image_count(); i++) {
        const char* nm = _dyld_get_image_name(i);
        if (nm && strstr(nm, "/nwmain")) {
            g_slide = (uintptr_t)_dyld_get_image_vmaddr_slide(i);
            logf("[nwn_cht] main image #%u %s slide=%p\n", i, nm, (void*)g_slide);
            break;
        }
    }
    if (!g_slide) { logf("[nwn_cht] nwmain image not found!\n"); return; }

    pGetTTFTexture     = (FnGetTTFTexture)    R(A_GetTTFTexture);
    pSingleCharToUTF8  = (FnSingleCharToUTF8) R(A_SingleCharToUTF8);
    pGetGUIScale       = (FnGetGUIScale)      R(A_GetGUIScale);
    pAlignGUIToPixel   = (FnAlignGUIToPixel)  R(A_AlignGUIToPixel);
    pProcessTextMarkup = (FnProcessTextMarkup)R(A_ProcessTextMarkup);
    pBuildAndStore     = (FnBuildAndStore)    R(A_BuildAndStore);
    pSetColor4f        = (FnSetColor4f)       R(A_SetColor4f);
    pRenderVSD         = (FnRenderVSD)        R(A_RenderVSD);
    pGetVSDToken       = (FnGetVSDToken)      R(A_GetVSDToken);
    pGetVertexData     = (FnGetVertexData)    R(A_GetVertexData);
    pCommitVertexData  = (FnCommitVertexData) R(A_CommitVertexData);
    pGetSymbolCoords   = (FnGetSymbolCoords)  R(A_GetSymbolCoords);

    orig_LoadFromTTF   = (FnLoadFromTTF)      R(C_LoadFromTTF);   // cave trampoline
    orig_nk_add        = (FnNkAdd)            R(C_NkAdd);
    orig_FromUTF8      = (FnFromUTF8)         R(C_FromUTF8);   // cave trampoline

    build_nk_ranges();

    // fill the dispatch slots (plain data writes — always permitted)
    *(void**)R(S_TextOut)     = (void*)&hook_TextOut;
    *(void**)R(S_CalcVis)     = (void*)&hook_CalcVis;
    *(void**)R(S_UpdateCaret) = (void*)&hook_UpdateCaret;
    *(void**)R(S_LoadFromTTF) = (void*)&hook_LoadFromTTF;
    *(void**)R(S_ToUTF8)      = (void*)&hook_ToUTF8;
    *(void**)R(S_NkAdd)       = (void*)&hook_nk_add;
    *(void**)R(S_FromUTF8)    = (void*)&hook_FromUTF8;
    logf("[nwn_cht] slots filled, nk ranges=%zu words\n", g_nk_count);

    logf("[nwn_cht] hooks installed (TextOut/Calc/UpdateCaret/LoadFromTTF)\n");
}
