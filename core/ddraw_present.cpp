// core/ddraw_present.cpp — DirectDraw present interception + D3D11 re-present (Phase A).  See .h.
//
// ENGINE THREAD: ddp_on_present() runs from the zdd_present hook (executor).  It Locks the finished
// 16bpp back-buffer, copies it into a lock-free triple buffer, and measures the frame-delivery pace.
// UI THREAD: ddp_draw_background() uploads the latest frame to a dynamic texture and draws it with a
// fullscreen-triangle shader (aspect-correct) into the companion window, behind the ImGui overlay.
// Nothing locks between the two threads: the triple buffer is single-writer/single-reader latest-wins
// (an unconsumed frame is dropped, never queued) — the same discipline as the UI snapshot pipeline.

#include "ddraw_present.h"
#include "loader_internal.h"   // ml_log (extern "C")
#include "ui.h"                // ui_overlay_present — draw mod.ui over the game frame (takeover)
#include "gfx.h"               // widescreen: the logical view width (the crop) + aspect "auto" output
#include "lua_host.h"          // lh_mods_ok (the title badge)
extern "C" {
#include "lua.h"
#include "lauxlib.h"
#include "config.h"
}

#define DIRECTDRAW_VERSION 0x0700
#include <windows.h>
#include <ddraw.h>
#include <d3d11.h>
#include <d3dcompiler.h>
#include <stdint.h>
#include <string.h>
#include <stdio.h>
#include <stdlib.h>

// ════════════════════════════ the captured frame (lock-free triple buffer) ════════════════════════
// SotES back-buffers are 640x480x16bpp; a frame is copied tightly packed (pitch = w*2).  Single
// writer (engine thread) / single reader (UI thread): the writer publishes an index with a FRESH bit
// via InterlockedExchange, taking back whatever buffer the reader last handed over; the reader claims
// the freshest the same way.  {write, read, published} stay a permutation of {0,1,2} — always 3
// distinct buffers, so neither thread ever touches the other's live buffer.
struct Frame {
    void    *buf;                     // tightly packed pixels (pitch = w * bpp/8)
    size_t   cap;                     // bytes allocated
    int      w, h, bpp;               // bpp: 16 (RGB565) / 24 (RGB888) / 32 (XRGB8888)
    uint32_t rmask, gmask, bmask;     // source pixel-format masks
};
static Frame        g_fr[3];
static volatile LONG g_latest   = 2;  // published index (| 0x100 FRESH); starts index 2, not fresh
static LONG         g_write_ix  = 0;  // engine-thread owned
static LONG         g_read_ix   = 1;  // UI-thread owned
static volatile LONG g_have     = 0;  // a real frame has been claimed at least once
static volatile uint32_t g_pubseq;    // published-frame counter (UI polls it to render the mirror)

// ── frame-pace measurement (engine thread) ────────────────────────────────────
static LARGE_INTEGER  g_qpf, g_last_qpc;
static volatile uint32_t g_interval_us;
static uint32_t       g_pcount;

extern "C" uint32_t ddp_present_interval_us(void) { return g_interval_us; }
extern "C" int      ddp_have_frame(void)          { return g_have ? 1 : 0; }
extern "C" uint32_t ddp_frame_seq(void)           { return g_pubseq; }

// ── shared pixel decode: RGB565/888/X888 (DirectDraw little-endian, B in low byte) -> R8G8B8A8 ──
static uint32_t g_lut5[32], g_lut6[64];        // 5/6-bit -> 8-bit expand (RGB565)
static void ensure_luts(void) {
    static int done = 0; if (done) return; done = 1;
    for (int i = 0; i < 32; i++) g_lut5[i] = (uint32_t)((i * 255 + 15) / 31);
    for (int i = 0; i < 64; i++) g_lut6[i] = (uint32_t)((i * 255 + 31) / 63);
}
static void convert_to_rgba(void *dstv, int dstPitch, const Frame *f) {
    ensure_luts();
    const int bypp = f->bpp / 8;
    for (int y = 0; y < f->h; y++) {
        uint32_t *drow = (uint32_t *)((char *)dstv + (size_t)y * dstPitch);
        const uint8_t *srow = (const uint8_t *)f->buf + (size_t)y * f->w * bypp;
        if (f->bpp == 16) {
            const uint16_t *s = (const uint16_t *)srow;
            for (int x = 0; x < f->w; x++) { uint16_t p = s[x];
                uint32_t r = g_lut5[(p >> 11) & 0x1f], g = g_lut6[(p >> 5) & 0x3f], b = g_lut5[p & 0x1f];
                drow[x] = 0xff000000u | (b << 16) | (g << 8) | r; }
        } else if (f->bpp == 24) {
            for (int x = 0; x < f->w; x++) { const uint8_t *p = srow + x * 3;   // B,G,R
                drow[x] = 0xff000000u | ((uint32_t)p[0] << 16) | ((uint32_t)p[1] << 8) | p[2]; }
        } else {   // 32bpp XRGB (0xXXRRGGBB)
            const uint32_t *s = (const uint32_t *)srow;
            for (int x = 0; x < f->w; x++) { uint32_t p = s[x];
                drow[x] = 0xff000000u | ((p & 0xff) << 16) | (p & 0xff00u) | ((p >> 16) & 0xff); }
        }
    }
}

// ── Phase B/C: own the game window — present into it + skip the game's own present ──
// g_tk_mode (config ddraw_takeover): 0 = off (mirror only), 1 = borderless-fullscreen, 2 = windowed
// (a normal resizable window).  Both takeover modes drive the window with our vsync'd sharp-bilinear
// present + the in-game overlay; they differ only in the window's style/size and resize handling.
static int  g_tk_mode;       // 0 off / 1 borderless / 2 windowed
static int  g_e_ready;       // the engine-thread device/swapchain on the game window is up
static HWND g_game_hwnd;     // the game window (captured from the present hook) — for cursor mapping + resize
static Frame g_e_lastframe;  // shallow copy of the last presented frame (buf points into g_fr[], stable at
static int  g_e_haveframe;   // 640x480 so it never reallocs) — re-presented on a windowed resize (drag stays live)
static void ddp_engine_present(HWND hwnd, const Frame *f);   // defined below
static int  g_integer = 1;   // config ddraw_integer: present at the largest WHOLE multiple that fits (pixel-exact)
static int  g_smooth;        // filter "smooth": plain bilinear (else sharp-bilinear; with g_integer = "pixel")
static int  g_vsync = 1;     // Present(1, 0) vs Present(0, 0)
static int  g_pend_mode = -1, g_pend_scale = -1, g_pend_filter = -1;   // mod.gfx.apply requests (next present)
static int  g_last_w = 640, g_last_h = 480;   // the last presented frame's size (cursor mapping)
static int  g_snap = 1;      // config ddraw_snap: windowed-takeover resizes snap to whole multiples of 640x480
static int  g_winscale;      // config ddraw_window_scale: the windowed takeover's starting size (x 640x480); 0 = the largest that fits
extern "C" void ddp_set_takeover(int mode) { g_tk_mode = mode; }
extern "C" void ddp_set_vsync(int on) { g_vsync = on != 0; }
// oss_loader.cfg ddraw_filter (the launcher's Scaling row): pixel = whole multiples, sharp = sharp-bilinear fill,
// smooth = bilinear.  "" = leave ddraw_integer's choice.  The display mod / UI checkbox still win (applied later).
extern "C" void ddp_set_filter(const char *f) {
    if (!f || !*f) return;
    if (!_stricmp(f, "pixel")) { g_integer = 1; g_smooth = 0; g_snap = 1; }
    else if (!_stricmp(f, "sharp")) { g_integer = 0; g_smooth = 0; }
    else if (!_stricmp(f, "smooth")) { g_integer = 0; g_smooth = 1; }
}
static int  g_dock_w;        // the docked UI sidebar width on the right of the client (0 = none): the game fits LEFT of it
static int  g_dock_cfg = 380;  // config ui_dock_width
static int  g_pend_dock = -1, g_pend_int = -1;   // checkbox requests, applied at the start of the next present
extern "C" void ddp_set_dock(int on, int width) { if (width > 0) g_dock_cfg = width; g_dock_w = on ? g_dock_cfg : 0; }
extern "C" int  ddp_dock_width(void) { return (g_tk_mode && g_e_ready) ? g_dock_w : 0; }
extern "C" int  ddp_integer(void) { return g_integer; }
extern "C" void ddp_request(int dock, int integer) { if (dock >= 0) g_pend_dock = dock; if (integer >= 0) g_pend_int = integer; }
extern "C" void ddp_set_scaling(int integer, int snap, int winscale) {
    g_integer = integer; g_snap = snap; g_winscale = winscale < 1 ? 1 : winscale;
}
// The on-screen image size for a sw x sh source in a cw x ch client: the largest whole multiple when integer scaling
// is on and at least 1x fits (centred, black borders), else aspect-correct fit (sharp-bilinear between multiples).
static void fit_view(float cw, float ch, float sw, float sh, float *vw, float *vh) {
    if (g_integer && !g_smooth) {
        int kx = (int)(cw / sw), ky = (int)(ch / sh), k = kx < ky ? kx : ky;
        if (k >= 1) { *vw = sw * k; *vh = sh * k; return; }
    }
    float srcA = sw / sh, dstA = cw / ch;
    if (dstA > srcA) { *vh = ch; *vw = *vh * srcA; } else { *vw = cw; *vh = *vw / srcA; }
}
extern "C" int  ddp_takeover_active(void)  { return (g_tk_mode && g_e_ready) ? 1 : 0; }   // skip the game present only if we ARE presenting

// ════════════════════════════ ENGINE THREAD: title screens (no room loaded) ════════════════════════════
// The boot logos, the opening and the title draw a 640 picture; at a wide view its side bars stayed black while the
// opening's fades flashed the picture white (and its full-width alpha fade-ins were tiled into the bars as a ghost
// copy that then snapped to black) — harsh on the eyes (USER 2026-11-28).  On the PRESENTED copy only (the game's
// back buffer is untouched), the bars get a blurred, dimmed continuation of the picture's edges: the picture is
// averaged on a 16 px grid (40 x 30), box-blurred, mirrored outward at the edge and sampled bilinearly at 45 %.
static inline void px_get(const uint8_t *row, int x, int bypp, int *r, int *g, int *b) {
    const uint8_t *p = row + (size_t)x * bypp; *b = p[0]; *g = p[1]; *r = p[2];
}
static void title_fill(Frame &f) {
    int w = f.w, h = f.h, bypp = f.bpp / 8;
    if ((f.bpp != 24 && f.bpp != 32) || w <= 640 || h < 32) return;
    int cx = (w - 640) / 2;
    enum { GW = 40, GH = 30, C = 16 };
    static float g[GH][GW][3], t[GH][GW][3];
    size_t pitch = (size_t)w * bypp;
    const uint8_t *base = (const uint8_t *)f.buf;
    for (int gy = 0; gy < GH; gy++) for (int gx = 0; gx < GW; gx++) {
        int sr = 0, sg = 0, sb = 0, n = 0;
        for (int y = gy * C; y < gy * C + C && y < h; y += 4)
            for (int x = gx * C; x < gx * C + C; x += 4) { int r, gg, b; px_get(base + y * pitch, cx + x, bypp, &r, &gg, &b); sr += r; sg += gg; sb += b; n++; }
        g[gy][gx][0] = n ? (float)sr / n : 0; g[gy][gx][1] = n ? (float)sg / n : 0; g[gy][gx][2] = n ? (float)sb / n : 0;
    }
    for (int pass = 0; pass < 2; pass++) {               // 5 x 5 box, twice: no grid shows through
        for (int gy = 0; gy < GH; gy++) for (int gx = 0; gx < GW; gx++) for (int c = 0; c < 3; c++) {
            float a = 0; int n = 0;
            for (int dy = -2; dy <= 2; dy++) for (int dx = -2; dx <= 2; dx++) {
                int yy = gy + dy, xx = gx + dx;
                if (yy < 0 || yy >= GH || xx < 0 || xx >= GW) continue;
                a += g[yy][xx][c]; n++;
            }
            t[gy][gx][c] = a / n;
        }
        memcpy(g, t, sizeof g);
    }
    for (int y = 0; y < h; y++) {
        uint8_t *row = (uint8_t *)f.buf + y * pitch;
        float fy = (y + 0.5f) / C - 0.5f; if (fy < 0) fy = 0; if (fy > GH - 1) fy = GH - 1;
        int y0 = (int)fy, y1 = y0 + 1 < GH ? y0 + 1 : y0; float wy = fy - y0;
        for (int side = 0; side < 2; side++) {
            for (int i = 0; i < cx; i++) {                    // i = distance from the picture's edge
                int x = side ? cx + 640 + i : cx - 1 - i;
                float m = (float)i;                           // mirrored: the picture's column i px inside the edge
                if (m > 639) m = 639;
                float fx = ((side ? 639 - m : m) + 0.5f) / C - 0.5f; if (fx < 0) fx = 0; if (fx > GW - 1) fx = GW - 1;
                int x0 = (int)fx, x1 = x0 + 1 < GW ? x0 + 1 : x0; float wx = fx - x0;
                float fade = 0.45f * (1.0f - 0.35f * (float)i / (float)cx);   // a little darker towards the screen edge
                uint8_t *p = row + (size_t)x * bypp;
                for (int c = 0; c < 3; c++) {
                    float v = (g[y0][x0][c] * (1 - wx) + g[y0][x1][c] * wx) * (1 - wy) + (g[y1][x0][c] * (1 - wx) + g[y1][x1][c] * wx) * wy;
                    int o = (int)(v * fade + 0.5f);
                    p[2 - c] = (uint8_t)(o > 255 ? 255 : o);
                }
            }
        }
    }
}

// the loader badge on title screens.  At a wide view it sits in the right side bar, three short lines at the bottom
// ("Mod Loader" / "0.1.0 · N mods" / "F10: panels") — clear of every window the title opens (the save list's
// page counter is at the picture's top right); at 4:3 one line at the top right.  Text rendered once by GDI into a DIB
// (white on black = coverage) and blended into the presented copy with a shadow.
static uint8_t *g_badge; static int g_badge_w, g_badge_h, g_badge_mods = -1, g_badge_stack = -1;
static void badge_build(int mods, int stack) {
    char l[3][96];
    _snprintf(l[0], 96, "Mod Loader");
    _snprintf(l[1], 96, "%s  -  %d mod%s", OSS_ML_VERSION, mods, mods == 1 ? "" : "s");
    _snprintf(l[2], 96, "F10: panels");
    char one[300];
    _snprintf(one, sizeof one, "%s %s  -  %d mod%s loaded  -  F10: mod panels", OSS_ML_NAME, OSS_ML_VERSION, mods, mods == 1 ? "" : "s");
    const char *lines[3]; int n;
    if (stack) { lines[0] = l[0]; lines[1] = l[1]; lines[2] = l[2]; n = 3; } else { lines[0] = one; n = 1; }
    HDC dc = CreateCompatibleDC(NULL);
    HFONT font = CreateFontA(-12, 0, 0, 0, FW_SEMIBOLD, 0, 0, 0, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                             NONANTIALIASED_QUALITY, DEFAULT_PITCH, "Tahoma");
    HGDIOBJ of = SelectObject(dc, font);
    int w = 0, lh = 0, lw[3];
    for (int i = 0; i < n; i++) { SIZE sz; GetTextExtentPoint32A(dc, lines[i], (int)strlen(lines[i]), &sz); lw[i] = sz.cx; if (sz.cx > w) w = sz.cx; lh = sz.cy; }
    w += 2; int hh = lh * n + 2;
    BITMAPINFO bi; memset(&bi, 0, sizeof bi);
    bi.bmiHeader.biSize = sizeof bi.bmiHeader; bi.bmiHeader.biWidth = w; bi.bmiHeader.biHeight = -hh;
    bi.bmiHeader.biPlanes = 1; bi.bmiHeader.biBitCount = 32; bi.bmiHeader.biCompression = BI_RGB;
    void *bits = NULL;
    HBITMAP bm = CreateDIBSection(dc, &bi, DIB_RGB_COLORS, &bits, NULL, 0);
    if (bm && bits) {
        HGDIOBJ ob = SelectObject(dc, bm);
        memset(bits, 0, (size_t)w * hh * 4);
        SetBkMode(dc, TRANSPARENT); SetTextColor(dc, RGB(255, 255, 255));
        for (int i = 0; i < n; i++) TextOutA(dc, w - 2 - lw[i], i * lh, lines[i], (int)strlen(lines[i]));   // right-aligned
        GdiFlush();
        free(g_badge);
        g_badge = (uint8_t *)malloc((size_t)w * hh);
        if (g_badge) { for (int i = 0; i < w * hh; i++) g_badge[i] = ((uint8_t *)bits)[i * 4 + 1]; g_badge_w = w; g_badge_h = hh; }
        SelectObject(dc, ob); DeleteObject(bm);
    }
    SelectObject(dc, of); DeleteObject(font); DeleteDC(dc);
    g_badge_mods = mods; g_badge_stack = stack;
}
static void badge_draw(Frame &f) {
    if (f.bpp != 24 && f.bpp != 32) return;
    int mods = lh_mods_ok(), cx = (f.w - 640) / 2;
    int stack = cx >= 100;                                // the side bar is wide enough for the short lines
    if (!g_badge || mods != g_badge_mods || stack != g_badge_stack) badge_build(mods, stack);
    if (!g_badge) return;
    int bypp = f.bpp / 8, x0 = f.w - g_badge_w - 6, y0 = stack ? f.h - g_badge_h - 6 : 4;
    if (stack && x0 < cx + 640 + 2) x0 = cx + 640 + 2;    // never onto the picture
    if (x0 < 0 || y0 < 0) return;
    size_t pitch = (size_t)f.w * bypp;
    for (int pass = 0; pass < 2; pass++) {              // 0: the shadow (+1, +1), 1: the text
        int ox = pass ? 0 : 1, oy = pass ? 0 : 1, col = pass ? 235 : 0;
        for (int y = 0; y < g_badge_h; y++) for (int x = 0; x < g_badge_w; x++) {
            int a = g_badge[y * g_badge_w + x];
            if (!a) continue;
            int X = x0 + x + ox, Y = y0 + y + oy;
            if (X >= f.w || Y >= f.h) continue;
            uint8_t *p = (uint8_t *)f.buf + Y * pitch + (size_t)X * bypp;
            int k = pass ? a * 3 / 4 : a / 2;             // the text a little translucent; the shadow half
            for (int c = 0; c < 3; c++) p[c] = (uint8_t)((p[c] * (255 - k) + col * k) / 255);
        }
    }
}

// ════════════════════════════ ENGINE THREAD: frame dump (videos) ════════════════════════════
// mod.gfx.dump(path[, width]): every presented frame (what the player sees: the wide view, the title bars and badge)
// appended to `path` as raw bgr24 at a fixed width x 480 (a narrower view is centred on black, as presented).
static FILE *g_dump; static int g_dump_w, g_dump_step = 1; static long g_dump_n, g_dump_seen; static uint8_t *g_dump_row;
extern "C" int ddp_dump(const char *path, int width, int step) {
    if (g_dump) { fclose(g_dump); g_dump = NULL; }
    if (!path) return 1;
    if (width < 640 || width > 1280) width = 854;
    g_dump = fopen(path, "wb");
    if (!g_dump) return 0;
    setvbuf(g_dump, NULL, _IOFBF, 8 << 20);
    g_dump_w = width; g_dump_n = 0; g_dump_seen = 0; g_dump_step = step > 0 ? step : 1;
    free(g_dump_row); g_dump_row = (uint8_t *)malloc((size_t)width * 3);
    ml_log("[ddraw] frame dump -> %s (%dx480 bgr24)", path, width);
    return 1;
}
extern "C" long ddp_dump_frames(void) { return g_dump_n; }
static void dump_frame(const Frame &f) {
    if (!g_dump || !g_dump_row || (f.bpp != 24 && f.bpp != 32) || f.h != 480) return;
    if (g_dump_seen++ % g_dump_step) return;                 // previews: every Nth frame
    int bypp = f.bpp / 8, w = f.w < g_dump_w ? f.w : g_dump_w, x0 = (g_dump_w - w) / 2;
    for (int y = 0; y < 480; y++) {
        memset(g_dump_row, 0, (size_t)g_dump_w * 3);
        const uint8_t *src = (const uint8_t *)f.buf + (size_t)y * f.w * bypp;
        uint8_t *d = g_dump_row + (size_t)x0 * 3;
        if (bypp == 3) memcpy(d, src, (size_t)w * 3);
        else for (int x = 0; x < w; x++) { d[3 * x] = src[4 * x]; d[3 * x + 1] = src[4 * x + 1]; d[3 * x + 2] = src[4 * x + 2]; }
        fwrite(g_dump_row, 1, (size_t)g_dump_w * 3, g_dump);
    }
    g_dump_n++;
}

// ════════════════════════════ ENGINE THREAD: capture ════════════════════════════
extern "C" void ddp_on_present(void *screen_ctx, void *hwnd) {
    if (hwnd) g_game_hwnd = (HWND)hwnd;

    // Frame-pace: interval between presents (EMA), independent of whether the capture below succeeds.
    if (!g_qpf.QuadPart) QueryPerformanceFrequency(&g_qpf);
    LARGE_INTEGER now; QueryPerformanceCounter(&now);
    if (g_last_qpc.QuadPart && g_qpf.QuadPart) {
        uint64_t d = (uint64_t)(now.QuadPart - g_last_qpc.QuadPart) * 1000000ull / (uint64_t)g_qpf.QuadPart;
        uint32_t prev = g_interval_us;
        g_interval_us = prev ? (uint32_t)((uint64_t)prev * 7 / 8 + d / 8) : (uint32_t)d;
    }
    g_last_qpc = now;

    static int diag = 1;   // one-shot: confirm the hook fires + the derived back-buffer pointer chain
    if (diag && screen_ctx) {
        diag = 0;
        char *z = *(char **)((char *)screen_ctx + 0x16c);
        void *s = z ? *(void **)(z + 0x2c) : NULL;
        ml_log("[ddraw] present hook live: ctx=%p mode=%d back_zdd=%p surf=%p", screen_ctx,
               *(int *)((char *)screen_ctx + 0x164), (void *)z, s);
    }

    if (!screen_ctx) return;
    char *ctx = (char *)screen_ctx;

    if ((++g_pcount % 300) == 0 && g_interval_us) {   // ~5 s @ 60 Hz: is the LOOP slow, or only the present?
        int mode = *(int *)(ctx + 0x164);             // 0 Full/Flip, 1 Safe, 2 Windowed/BitBlt, 3 DB, 4 Zoom
        ml_log("[ddraw] present pace ~%u us (~%u fps), game mode=%d", g_interval_us, 1000000u / g_interval_us, mode);
    }

    // back-buffer ZDDObject at ctx+0x16c; its IDirectDrawSurface7 at +0x2c (mode-independent — RE).
    char *zddobj = *(char **)(ctx + 0x16c);
    if (!zddobj) return;
    IDirectDrawSurface7 *surf = *(IDirectDrawSurface7 **)(zddobj + 0x2c);
    if (!surf) return;
    gfx_set_screen(screen_ctx);

    DDSURFACEDESC2 dd; memset(&dd, 0, sizeof dd); dd.dwSize = sizeof dd;
    HRESULT hr = surf->Lock(NULL, &dd, DDLOCK_READONLY | DDLOCK_WAIT, NULL);
    if (FAILED(hr) || !dd.lpSurface) {
        static int warned = 0; if (!warned) { warned = 1; ml_log("[ddraw] back-buffer Lock failed hr=0x%08lx — capture off", (unsigned long)hr); }
        return;
    }
    int w = (int)dd.dwWidth, h = (int)dd.dwHeight, srcPitch = (int)dd.lPitch;
    int bpp = (int)dd.ddpfPixelFormat.dwRGBBitCount;
    { int vw = gfx_view_w(); if (vw > 0 && vw < w) w = vw; }   // widescreen: the surface is WMAX wide, the view is vw
    if (w > 0 && h > 0 && (bpp == 16 || bpp == 24 || bpp == 32)) {
        int bypp = bpp / 8;
        Frame &f = g_fr[g_write_ix];
        size_t rowbytes = (size_t)w * bypp, need = (size_t)dd.dwWidth * bypp * h;   // sized for the whole surface: no realloc on an aspect change
        if (f.cap < need) { void *nb = realloc(f.buf, need); if (nb) { f.buf = nb; f.cap = need; } }
        if (f.buf && f.cap >= need) {
            const char *src = (const char *)dd.lpSurface;
            char *dst = (char *)f.buf;
            for (int y = 0; y < h; y++) memcpy(dst + (size_t)y * rowbytes, src + (size_t)y * srcPitch, rowbytes);
            f.w = w; f.h = h; f.bpp = bpp;
            if (gfx_title_mode()) { title_fill(f); badge_draw(f); }   // title screens: side bars + the loader badge
            if (g_dump) dump_frame(f);
            f.rmask = dd.ddpfPixelFormat.dwRBitMask;
            f.gmask = dd.ddpfPixelFormat.dwGBitMask;
            f.bmask = dd.ddpfPixelFormat.dwBBitMask;
            // Phase B takeover: present THIS just-captured buffer straight into the game window on the
            // engine thread (the write buffer is ours until we publish, so no reader can race it).
            if (g_tk_mode && hwnd) ddp_engine_present((HWND)hwnd, &f);
            LONG prev = InterlockedExchange(&g_latest, g_write_ix | 0x100);   // publish (fresh, for the companion)
            g_write_ix = prev & 0xff;                                         // take the reader's old buffer
            g_pubseq++;
            static int announced = 0;
            if (!announced) { announced = 1; ml_log("[ddraw] capturing back-buffer %dx%d %dbpp masks R=%08x G=%08x B=%08x", w, h, bpp, f.rmask, f.gmask, f.bmask); }
        }
    } else {
        static int warned = 0; if (!warned) { warned = 1; ml_log("[ddraw] back-buffer %dx%d bpp=%d unsupported — capture skipped", w, h, bpp); }
    }
    surf->Unlock(NULL);
    gfx_after_present();
}

// ════════════════════════════ UI THREAD: D3D11 re-present ════════════════════════════
static ID3D11Texture2D          *g_tex;
static ID3D11ShaderResourceView *g_srv;
static ID3D11VertexShader       *g_vs;
static ID3D11PixelShader        *g_ps;
static ID3D11SamplerState       *g_smp;
static int                       g_tex_w, g_tex_h;
static bool                      g_pipe_ready;

static const char *VS_SRC =
    "struct VSOut{float4 pos:SV_Position;float2 uv:TEXCOORD0;};"
    "VSOut main(uint id:SV_VertexID){VSOut o;float2 uv=float2((id<<1)&2,id&2);"
    "o.uv=uv;o.pos=float4(uv*float2(2,-2)+float2(-1,1),0,1);return o;}";
static const char *PS_SRC =
    "Texture2D t:register(t0);SamplerState s:register(s0);"
    "float4 main(float4 pos:SV_Position,float2 uv:TEXCOORD0):SV_Target{return t.Sample(s,uv);}";

static Frame *fetch_latest(void) {
    LONG cur = g_latest;
    if (cur >= 0 && (cur & 0x100)) {
        LONG prev = InterlockedExchange(&g_latest, g_read_ix);   // hand back our buffer (clear fresh)
        g_read_ix = prev & 0xff;                                 // adopt the freshest
        g_have = 1;
    }
    return g_have ? &g_fr[g_read_ix] : NULL;
}

static bool ensure_pipeline(ID3D11Device *dev) {
    if (g_pipe_ready) return true;
    ID3DBlob *vsb = NULL, *psb = NULL, *err = NULL;
    if (FAILED(D3DCompile(VS_SRC, strlen(VS_SRC), NULL, NULL, NULL, "main", "vs_4_0", 0, 0, &vsb, &err))) {
        ml_log("[ddraw] VS compile failed: %s", err ? (char *)err->GetBufferPointer() : "?"); if (err) err->Release(); return false; }
    if (FAILED(D3DCompile(PS_SRC, strlen(PS_SRC), NULL, NULL, NULL, "main", "ps_4_0", 0, 0, &psb, &err))) {
        ml_log("[ddraw] PS compile failed: %s", err ? (char *)err->GetBufferPointer() : "?"); if (err) err->Release(); vsb->Release(); return false; }
    bool ok = SUCCEEDED(dev->CreateVertexShader(vsb->GetBufferPointer(), vsb->GetBufferSize(), NULL, &g_vs))
           && SUCCEEDED(dev->CreatePixelShader(psb->GetBufferPointer(), psb->GetBufferSize(), NULL, &g_ps));
    vsb->Release(); psb->Release();
    if (!ok) { ml_log("[ddraw] shader create failed"); return false; }
    D3D11_SAMPLER_DESC sd; memset(&sd, 0, sizeof sd);
    sd.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;                 // bilinear (spike); sharp-bilinear = Phase B
    sd.AddressU = sd.AddressV = sd.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
    sd.MaxLOD = D3D11_FLOAT32_MAX;
    if (FAILED(dev->CreateSamplerState(&sd, &g_smp))) { ml_log("[ddraw] sampler create failed"); return false; }
    g_pipe_ready = true;
    ml_log("[ddraw] D3D11 re-present pipeline ready");
    return true;
}

static bool ensure_texture(ID3D11Device *dev, int w, int h) {
    if (g_tex && g_tex_w == w && g_tex_h == h) return true;
    if (g_srv) { g_srv->Release(); g_srv = NULL; }
    if (g_tex) { g_tex->Release(); g_tex = NULL; }
    D3D11_TEXTURE2D_DESC td; memset(&td, 0, sizeof td);
    td.Width = w; td.Height = h; td.MipLevels = 1; td.ArraySize = 1;
    td.Format = DXGI_FORMAT_R8G8B8A8_UNORM; td.SampleDesc.Count = 1;
    td.Usage = D3D11_USAGE_DYNAMIC; td.BindFlags = D3D11_BIND_SHADER_RESOURCE; td.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
    if (FAILED(dev->CreateTexture2D(&td, NULL, &g_tex))) { ml_log("[ddraw] texture create failed %dx%d", w, h); return false; }
    if (FAILED(dev->CreateShaderResourceView(g_tex, NULL, &g_srv))) { g_tex->Release(); g_tex = NULL; return false; }
    g_tex_w = w; g_tex_h = h;
    return true;
}

extern "C" void ddp_draw_background(void *dev_, void *ctx_, int dstW, int dstH) {
    ID3D11Device *dev = (ID3D11Device *)dev_;
    ID3D11DeviceContext *ctx = (ID3D11DeviceContext *)ctx_;
    if (!dev || !ctx || dstW <= 0 || dstH <= 0) return;
    if (g_tk_mode && g_e_ready) return;   // the game window owns the display in takeover — no redundant mirror
    Frame *f = fetch_latest();
    if (!f || !f->buf || f->w <= 0 || f->h <= 0) return;
    if (!ensure_pipeline(dev) || !ensure_texture(dev, f->w, f->h)) return;

    // upload the captured frame -> the dynamic texture (shared decode helper)
    D3D11_MAPPED_SUBRESOURCE map;
    if (FAILED(ctx->Map(g_tex, 0, D3D11_MAP_WRITE_DISCARD, 0, &map))) return;
    convert_to_rgba(map.pData, (int)map.RowPitch, f);
    ctx->Unmap(g_tex, 0);

    // aspect-correct fit within dstW x dstH (letterbox / pillarbox)
    float srcA = (float)f->w / (float)f->h, dstA = (float)dstW / (float)dstH, vw, vh;
    if (dstA > srcA) { vh = (float)dstH; vw = vh * srcA; } else { vw = (float)dstW; vh = vw / srcA; }
    D3D11_VIEWPORT vp;
    vp.TopLeftX = ((float)dstW - vw) * 0.5f; vp.TopLeftY = ((float)dstH - vh) * 0.5f;
    vp.Width = vw; vp.Height = vh; vp.MinDepth = 0; vp.MaxDepth = 1;
    ctx->RSSetViewports(1, &vp);

    ctx->IASetInputLayout(NULL);
    ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    ctx->VSSetShader(g_vs, NULL, 0);
    ctx->PSSetShader(g_ps, NULL, 0);
    ctx->PSSetShaderResources(0, 1, &g_srv);
    ctx->PSSetSamplers(0, 1, &g_smp);
    ctx->Draw(3, 0);                                            // fullscreen triangle (no vertex buffer)
}

// ════════════════════════ Phase B: present into the game window (engine thread) ════════════════════════
// Own the game window: skip the game's own (unsynced ~130fps GDI BitBlt) present and drive the window
// ourselves — borderless-fullscreen, vsync'd (Present(1,0) both smooths AND paces the loop), sharp-bilinear
// upscale, aspect-correct.  Its own D3D11 device on the ENGINE thread (the thread that owns the window).
static ID3D11Device           *g_e_dev;   static ID3D11DeviceContext      *g_e_ctx;
static IDXGISwapChain         *g_e_swap;  static ID3D11RenderTargetView   *g_e_rtv;
static ID3D11Texture2D        *g_e_tex;   static ID3D11ShaderResourceView *g_e_srv;
static ID3D11VertexShader     *g_e_vs;    static ID3D11PixelShader        *g_e_ps;
static ID3D11SamplerState     *g_e_smp;   static ID3D11Buffer             *g_e_cb;
static int g_e_bbw, g_e_bbh, g_e_tw, g_e_th;

// sharp-bilinear ("sharp-bilinear-simple"): integer-prescale then bilinear only across the ~1px texel edge
// — crisp like nearest, no shimmer, no blur.  cbuffer: source size + the on-screen (scaled) image size.
static const char *PS_SHARP =
    "cbuffer P:register(b0){float2 srcSize;float2 outSize;};"
    "Texture2D t:register(t0);SamplerState s:register(s0);"
    "float4 main(float4 pos:SV_Position,float2 uv:TEXCOORD0):SV_Target{"
    "float2 sc=max(floor(outSize/srcSize),1.0);float2 tx=uv*srcSize;float2 tf=floor(tx);"
    "float2 cd=(tx-tf)-0.5;float2 rr=0.5-0.5/sc;float2 f=(cd-clamp(cd,-rr,rr))*sc+0.5;"
    "return t.Sample(s,(tf+f)/srcSize);}";

// The desktop's scale (1 = 100 %), for the mod panels: the process is DPI-aware while the loader presents.
extern "C" float ddp_ui_scale(void) {
    static float u;
    if (u <= 0) { HDC dc = GetDC(NULL); int dpi = dc ? GetDeviceCaps(dc, LOGPIXELSX) : 96; if (dc) ReleaseDC(NULL, dc); u = dpi > 96 ? dpi / 96.0f : 1.0f; }
    return u;
}
// The largest whole multiple of a vw x 480 picture whose window (frame included) fits the monitor's work area.
static int max_scale(HWND hwnd, int vw) {
    HMONITOR mon = hwnd ? MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST) : MonitorFromPoint(POINT{0, 0}, MONITOR_DEFAULTTOPRIMARY);
    MONITORINFO mi; mi.cbSize = sizeof mi; if (!GetMonitorInfoA(mon, &mi)) return 1;
    int aw = mi.rcWork.right - mi.rcWork.left, ah = mi.rcWork.bottom - mi.rcWork.top, k = 8;
    for (; k > 1; k--) {
        RECT r = { 0, 0, vw * k + g_dock_w, 480 * k }; AdjustWindowRect(&r, WS_OVERLAPPEDWINDOW, FALSE);
        if (r.right - r.left <= aw && r.bottom - r.top <= ah) break;
    }
    return k;
}
// DllMain, before any window.  Not DPI-aware, Windows shrank the desktop it showed us (1920x1080 at 125 % = 1536x864): a 2x
// window "didn't fit" and silently opened at 1x, stretched blurry.  The game's own small window (takeover off) stays as is.
extern "C" void ddp_boot_dpi(void) { if (g_tk_mode) SetProcessDPIAware(); }

// Give the game window its takeover shape: borderless (WS_POPUP over the monitor) or a normal RESIZABLE window, N x the
// view, centred on the work area.  The game keeps rendering to its fixed back buffer whatever the window's size.  Used
// by the boot screens (core/bootui.c, right after the game creates its window: `vw` = the view width it is going to
// have) and again by the first present — the same result, so the window doesn't jump.  The client size in cw / ch.
static bool shape_window(HWND hwnd, int vw, int *cw, int *ch) {
    HMONITOR mon = MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST);
    MONITORINFO mi; mi.cbSize = sizeof mi; if (!GetMonitorInfoA(mon, &mi)) return false;
    LONG st = GetWindowLongA(hwnd, GWL_STYLE);
    if (g_tk_mode == 2) {
        LONG wst = (st & ~WS_POPUP) | WS_OVERLAPPEDWINDOW;
        SetWindowLongA(hwnd, GWL_STYLE, wst);
        RECT wa = mi.rcWork; int aw = wa.right - wa.left, ah = wa.bottom - wa.top;
        int k = g_winscale ? g_winscale : 8, winw, winh;                                    // N x 640x480 client, shrunk to fit
        for (;; k--) {
            RECT r = { 0, 0, vw * k + g_dock_w, 480 * k }; AdjustWindowRect(&r, wst, FALSE);
            winw = r.right - r.left; winh = r.bottom - r.top;
            if (k <= 1 || (winw <= aw && winh <= ah)) break;
        }
        if (winw > aw) winw = aw;
        if (winh > ah) winh = ah;
        SetWindowPos(hwnd, HWND_TOP, wa.left + (aw - winw) / 2, wa.top + (ah - winh) / 2, winw, winh, SWP_FRAMECHANGED | SWP_SHOWWINDOW);
        RECT cr; GetClientRect(hwnd, &cr); *cw = cr.right - cr.left; *ch = cr.bottom - cr.top;
        if (*cw <= 0 || *ch <= 0) { *cw = vw + g_dock_w; *ch = 480; }
    } else {
        SetWindowLongA(hwnd, GWL_STYLE, (st & ~(WS_CAPTION|WS_THICKFRAME|WS_MINIMIZEBOX|WS_MAXIMIZEBOX|WS_SYSMENU|WS_DLGFRAME|WS_BORDER)) | WS_POPUP);
        *cw = mi.rcMonitor.right - mi.rcMonitor.left; *ch = mi.rcMonitor.bottom - mi.rcMonitor.top;
        SetWindowPos(hwnd, HWND_TOP, mi.rcMonitor.left, mi.rcMonitor.top, *cw, *ch, SWP_FRAMECHANGED | SWP_SHOWWINDOW);
    }
    return true;
}
static void monitor_output(HWND hwnd);
extern "C" int ddp_boot_shape(void *hwnd) {
    if (!g_tk_mode || !hwnd) return 0;
    monitor_output((HWND)hwnd);
    int cw, ch;
    return shape_window((HWND)hwnd, gfx_view_w_planned(), &cw, &ch) ? 1 : 0;
}

// The display settings at boot, decided once for every consumer (the window shape, the presenter, the UI host):
// oss_mods.cfg display.* (the Options page) > oss_loader.cfg > borderless on the whole screen, sharp, with the screen's
// aspect and refresh rate (gfx_boot_config) — what a player gets with no file (USER 2026-12-11).
extern "C" void ddp_boot_config(void) {
    const char *d = config_mod_get("display.display"), *pi = config_mod_get("loader.ddraw_integer"), *pd = config_mod_get("loader.ui_dock");
    int mode = config_get_int("ddraw_takeover", 1);
    if (d && !_stricmp(d, "borderless")) mode = 1; else if (d && !_stricmp(d, "windowed")) mode = 2;
    g_tk_mode = config_get_bool("ddraw", 1) && mode >= 0 && mode <= 2 ? mode : 0;
    const char *sc = config_mod_get("display.scale");
    g_winscale = sc && atoi(sc) > 0 ? atoi(sc) : config_get_int("ddraw_window_scale", 0);
    if (g_winscale < 0 || g_winscale > 8) g_winscale = 0;
    const char *f = config_mod_get("display.filter");
    if (!f || !*f) f = config_get_str("ddraw_filter", "");
    if (!*f) f = config_get_str("ddraw_integer", NULL) ? (config_get_bool("ddraw_integer", 0) ? "pixel" : "sharp") : "sharp";
    if (pi) f = atoi(pi) ? "pixel" : "sharp";            // the panel's "Pixel-perfect scaling" checkbox
    g_integer = !_stricmp(f, "pixel"); g_smooth = !_stricmp(f, "smooth");
    g_snap = pi ? g_integer : config_get_bool("ddraw_snap", g_integer);
    const char *v = config_mod_get("display.vsync");
    g_vsync = v && *v ? !_stricmp(v, "on") : config_get_bool("vsync", 1);
    ddp_set_dock(pd ? atoi(pd) != 0 : config_get_bool("ui_dock", 0), config_get_int("ui_dock_width", 380));
    ml_log("[ddraw] display at boot: %s, window size %d%s, %s, vsync %s", g_tk_mode == 1 ? "borderless" : g_tk_mode == 2 ? "windowed" : "the game's own",
           g_winscale, g_winscale ? "x" : " (the largest that fits)", g_smooth ? "smooth" : g_integer ? "pixel" : "sharp", g_vsync ? "on" : "off");
}
extern "C" int ddp_boot_mode(void) { return g_tk_mode; }

static bool e_create(HWND hwnd) {
    int mw, mh;                                          // the swapchain (client) size
    if (!shape_window(hwnd, gfx_wide_capable() ? gfx_view_w_planned() : 640, &mw, &mh)) return false;

    DXGI_SWAP_CHAIN_DESC sd; ZeroMemory(&sd, sizeof sd);
    sd.BufferCount = 2; sd.BufferDesc.Width = mw; sd.BufferDesc.Height = mh;
    sd.BufferDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM; sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    sd.OutputWindow = hwnd; sd.SampleDesc.Count = 1; sd.Windowed = TRUE; sd.SwapEffect = DXGI_SWAP_EFFECT_DISCARD;
    const D3D_FEATURE_LEVEL lv[] = { D3D_FEATURE_LEVEL_11_0, D3D_FEATURE_LEVEL_10_0 };
    D3D_FEATURE_LEVEL got;
    HRESULT hr = D3D11CreateDeviceAndSwapChain(NULL, D3D_DRIVER_TYPE_HARDWARE, NULL, 0, lv, 2, D3D11_SDK_VERSION, &sd, &g_e_swap, &g_e_dev, &got, &g_e_ctx);
    if (FAILED(hr)) hr = D3D11CreateDeviceAndSwapChain(NULL, D3D_DRIVER_TYPE_WARP, NULL, 0, lv, 2, D3D11_SDK_VERSION, &sd, &g_e_swap, &g_e_dev, &got, &g_e_ctx);
    if (FAILED(hr)) { ml_log("[ddraw] takeover device create FAILED hr=0x%08lx", (unsigned long)hr); return false; }
    g_e_bbw = mw; g_e_bbh = mh;
    // We own the window (esp. in windowed mode): stop DXGI from hijacking Alt+Enter into its own
    // exclusive-fullscreen toggle, which would fight our borderless/windowed presentation.
    { IDXGIFactory *fac = NULL;
      if (SUCCEEDED(g_e_swap->GetParent(IID_PPV_ARGS(&fac))) && fac) { fac->MakeWindowAssociation(hwnd, DXGI_MWA_NO_ALT_ENTER); fac->Release(); } }
    ID3D11Texture2D *bb = NULL;
    if (SUCCEEDED(g_e_swap->GetBuffer(0, IID_PPV_ARGS(&bb))) && bb) { g_e_dev->CreateRenderTargetView(bb, NULL, &g_e_rtv); bb->Release(); }
    ID3DBlob *vsb = NULL, *psb = NULL, *err = NULL;
    if (FAILED(D3DCompile(VS_SRC, strlen(VS_SRC), NULL, NULL, NULL, "main", "vs_4_0", 0, 0, &vsb, &err)) ||
        FAILED(D3DCompile(PS_SHARP, strlen(PS_SHARP), NULL, NULL, NULL, "main", "ps_4_0", 0, 0, &psb, &err))) {
        ml_log("[ddraw] takeover shader compile failed: %s", err ? (char *)err->GetBufferPointer() : "?");
        if (err) err->Release();
        if (vsb) vsb->Release();
        return false;
    }
    g_e_dev->CreateVertexShader(vsb->GetBufferPointer(), vsb->GetBufferSize(), NULL, &g_e_vs);
    g_e_dev->CreatePixelShader(psb->GetBufferPointer(), psb->GetBufferSize(), NULL, &g_e_ps);
    vsb->Release(); psb->Release();
    D3D11_SAMPLER_DESC sm; memset(&sm, 0, sizeof sm); sm.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
    sm.AddressU = sm.AddressV = sm.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP; sm.MaxLOD = D3D11_FLOAT32_MAX;
    g_e_dev->CreateSamplerState(&sm, &g_e_smp);
    D3D11_BUFFER_DESC bd; memset(&bd, 0, sizeof bd); bd.ByteWidth = 16; bd.Usage = D3D11_USAGE_DYNAMIC;
    bd.BindFlags = D3D11_BIND_CONSTANT_BUFFER; bd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
    g_e_dev->CreateBuffer(&bd, NULL, &g_e_cb);
    if (!g_e_rtv || !g_e_vs || !g_e_ps || !g_e_smp || !g_e_cb) { ml_log("[ddraw] takeover resource create failed"); return false; }
    ml_log("[ddraw] TAKEOVER (%s): game window %p -> %dx%d, presenting via vsync'd D3D11 (sharp-bilinear)",
           g_tk_mode == 2 ? "windowed" : "borderless", (void *)hwnd, mw, mh);
    return true;
}

static bool e_tex(int w, int h) {
    if (g_e_tex && g_e_tw == w && g_e_th == h) return true;
    if (g_e_srv) { g_e_srv->Release(); g_e_srv = NULL; } if (g_e_tex) { g_e_tex->Release(); g_e_tex = NULL; }
    D3D11_TEXTURE2D_DESC td; memset(&td, 0, sizeof td); td.Width = w; td.Height = h; td.MipLevels = 1; td.ArraySize = 1;
    td.Format = DXGI_FORMAT_R8G8B8A8_UNORM; td.SampleDesc.Count = 1; td.Usage = D3D11_USAGE_DYNAMIC;
    td.BindFlags = D3D11_BIND_SHADER_RESOURCE; td.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
    if (FAILED(g_e_dev->CreateTexture2D(&td, NULL, &g_e_tex))) return false;
    if (FAILED(g_e_dev->CreateShaderResourceView(g_e_tex, NULL, &g_e_srv))) { g_e_tex->Release(); g_e_tex = NULL; return false; }
    g_e_tw = w; g_e_th = h; return true;
}

// Draw one captured frame into the swapchain: the game frame scaled (sharp-bilinear, aspect-fit
// pillarbox within the client), then the in-game overlay, then Present (vsync — smooths + paces the
// loop).  Shared by the per-frame present and the windowed-resize re-present.
static void e_present_frame(HWND hwnd, const Frame *f) {
    if (!g_e_rtv || !e_tex(f->w, f->h)) return;
    D3D11_MAPPED_SUBRESOURCE m;
    if (FAILED(g_e_ctx->Map(g_e_tex, 0, D3D11_MAP_WRITE_DISCARD, 0, &m))) return;
    convert_to_rgba(m.pData, (int)m.RowPitch, f);
    g_e_ctx->Unmap(g_e_tex, 0);

    // aspect-correct fit within the client (pillarbox); the on-screen image size feeds sharp-bilinear.
    float vw, vh, aw = (float)(g_e_bbw - g_dock_w > 1 ? g_e_bbw - g_dock_w : 1);   // the game area = left of the dock
    fit_view(aw, (float)g_e_bbh, (float)f->w, (float)f->h, &vw, &vh);
    D3D11_MAPPED_SUBRESOURCE cm;
    if (SUCCEEDED(g_e_ctx->Map(g_e_cb, 0, D3D11_MAP_WRITE_DISCARD, 0, &cm))) {
        float *p = (float *)cm.pData; p[0] = (float)f->w; p[1] = (float)f->h;
        p[2] = g_smooth ? (float)f->w : vw; p[3] = g_smooth ? (float)f->h : vh;   // smooth: scale 1 in the shader = plain bilinear
        g_e_ctx->Unmap(g_e_cb, 0); }
    g_last_w = f->w; g_last_h = f->h;
    D3D11_VIEWPORT vp; vp.TopLeftX = (aw - vw) * 0.5f; vp.TopLeftY = ((float)g_e_bbh - vh) * 0.5f;
    vp.Width = vw; vp.Height = vh; vp.MinDepth = 0; vp.MaxDepth = 1;

    const float clr[4] = { 0, 0, 0, 1 };
    g_e_ctx->OMSetRenderTargets(1, &g_e_rtv, NULL);
    g_e_ctx->ClearRenderTargetView(g_e_rtv, clr);
    g_e_ctx->RSSetViewports(1, &vp);
    g_e_ctx->IASetInputLayout(NULL); g_e_ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    g_e_ctx->VSSetShader(g_e_vs, NULL, 0); g_e_ctx->PSSetShader(g_e_ps, NULL, 0);
    g_e_ctx->PSSetShaderResources(0, 1, &g_e_srv); g_e_ctx->PSSetSamplers(0, 1, &g_e_smp);
    g_e_ctx->PSSetConstantBuffers(0, 1, &g_e_cb);
    g_e_ctx->Draw(3, 0);
    ui_overlay_present(g_e_dev, g_e_ctx, hwnd);   // the in-game overlay: mod.ui on top of the game frame
    g_e_swap->Present(g_vsync ? 1 : 0, 0);
}

// Apply the UI's checkbox requests (dock on/off, pixel-perfect on/off) between frames — never inside a draw: a window
// resize re-presents through ddp_on_resize.  Windowed takeover keeps the game's current whole scale and grows /
// shrinks the window by the sidebar; borderless just re-lays out within the monitor.
static void apply_requests(HWND hwnd) {
    int dock = g_pend_dock, integer = g_pend_int;
    g_pend_dock = g_pend_int = -1;
    if (integer >= 0) { g_integer = integer; g_snap = integer; }
    int newdock = dock >= 0 ? (dock ? g_dock_cfg : 0) : g_dock_w;
    if (g_tk_mode != 2) { g_dock_w = newdock; return; }
    if (newdock == g_dock_w && !(integer > 0)) return;
    RECT cr; GetClientRect(hwnd, &cr);
    int cw = cr.right - cr.left - g_dock_w, ch = cr.bottom - cr.top;
    const int VW = gfx_view_w();
    int kx = cw / VW, ky = ch / 480, k = kx < ky ? kx : ky;
    if (k < 1) k = 1;
    g_dock_w = newdock;
    int w = VW * k + g_dock_w, h = 480 * k;
    if (!g_integer) { w = cw + g_dock_w; h = ch; }   // free scaling: keep the game area as it is
    LONG st = GetWindowLongA(hwnd, GWL_STYLE);
    MONITORINFO mi; mi.cbSize = sizeof mi; GetMonitorInfoA(MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST), &mi);
    for (;;) {
        RECT r = { 0, 0, w, h }; AdjustWindowRect(&r, st, FALSE);
        int ww = r.right - r.left, wh = r.bottom - r.top;
        if (k <= 1 || !g_integer || (ww <= mi.rcWork.right - mi.rcWork.left && wh <= mi.rcWork.bottom - mi.rcWork.top)) {
            RECT wr; GetWindowRect(hwnd, &wr);   // keep it on screen: slide left / up when the new size overhangs
            int x = wr.left, y = wr.top;
            if (x + ww > mi.rcWork.right)  x = mi.rcWork.right - ww;
            if (y + wh > mi.rcWork.bottom) y = mi.rcWork.bottom - wh;
            if (x < mi.rcWork.left) x = mi.rcWork.left;
            if (y < mi.rcWork.top)  y = mi.rcWork.top;
            SetWindowPos(hwnd, NULL, x, y, ww, wh, SWP_NOZORDER | SWP_NOACTIVATE);
            break;
        }
        k--; w = VW * k + g_dock_w; h = 480 * k;
    }
    ui_mark_resized();
}

static void e_resize_swap(int w, int h);
// aspect "auto" = the shape of the monitor the game window is on
static void monitor_output(HWND hwnd) {
    MONITORINFO mi; mi.cbSize = sizeof mi;
    if (hwnd && GetMonitorInfoA(MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST), &mi))
        gfx_set_output(mi.rcMonitor.right - mi.rcMonitor.left, mi.rcMonitor.bottom - mi.rcMonitor.top);
}
// mod.gfx.apply's window requests, between frames: display mode (1 borderless / 2 windowed), windowed scale, filter;
// and keeping a windowed client at its whole multiple of the view when the aspect (view width) changed.
static int g_win_vw;   // the view width the windowed client was last sized for
static void apply_gfx_requests(HWND hwnd) {
    int mode = g_pend_mode, scale = g_pend_scale, filt = g_pend_filter;
    g_pend_mode = g_pend_scale = g_pend_filter = -1;
    if (filt >= 0) { g_smooth = filt == 2; g_integer = filt == 0; g_snap = g_integer; }
    if (mode > 0 && mode != g_tk_mode) {
        g_tk_mode = mode;
        LONG st = GetWindowLongA(hwnd, GWL_STYLE);
        MONITORINFO mi; mi.cbSize = sizeof mi; GetMonitorInfoA(MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST), &mi);
        if (mode == 1) {
            SetWindowLongA(hwnd, GWL_STYLE, (st & ~(WS_CAPTION|WS_THICKFRAME|WS_MINIMIZEBOX|WS_MAXIMIZEBOX|WS_SYSMENU|WS_DLGFRAME|WS_BORDER)) | WS_POPUP);
            SetWindowPos(hwnd, HWND_TOP, mi.rcMonitor.left, mi.rcMonitor.top, mi.rcMonitor.right - mi.rcMonitor.left,
                         mi.rcMonitor.bottom - mi.rcMonitor.top, SWP_FRAMECHANGED | SWP_SHOWWINDOW);
        } else {
            SetWindowLongA(hwnd, GWL_STYLE, (st & ~WS_POPUP) | WS_OVERLAPPEDWINDOW);
            if (scale < 1) scale = g_winscale ? g_winscale : max_scale(hwnd, gfx_view_w());
        }
        ml_log("[ddraw] display mode -> %s", mode == 1 ? "borderless" : "windowed");
    }
    if (scale >= 1) g_winscale = scale;
    int vw = gfx_view_w();
    if (g_tk_mode == 2 && (scale >= 1 || mode == 2 || (g_win_vw && g_win_vw != vw && strcmp(gfx_aspect(), "auto")))) {
        LONG st = GetWindowLongA(hwnd, GWL_STYLE);
        MONITORINFO mi; mi.cbSize = sizeof mi; GetMonitorInfoA(MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST), &mi);
        RECT wa = mi.rcWork; int aw = wa.right - wa.left, ah = wa.bottom - wa.top;
        int k = g_winscale ? g_winscale : 8, ww, wh;
        for (;; k--) {
            RECT r = { 0, 0, vw * k + g_dock_w, 480 * k }; AdjustWindowRect(&r, st, FALSE);
            ww = r.right - r.left; wh = r.bottom - r.top;
            if (k <= 1 || (ww <= aw && wh <= ah)) break;
        }
        if (ww > aw) ww = aw;
        if (wh > ah) wh = ah;
        SetWindowPos(hwnd, HWND_TOP, wa.left + (aw - ww) / 2, wa.top + (ah - wh) / 2, ww, wh, SWP_FRAMECHANGED | SWP_SHOWWINDOW);
    }
    g_win_vw = vw;
    RECT cr; GetClientRect(hwnd, &cr);
    if (cr.right - cr.left != g_e_bbw || cr.bottom - cr.top != g_e_bbh) e_resize_swap(cr.right - cr.left, cr.bottom - cr.top);
}

static void ddp_engine_present(HWND hwnd, const Frame *f) {
    if (!f || !f->buf || f->w <= 0 || f->h <= 0) return;
    if (!g_e_ready) {   // create fail -> stays 0 -> game presents (fallback)
        monitor_output(hwnd);   // aspect "auto" sizes the first window
        if (!e_create(hwnd)) { g_tk_mode = 0; return; }   // the game's own present (and the companion window) from here on
        g_e_ready = 1;
        gfx_set_presenting(1);
        g_win_vw = gfx_view_w();
        monitor_output(hwnd);
    }
    if (g_pend_dock >= 0 || g_pend_int >= 0) apply_requests(hwnd);
    if (g_pend_mode >= 0 || g_pend_scale >= 0 || g_pend_filter >= 0 || (g_tk_mode == 2 && g_win_vw != gfx_view_w()))
        apply_gfx_requests(hwnd);
    g_e_lastframe = *f; g_e_haveframe = 1;   // remember for a windowed-resize re-present (buf stable at 640x480)
    e_present_frame(hwnd, f);
}

// Windowed takeover only, WM_SIZING: snap the drag to a whole multiple of 640x480 (client), keeping the edge opposite
// the dragged one fixed.  The dragged edge picks the axis (sides: that axis; corners: the larger multiple).  Returns 1
// when it adjusted *r (the caller returns TRUE).
extern "C" int ddp_on_sizing(int edge, void *rv) {
    if (g_tk_mode != 2 || !g_e_ready || !g_snap || !rv || !g_game_hwnd) return 0;
    RECT *r = (RECT *)rv;
    RECT z = { 0, 0, 0, 0 };
    AdjustWindowRect(&z, (DWORD)GetWindowLongA(g_game_hwnd, GWL_STYLE), FALSE);   // frame thickness (z is negative-left)
    int fw = z.right - z.left + g_dock_w, fh = z.bottom - z.top;
    float cw = (float)(r->right - r->left - fw), ch = (float)(r->bottom - r->top - fh);
    const int VW = gfx_view_w();
    int kx = (int)(cw / (float)VW + 0.5f), ky = (int)(ch / 480.0f + 0.5f), k;
    if (edge == WMSZ_LEFT || edge == WMSZ_RIGHT) k = kx;
    else if (edge == WMSZ_TOP || edge == WMSZ_BOTTOM) k = ky;
    else k = kx > ky ? kx : ky;
    MONITORINFO mi; mi.cbSize = sizeof mi;
    if (GetMonitorInfoA(MonitorFromWindow(g_game_hwnd, MONITOR_DEFAULTTONEAREST), &mi)) {
        // any multiple that fits the work area; if it overhangs, WM_EXITSIZEMOVE slides the window back (ddp_keep_onscreen)
        int aw = mi.rcWork.right - mi.rcWork.left, ah = mi.rcWork.bottom - mi.rcWork.top;
        while (k > 1 && (VW * k + fw > aw || 480 * k + fh > ah)) k--;
    }
    if (k < 1) k = 1;
    int w = VW * k + fw, h = 480 * k + fh;
    if (edge == WMSZ_LEFT || edge == WMSZ_TOPLEFT || edge == WMSZ_BOTTOMLEFT) r->left = r->right - w; else r->right = r->left + w;
    if (edge == WMSZ_TOP || edge == WMSZ_TOPLEFT || edge == WMSZ_TOPRIGHT) r->top = r->bottom - h; else r->bottom = r->top + h;
    return 1;
}

// Slide the (windowed takeover) window fully onto its monitor's work area — after a drag-resize ends (WM_EXITSIZEMOVE)
// a snapped size may overhang the screen edge.
extern "C" void ddp_keep_onscreen(void) {
    if (g_tk_mode != 2 || !g_e_ready || !g_game_hwnd) return;
    RECT wr; if (!GetWindowRect(g_game_hwnd, &wr)) return;
    MONITORINFO mi; mi.cbSize = sizeof mi;
    if (!GetMonitorInfoA(MonitorFromWindow(g_game_hwnd, MONITOR_DEFAULTTONEAREST), &mi)) return;
    int ww = wr.right - wr.left, wh = wr.bottom - wr.top, x = wr.left, y = wr.top;
    if (x + ww > mi.rcWork.right)  x = mi.rcWork.right - ww;
    if (y + wh > mi.rcWork.bottom) y = mi.rcWork.bottom - wh;
    if (x < mi.rcWork.left) x = mi.rcWork.left;
    if (y < mi.rcWork.top)  y = mi.rcWork.top;
    if (x != wr.left || y != wr.top) SetWindowPos(g_game_hwnd, NULL, x, y, 0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
}

// Windowed takeover only: the user resized the game window — resize the swapchain to the new client and
// re-present the last frame so the drag stays live (during a resize the game loop is parked in the modal
// size loop, so no capture arrives).  Called from the executor's window subclass (WM_SIZE), engine thread.
static void e_resize_swap(int w, int h) {
    if (!g_e_ready || !g_e_swap || w <= 0 || h <= 0) return;
    if (w == g_e_bbw && h == g_e_bbh) return;
    if (g_e_rtv) { g_e_rtv->Release(); g_e_rtv = NULL; }
    if (FAILED(g_e_swap->ResizeBuffers(0, (UINT)w, (UINT)h, DXGI_FORMAT_UNKNOWN, 0))) { ml_log("[ddraw] ResizeBuffers %dx%d failed", w, h); return; }
    ID3D11Texture2D *bb = NULL;
    if (SUCCEEDED(g_e_swap->GetBuffer(0, IID_PPV_ARGS(&bb))) && bb) { g_e_dev->CreateRenderTargetView(bb, NULL, &g_e_rtv); bb->Release(); }
    g_e_bbw = w; g_e_bbh = h;
    monitor_output(g_game_hwnd);
    ui_mark_resized();
}
extern "C" void ddp_on_resize(int w, int h) {
    if (g_tk_mode != 2 || !g_e_ready || w <= 0 || h <= 0) return;
    if (w == g_e_bbw && h == g_e_bbh) return;                          // no real change
    if (g_e_rtv) { g_e_rtv->Release(); g_e_rtv = NULL; }
    HRESULT hr = g_e_swap->ResizeBuffers(0, (UINT)w, (UINT)h, DXGI_FORMAT_UNKNOWN, 0);
    if (FAILED(hr)) { ml_log("[ddraw] ResizeBuffers %dx%d failed hr=0x%08lx", w, h, (unsigned long)hr); return; }
    ID3D11Texture2D *bb = NULL;
    if (SUCCEEDED(g_e_swap->GetBuffer(0, IID_PPV_ARGS(&bb))) && bb) { g_e_dev->CreateRenderTargetView(bb, NULL, &g_e_rtv); bb->Release(); }
    g_e_bbw = w; g_e_bbh = h;
    monitor_output(g_game_hwnd);
    ui_mark_resized();                                                 // nudge overlay windows back on-screen
    if (g_e_haveframe) e_present_frame(g_game_hwnd, &g_e_lastframe);   // repaint live during the drag
}

// ── cursor -> game-screen (640x480) mapping ──────────────────────────────────────────────────────────
// Undo the on-screen transform (the takeover's aspect-fit pillarbox, or the game's windowed client
// scale) so a mod / the trainer gets the cursor in the game's own 640x480 screen space.  On-demand from
// the mod.game.mouse binding (engine thread).  Returns 1 if the cursor is over the game area (else 0,
// but still fills gx/gy with the extrapolated position so a drag past the edge stays continuous).
extern "C" int ddp_cursor_game(float *gx, float *gy) {
    if (gx) *gx = 0;
    if (gy) *gy = 0;
    HWND h = g_game_hwnd;
    if (!h) return 0;
    POINT p; if (!GetCursorPos(&p)) return 0;
    ScreenToClient(h, &p);
    RECT rc; if (!GetClientRect(h, &rc)) return 0;
    float cw = (float)(rc.right - rc.left), ch = (float)(rc.bottom - rc.top);
    if (cw <= 0 || ch <= 0) return 0;
    float ox = 0, oy = 0, sx, sy;
    if (g_tk_mode && g_e_ready) {           // takeover: the present's fit within the client (monitor OR window)
        float vw, vh;
        cw -= (float)g_dock_w; if (cw < 1) cw = 1;
        fit_view(cw, ch, (float)g_last_w, (float)g_last_h, &vw, &vh);
        ox = (cw - vw) * 0.5f; oy = (ch - vh) * 0.5f; sx = vw / (float)g_last_w; sy = vh / (float)g_last_h;
    } else {                                 // windowed: the game BitBlt's 640x480 to the full client
        sx = cw / 640.0f; sy = ch / 480.0f;
    }
    float x = (p.x - ox) / sx, y = (p.y - oy) / sy;
    if (gx) *gx = x;
    if (gy) *gy = y;
    return (x >= 0 && y >= 0 && x < g_last_w && y < g_last_h) ? 1 : 0;
}

// ════════════════════════════ ENGINE THREAD: one-shot screenshot (dev / tests) ════════════════════════════
// Lock the game's back buffer (the finished frame the Flip is about to present) and write a 24-bit BMP.
// Called from the frame hook's drain, i.e. inside flip, before the present.  Returns 1 on success.
extern "C" int ddp_shot_bmp(void *screen_ctx, const char *path) {
    if (!screen_ctx || !path) return 0;
    char *zddobj = *(char **)((char *)screen_ctx + 0x16c);
    if (!zddobj) return 0;
    IDirectDrawSurface7 *surf = *(IDirectDrawSurface7 **)(zddobj + 0x2c);
    if (!surf) return 0;
    DDSURFACEDESC2 dd; memset(&dd, 0, sizeof dd); dd.dwSize = sizeof dd;
    if (FAILED(surf->Lock(NULL, &dd, DDLOCK_READONLY | DDLOCK_WAIT, NULL)) || !dd.lpSurface) return 0;
    int w = (int)dd.dwWidth, h = (int)dd.dwHeight, bpp = (int)dd.ddpfPixelFormat.dwRGBBitCount;
    { int vw = gfx_view_w(); if (vw > 0 && vw < w) w = vw; }   // the presented view (the surface is wider in widescreen)
    int ok = 0;
    FILE *fp = (w > 0 && h > 0 && (bpp == 16 || bpp == 24 || bpp == 32)) ? fopen(path, "wb") : NULL;
    if (fp) {
        int row = (w * 3 + 3) & ~3;
        uint32_t fsz = 54u + (uint32_t)row * (uint32_t)h;
        uint8_t hd[54] = { 'B', 'M' };
        memcpy(hd + 2, &fsz, 4); hd[10] = 54; hd[14] = 40;
        memcpy(hd + 18, &w, 4); memcpy(hd + 22, &h, 4); hd[26] = 1; hd[28] = 24;
        fwrite(hd, 1, 54, fp);
        uint8_t *line = (uint8_t *)calloc((size_t)row, 1);
        for (int y = h - 1; y >= 0; y--) {
            const uint8_t *s = (const uint8_t *)dd.lpSurface + (size_t)y * dd.lPitch;
            for (int x = 0; x < w; x++) {
                uint8_t r, g, b;
                if (bpp == 16) { uint16_t p = ((const uint16_t *)s)[x]; r = (uint8_t)(((p >> 11) & 31) * 255 / 31); g = (uint8_t)(((p >> 5) & 63) * 255 / 63); b = (uint8_t)((p & 31) * 255 / 31); }
                else { const uint8_t *q = s + x * (bpp / 8); b = q[0]; g = q[1]; r = q[2]; }
                line[x * 3] = b; line[x * 3 + 1] = g; line[x * 3 + 2] = r;
            }
            fwrite(line, 1, (size_t)row, fp);
        }
        free(line);
        fclose(fp);
        ok = 1;
    }
    surf->Unlock(NULL);
    return ok;
}

// ════════════════════════════ mod.gfx — the presenter's half (engine thread) ════════════════════════════
extern "C" int ddp_vsync_on(void) { return g_vsync && g_tk_mode && g_e_ready; }
static const char *mode_name(int m) { return m == 1 ? "borderless" : m == 2 ? "windowed" : "off"; }
static const char *filter_name(void) { return g_smooth ? "smooth" : g_integer ? "pixel" : "sharp"; }
static void monitor_of(int *w, int *h, int *hz) {
    HWND hw = g_game_hwnd;
    HMONITOR mon = hw ? MonitorFromWindow(hw, MONITOR_DEFAULTTONEAREST) : MonitorFromPoint(POINT{0, 0}, MONITOR_DEFAULTTOPRIMARY);
    MONITORINFOEXA mi; mi.cbSize = sizeof mi;
    *w = *h = *hz = 0;
    if (!GetMonitorInfoA(mon, (MONITORINFO *)&mi)) return;
    *w = mi.rcMonitor.right - mi.rcMonitor.left; *h = mi.rcMonitor.bottom - mi.rcMonitor.top;
    DEVMODEA dm; memset(&dm, 0, sizeof dm); dm.dmSize = sizeof dm;
    if (EnumDisplaySettingsA(mi.szDevice, ENUM_CURRENT_SETTINGS, &dm)) *hz = (int)dm.dmDisplayFrequency;
}
extern "C" int ddp_lua_monitor(lua_State *L) {
    int w, h, hz; monitor_of(&w, &h, &hz);
    lua_newtable(L);
    lua_pushinteger(L, w); lua_setfield(L, -2, "w");
    lua_pushinteger(L, h); lua_setfield(L, -2, "h");
    lua_pushinteger(L, hz); lua_setfield(L, -2, "hz");
    lua_pushinteger(L, max_scale(g_game_hwnd, gfx_view_w_planned())); lua_setfield(L, -2, "max_scale");   // api 1.20
    return 1;
}
extern "C" int ddp_lua_info(lua_State *L) {   // table on top
    lua_pushstring(L, mode_name(g_e_ready ? g_tk_mode : 0)); lua_setfield(L, -2, "display");
    lua_pushinteger(L, g_winscale ? g_winscale : max_scale(g_game_hwnd, gfx_view_w_planned())); lua_setfield(L, -2, "scale");
    lua_pushstring(L, filter_name()); lua_setfield(L, -2, "filter");
    lua_pushboolean(L, g_vsync); lua_setfield(L, -2, "vsync");
    lua_pushinteger(L, g_e_bbw); lua_setfield(L, -2, "client_w");
    lua_pushinteger(L, g_e_bbh); lua_setfield(L, -2, "client_h");
    lua_pushinteger(L, g_interval_us ? (int)(1000000u / g_interval_us) : 0); lua_setfield(L, -2, "present_fps");
    ddp_lua_monitor(L); lua_setfield(L, -2, "monitor");
    return 0;
}
extern "C" int ddp_lua_apply(lua_State *L, int idx, char *msg, int msgn) {
    int ok = 1;
    lua_getfield(L, idx, "display");
    if (lua_isstring(L, -1)) {
        const char *d = lua_tostring(L, -1);
        if (!strcmp(d, "borderless")) g_pend_mode = 1;
        else if (!strcmp(d, "windowed")) g_pend_mode = 2;
        else { ok = 0; _snprintf(msg, msgn, "display: windowed / borderless"); }
        if (ok && !g_tk_mode) { g_tk_mode = g_pend_mode; g_pend_mode = -1; }   // takeover was off: it starts at the next frame
    }
    lua_pop(L, 1);
    lua_getfield(L, idx, "scale");
    if (lua_isnumber(L, -1)) { int k = (int)lua_tointeger(L, -1); if (k >= 1 && k <= 8) g_pend_scale = k; }
    lua_pop(L, 1);
    lua_getfield(L, idx, "filter");
    if (lua_isstring(L, -1)) {
        const char *f = lua_tostring(L, -1);
        if (!strcmp(f, "pixel")) g_pend_filter = 0; else if (!strcmp(f, "sharp")) g_pend_filter = 1;
        else if (!strcmp(f, "smooth")) g_pend_filter = 2; else { ok = 0; _snprintf(msg, msgn, "filter: pixel / sharp / smooth"); }
    }
    lua_pop(L, 1);
    lua_getfield(L, idx, "vsync");
    if (lua_isboolean(L, -1)) g_vsync = lua_toboolean(L, -1);
    lua_pop(L, 1);
    return ok;
}
