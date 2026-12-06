// core/fastconv.c — the sprite sheets' 8 → 24-bit conversion as a table loop.  See fastconv.h.
//
// Room entry decodes every sprite bank the room draws (lazily, inside the first frame: the frame getter enold
// 0x418470 → the decoder 0x4184a0 → the cut 0x4188b0), and on a 24 / 32-bit display each 8-bit sheet goes through
// bitmap_session's depth converter bs_5b74f0 (SE-EN 0x5df7e0, SE-JP 0x5dd4a0; the same 293 bytes on all three).
// Retail's loop re-reads this->stride / pixels / palette and recomputes the row offset for every pixel: perf of the
// harpy door (410210 → 410190, wine, ense-en) put 67 % of the 109 ms stall inside it (307 of 455 main-thread samples).
//
// The detour does what retail does, in retail's order: LocalAlloc(LPTR, 3 * h * w); pixel (x, y) → dst[3 * (y *
// stride + x)] = the palette's b, g, r — or key's bytes 0 / 1 / 2 where the index == key; LocalFree(old pixels);
// pixels = dst; retail's own depth setter bs_5b6f10(this, 24).  Taken only when biBitCount == 8 and stride == width
// (always so for 8 bpp: bs_5b6f10 sets stride = width * bpp / 8); anything else runs the original.
// sprite_fastconv = on (default) | off | verify (each call also runs the original on a clone of the session and
// compares pixels + header: mismatches logged; debug only — twice the work).

#include "fastconv.h"
#include "config.h"
#include "loader_internal.h"
#include "syms.h"
#include "MinHook.h"

#include <windows.h>
#include <stdint.h>
#include <string.h>

// bitmap_session (OpenSummoners src/bitmap_session.h; the same on SE: the functions are byte-identical)
typedef struct {
    uint8_t *pixels;          // +0x00
    uint32_t stride;          // +0x04
    uint32_t f_08, biSize;    // +0x08 / +0x0c
    int32_t  biWidth;         // +0x10
    int32_t  biHeight;        // +0x14
    uint16_t biPlanes;        // +0x18
    uint16_t biBitCount;      // +0x1a
    uint32_t hdr[6];          // +0x1c .. +0x33
    uint8_t  palette[1024];   // +0x34 RGBQUAD[256]
} bsess;
_Static_assert(sizeof(bsess) == 0x434, "bitmap_session header + palette");

typedef int  (__attribute__((thiscall)) *conv_t)(bsess *self, int key, uint32_t keyc);
typedef void (__attribute__((thiscall)) *setdepth_t)(bsess *self, uint16_t bits);

static conv_t o_conv;
static setdepth_t g_setdepth;
static int g_verify;
static volatile long g_fast, g_slow, g_px, g_bad;
static volatile LONG64 g_ticks;   // QPC ticks inside the fast path

static void convert(const bsess *s, uint8_t *dst, int key, uint32_t keyc) {
    uint32_t lut[256];
    const uint8_t *p = s->palette;
    for (int i = 0; i < 256; i++) lut[i] = p[4 * i] | (uint32_t)p[4 * i + 1] << 8 | (uint32_t)p[4 * i + 2] << 16;
    if (key >= 0 && key < 256) lut[key] = keyc & 0xffffffu;
    const int w = s->biWidth, h = s->biHeight;
    const uint8_t *src = s->pixels;
    for (int y = 0; y < h; y++) {
        const uint8_t *sr = src + (size_t)y * s->stride;
        uint8_t *d = dst + (size_t)3 * y * s->stride;
        int x = 0;
        for (; x + 4 <= w; x += 4, d += 12) {   // 4 pixels = 12 bytes = 3 unaligned dwords
            uint32_t a = lut[sr[x]], b = lut[sr[x + 1]], c = lut[sr[x + 2]], e = lut[sr[x + 3]];
            uint32_t w0 = a | b << 24, w1 = b >> 8 | c << 16, w2 = c >> 16 | e << 8;
            memcpy(d, &w0, 4); memcpy(d + 4, &w1, 4); memcpy(d + 8, &w2, 4);
        }
        for (; x < w; x++, d += 3) { uint32_t a = lut[sr[x]]; d[0] = (uint8_t)a; d[1] = (uint8_t)(a >> 8); d[2] = (uint8_t)(a >> 16); }
    }
}

static void verify(const bsess *before, const uint8_t *srcpix, const bsess *after, int key, uint32_t keyc) {
    bsess *c = (bsess *)LocalAlloc(LPTR, sizeof *c);
    size_t n8 = (size_t)before->stride * (size_t)before->biHeight;
    uint8_t *sp = (uint8_t *)LocalAlloc(LPTR, n8 ? n8 : 1);
    if (!c || !sp) { if (c) LocalFree(c); if (sp) LocalFree(sp); return; }
    *c = *before; memcpy(sp, srcpix, n8); c->pixels = sp;
    int r = o_conv(c, key, keyc);                       // frees sp, allocates c->pixels
    size_t n24 = (size_t)3 * after->biHeight * after->biWidth;
    int bad = r != 1 || memcmp(c->pixels, after->pixels, n24) || c->stride != after->stride ||
              c->biBitCount != after->biBitCount || memcmp(c->palette, after->palette, sizeof c->palette);
    if (bad && InterlockedIncrement(&g_bad) <= 8)
        ml_log("[fastconv] VERIFY MISMATCH %dx%d key=%d keyc=%06x (r=%d stride %u/%u bpp %u/%u)", after->biWidth,
               after->biHeight, key, keyc, r, c->stride, after->stride, c->biBitCount, after->biBitCount);
    LocalFree(c->pixels); LocalFree(c);
}

static int __attribute__((thiscall)) h_conv(bsess *s, int key, uint32_t keyc) {
    if (s->biBitCount != 8 || s->biWidth <= 0 || s->biHeight <= 0 || s->stride != (uint32_t)s->biWidth || !s->pixels) {
        InterlockedIncrement(&g_slow);
        return o_conv(s, key, keyc);
    }
    LARGE_INTEGER t0, t1; QueryPerformanceCounter(&t0);
    bsess before; uint8_t *keep = NULL;
    if (g_verify) {
        before = *s;
        size_t n8 = (size_t)s->stride * s->biHeight;
        if ((keep = (uint8_t *)LocalAlloc(LMEM_FIXED, n8))) memcpy(keep, s->pixels, n8);
    }
    uint8_t *dst = (uint8_t *)LocalAlloc(LPTR, (SIZE_T)3 * s->biHeight * s->biWidth);
    if (!dst) { if (keep) LocalFree(keep); InterlockedIncrement(&g_slow); return o_conv(s, key, keyc); }
    convert(s, dst, key, keyc);
    LocalFree(s->pixels);
    s->pixels = dst;
    g_setdepth(s, 24);
    QueryPerformanceCounter(&t1);
    InterlockedExchangeAdd64(&g_ticks, t1.QuadPart - t0.QuadPart);
    InterlockedIncrement(&g_fast);
    InterlockedExchangeAdd(&g_px, s->biWidth * s->biHeight);
    if (keep) { verify(&before, keep, s, key, keyc); LocalFree(keep); }
    return 1;
}

void fastconv_init(void) {
    const char *m = config_get_str("sprite_fastconv", "on");
    if (!_stricmp(m, "off") || !strcmp(m, "0")) { ml_log("[fastconv] off (sprite_fastconv=%s)", m); return; }
    g_verify = !_stricmp(m, "verify");
    uintptr_t va = sym_va("bs_5b74f0"), sd = sym_va("bs_5b6f10");
    if (!va || !sd) { ml_log("[fastconv] symbols missing (bs_5b74f0 %p, bs_5b6f10 %p) — off", (void *)va, (void *)sd); return; }
    g_setdepth = (setdepth_t)sd;
    MH_STATUS s = MH_Initialize();
    if (s != MH_OK && s != MH_ERROR_ALREADY_INITIALIZED) { ml_log("[fastconv] MH_Initialize failed (%d)", s); return; }
    s = MH_CreateHook((void *)va, (void *)h_conv, (void **)&o_conv);
    if (s == MH_OK) s = MH_EnableHook((void *)va);
    ml_log("[fastconv] %s: sprite sheets' 8→24-bit conversion at %p%s", s == MH_OK ? "on" : "FAILED", (void *)va,
           g_verify ? " (verify: the original runs too, compared)" : "");
}

void fastconv_stats(long *fast, long *slow, long *px, double *ms, long *bad) {
    LARGE_INTEGER f; QueryPerformanceFrequency(&f);
    if (fast) *fast = g_fast;
    if (slow) *slow = g_slow;
    if (px) *px = g_px;
    if (bad) *bad = g_bad;
    if (ms) *ms = (double)g_ticks * 1000.0 / (double)f.QuadPart;
}
