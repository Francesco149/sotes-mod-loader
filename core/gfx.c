// core/gfx.c — the graphics layer (api 1.14): widescreen on retail's software renderer, and the display state
// behind mod.gfx.
//
// Retail draws every frame into ONE 640x480 DirectDraw back buffer (zdd ctx +0x16c; windowed = an offscreen
// surface the game BitBlts to its window).  Widescreen here = the game itself draws a wider picture:
//   * the back buffer is created WMAX px wide (zdd_create_primary_surface's width arg) — once, at boot — so the
//     aspect can change live: the logical view width g_vw (640..WMAX) is what the camera shows and what the
//     presenter crops; the columns past it are never shown;
//   * the camera viewport (view +0x64, 64000 = 640 px) is g_vw*100: the tile walk, the draw-pool cull and
//     the camera clamp all read it, so the world fills the wide view by retail's own code; rooms narrower than
//     the view are centred (pillarboxed by the empty map edge);
//   * the parallax backdrop draws a fixed count of 80-px strips (8 sky + 9 per layer): the layer loop counts are
//     raised (their frames wrap modulo the layer's own count), the sky's 8 strips are stretched to the width;
//   * everything drawn in SCREEN space (HUD, message boxes, menus, the title, fades) is remapped where it lands
//     in the back buffer, by render CONTEXT (who is drawing): world passes as they are; the HUD to the screen
//     edges (g_hud %: 0 = inside the 4:3 centre, 100 = the edges; each element by the half it sits in); fades /
//     letterbox bars / full-width fills stretched to the width; anything else centred (+ (g_vw-640)/2).
//     The remap points: IDirectDrawSurface7::Blt / BltFast on the back buffer (all of retail's blit primitives
//     end there), retail's software alpha blit (blt_alpha: dst x), and GDI on the back buffer's DC (GetDC →
//     viewport origin).
// Wide needs the loader's presenter (takeover): the game's own present BitBlts 640 columns.
//
// SE editions (ense-en, ense-jp); enold: off (its HUD calls differ — not mapped yet).
#include <windows.h>
#define DIRECTDRAW_VERSION 0x0700
#include <ddraw.h>
#include <stdint.h>
#include <string.h>
#include <stdio.h>
#include <math.h>
#include <stdlib.h>
#include "MinHook.h"
#include "syms.h"
#include "config.h"
#include "loader_internal.h"
#include "executor.h"
#include "gfx.h"
#include "gdifast.h"
#include "fastconv.h"
#include "lua.h"
#include "lauxlib.h"

#define WMAX 1280            // physical back-buffer width when wide is armed (21:9 at 480 = 1120)
#define POLL_MS 2
#define TIMEOUT_MS 60000

static int g_ed = -1;
static int g_want_wide;
static double now_ms(void);              // the high-refresh half (below) shares the present clock
static double g_pres_last, g_R;
static volatile int g_fps;
int ddp_vsync_on(void);
static volatile int g_cap;           // the back buffer was created WMAX wide
static volatile int g_vw = 640;      // the logical view width
static volatile int g_hud = 100;
static volatile int g_presenting;    // the takeover presenter shows our crop
static int g_out_w = 640, g_out_h = 480;
static char g_aspect[8] = "auto";
static volatile LONG g_stats_remap, g_stats_stretch, g_stats_world, g_stats_copyout, g_stats_save, g_stats_restore;

// ── the back buffer ──
static void *g_zctx;                  // the zdd screen ctx (create_primary's this)
static IDirectDrawSurface7 *g_bb;     // its back-buffer surface (*(*(ctx+0x16c)+0x2c))
static void *g_bb_obj;                // the zdd surface object (*(ctx+0x16c))
static void refresh_bb(void) {
    if (!g_zctx) return;
    void *obj = *(void **)((char *)g_zctx + 0x16c);
    g_bb_obj = obj;
    g_bb = obj ? *(IDirectDrawSurface7 **)((char *)obj + 0x2c) : NULL;
}

// The present hook's screen ctx, for a game whose back buffer wasn't made wide (d_create sees only that one): the 2012
// edition, the SE with wide=0.  Without it mod.gfx.fill / image / text had no surface there and drew nothing.
void gfx_set_screen(void *ctx) { if (!g_zctx) g_zctx = ctx; }

int gfx_wide_capable(void) { return g_cap; }
int gfx_view_w(void) { return (g_cap && g_presenting) ? g_vw : 640; }
int gfx_view_w_planned(void) {
    if (g_presenting) return gfx_view_w();
    int ed = sym_guess_edition();
    return (ed == SYM_ENSE_EN || ed == SYM_ENSE_JP) && config_get_bool("wide", 1) ? g_vw : 640;
}
int gfx_hud(void) { return g_hud; }
void gfx_set_hud(int p) { g_hud = p < 0 ? 0 : p > 100 ? 100 : p; }
void gfx_set_presenting(int on) { g_presenting = on; }
const char *gfx_aspect(void) { return g_aspect; }

static int width_for(const char *a) {
    double r = 4.0 / 3.0;
    if (!strcmp(a, "16:9")) r = 16.0 / 9.0;
    else if (!strcmp(a, "16:10")) r = 16.0 / 10.0;
    else if (!strcmp(a, "21:9")) r = 21.0 / 9.0;
    else if (!strcmp(a, "auto")) r = g_out_h > 0 ? (double)g_out_w / g_out_h : 16.0 / 9.0;
    int w = (int)(480.0 * r + 0.5);
    w = (w + 1) & ~1;                       // even: the centring offset is whole
    if (w < 640) w = 640;
    if (w > WMAX) w = WMAX;
    return w;
}
int gfx_set_aspect(const char *a) {
    if (strcmp(a, "4:3") && strcmp(a, "16:10") && strcmp(a, "16:9") && strcmp(a, "21:9") && strcmp(a, "auto")) return 0;
    _snprintf(g_aspect, sizeof g_aspect, "%s", a);
    g_vw = width_for(a);
    return 1;
}
void gfx_set_output(int w, int h) {
    if (w <= 0 || h <= 0) return;
    g_out_w = w; g_out_h = h;
    if (!strcmp(g_aspect, "auto")) g_vw = width_for("auto");
}

// ── render contexts (engine thread only) ──
enum { CX_CENTER = 0, CX_WORLD, CX_HUD, CX_STRETCH, CX_SNAPSKY };
static int g_cx[32], g_depth;
static int g_cx_override = -1;        // one call's mode (a blt_onto we classified by its call site)
static IDirectDrawSurface7 *g_ov_dst; // CX_SNAPSKY: the cached scene picture its stretched sky strips go to
static inline void cx_push(int c) { if (g_depth < 32) g_cx[g_depth] = c; g_depth++; }
static inline void cx_pop(void) { if (g_depth > 0) g_depth--; }
static inline int cx_now(void) {
    if (g_cx_override >= 0) return g_cx_override;
    return g_depth > 0 && g_depth <= 32 ? g_cx[g_depth - 1] : CX_CENTER;
}
static inline int on_engine(void) { return GetCurrentThreadId() == exec_main_tid(); }

// the x offset a HUD rect [l, r) x [t, ..) gets now.  Panels, not pieces: the bottom row is the party list + coin
// counter (left, x < 235) and the hotbar + target window (right: the hotbar slides left of the target window, to x 240,
// crossing the middle); above it, by the half a piece sits in.
static int hud_off_y(int l, int r, int t) {
    int cx = (gfx_view_w() - 640) / 2;
    int edge = cx * g_hud / 100;
    if (t >= 400) return l < 235 ? cx - edge : cx + edge;   // party list + coins | hotbar (240.. when the target shows)
    if (r <= 330) return cx - edge;           // the left half: towards the left edge
    if (l >= 310) return cx + edge;           // the right half
    return cx;                                // straddles the middle: centred
}
static void remap_rect(RECT *r, int mode, int fill) {
    int vw = gfx_view_w();
    if (vw == 640 || mode == CX_WORLD) return;
    int cx = (vw - 640) / 2;
    if (mode == CX_STRETCH || (fill && r->left <= 0 && r->right >= 640)) {
        r->left = (int)((int64_t)r->left * vw / 640);
        r->right = (int)((int64_t)r->right * vw / 640);
        InterlockedIncrement(&g_stats_stretch);
        return;
    }
    int d = mode == CX_HUD ? hud_off_y(r->left, r->right, r->top) : cx;
    r->left += d; r->right += d;
    InterlockedIncrement(&g_stats_remap);
}

// ── IDirectDrawSurface7 hooks (every surface shares the vtable: filter on the back buffer) ──
typedef HRESULT (STDMETHODCALLTYPE *Blt_t)(IDirectDrawSurface7 *, LPRECT, IDirectDrawSurface7 *, LPRECT, DWORD, LPDDBLTFX);
typedef HRESULT (STDMETHODCALLTYPE *BltFast_t)(IDirectDrawSurface7 *, DWORD, DWORD, IDirectDrawSurface7 *, LPRECT, DWORD);
typedef HRESULT (STDMETHODCALLTYPE *GetDC_t)(IDirectDrawSurface7 *, HDC *);
typedef HRESULT (STDMETHODCALLTYPE *ReleaseDC_t)(IDirectDrawSurface7 *, HDC);
static Blt_t o_Blt; static BltFast_t o_BltFast; static GetDC_t o_GetDC; static ReleaseDC_t o_ReleaseDC;

// the wide frame behind a snapshot: when the game copies the whole screen out (a menu's backdrop, a transition's
// still) we keep the side strips of that moment; when the snapshot is drawn back full-screen, the sides are
// repainted from them (else the sides keep whatever was drawn there since — HUD pieces sliding out smear).
static struct { IDirectDrawSurface7 *snap; int vw, bypp; uint8_t *buf; size_t cap; } g_side;
static void side_io(int save) {
    int vw = save ? gfx_view_w() : g_side.vw, cx = (vw - 640) / 2;
    if (cx <= 0 || !g_bb) return;
    DDSURFACEDESC2 d; memset(&d, 0, sizeof d); d.dwSize = sizeof d;
    if (FAILED(g_bb->lpVtbl->Lock(g_bb, NULL, &d, DDLOCK_WAIT | (save ? DDLOCK_READONLY : 0), NULL)) || !d.lpSurface) return;
    int bypp = (int)d.ddpfPixelFormat.dwRGBBitCount / 8, h = (int)d.dwHeight < 480 ? (int)d.dwHeight : 480;
    size_t row = (size_t)cx * bypp, need = row * 2 * h;
    if (save) {
        if (g_side.cap < need) { uint8_t *nb = (uint8_t *)realloc(g_side.buf, need); if (nb) { g_side.buf = nb; g_side.cap = need; } }
        if (g_side.cap >= need) {
            for (int y = 0; y < h; y++) {
                const uint8_t *r = (const uint8_t *)d.lpSurface + (size_t)y * d.lPitch;
                memcpy(g_side.buf + (size_t)y * 2 * row, r, row);
                memcpy(g_side.buf + (size_t)y * 2 * row + row, r + (size_t)(cx + 640) * bypp, row);
            }
            g_side.vw = vw; g_side.bypp = bypp; InterlockedIncrement(&g_stats_save);
        }
    } else if (g_side.buf && g_side.bypp == bypp && g_side.cap >= need) {
        InterlockedIncrement(&g_stats_restore);
        for (int y = 0; y < h; y++) {
            uint8_t *r = (uint8_t *)d.lpSurface + (size_t)y * d.lPitch;
            memcpy(r, g_side.buf + (size_t)y * 2 * row, row);
            memcpy(r + (size_t)(cx + 640) * bypp, g_side.buf + (size_t)y * 2 * row + row, row);
        }
    }
    g_bb->lpVtbl->Unlock(g_bb, NULL);
}

// after each present: the side strips go black, so a screen that never draws there shows a clean pillarbox (not
// the last frame's leftovers)
void gfx_after_present(void) {
    gfx_vclock_tick();
    double t = now_ms();
    if (g_pres_last) {
        double d = t - g_pres_last;
        if (d > 2 && d < 50) g_R = g_R ? g_R * 0.9 + d * 0.1 : d;
    }
    g_pres_last = t;
    if (g_fps > 0 && !ddp_vsync_on()) {        // a cap without vsync: pace the loop (sleep most, spin the rest)
        static double next;
        double slot = 1000.0 / g_fps;
        if (!next || t - next > slot * 2) next = t;
        next += slot;
        for (;;) { double r = next - now_ms(); if (r <= 0) break; if (r > 2) Sleep((DWORD)(r - 1.5)); }
        g_pres_last = now_ms();
    }
    int vw = gfx_view_w();
    if (!g_cap || vw == 640 || !g_bb || !o_Blt) return;
    int cx = (vw - 640) / 2;
    DDBLTFX fx; memset(&fx, 0, sizeof fx); fx.dwSize = sizeof fx; fx.dwFillColor = 0;
    RECT l = { 0, 0, cx, 480 }, r = { cx + 640, 0, vw, 480 };
    o_Blt(g_bb, &l, NULL, NULL, DDBLT_COLORFILL | DDBLT_WAIT, &fx);
    o_Blt(g_bb, &r, NULL, NULL, DDBLT_COLORFILL | DDBLT_WAIT, &fx);
}

// a copy OUT of the back buffer (a frame snapshot: the menus' backdrop, transitions) reads the centred 640 columns —
// the screen-space picture the game thinks it has; the wide sides stay in the back buffer around it
static HRESULT copy_out(IDirectDrawSurface7 *s, LPRECT dst, IDirectDrawSurface7 *src, LPRECT sr, DWORD fl, LPDDBLTFX fx) {
    int cx = (gfx_view_w() - 640) / 2;
    InterlockedIncrement(&g_stats_copyout);
    DDSURFACEDESC2 d; memset(&d, 0, sizeof d); d.dwSize = sizeof d;
    if (g_stats_copyout < 20) ml_log("[gfx] copy-out #%ld: dst %p rect %ld,%ld,%ld,%ld src rect %ld,%ld,%ld,%ld", g_stats_copyout, (void *)s,
        dst ? dst->left : -1, dst ? dst->top : -1, dst ? dst->right : -1, dst ? dst->bottom : -1, sr ? sr->left : -1, sr ? sr->top : -1, sr ? sr->right : -1, sr ? sr->bottom : -1);
    if (FAILED(s->lpVtbl->GetSurfaceDesc(s, &d))) return o_Blt(s, dst, src, sr, fl, fx);
    RECT dr = dst ? *dst : (RECT){ 0, 0, (LONG)d.dwWidth, (LONG)d.dwHeight };
    if (dr.right - dr.left > (LONG)d.dwWidth) dr.right = dr.left + (LONG)d.dwWidth;
    RECT q = sr ? *sr : (RECT){ 0, 0, dr.right - dr.left, dr.bottom - dr.top };
    if (!sr || q.right - q.left > 640) q.right = q.left + (dr.right - dr.left);
    q.left += cx; q.right += cx;
    if (dr.right - dr.left == 640 && dr.bottom - dr.top == 480 && q.top == 0) { side_io(1); g_side.snap = s; }
    return o_Blt(s, &dr, src, &q, fl, fx);
}

static HRESULT STDMETHODCALLTYPE h_Blt(IDirectDrawSurface7 *s, LPRECT dst, IDirectDrawSurface7 *src, LPRECT sr, DWORD fl, LPDDBLTFX fx) {
    if (g_cx_override == CX_SNAPSKY && s == g_ov_dst && dst && on_engine()) {   // the menus' scene re-render: its sky
        int vw = gfx_view_w(), cx = (vw - 640) / 2;                              // as the live frame shows it (stretched)
        RECT r = *dst;
        r.left = (int)((int64_t)r.left * vw / 640) - cx; r.right = (int)((int64_t)r.right * vw / 640) - cx;
        if (r.right <= 0 || r.left >= 640) return DD_OK;
        return o_Blt(s, &r, src, sr, fl, fx);
    }
    if (src == g_bb && s != g_bb && src && gfx_view_w() != 640 && on_engine() && cx_now() == CX_CENTER)   // (the HUD's
        // target portrait crops the screen at the target's projected spot — world coordinates: as it is)
        return copy_out(s, dst, src, sr, fl, fx);
    if (s == g_bb && dst && gfx_view_w() != 640 && on_engine()) {
        int mode = cx_now();
        if (mode == CX_WORLD) { InterlockedIncrement(&g_stats_world); return o_Blt(s, dst, src, sr, fl, fx); }
        RECT r = *dst;
        int fill = (fl & DDBLT_COLORFILL) != 0;
        int full = r.left == 0 && r.top == 0 && r.right == 640 && r.bottom == 480;
        int stretched = mode == CX_STRETCH || (fill && r.left <= 0 && r.right >= 640);
        remap_rect(&r, mode, fill);
        RECT q;
        if (mode == CX_CENTER && !stretched) {   // UI made for a 640 screen stays in the 4:3 column (the title carousel)
            int cx = (gfx_view_w() - 640) / 2;
            if (r.right <= cx || r.left >= cx + 640) return DD_OK;
            if (r.left < cx || r.right > cx + 640) {
                if (src && sr && sr->right - sr->left == r.right - r.left) {   // 1:1: trim the source with it
                    q = *sr;
                    if (r.left < cx) { q.left += cx - r.left; r.left = cx; }
                    if (r.right > cx + 640) { q.right -= r.right - (cx + 640); r.right = cx + 640; }
                    sr = &q;
                } else if (!src) {
                    if (r.left < cx) r.left = cx;
                    if (r.right > cx + 640) r.right = cx + 640;
                }
            }
        }
        HRESULT hr = o_Blt(s, &r, src, sr, fl, fx);
        if (full && src && src == g_side.snap && g_side.vw == gfx_view_w()) side_io(0);   // the snapshot's own sides
        return hr;
    }
    return o_Blt(s, dst, src, sr, fl, fx);
}
static HRESULT STDMETHODCALLTYPE h_BltFast(IDirectDrawSurface7 *s, DWORD x, DWORD y, IDirectDrawSurface7 *src, LPRECT sr, DWORD tr) {
    if (s == g_bb && gfx_view_w() != 640 && on_engine()) {
        int mode = cx_now();
        if (mode != CX_WORLD) {
            int w = sr ? sr->right - sr->left : 640;
            RECT r = { (LONG)x, (LONG)y, (LONG)x + w, (LONG)y + 1 };
            if (mode == CX_STRETCH) mode = CX_CENTER;   // BltFast can't stretch
            remap_rect(&r, mode, 0);
            x = (DWORD)r.left;
        }
    }
    return o_BltFast(s, x, y, src, sr, tr);
}
static HDC g_bb_dc;
static HRESULT STDMETHODCALLTYPE h_GetDC(IDirectDrawSurface7 *s, HDC *out) {
    LONGLONG t0 = gdifast_clock();
    HRESULT hr = o_GetDC(s, out);
    gdifast_took(GDI_DC, t0);
    int world = 1;
    if (SUCCEEDED(hr) && out && *out && s == g_bb && on_engine()) {
        int vw = gfx_view_w(), mode = cx_now(), off = 0;
        if (vw != 640 && mode != CX_WORLD && mode != CX_HUD) off = (vw - 640) / 2;   // GDI text: menus / message boxes (centred)
        g_bb_dc = *out;
        if (off) { SetViewportOrgEx(*out, off, 0, NULL); IntersectClipRect(*out, 0, 0, 640, 480); world = 0; }   // + the 4:3 column
    }
    // the SE strokes its magic circles on a surface of their own, not the back buffer: any surface's DC is a session
    if (SUCCEEDED(hr) && out && *out && world && on_engine()) gdifast_session(*out);
    return hr;
}
static HRESULT STDMETHODCALLTYPE h_ReleaseDC(IDirectDrawSurface7 *s, HDC dc) {
    if (s == g_bb && dc && dc == g_bb_dc) { SetViewportOrgEx(dc, 0, 0, NULL); SelectClipRgn(dc, NULL); g_bb_dc = NULL; }
    if (on_engine()) gdifast_session(NULL);
    LONGLONG t0 = gdifast_clock();
    HRESULT hr = o_ReleaseDC(s, dc);
    gdifast_took(GDI_DC, t0);
    return hr;
}

// GDI text in the HUD (the HP / MP numbers): each string by the half it sits in (TextOutA / ExtTextOutA on the DC)
typedef BOOL (WINAPI *TextOutA_t)(HDC, int, int, LPCSTR, int);
typedef BOOL (WINAPI *ExtTextOutA_t)(HDC, int, int, UINT, const RECT *, LPCSTR, UINT, const INT *);
static TextOutA_t o_TextOutA; static ExtTextOutA_t o_ExtTextOutA;
static int text_dx(HDC dc, int x, int y, int n) {
    if (!dc || dc != g_bb_dc || gfx_view_w() == 640 || !on_engine() || cx_now() != CX_HUD) return 0;
    return hud_off_y(x, x + 7 * (n > 0 ? n : 1), y);
}
static BOOL WINAPI h_TextOutA(HDC dc, int x, int y, LPCSTR s, int n) {
    LONGLONG t0 = gdifast_clock();
    BOOL ok = o_TextOutA(dc, x + text_dx(dc, x, y, n), y, s, n);
    gdifast_gdi_drew();
    gdifast_took(GDI_TEXT, t0);
    return ok;
}
static BOOL WINAPI h_ExtTextOutA(HDC dc, int x, int y, UINT o, const RECT *r, LPCSTR s, UINT n, const INT *dx) {
    int d = text_dx(dc, x, y, (int)n);
    if (d && r) { RECT q = *r; q.left += d; q.right += d; return o_ExtTextOutA(dc, x + d, y, o, &q, s, n, dx); }
    return o_ExtTextOutA(dc, x + d, y, o, r, s, n, dx);
}
static void hook_gdi(void) {
    HMODULE g = GetModuleHandleA("gdi32.dll");
    if (!g) return;
    void *t = (void *)GetProcAddress(g, "TextOutA"), *e = (void *)GetProcAddress(g, "ExtTextOutA");
    if (t && MH_CreateHook(t, (void *)h_TextOutA, (void **)&o_TextOutA) == MH_OK) MH_EnableHook(t);
    if (e && MH_CreateHook(e, (void *)h_ExtTextOutA, (void **)&o_ExtTextOutA) == MH_OK) MH_EnableHook(e);
}

static int g_vt_hooked;
static void hook_surface_vtable(IDirectDrawSurface7 *s) {
    if (g_vt_hooked || !s) return;
    void **vt = *(void ***)s;
    struct { int ix; void *det; void **orig; const char *name; } h[] = {
        { 5, (void *)h_Blt, (void **)&o_Blt, "Blt" }, { 7, (void *)h_BltFast, (void **)&o_BltFast, "BltFast" },
        { 17, (void *)h_GetDC, (void **)&o_GetDC, "GetDC" }, { 26, (void *)h_ReleaseDC, (void **)&o_ReleaseDC, "ReleaseDC" },
    };
    for (unsigned i = 0; i < sizeof h / sizeof h[0]; i++) {
        MH_STATUS st = MH_CreateHook(vt[h[i].ix], h[i].det, h[i].orig);
        if (st == MH_OK) st = MH_EnableHook(vt[h[i].ix]);
        if (st != MH_OK) { ml_log("[gfx] surface %s hook failed (%d) — wide off", h[i].name, st); g_cap = 0; return; }
    }
    g_vt_hooked = 1;
    hook_gdi();
    ml_log("[gfx] back-buffer surface hooks armed (Blt / BltFast / GetDC / ReleaseDC; GDI text %s)", o_TextOutA ? "on" : "off");
}

// ── retail detours (thiscall via __fastcall + a dummy edx) ──
typedef int (__fastcall *create_t)(void *, void *, int, int, int, int, int, const void *);
static create_t o_create;
static int __fastcall d_create(void *t, void *edx, int w, int h, int bpp, int mode, int a6, const void *a7) {
    int want = (w == 640 && h == 480) ? WMAX : w;
    int r = o_create(t, edx, want, h, bpp, mode, a6, a7);
    if (r && want != w) {
        g_zctx = t;
        refresh_bb();
        g_cap = g_bb != NULL;
        ml_log("[gfx] back buffer %dx%d (mode %d, %d bpp) — wide armed, view %dx480", want, h, mode, bpp, g_vw);
        hook_surface_vtable(g_bb);
    } else if (!r && want != w) {
        ml_log("[gfx] the %dx%d back buffer failed — retrying 640 (wide off)", want, h);
        r = o_create(t, edx, w, h, bpp, mode, a6, a7);
    }
    return r;
}

// the camera viewport: g_vw*100 wide; rooms narrower than it centred
static int32_t *view_ptr(void) {
    uintptr_t gw = sym_va("g_world");
    if (!gw) return NULL;
    char *w = *(char **)gw;
    return w ? *(int32_t **)(w + 0x104c) : NULL;
}

// ══ high refresh: state interpolation ══
// The room loop ticks the world ~62.5 times a second (a 16 ms GetTickCount budget) and renders + flips in between as
// often as it can (vsync'd by our presenter: the monitor's rate).  Between ticks those renders are copies.  With
// fps != 60 every world render is drawn one tick behind, between the previous tick's state and the current one:
// right before the world passes (the parallax call) the camera and every live entity's body positions are set to the
// blend at alpha, the frame renders by retail's own code, and the true values are written back when it returns.
// Animation frames, HUD values, everything else = the current tick's (so cycles stay the game's own); an entity that
// appeared, vanished, was moved after the tick, or jumped (> 128 px) is drawn where it is.
// Entities: the world's six bands (SE: +0x1060 x64, +0x1160 x32 chars, +0x11e0 x128 actors, +0x13e0 x2048
// particles, +0x33e0 x96, +0x3560 x128 — the frame render's own loops), alive = +0x1d0, bodies at +0x40 (count u16
// +0x44, 0x294 bytes each, x / y at +4 / +8, centi-px).  Camera = view +0x60 / +0x5c.
static volatile int g_fps = 0;          // 0 = 60 (stock: no interpolation), -1 = auto (the display's rate), N = cap
#define IBODY 8
static const struct { uint16_t off, n; } IBANDS[] = { {0x1060, 64}, {0x1160, 32}, {0x11e0, 128}, {0x13e0, 2048}, {0x33e0, 96}, {0x3560, 128} };
#define INSLOT (64 + 32 + 128 + 2048 + 96 + 128)
typedef struct { char *e; uint8_t nb; int32_t x[IBODY], y[IBODY]; } isamp_t;
static isamp_t g_is[2][INSLOT];
static int32_t g_icam[2][2];
static int g_icur = -1;                  // which g_is holds the latest tick (-1 = none yet)
static uint32_t g_iticks;                // ticks sampled
static double g_qpf_ms, g_tau, g_T = 16.0, g_last_tick;   // tick clock (ms): phase-locked nominal tick time + period
static double g_rate_t0; static uint32_t g_rate_n;
static double g_pres_last, g_R = 0;      // presents: last return time + the refresh interval
static volatile LONG g_i_frames, g_i_lerped, g_i_snapped;
static double g_i_alpha;
static struct { int32_t *p; int32_t v; } g_undo[INSLOT * 2 * 2 + 4];
static int g_nundo;
#define ITR 4096
static struct { double t, shown, a, pres; int32_t cam, lead; } g_itr[ITR];
static struct { double t; int32_t cam, lead; } g_itk[ITR];
static unsigned g_itk_n;
int ddp_vsync_on(void);

static double now_ms(void) {
    LARGE_INTEGER q, f;
    if (!g_qpf_ms) { QueryPerformanceFrequency(&f); g_qpf_ms = (double)f.QuadPart / 1000.0; }
    QueryPerformanceCounter(&q);
    return (double)q.QuadPart / g_qpf_ms;
}
static char *world_ptr(void) { uintptr_t gw = sym_va("g_world"); return gw ? *(char **)gw : NULL; }

static void interp_sample(void) {          // end of a tick (the camera follow): positions + the tick clock
    char *w = world_ptr();
    int32_t *v = view_ptr();
    if (!w || !v) return;
    int n = g_icur < 0 ? 0 : 1 - g_icur, k = 0;
    for (unsigned b = 0; b < sizeof IBANDS / sizeof IBANDS[0]; b++)
        for (int i = 0; i < IBANDS[b].n; i++, k++) {
            isamp_t *s = &g_is[n][k];
            char *e = *(char **)(w + IBANDS[b].off + 4 * i);
            s->e = NULL;
            if (!e || !*(int32_t *)(e + 0x1d0)) continue;
            char *body = *(char **)(e + 0x40);
            int nb = *(uint16_t *)(e + 0x44);
            if (!body || nb <= 0) continue;
            if (nb > IBODY) nb = IBODY;
            s->e = e; s->nb = (uint8_t)nb;
            for (int j = 0; j < nb; j++) { s->x[j] = *(int32_t *)(body + j * 0x294 + 4); s->y[j] = *(int32_t *)(body + j * 0x294 + 8); }
        }
    g_icam[n][0] = v[0x60 / 4]; g_icam[n][1] = v[0x5c / 4];
    g_icur = n; g_iticks++;
    double t = now_ms();
    if (!g_rate_t0) { g_rate_t0 = t; g_rate_n = 0; }
    else if (++g_rate_n >= 60 && t - g_rate_t0 > 500) {   // the long-run tick period (bursts of back-to-back ticks average out)
        double T = (t - g_rate_t0) / g_rate_n;
        if (T > 10 && T < 40) g_T = g_T * 0.5 + T * 0.5;
        g_rate_t0 = t; g_rate_n = 0;
    }
    // the tick GRID: the room loop ticks on a fixed 16 ms schedule and catches up (each tick lands late by up to one
    // loop pass, never early).  Lock onto the earliest arrivals: one earlier than the prediction re-anchors at once, a
    // later one nudges the prediction 2 % (drift).  Locked to the average instead (the old 10 % pull), on-time ticks
    // looked early and the blend clamped to 0 for a frame at every tick (a stall + catch-up: owner's box, 13 % of frames).
    if (!g_tau || t - g_tau > 4 * g_T || t < g_tau - 2 * g_T) g_tau = t;
    else { double pred = g_tau + g_T; g_tau = t < pred ? t : pred + (t - pred) * 0.02; }
    g_last_tick = t;
    { unsigned i = g_itk_n++ & (ITR - 1); g_itk[i].t = t; g_itk[i].cam = v[0x60 / 4]; g_itk[i].lead = 0; }
}
static void interp_trace(double t, double shown, double a);
static void interp_undo(int32_t *p) { if (g_nundo < (int)(sizeof g_undo / sizeof g_undo[0])) { g_undo[g_nundo].p = p; g_undo[g_nundo].v = *p; g_nundo++; } }
static inline int32_t lerp_i(int32_t a, int32_t b, double t) { return a + (int32_t)((double)(b - a) * t + (b >= a ? 0.5 : -0.5)); }
static void interp_apply(void) {          // before the world passes
    g_nundo = 0;
    if (!g_fps || g_icur < 0 || g_iticks < 2 || !g_presenting) return;
    double now = now_ms();
    if (now - g_last_tick > 3 * g_T) return;                  // the world isn't ticking (menus, a pause): as it is
    // the time this frame stands for.  vsync: the vblank the loop pass started on (the last present's return) — the
    // ticks due by then have run, so the blend stays in [0, 1).  Aiming at the NEXT vblank (+ one refresh) pushed it
    // past 1 whenever the next tick was not processed yet and those frames held: the camera moved every other
    // vblank (~72 Hz at 144, owner's box 2026-11-28).  One refresh more latency, an even cadence.  No vsync: now.
    double shown = (ddp_vsync_on() && g_R > 0 && now - g_pres_last < 2 * g_R) ? g_pres_last : now;
    double a = (shown - g_tau) / g_T;
    if (a < 0) a = 0;
    if (a >= 1) return;
    g_i_alpha = a;
    InterlockedIncrement(&g_i_frames);
    char *w = world_ptr();
    int32_t *v = view_ptr();
    if (!w || !v) return;
    int c = g_icur, p = 1 - g_icur, k = 0;
    // the camera first, to whole pixels (the projector floors world/100 and cam/100 apart: a fractional camera
    // against a fractional sprite would wobble a pixel); moving entities shift by the same fraction, so where they
    // land on screen depends only on their own blend
    int32_t camd = 0, wx = 0, wy = 0;
    int32_t *cx = &v[0x60 / 4], *cy = &v[0x5c / 4];
    if (*cx == g_icam[c][0] && *cy == g_icam[c][1] && abs(g_icam[c][0] - g_icam[p][0]) <= 25600 && abs(g_icam[c][1] - g_icam[p][1]) <= 25600
        && (g_icam[c][0] != g_icam[p][0] || g_icam[c][1] != g_icam[p][1])) {
        int32_t lx = lerp_i(g_icam[p][0], g_icam[c][0], a), ly = lerp_i(g_icam[p][1], g_icam[c][1], a);
        wx = lx >= 0 ? lx / 100 * 100 : -((-lx + 99) / 100 * 100);
        wy = ly >= 0 ? ly / 100 * 100 : -((-ly + 99) / 100 * 100);
        camd = 1;
        interp_undo(cx); interp_undo(cy);
        *cx = wx; *cy = wy;
    }
    for (unsigned b = 0; b < sizeof IBANDS / sizeof IBANDS[0]; b++)
        for (int i = 0; i < IBANDS[b].n; i++, k++) {
            isamp_t *sc = &g_is[c][k], *sp = &g_is[p][k];
            if (!sc->e || sc->e != sp->e || sc->nb != sp->nb) continue;
            char *e = sc->e;
            if (*(char **)(w + IBANDS[b].off + 4 * i) != e || !*(int32_t *)(e + 0x1d0)) continue;
            char *body = *(char **)(e + 0x40);
            if (!body || *(uint16_t *)(e + 0x44) < sc->nb) continue;
            int ok = 1;
            for (int j = 0; j < sc->nb && ok; j++) {
                int32_t *bx = (int32_t *)(body + j * 0x294 + 4), *by = bx + 1;
                if (*bx != sc->x[j] || *by != sc->y[j]) ok = 0;                       // moved after the tick
                else if (abs(sc->x[j] - sp->x[j]) > 12800 || abs(sc->y[j] - sp->y[j]) > 12800) ok = 0;   // a jump
            }
            if (!ok) { InterlockedIncrement(&g_i_snapped); continue; }
            for (int j = 0; j < sc->nb; j++) {
                int32_t *bx = (int32_t *)(body + j * 0x294 + 4), *by = bx + 1;
                if (sc->x[j] == sp->x[j] && sc->y[j] == sp->y[j]) continue;
                interp_undo(bx); interp_undo(by);
                if (camd) {   // the offset from the camera, blended (one rounding: a sprite riding the camera stays put)
                    *bx = wx + lerp_i(sp->x[j] - g_icam[p][0], sc->x[j] - g_icam[c][0], a);
                    *by = wy + lerp_i(sp->y[j] - g_icam[p][1], sc->y[j] - g_icam[c][1], a);
                } else { *bx = lerp_i(sp->x[j], sc->x[j], a); *by = lerp_i(sp->y[j], sc->y[j], a); }
                InterlockedIncrement(&g_i_lerped);
            }
        }
    interp_trace(now, shown, a);
}
// debug trace: per world render, (time, shown time, alpha, camera x, leader x) as drawn

static unsigned g_itr_n;
static void interp_trace(double t, double shown, double a) {
    int32_t *v = view_ptr();
    char *w = world_ptr();
    int32_t lead = 0;
    if (w) {   // the controlled member: room (+0x3788 SE) -> leader pslot (+0x200c) -> char (+0xa14 SE) -> body x
        char *room = *(char **)(w + 0x3788);
        char *ps = room ? *(char **)(room + 0x200c) : NULL;
        char *ch = ps ? *(char **)(ps + 0xa14) : NULL;
        char *body = ch ? *(char **)(ch + 0x40) : NULL;
        if (body) lead = *(int32_t *)(body + 4);
    }
    unsigned i = g_itr_n++ & (ITR - 1);
    g_itr[i].t = t; g_itr[i].shown = shown; g_itr[i].a = a; g_itr[i].cam = v ? v[0x60 / 4] : 0; g_itr[i].lead = lead;
    g_itr[i].pres = g_pres_last;
}
static void interp_restore(void) {
    while (g_nundo > 0) { g_nundo--; *g_undo[g_nundo].p = g_undo[g_nundo].v; }
}
int gfx_fps(void) { return g_fps; }
void gfx_set_fps(int f) { g_fps = f; }
static int g_vp_set;     // the width we last wrote (so a retail write of something else is left alone)
static void view_fix(int32_t *v) {
    if (!v) return;
    int want = gfx_view_w() * 100, cur = v[0x64 / 4];
    if (cur != want && (cur == 64000 || cur == g_vp_set)) {
        int d = (want - cur) / 2;
        v[0x64 / 4] = want;
        v[0x60 / 4] -= d; v[0x6c / 4] -= d;   // keep the picture's centre where it was
        g_vp_set = want;
        int mx = v[0] - want;                  // and inside the map, as retail's clamp would have put it
        if (mx >= 0) {
            for (int o = 0x60; o <= 0x6c; o += 0xc) { if (v[o / 4] > mx) v[o / 4] = mx; if (v[o / 4] < 0) v[o / 4] = 0; }
        }
    }
    if (v[0x64 / 4] == want && want != 64000 && v[0] > 0 && v[0] < want) {   // narrower room: centre it
        int c = (v[0] - want) / 2;
        v[0x60 / 4] = c; v[0x6c / 4] = c;
    }
}
typedef int (__fastcall *follow_t)(void *, void *);
static follow_t o_follow;
static int __fastcall d_follow(void *v, void *edx) {
    if (g_cap && on_engine()) view_fix((int32_t *)v);
    int r = o_follow(v, edx);
    if (on_engine()) {
        if (g_cap) view_fix((int32_t *)v);
        if (g_fps && (int32_t *)v == view_ptr()) interp_sample();
    }
    return r;
}
// the leader's place in a wide view.  Retail aims the camera at leader x - 30000 (+ the room's bias): the leader
// stands at ~300 of 640, the centre.  A wide view keeps that origin, so the leader stood at ~300 of 854 (USER
// 2026-11-29: "Arche is a bit to the left", and right after a switch to wide the camera drifted right until she
// was).  Both of retail's leader aims — cam_set_target (thiscall view, x, y, far-boost, cap: the free-roam follow
// and a scene's camera-follows-actor, its one call site in the room loop) and camera_snap (room entry) — aim
// (vp - 64000) / 2 further left, clamped to the map by retail's own clamp.
static int wide_half(const int32_t *v) {
    int want = gfx_view_w() * 100;
    return (g_cap && v && want > 64000 && v[0x64 / 4] == want && v[0] >= want) ? (want - 64000) / 2 : 0;
}
typedef int (__fastcall *settgt_t)(void *, void *, int, int, int, int);
static settgt_t o_settgt;
static int __fastcall d_settgt(void *v, void *edx, int x, int y, int boost, int cap) {
    if (g_cap && on_engine() && (int32_t *)v == view_ptr()) { view_fix((int32_t *)v); x -= wide_half((int32_t *)v); }
    return o_settgt(v, edx, x, y, boost, cap);
}
typedef void *(__fastcall *snap_t)(void *, void *, void *);
static snap_t o_snap;
static void *__fastcall d_snap(void *t, void *edx, void *a2) {
    if (!g_cap || !on_engine()) return o_snap(t, edx, a2);
    int32_t *v = view_ptr();
    view_fix(v);
    int d = wide_half(v);
    // clamp(x - d, 0, M) by retail's clamp(x, 0, M + d) - d: the map d wider for the call
    if (d) v[0] += d;
    void *r = o_snap(t, edx, a2);
    if (d) {
        v[0] -= d;
        int32_t old = v[0x6c / 4], tgt = old - d < 0 ? 0 : old - d;
        v[0x6c / 4] = tgt;
        if (v[0x60 / 4] == old) v[0x60 / 4] = tgt;   // the snap put the camera on the target
    }
    view_fix(v);
    return r;
}

// the frame render: world passes → WORLD, its own direct blits (letterbox) → STRETCH
static uintptr_t g_frame_va, g_frame_end, g_par_va, g_par_end, g_sky_ret, g_snap_sky_ret;
typedef int (__fastcall *frame_t)(void *, void *, int, int, int);
static frame_t o_frame;
static int __fastcall d_frame(void *t, void *edx, int a2, int a3, int a4) {
    if (!on_engine()) return o_frame(t, edx, a2, a3, a4);
    if (g_cap) { view_fix(view_ptr()); refresh_bb(); }
    cx_push(CX_CENTER);
    int r = o_frame(t, edx, a2, a3, a4);
    cx_pop();
    interp_restore();
    return r;
}
typedef int (__fastcall *par_t)(void *, void *, int, void *);
static par_t o_par;
static int __fastcall d_par(void *t, void *edx, int dst, void *view) {
    if (!on_engine()) return o_par(t, edx, dst, view);
    if (g_fps && g_nundo == 0) interp_apply();
    cx_push(CX_WORLD);
    int r = o_par(t, edx, dst, view);
    cx_pop();
    return r;
}
typedef void (__fastcall *flush_t)(void *, void *, int);
static flush_t o_flush;
static void __fastcall d_flush(void *t, void *edx, int dst) {
    if (!g_cap || !on_engine()) { o_flush(t, edx, dst); return; }
    cx_push(CX_WORLD);
    o_flush(t, edx, dst);
    cx_pop();
    if (dst == (int)(uintptr_t)g_bb_obj && gfx_view_w() > 640) side_io(1);   // the world's sides, pre-HUD (menu backdrops)
}
typedef int (__fastcall *hud3_t)(void *, void *, void *, void *);
static hud3_t o_hud_team, o_hud_extra;
static int __fastcall d_hud_team(void *t, void *edx, void *dst, void *a) {
    if (!g_cap || !on_engine()) return o_hud_team(t, edx, dst, a);
    cx_push(CX_HUD); int r = o_hud_team(t, edx, dst, a); cx_pop(); return r;
}
// the team HUD's sprites at an entity (thiscall entity, dst, body, view, alpha, frame: the "PLAYER" label as a room
// is entered, beside the second call's arrow): world (as HUD, the remap carried the label of a leader in the right
// half to the screen edge — USER 2026-11-29, out of Arche's house)
typedef int (__fastcall *wmark_t)(void *, void *, int, int, void *, int, int);
static wmark_t o_wmark;
static int __fastcall d_wmark(void *t, void *edx, int dst, int body, void *view, int alpha, int frame) {
    if (!g_cap || !on_engine()) return o_wmark(t, edx, dst, body, view, alpha, frame);
    cx_push(CX_WORLD); int r = o_wmark(t, edx, dst, body, view, alpha, frame); cx_pop(); return r;
}
// the second HUD call draws world-anchored markers ("PLAYER" over the leader, clamped to the view): world
static int __fastcall d_hud_extra(void *t, void *edx, void *dst, void *a) {
    if (!g_cap || !on_engine()) return o_hud_extra(t, edx, dst, a);
    cx_push(CX_WORLD); int r = o_hud_extra(t, edx, dst, a); cx_pop(); return r;
}
typedef int (__stdcall *bars_t)(int, int, int);
static bars_t o_bars;
static int __stdcall d_bars(int a, int b, int c) {
    if (!g_cap || !on_engine()) return o_bars(a, b, c);
    cx_push(CX_STRETCH); int r = o_bars(a, b, c); cx_pop(); return r;
}
typedef int (__fastcall *fade_t)(void *, void *, int);
static fade_t o_fade;
static int __fastcall d_fade(void *t, void *edx, int dst) {
    if (!g_cap || !on_engine()) return o_fade(t, edx, dst);
    cx_push(CX_STRETCH); int r = o_fade(t, edx, dst); cx_pop(); return r;
}
// the one-shot scene re-render into the frame render's cached 640x480 picture: rendered from a centred 640 view, so
// the picture (drawn centred) lines up with the live frame's sides around it
static int32_t g_snap_cur;
typedef void (__fastcall *snapr_t)(void *, void *, int);
static snapr_t o_snapr;
static void __fastcall d_snapr(void *t, void *edx, int dst) {
    int32_t *v = (g_cap && on_engine() && gfx_view_w() > 640) ? view_ptr() : NULL;
    if (!v || v[0x64 / 4] != gfx_view_w() * 100) { o_snapr(t, edx, dst); return; }
    int32_t cur = v[0x60 / 4], vp = v[0x64 / 4];
    v[0x60 / 4] = cur + (vp - 64000) / 2; v[0x64 / 4] = 64000;
    g_snap_cur = cur;
    o_snapr(t, edx, dst);
    g_snap_cur = INT32_MIN;
    v[0x60 / 4] = cur; v[0x64 / 4] = vp;
}

// the cutscene message box's placement (stdcall: …, the speaker entity a6): it projects the speaker through the
// view's cur_x and clamps to [32, 608 - w] of the 640 screen; the box is then drawn as UI (centred, + cx).  Placed
// with the camera shifted by cx, the box sits over the speaker in the wide picture (kept inside the 4:3 column).
typedef int (__stdcall *boxp_t)(int, int, int, int, int, void *, int, int);
static boxp_t o_boxp;
static int __stdcall d_boxp(int a1, int a2, int a3, int a4, int a5, void *who, int a7, int a8) {
    int32_t *v = (who && g_cap && on_engine() && gfx_view_w() > 640) ? view_ptr() : NULL;
    if (!v) return o_boxp(a1, a2, a3, a4, a5, who, a7, a8);
    int d = (gfx_view_w() - 640) / 2 * 100;
    v[0x60 / 4] += d;
    int r = o_boxp(a1, a2, a3, a4, a5, who, a7, a8);
    v[0x60 / 4] -= d;
    return r;
}

// blt_onto (thiscall src, dst obj, x, y): classify by call site — the frame render's own (letterbox strips) stretch,
// the sky's 8 strips stretch; a full 640-wide picture is never stretched
typedef int (__fastcall *onto_t)(void *, void *, void *, int, int);
static onto_t o_onto;
int gfx_title_mode(void) {
    static const uint16_t ROOM[3] = { 0x2784, 0x3788, 0x3788 };
    int ed = sym_edition();
    char *w = world_ptr();
    if (ed < 0 || ed > 2) return 0;
    return !w || !*(void **)(w + ROOM[ed]);
}
static int __fastcall d_onto(void *src, void *edx, void *dst, int x, int y) {
    uintptr_t ret = (uintptr_t)__builtin_return_address(0);
    if (g_cap && ret == g_snap_sky_ret && g_snap_sky_ret && gfx_view_w() > 640 && on_engine()) {
        int keep = g_cx_override;
        g_cx_override = CX_SNAPSKY; g_ov_dst = dst ? *(IDirectDrawSurface7 **)((char *)dst + 0x2c) : NULL;
        int r = o_onto(src, edx, dst, x, y);
        g_cx_override = keep; g_ov_dst = NULL;
        return r;
    }
    if (!g_cap || dst != g_bb_obj || gfx_view_w() == 640 || !on_engine()) return o_onto(src, edx, dst, x, y);
    int sw = src ? *(int *)((char *)src + 0xb8) : 0;
    int ov = -1;

    if (ret == g_sky_ret) ov = CX_STRETCH;
    else if (ret >= g_frame_va && ret < g_frame_end) ov = sw >= 640 ? CX_CENTER : CX_STRETCH;
    if (ov < 0) return o_onto(src, edx, dst, x, y);
    int keep = g_cx_override;
    g_cx_override = ov;
    int r = o_onto(src, edx, dst, x, y);
    g_cx_override = keep;
    // the frame render's cached full-screen picture (the menus' backdrop: the scene re-rendered once into a 640 x
    // 480 surface): its sides = the last live frame's world
    if (ov == CX_CENTER && sw == 640 && ret >= g_frame_va && ret < g_frame_end && g_side.vw == gfx_view_w()) side_io(0);
    return r;
}
// blt_alpha (thiscall lut, dst obj, src obj, x1, y1, w, h, sx, sy, a10, hdc): software — remap x1 on the back buffer
typedef int (__fastcall *alpha_t)(void *, void *, void *, int, int, int, int, int, int, int, int, void *);
static alpha_t o_alpha;
static int __fastcall d_alpha(void *t, void *edx, void *dst, int src, int x1, int y1, int w, int h, int a8, int a9, int a10, void *hdc) {
    if (g_cap && dst == g_bb_obj && gfx_view_w() != 640 && on_engine()) {
        int mode = cx_now();
        if (mode != CX_WORLD) {
            int vw = gfx_view_w(), cx = (vw - 640) / 2;
            if (mode == CX_STRETCH) x1 = (int)((int64_t)x1 * vw / 640);
            else if (x1 <= 0 && x1 + w >= 640) {           // a full-width overlay (menu dim): cover the sides too
                o_alpha(t, edx, dst, src, x1 + cx - 640, y1, w, h, a8, a9, a10, hdc);
                o_alpha(t, edx, dst, src, x1 + cx + 640, y1, w, h, a8, a9, a10, hdc);
                x1 += cx;
            } else if (mode == CX_HUD) x1 += hud_off_y(x1, x1 + w, y1);
            else {                                         // centred UI: clipped to the 4:3 column
                x1 += cx;
                if (x1 + w <= cx || x1 >= cx + 640) return 1;
                if (x1 < cx) { a8 += cx - x1; w -= cx - x1; x1 = cx; }
                if (x1 + w > cx + 640) w = cx + 640 - x1;
            }
        }
    }
    return o_alpha(t, edx, dst, src, x1, y1, w, h, a8, a9, a10, hdc);
}

// the parallax layers draw 9 strips of 80 px: raise to cover WMAX (frames wrap by the layer's own count)
static void patch_parallax(uintptr_t fn, uint32_t size) {
    int n = 0;
    uint8_t *p = (uint8_t *)fn;
    for (uint32_t i = 0; i + 8 <= size; i++) {
        // mov dword [esp+10h], 9
        if (p[i] == 0xC7 && p[i + 1] == 0x44 && p[i + 2] == 0x24 && p[i + 3] == 0x10 && p[i + 4] == 9 && !p[i + 5] && !p[i + 6] && !p[i + 7]) {
            DWORD old;
            if (VirtualProtect(p + i + 4, 1, PAGE_EXECUTE_READWRITE, &old)) {
                p[i + 4] = (uint8_t)(WMAX / 80 + 2);
                VirtualProtect(p + i + 4, 1, old, &old);
                n++;
            }
        }
        // mov ebp, 9 (the second layer's counter)
        if (p[i] == 0xBD && p[i + 1] == 9 && !p[i + 2] && !p[i + 3] && !p[i + 4] && i >= 2 && p[i - 2] == 0x8B && p[i - 1] == 0xF5) {
            DWORD old;
            if (VirtualProtect(p + i + 1, 1, PAGE_EXECUTE_READWRITE, &old)) {
                p[i + 1] = (uint8_t)(WMAX / 80 + 2);
                VirtualProtect(p + i + 1, 1, old, &old);
                n++;
            }
        }
        // the sky's blt_onto call: E8 rel32 right after `mov ecx, eax` that follows the first parallax grade call
        if (!g_sky_ret && p[i] == 0x8B && p[i + 1] == 0xC8 && p[i + 2] == 0xE8 && i < 0x40)
            g_sky_ret = fn + i + 7;
    }
    FlushInstructionCache(GetCurrentProcess(), (void *)fn, size);
    ml_log("[gfx] parallax: %d layer loops raised to %d strips; sky strips stretched (call site %08x)", n, WMAX / 80 + 2,
           (unsigned)g_sky_ret);
}

// the map's tile layer (gfx_map_tiles: SE 0x48bac0) starts one column left of the camera and walks vp_w/3200 + 2
// columns: enough for 640 (a multiple of 32), one short for a wide view whose width is not — the rightmost column went
// missing whenever the camera sat more than (32 - vw % 32) px into a tile (USER 2026-11-28: "tiles disappear one row
// before going off screen on the right").  `lea edx, [edx+eax+2]; cmp ecx, edx` → + 3 (the pool flush culls the extra).
static void patch_tilecols(void) {
    uint32_t size = 0;
    uintptr_t fn = sym_va_early("gfx_map_tiles", g_ed, &size);
    if (!fn) { ml_log("[gfx] gfx_map_tiles not found — the last tile column may drop at wide views"); return; }
    uint8_t *p = (uint8_t *)fn;
    for (uint32_t i = 0; i + 6 <= size && i < 0x100; i++) {
        if (p[i] == 0x8D && p[i + 1] == 0x54 && p[i + 2] == 0x02 && p[i + 3] == 0x02 && p[i + 4] == 0x3B && p[i + 5] == 0xCA) {
            DWORD old;
            if (VirtualProtect(p + i + 3, 1, PAGE_EXECUTE_READWRITE, &old)) {
                p[i + 3] = 3;
                VirtualProtect(p + i + 3, 1, old, &old);
                FlushInstructionCache(GetCurrentProcess(), p + i, 6);
                ml_log("[gfx] map tiles: column count + 3 (%08x)", (unsigned)(fn + i));
            }
            return;
        }
    }
    ml_log("[gfx] map tiles: column-count site not found — unchanged");
}

// the scene snapshot (the menus' backdrop) runs with a centred 640 view (camera + cx); its two scenery layers
// (parallax_strip: stdcall dst, view, layer, factor ‰ — far 250, near 500) scroll by factor × camera, so they landed
// cx (1 - f) px right of the live frame around the picture (80 / 53 px at 16:9: "one block of tiles moves right when
// paused", USER 2026-11-28).  Give each strip the camera at which factor × camera = live factor × camera + cx: every
// strip is then drawn exactly cx left of where the live frame has it — where the centred picture needs it.
static int32_t g_snap_cur = INT32_MIN;      // the live view's cur_x while d_snapr runs (INT32_MIN = not in a snapshot)
typedef int (__stdcall *pstrip_t)(int, int32_t *, int, int);
static pstrip_t o_pstrip;
static int __stdcall d_pstrip(int dst, int32_t *view, int layer, int f) {
    if (g_snap_cur == INT32_MIN || !view || f <= 0 || !on_engine()) return o_pstrip(dst, view, layer, f);
    int cx = (gfx_view_w() - 640) / 2;
    int32_t keep = view[0x60 / 4];
    view[0x60 / 4] = g_snap_cur + (int32_t)(((int64_t)cx * 100000 + f / 2) / f);
    int r = o_pstrip(dst, view, layer, f);
    view[0x60 / 4] = keep;
    return r;
}

// ── the game's clock at high refresh ─────────────────────────────────────────────────────────────────────────────
// The room loop ticks when GetTickCount has moved 16 ms.  On Windows GetTickCount advances in 15.6 ms steps, so ticks
// came in pairs — two back to back, then a ~31 ms gap (owner's box, 2026-11-28: tick gaps 0-4 / 28-32 ms; wine's is
// 1 ms-exact, hence smooth there) — and no interpolation can hide that: most frames fell back to alpha 0 and the
// camera stepped 0/1/2/3/4 px.  With interpolation on (fps ≠ 60), the exe's GetTickCount import answers from the
// performance counter instead: same epoch, 1 ms steps, never backwards → a tick every 16 ms.  Per-tick physics is
// untouched; only WHEN ticks run differs from stock (USER: fine for high refresh).  Plus timeBeginPeriod(1): the
// vsync-off frame cap's Sleep() no longer oversleeps a 15.6 ms timer slice.
typedef DWORD (WINAPI *gtc_t)(void);
static gtc_t r_gtc;
static DWORD g_gtc_base; static double g_gtc_q0;
static volatile LONG g_gtc_last;
// Frame dump (mod.gfx.dump, a capture for videos): while it runs the clock is VIRTUAL — +16 ms per present, so the
// room loop runs exactly one tick per presented frame however slowly the disk takes them; after it the real clock
// resumes from where the virtual one stopped (an offset), with no burst of catch-up ticks.
static volatile int g_vclk_on;
static DWORD g_vclk;
static int32_t g_clk_off;
static DWORD clk_real(void) { return (g_fps ? g_gtc_base + (DWORD)(now_ms() - g_gtc_q0) : r_gtc()) + (DWORD)g_clk_off; }
void gfx_vclock(int on) {
    if (!r_gtc) return;
    if (on && !g_vclk_on) { g_vclk = clk_real(); g_vclk_on = 1; }
    else if (!on && g_vclk_on) { g_vclk_on = 0; g_clk_off += (int32_t)(g_vclk - clk_real()); }
}
void gfx_vclock_tick(void) { if (g_vclk_on) g_vclk += 16; }
static DWORD WINAPI d_gtc(void) {
    DWORD v = g_vclk_on ? g_vclk : clk_real();
    LONG last = g_gtc_last;
    if ((int32_t)(v - (DWORD)last) < 0) v = (DWORD)last;      // monotonic across fps changes (the clocks differ < 16 ms)
    g_gtc_last = (LONG)v;
    return v;
}
// the game's own clock (what its GetTickCount import answers): injected input events are stamped with it, since the
// game drops buffered key events more than 100 ms older than its clock (a virtual or offset clock would lose every tap)
uint32_t gfx_game_clock(void) { return r_gtc ? d_gtc() : GetTickCount(); }
static void hook_clock(void) {
    uint8_t *base = (uint8_t *)GetModuleHandleA(NULL);
    IMAGE_NT_HEADERS *nt = (IMAGE_NT_HEADERS *)(base + ((IMAGE_DOS_HEADER *)base)->e_lfanew);
    IMAGE_DATA_DIRECTORY dd = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT];
    if (!dd.VirtualAddress) return;
    for (IMAGE_IMPORT_DESCRIPTOR *d = (IMAGE_IMPORT_DESCRIPTOR *)(base + dd.VirtualAddress); d->Name; d++) {
        if (lstrcmpiA((const char *)(base + d->Name), "KERNEL32.dll")) continue;
        IMAGE_THUNK_DATA *names = (IMAGE_THUNK_DATA *)(base + (d->OriginalFirstThunk ? d->OriginalFirstThunk : d->FirstThunk));
        IMAGE_THUNK_DATA *slots = (IMAGE_THUNK_DATA *)(base + d->FirstThunk);
        for (; names->u1.AddressOfData; names++, slots++) {
            if (IMAGE_SNAP_BY_ORDINAL(names->u1.Ordinal)) continue;
            if (strcmp((const char *)((IMAGE_IMPORT_BY_NAME *)(base + names->u1.AddressOfData))->Name, "GetTickCount")) continue;
            r_gtc = (gtc_t)(void *)GetProcAddress(GetModuleHandleA("kernel32.dll"), "GetTickCount");
            g_gtc_base = r_gtc(); g_gtc_q0 = now_ms(); g_gtc_last = (LONG)g_gtc_base;
            DWORD old;
            if (!VirtualProtect(&slots->u1.Function, sizeof(void *), PAGE_READWRITE, &old)) return;
            slots->u1.Function = (uintptr_t)d_gtc;
            VirtualProtect(&slots->u1.Function, sizeof(void *), old, &old);
            HMODULE wm = LoadLibraryA("winmm.dll");
            typedef UINT (WINAPI *tbp_t)(UINT);
            tbp_t tbp = wm ? (tbp_t)(void *)GetProcAddress(wm, "timeBeginPeriod") : NULL;
            if (tbp) tbp(1);
            ml_log("[gfx] game clock: GetTickCount at 1 ms while interpolating (high refresh); timer period 1 ms");
            return;
        }
    }
}

static int hook(const char *name, void *det, void **orig, uintptr_t *va_out, uint32_t *size_out) {
    uint32_t size = 0;
    uintptr_t va = sym_va_early(name, g_ed, &size);   // still hash-checked here: called after sym_init (late) too
    if (!va) { ml_log("[gfx] %s: not found / not verified — wide off", name); return 0; }
    MH_STATUS s = MH_CreateHook((void *)va, det, orig);
    if (s == MH_OK) s = MH_EnableHook((void *)va);
    if (s != MH_OK) { ml_log("[gfx] %s: hook failed (%d)", name, s); return 0; }
    if (va_out) *va_out = va;
    if (size_out) *size_out = size;
    return 1;
}

static DWORD WINAPI gfx_waiter(void *unused) {
    (void)unused;
    uint32_t sz;
    for (int ms = 0; ; ms += POLL_MS) {
        if (sym_va_early("zdd_create_primary_surface", g_ed, &sz)) break;
        if (ms > TIMEOUT_MS) { ml_log("[gfx] TIMEOUT waiting for .text — wide off"); return 0; }
        Sleep(POLL_MS);
    }
    // SteamStub decrypts .text in a writable mapping and only then restores PAGE_EXECUTE_READ: the hash can match
    // while the page is still RW, and MinHook refuses a non-executable target (MH_ERROR_NOT_EXECUTABLE, seen on the
    // Deck: "hook failed (7)" → no wide back buffer that run).  Wait for the protection too.
    {
        uintptr_t va = sym_va_early("zdd_create_primary_surface", g_ed, &sz);
        for (int ms = 0; va && ms < 10000; ms += POLL_MS) {
            MEMORY_BASIC_INFORMATION mbi;
            if (VirtualQuery((void *)va, &mbi, sizeof mbi) && (mbi.Protect & (PAGE_EXECUTE | PAGE_EXECUTE_READ |
                PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_WRITECOPY))) break;
            Sleep(POLL_MS);
        }
    }
    MH_Initialize();
    // only the back buffer's creation is hooked this early: sym_init hashes every function's head later (a
    // detour there would fail the check — camera_follow_step is an edition anchor); the rest arm on the
    // first frame (gfx_late), long before the first room renders
    if (!hook("zdd_create_primary_surface", (void *)d_create, (void **)&o_create, NULL, NULL)) return 0;
    ml_log("[gfx] %s: wide back buffer hook armed; aspect %s → view %d", SYM_EDITIONS[g_ed].tag, g_aspect, g_vw);
    return 0;
}

static uintptr_t g_snap_va; static uint32_t g_snap_size;
static void gfx_late(void) {
    if (sym_edition() != g_ed) { ml_log("[gfx] edition not confirmed — wide off"); g_cap = 0; return; }
    uint32_t fsize = 0, psize = 0;
    int ok = hook("rd_48c150", (void *)d_frame, (void **)&o_frame, &g_frame_va, &fsize)
          && hook("gfx_parallax", (void *)d_par, (void **)&o_par, &g_par_va, &psize)
          && hook("gfx_pool_flush", (void *)d_flush, (void **)&o_flush, NULL, NULL)
          && hook("gfx_hud_team", (void *)d_hud_team, (void **)&o_hud_team, NULL, NULL)
          && hook("gfx_hud_extra", (void *)d_hud_extra, (void **)&o_hud_extra, NULL, NULL)
          && hook("gfx_bars_top", (void *)d_bars, (void **)&o_bars, NULL, NULL)
          && hook("scene_fade_grid_render", (void *)d_fade, (void **)&o_fade, NULL, NULL)
          && hook("gfx_scene_snapshot", (void *)d_snapr, (void **)&o_snapr, &g_snap_va, &g_snap_size)
          && hook("box_place", (void *)d_boxp, (void **)&o_boxp, NULL, NULL)
          && hook("blt_onto", (void *)d_onto, (void **)&o_onto, NULL, NULL)
          && hook("blt_alpha", (void *)d_alpha, (void **)&o_alpha, NULL, NULL)
          && hook("cam_follow", (void *)d_follow, (void **)&o_follow, NULL, NULL)
          && hook("camera_snap", (void *)d_snap, (void **)&o_snap, NULL, NULL)
          && hook("cam_set_target", (void *)d_settgt, (void **)&o_settgt, NULL, NULL)
          && hook("gfx_world_mark", (void *)d_wmark, (void **)&o_wmark, NULL, NULL);
    if (!ok) { g_cap = 0; return; }
    if (!hook("parallax_strip", (void *)d_pstrip, (void **)&o_pstrip, NULL, NULL))
        ml_log("[gfx] parallax_strip not hooked — paused backdrops' scenery layers sit off at wide views");
    if (g_cap) patch_tilecols();
    hook_clock();
    g_frame_end = g_frame_va + fsize;
    g_par_end = g_par_va + psize;
    if (g_cap) patch_parallax(g_par_va, psize);
    for (uint32_t i = 0; g_snap_va && i + 7 < g_snap_size && i < 0x80; i++) {   // its sky loop's blt_onto (mov ecx, eax; call)
        const uint8_t *p = (const uint8_t *)g_snap_va;
        if (p[i] == 0x8B && p[i + 1] == 0xC8 && p[i + 2] == 0xE8) { g_snap_sky_ret = g_snap_va + i + 7; break; }
    }
    ml_log("[gfx] render hooks armed (frame %08x, parallax %08x)", (unsigned)g_frame_va, (unsigned)g_par_va);
}

void gfx_boot_config(void) {              // oss_mods.cfg display.* (the display mod) > oss_loader.cfg > auto
    const char *a = config_get_str("aspect", NULL), *m = config_mod_get("display.aspect");
    if (m && *m) a = m;
    if (!gfx_set_aspect(a && *a ? a : "auto")) gfx_set_aspect("auto");
    const char *hm = config_mod_get("display.hud");
    gfx_set_hud(hm && *hm && atoi(hm) >= 0 ? atoi(hm) : config_get_int("hud", 100));
    const char *f = config_mod_get("display.fps");
    if (!f || !*f) f = config_get_str("fps", "auto");
    g_fps = !strcmp(f, "auto") ? -1 : (atoi(f) > 60 ? atoi(f) : 0);
}
void gfx_early_init(void) {
    g_ed = sym_guess_edition();
    if (g_ed != SYM_ENSE_EN && g_ed != SYM_ENSE_JP) { ml_log("[gfx] widescreen / high refresh: SE editions only (this is %s)", g_ed >= 0 ? SYM_EDITIONS[g_ed].tag : "?"); return; }
    g_want_wide = config_get_bool("wide", 1);
    if (g_want_wide) CreateThread(NULL, 0, gfx_waiter, NULL, 0, NULL);
    else ml_log("[gfx] wide=0 — stock 640x480 back buffer");
    exec_defer_fn(gfx_late);   // the render hooks (wide + high refresh)
}

// ── mod.gfx (the presenter half lives in ddraw_present.cpp) ──
int ddp_lua_info(struct lua_State *L);      // fills the presenter fields into the table on top
int ddp_lua_apply(struct lua_State *L, int idx, char *msg, int msgn);   // applies presenter keys; 1 ok
int ddp_lua_monitor(struct lua_State *L);

static long g_tc_hits, g_tc_miss;           // mod.gfx.text's cache (below)
static int l_info(lua_State *L) {
    lua_newtable(L);
    lua_pushstring(L, g_aspect); lua_setfield(L, -2, "aspect");
    lua_pushinteger(L, g_hud); lua_setfield(L, -2, "hud");
    lua_pushinteger(L, gfx_view_w()); lua_setfield(L, -2, "view_w");
    lua_pushinteger(L, 480); lua_setfield(L, -2, "view_h");
    lua_pushboolean(L, gfx_view_w() > 640); lua_setfield(L, -2, "wide");
    lua_pushboolean(L, g_cap); lua_setfield(L, -2, "wide_capable");
    { long fa = 0, sl = 0, di = 0; gdifast_counts(&fa, &sl, &di);
      lua_pushnumber(L, (double)di); lua_setfield(L, -2, "arc_direct");
      long pd = 0, ps = 0; gdifast_polyline_counts(&pd, &ps);
      lua_pushnumber(L, (double)pd); lua_setfield(L, -2, "polyline_direct"); lua_pushnumber(L, (double)ps); lua_setfield(L, -2, "polyline_slow");
      lua_pushnumber(L, (double)fa); lua_setfield(L, -2, "arc_fast"); lua_pushnumber(L, (double)sl); lua_setfield(L, -2, "arc_slow");
      lua_pushnumber(L, (double)g_tc_hits); lua_setfield(L, -2, "text_cached"); lua_pushnumber(L, (double)g_tc_miss); lua_setfield(L, -2, "text_rendered"); }
    { long fa = 0, sl = 0, px = 0, bad = 0; double ms = 0; fastconv_stats(&fa, &sl, &px, &ms, &bad);
      lua_pushnumber(L, (double)fa); lua_setfield(L, -2, "conv_fast"); lua_pushnumber(L, (double)sl); lua_setfield(L, -2, "conv_slow");
      lua_pushnumber(L, (double)px); lua_setfield(L, -2, "conv_px"); lua_pushnumber(L, ms); lua_setfield(L, -2, "conv_ms");
      lua_pushnumber(L, (double)bad); lua_setfield(L, -2, "conv_bad"); }
    lua_newtable(L);
    lua_pushinteger(L, g_stats_remap); lua_setfield(L, -2, "remapped");
    lua_pushinteger(L, g_stats_stretch); lua_setfield(L, -2, "stretched");
    lua_pushinteger(L, g_stats_world); lua_setfield(L, -2, "world");
    lua_pushinteger(L, g_stats_copyout); lua_setfield(L, -2, "copy_out");
    lua_pushinteger(L, g_stats_save); lua_setfield(L, -2, "side_saves");
    lua_pushinteger(L, g_stats_restore); lua_setfield(L, -2, "side_restores");
    lua_setfield(L, -2, "stats");
    { char b[16]; if (g_fps == 0) strcpy(b, "60"); else if (g_fps < 0) strcpy(b, "auto"); else _snprintf(b, sizeof b, "%d", g_fps);
      lua_pushstring(L, b); lua_setfield(L, -2, "fps"); }
    lua_newtable(L);
    lua_pushnumber(L, g_i_alpha); lua_setfield(L, -2, "alpha");
    lua_pushnumber(L, g_T); lua_setfield(L, -2, "tick_ms");
    lua_pushnumber(L, g_R); lua_setfield(L, -2, "refresh_ms");
    lua_pushinteger(L, g_iticks); lua_setfield(L, -2, "ticks");
    lua_pushinteger(L, g_i_frames); lua_setfield(L, -2, "frames");
    lua_pushinteger(L, g_i_lerped); lua_setfield(L, -2, "lerped");
    lua_pushinteger(L, g_i_snapped); lua_setfield(L, -2, "snapped");
    lua_setfield(L, -2, "interp");
    ddp_lua_info(L);
    {   // the loader decided every display setting at the attach (saved rows > oss_loader.cfg > its defaults): the display
        // mod applies nothing at start.  (Up to api 1.19 only the keys oss_loader.cfg had; display 0.1.1 reads the same.)
        static const char *k[] = { "display", "filter", "aspect", "fps", "vsync", "scale", "hud" };
        lua_newtable(L);
        for (unsigned i = 0; i < sizeof k / sizeof k[0]; i++) { lua_pushboolean(L, 1); lua_setfield(L, -2, k[i]); }
        lua_setfield(L, -2, "cfg_set");
    }
    return 1;
}
// mod.gfx.gdifast([mode]) -> mode, {kind = {ms, n}} | nil: the wide-pen fast paths live (dev: an A/B inside one fight): 0 GDI,
// 1 per-stroke queries, 2 per-session queries (default); the time spent in the game's GDI calls so far.  nil = not hooked
static int l_gdifast(lua_State *L) {
    static const char *k[GDI_NKIND] = { "arc_wide", "arc_thin", "line_wide", "line_thin", "dc", "text" };
    int r = gdifast_live(lua_isnumber(L, 1) ? (int)lua_tointeger(L, 1) : -1);
    if (r < 0) { lua_pushnil(L); return 1; }
    lua_pushinteger(L, r);
    lua_newtable(L);
    for (int i = 0; i < GDI_NKIND; i++) {
        long n; double ms = gdifast_ms(i, &n);
        lua_newtable(L);
        lua_pushnumber(L, ms); lua_rawseti(L, -2, 1);
        lua_pushinteger(L, n); lua_rawseti(L, -2, 2);
        lua_setfield(L, -2, k[i]);
    }
    return 2;
}
// mod.gfx.blit(bank | slot, frame, x, y) — draw a sprite cel into the frame being presented (call it from
// mod.on_frame: those run before the present).  Screen coordinates of the 640 x 480 UI (centred like retail's UI in
// widescreen, clipped to the 4:3 column); bank = a retail bank index, or a slot pointer (sprites.bank(i).slot).
// Retail's own resolver (decodes on demand) + keyed blit.
static int l_blit(lua_State *L) {
    if (!on_engine()) { lua_pushnil(L); lua_pushstring(L, "engine thread only"); return 2; }
    refresh_bb();
    if (!g_bb_obj) { lua_pushnil(L); lua_pushstring(L, "no back buffer"); return 2; }
    double a = luaL_checknumber(L, 1);
    int frame = (int)luaL_checkinteger(L, 2), x = (int)luaL_checkinteger(L, 3), y = (int)luaL_checkinteger(L, 4);
    void *slot, *cel;
    uintptr_t bk = sym_va("blt_keyed");
    if (!bk) { lua_pushnil(L); lua_pushstring(L, "no blt_keyed"); return 2; }
    if (a >= 0 && a < 8192) {
        // a bank index: retail's own draw entry (SE 0x411da0, thiscall sys, bank, frame).  It (re)builds the bank's
        // palette from the sheet (the resource overlay: a recolour) + the brightness / contrast grade before decoding,
        // and caches it on the bank.  The raw cel getter (rd_418470 / SE 0x4125d0) decodes with that CACHED palette:
        // after a recolour + sprites.reload it drew the old colours, and its decode then made the world draw skip the
        // rebuild too (frames present) — a wardrobe change never showed where the grade is on (USER, 2026-11-28).
        uintptr_t sys = sym_va("g_sys"), draw = sym_va("game_arm_parallax_grade");
        if (!sys || !draw) { lua_pushnil(L); lua_pushstring(L, "no sys / draw entry"); return 2; }
        cel = ((void *(__fastcall *)(void *, void *, int, int))draw)((void *)sys, NULL, (int)a & 0xffff, frame & 0xffff);
    } else {
        slot = (void *)(uintptr_t)a;             // a raw slot pointer: no palette rebuild (no bank index to grade)
        uintptr_t res = sym_va("rd_418470");
        if (!res) { lua_pushnil(L); lua_pushstring(L, "no rd_418470"); return 2; }
        cel = ((void *(__fastcall *)(void *, void *, int))res)(slot, NULL, frame & 0xffff);
    }
    if (!cel) { lua_pushnil(L); lua_pushstring(L, "no such frame"); return 2; }
    ((int (__fastcall *)(void *, void *, void *, int, int))bk)(cel, NULL, g_bb_obj, x, y);
    lua_pushboolean(L, 1);
    return 1;
}
static int l_trace(lua_State *L) {   // mod.gfx.trace() -> {renders = {{t, shown, a, cam, lead, pres}...}, ticks = {{t, cam}...}}
    lua_newtable(L);
    lua_newtable(L);
    unsigned n = g_itr_n < ITR ? g_itr_n : ITR;
    for (unsigned k = 0; k < n; k++) {
        unsigned i = (g_itr_n - n + k) & (ITR - 1);
        lua_newtable(L);
        lua_pushnumber(L, g_itr[i].t); lua_rawseti(L, -2, 1);
        lua_pushnumber(L, g_itr[i].shown); lua_rawseti(L, -2, 2);
        lua_pushnumber(L, g_itr[i].a); lua_rawseti(L, -2, 3);
        lua_pushinteger(L, g_itr[i].cam); lua_rawseti(L, -2, 4);
        lua_pushinteger(L, g_itr[i].lead); lua_rawseti(L, -2, 5);
        lua_pushnumber(L, g_itr[i].pres); lua_rawseti(L, -2, 6);
        lua_rawseti(L, -2, (int)k + 1);
    }
    lua_setfield(L, -2, "renders");
    lua_newtable(L);
    n = g_itk_n < ITR ? g_itk_n : ITR;
    for (unsigned k = 0; k < n; k++) {
        unsigned i = (g_itk_n - n + k) & (ITR - 1);
        lua_newtable(L);
        lua_pushnumber(L, g_itk[i].t); lua_rawseti(L, -2, 1);
        lua_pushinteger(L, g_itk[i].cam); lua_rawseti(L, -2, 2);
        lua_rawseti(L, -2, (int)k + 1);
    }
    lua_setfield(L, -2, "ticks");
    return 1;
}
int ddp_dump(const char *path, int width, int step);   // presenter: start (path) / stop (NULL) the frame dump; frames written
long ddp_dump_frames(void);
static int l_dump(lua_State *L) {   // mod.gfx.dump(path | nil[, width]) -> true | frames written (stop)
    if (lua_isnoneornil(L, 1)) {
        long n = ddp_dump_frames();
        ddp_dump(NULL, 0, 1);
        lua_pushinteger(L, n);
        return 1;
    }
    const char *p = luaL_checkstring(L, 1);
    int w = (int)luaL_optinteger(L, 2, 854), step = (int)luaL_optinteger(L, 3, 1);
    if (!ddp_dump(p, w, step)) { lua_pushnil(L); lua_pushstring(L, "cannot open the dump file"); return 2; }
    lua_pushboolean(L, 1);
    return 1;
}
static int l_vclock(lua_State *L) {   // mod.gfx.vclock(on) — the game clock: one 16 ms tick per present (captures)
    if (!r_gtc) { lua_pushnil(L); lua_pushstring(L, "no game clock hook (SE editions)"); return 2; }
    gfx_vclock(lua_toboolean(L, 1));
    lua_pushboolean(L, 1);
    return 1;
}
static int l_dump_frames(lua_State *L) { lua_pushinteger(L, ddp_dump_frames()); return 1; }
static int l_apply(lua_State *L) {
    luaL_checktype(L, 1, LUA_TTABLE);
    char msg[256] = "";
    int ok = 1;
    lua_getfield(L, 1, "aspect");
    if (lua_isstring(L, -1)) { if (!gfx_set_aspect(lua_tostring(L, -1))) { ok = 0; _snprintf(msg, sizeof msg, "bad aspect"); } }
    lua_pop(L, 1);
    lua_getfield(L, 1, "fps");
    if (lua_isstring(L, -1)) {
        const char *f = lua_tostring(L, -1);
        if (!strcmp(f, "auto")) g_fps = -1;
        else { int n = atoi(f); if (n == 60 || n == 0) g_fps = 0; else if (n > 60 && n <= 500) g_fps = n; else { ok = 0; _snprintf(msg, sizeof msg, "fps: 60 / auto / 61..500"); } }
    }
    lua_pop(L, 1);
    lua_getfield(L, 1, "hud");
    if (lua_isnumber(L, -1)) gfx_set_hud((int)lua_tointeger(L, -1));
    lua_pop(L, 1);
    if (ok) ok = ddp_lua_apply(L, 1, msg, sizeof msg);
    lua_pushboolean(L, ok);
    lua_pushstring(L, msg[0] ? msg : "applied");
    return 2;
}

// ── mod.gfx.fill / image / text (api 1.16): mod drawing into the frame being presented ──
// Coordinates are the VIEW's (0..view_w x 0..480; 640 wide without widescreen): the caller places things itself
// (mod.gfx.info().view_w).  Call from mod.on_frame (engine thread), after the game drew its frame, before the present.
typedef struct { uint8_t *p; int pitch, bypp, w, h; int sh[3], bits[3]; } bbl_t;
static void mask_shift(DWORD m, int *sh, int *bits) {
    int s = 0, b = 0;
    if (m) { while (!(m & 1)) { m >>= 1; s++; } while (m & 1) { m >>= 1; b++; } }
    *sh = s; *bits = b;
}
static int bb_lock(bbl_t *b) {
    refresh_bb();
    if (!g_bb) return 0;
    DDSURFACEDESC2 d; memset(&d, 0, sizeof d); d.dwSize = sizeof d;
    if (FAILED(g_bb->lpVtbl->Lock(g_bb, NULL, &d, DDLOCK_WAIT, NULL)) || !d.lpSurface) return 0;
    b->p = (uint8_t *)d.lpSurface; b->pitch = (int)d.lPitch; b->bypp = (int)d.ddpfPixelFormat.dwRGBBitCount / 8;
    b->w = (int)d.dwWidth; if (b->w > gfx_view_w()) b->w = gfx_view_w();
    b->h = (int)d.dwHeight < 480 ? (int)d.dwHeight : 480;
    DWORD rm = d.ddpfPixelFormat.dwRBitMask, gm = d.ddpfPixelFormat.dwGBitMask, bm = d.ddpfPixelFormat.dwBBitMask;
    if (!rm) { rm = b->bypp == 2 ? 0xf800 : 0xff0000; gm = b->bypp == 2 ? 0x07e0 : 0xff00; bm = b->bypp == 2 ? 0x1f : 0xff; }
    mask_shift(rm, &b->sh[0], &b->bits[0]); mask_shift(gm, &b->sh[1], &b->bits[1]); mask_shift(bm, &b->sh[2], &b->bits[2]);
    if (b->bypp < 2 || b->bypp > 4) { g_bb->lpVtbl->Unlock(g_bb, NULL); return 0; }
    return 1;
}
static void bb_unlock(void) { g_bb->lpVtbl->Unlock(g_bb, NULL); }
static inline uint32_t px_get(const bbl_t *b, const uint8_t *q) {
    return b->bypp == 2 ? *(const uint16_t *)q : b->bypp == 3 ? (uint32_t)q[0] | q[1] << 8 | q[2] << 16 : *(const uint32_t *)q;
}
static inline void px_put(const bbl_t *b, uint8_t *q, uint32_t v) {
    if (b->bypp == 2) *(uint16_t *)q = (uint16_t)v;
    else if (b->bypp == 3) { q[0] = (uint8_t)v; q[1] = (uint8_t)(v >> 8); q[2] = (uint8_t)(v >> 16); }
    else *(uint32_t *)q = v;
}
static inline int ch_get(const bbl_t *b, uint32_t v, int c) {
    int n = b->bits[c]; uint32_t x = (v >> b->sh[c]) & ((1u << n) - 1);
    return n >= 8 ? (int)(x >> (n - 8)) : (int)((x << (8 - n)) | (x >> (2 * n - 8 > 0 ? 2 * n - 8 : 0)));
}
static inline uint32_t ch_put(const bbl_t *b, int v, int c) {
    int n = b->bits[c]; return (uint32_t)(n >= 8 ? v << (n - 8) : v >> (8 - n)) << b->sh[c];
}
static inline void blend(const bbl_t *b, uint8_t *q, int r, int g, int bl, int a) {
    if (a <= 0) return;
    if (a < 255) {
        uint32_t o = px_get(b, q);
        r = (r * a + ch_get(b, o, 0) * (255 - a) + 127) / 255;
        g = (g * a + ch_get(b, o, 1) * (255 - a) + 127) / 255;
        bl = (bl * a + ch_get(b, o, 2) * (255 - a) + 127) / 255;
    }
    px_put(b, q, ch_put(b, r, 0) | ch_put(b, g, 1) | ch_put(b, bl, 2));
}
// r5g6b5 (a 16-bpp back buffer): the same channel expansion / rounding as ch_get / blend / ch_put, specialised
static inline int is565(const bbl_t *b) {
    return b->bypp == 2 && b->sh[0] == 11 && b->bits[0] == 5 && b->sh[1] == 5 && b->bits[1] == 6 && b->sh[2] == 0 && b->bits[2] == 5;
}
static inline uint16_t pack565(int r, int g, int b) { return (uint16_t)((r >> 3) << 11 | (g >> 2) << 5 | (b >> 3)); }
static inline uint16_t blend565(uint16_t o, int r, int g, int bl, int a) {
    int orr = (o >> 11) & 31, og = (o >> 5) & 63, ob = o & 31;
    orr = orr << 3 | orr >> 2; og = og << 2 | og >> 4; ob = ob << 3 | ob >> 2;
    r = (r * a + orr * (255 - a) + 127) / 255;
    g = (g * a + og * (255 - a) + 127) / 255;
    bl = (bl * a + ob * (255 - a) + 127) / 255;
    return pack565(r, g, bl);
}
// b8g8r8 (24 bpp: the SE back buffer, wine + the Deck): blend()'s arithmetic on bytes (full view image 2.4 -> 0.9 ms, Deck)
static inline int is888(const bbl_t *b) {
    return b->bypp == 3 && b->sh[0] == 16 && b->bits[0] == 8 && b->sh[1] == 8 && b->bits[1] == 8 && b->sh[2] == 0 && b->bits[2] == 8;
}
static inline void blend888(uint8_t *q, int r, int g, int bl, int a) {
    q[0] = (uint8_t)((bl * a + q[0] * (255 - a) + 127) / 255);
    q[1] = (uint8_t)((g * a + q[1] * (255 - a) + 127) / 255);
    q[2] = (uint8_t)((r * a + q[2] * (255 - a) + 127) / 255);
}
// mod.gfx.fill(x, y, w, h, r, g, b[, a = 255]) -> true | nil, why
static int l_fill(lua_State *L) {
    if (!on_engine()) { lua_pushnil(L); lua_pushstring(L, "engine thread only"); return 2; }
    int x = (int)luaL_checkinteger(L, 1), y = (int)luaL_checkinteger(L, 2), w = (int)luaL_checkinteger(L, 3), h = (int)luaL_checkinteger(L, 4);
    int r = (int)luaL_checkinteger(L, 5), g = (int)luaL_checkinteger(L, 6), bl = (int)luaL_checkinteger(L, 7), a = (int)luaL_optinteger(L, 8, 255);
    bbl_t b;
    if (!bb_lock(&b)) { lua_pushnil(L); lua_pushstring(L, "no back buffer"); return 2; }
    int x0 = x < 0 ? 0 : x, y0 = y < 0 ? 0 : y, x1 = x + w > b.w ? b.w : x + w, y1 = y + h > b.h ? b.h : y + h;
    if (is565(&b) && a > 0) {                  // 16 bpp: same arithmetic as blend(), unrolled
        uint16_t sp = pack565(r, g, bl);
        for (int yy = y0; yy < y1; yy++) {
            uint16_t *q = (uint16_t *)(b.p + (size_t)yy * b.pitch) + x0;
            if (a >= 255) for (int xx = x0; xx < x1; xx++) q[xx - x0] = sp;
            else for (int xx = x0; xx < x1; xx++) q[xx - x0] = blend565(q[xx - x0], r, g, bl, a);
        }
    } else if (is888(&b) && a > 0) {
        for (int yy = y0; yy < y1; yy++) {
            uint8_t *q = b.p + (size_t)yy * b.pitch + (size_t)x0 * 3;
            if (a >= 255) for (int xx = x0; xx < x1; xx++, q += 3) { q[0] = (uint8_t)bl; q[1] = (uint8_t)g; q[2] = (uint8_t)r; }
            else for (int xx = x0; xx < x1; xx++, q += 3) blend888(q, r, g, bl, a);
        }
    } else
    for (int yy = y0; yy < y1; yy++) {
        uint8_t *q = b.p + (size_t)yy * b.pitch + (size_t)x0 * b.bypp;
        for (int xx = x0; xx < x1; xx++, q += b.bypp) blend(&b, q, r, g, bl, a);
    }
    bb_unlock();
    lua_pushboolean(L, 1);
    return 1;
}
// mod.gfx.image(img, x, y[, {sx=, sy=, w=, h=, alpha=255}]) -> true | nil, why   img = a mod.image (RGBA, px = uint8_t[])
static int l_image(lua_State *L) {
    if (!on_engine()) { lua_pushnil(L); lua_pushstring(L, "engine thread only"); return 2; }
    luaL_checktype(L, 1, LUA_TTABLE);
    lua_getfield(L, 1, "w"); lua_getfield(L, 1, "h"); lua_getfield(L, 1, "px");
    int iw = (int)lua_tointeger(L, -3), ih = (int)lua_tointeger(L, -2);
    const uint8_t *px = (const uint8_t *)lua_topointer(L, -1);
    lua_pop(L, 3);
    if (iw <= 0 || ih <= 0 || !px) { lua_pushnil(L); lua_pushstring(L, "not an image"); return 2; }
    int x = (int)luaL_checkinteger(L, 2), y = (int)luaL_checkinteger(L, 3);
    int sx = 0, sy = 0, sw = iw, shh = ih, ga = 255;
    if (lua_istable(L, 4)) {
        lua_getfield(L, 4, "sx"); if (lua_isnumber(L, -1)) sx = (int)lua_tointeger(L, -1); lua_pop(L, 1);
        lua_getfield(L, 4, "sy"); if (lua_isnumber(L, -1)) sy = (int)lua_tointeger(L, -1); lua_pop(L, 1);
        lua_getfield(L, 4, "w"); if (lua_isnumber(L, -1)) sw = (int)lua_tointeger(L, -1); lua_pop(L, 1);
        lua_getfield(L, 4, "h"); if (lua_isnumber(L, -1)) shh = (int)lua_tointeger(L, -1); lua_pop(L, 1);
        lua_getfield(L, 4, "alpha"); if (lua_isnumber(L, -1)) ga = (int)lua_tointeger(L, -1); lua_pop(L, 1);
    }
    if (sx < 0) { sw += sx; x -= sx; sx = 0; }
    if (sy < 0) { shh += sy; y -= sy; sy = 0; }
    if (sx + sw > iw) sw = iw - sx;
    if (sy + shh > ih) shh = ih - sy;
    bbl_t b;
    if (!bb_lock(&b)) { lua_pushnil(L); lua_pushstring(L, "no back buffer"); return 2; }
    int i0 = x < 0 ? -x : 0, i1 = x + sw > b.w ? b.w - x : sw;
    if (is565(&b)) {                           // 16 bpp: opaque texels packed directly, the rest as blend()
        for (int j = 0; j < shh; j++) {
            int yy = y + j; if (yy < 0 || yy >= b.h) continue;
            const uint8_t *s = px + ((size_t)(sy + j) * iw + sx + i0) * 4;
            uint16_t *q = (uint16_t *)(b.p + (size_t)yy * b.pitch);
            for (int i = i0; i < i1; i++, s += 4) {
                int a = s[3]; if (!a) continue;
                if (ga != 255) a = a * ga / 255;
                if (a >= 255) q[x + i] = pack565(s[0], s[1], s[2]);
                else if (a > 0) q[x + i] = blend565(q[x + i], s[0], s[1], s[2], a);
            }
        }
    } else if (is888(&b)) {
        for (int j = 0; j < shh; j++) {
            int yy = y + j; if (yy < 0 || yy >= b.h) continue;
            const uint8_t *s = px + ((size_t)(sy + j) * iw + sx + i0) * 4;
            uint8_t *row = b.p + (size_t)yy * b.pitch;
            for (int i = i0; i < i1; i++, s += 4) {
                int a = s[3]; if (!a) continue;
                if (ga != 255) a = a * ga / 255;
                uint8_t *q = row + (size_t)(x + i) * 3;
                if (a >= 255) { q[0] = s[2]; q[1] = s[1]; q[2] = s[0]; }
                else if (a > 0) blend888(q, s[0], s[1], s[2], a);
            }
        }
    } else
    for (int j = 0; j < shh; j++) {
        int yy = y + j; if (yy < 0 || yy >= b.h) continue;
        const uint8_t *s = px + ((size_t)(sy + j) * iw + sx) * 4;
        uint8_t *q = b.p + (size_t)yy * b.pitch;
        for (int i = 0; i < sw; i++, s += 4) {
            int xx = x + i; if (xx < 0 || xx >= b.w || !s[3]) continue;
            blend(&b, q + (size_t)xx * b.bypp, s[0], s[1], s[2], s[3] * ga / 255);
        }
    }
    bb_unlock();
    lua_pushboolean(L, 1);
    return 1;
}
// mod.gfx.text(x, y, str[, {r=, g=, b=, size=14, face="Tahoma", bold=true, outline=true, align="left"|"center"|"right",
//   measure=false, cache=true}]) -> width, height | nil, why     GDI text (the edition's ANSI code page); size = cell
//   height in px.  Each (face, size, bold, string) is rendered by GDI ONCE, non-antialiased, into a private DIB and kept
//   as a 1-bit mask; a draw stamps the mask (outline = the mask's 8-neighbour dilation = the 8 offset TextOuts) — the
//   same pixels as TextOut on the back buffer without a GDI call per frame (Wine: ~0.1 ms per string, ~0.25 outlined,
//   on the Deck).  cache=false = the direct GDI path (A/B).
#define TC_SETS 128
#define TC_WAYS 4
typedef struct {
    uint32_t hash, used; int size, bold, n, aa; char face[32]; char *str;
    int cx, cy;                       // GetTextExtentPoint32A
    int ox, oy, w, h; uint8_t *m;     // ink bbox relative to TextOut's (x, y); w*h bytes, 1 = ink
    int dw, dh; uint8_t *d;           // the outline dilation (w+2 x h+2, origin ox-1, oy-1), made on first use
} tc_ent;
static tc_ent g_tc[TC_SETS][TC_WAYS];
static uint32_t g_tc_clock;
static struct { HFONT f; int size, bold; char face[32]; uint32_t used; } g_fonts[16];
static HFONT font_get(const char *face, int size, int bold) {
    int lru = 0;
    for (int k = 0; k < 16; k++) {
        if (g_fonts[k].f && g_fonts[k].size == size && g_fonts[k].bold == bold && !strncmp(g_fonts[k].face, face, sizeof g_fonts[k].face - 1)) {
            g_fonts[k].used = ++g_tc_clock; return g_fonts[k].f;
        }
        if (g_fonts[k].used < g_fonts[lru].used) lru = k;
    }
    if (g_fonts[lru].f) DeleteObject(g_fonts[lru].f);
    g_fonts[lru].f = CreateFontA(-size, 0, 0, 0, bold ? FW_BOLD : FW_NORMAL, 0, 0, 0, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS,
                                 CLIP_DEFAULT_PRECIS, NONANTIALIASED_QUALITY, DEFAULT_PITCH, face);
    g_fonts[lru].size = size; g_fonts[lru].bold = bold; g_fonts[lru].used = ++g_tc_clock;
    snprintf(g_fonts[lru].face, sizeof g_fonts[lru].face, "%s", face);
    return g_fonts[lru].f;
}
static uint32_t fnv(uint32_t h, const void *p, size_t n) { const uint8_t *b = p; while (n--) { h ^= *b++; h *= 16777619u; } return h; }
static void tc_free(tc_ent *e) { free(e->str); free(e->m); free(e->d); memset(e, 0, sizeof *e); }
// render str once: white on black in a 32-bpp top-down DIB with a margin (overhangs), ink = any non-black pixel
static int tc_render(tc_ent *e, HFONT f, const char *str, int n) {
    static HDC mdc;
    if (!mdc && !(mdc = CreateCompatibleDC(NULL))) return 0;
    HGDIOBJ of = SelectObject(mdc, f);
    SIZE ext = {0, 0}; GetTextExtentPoint32A(mdc, str, n, &ext);
    e->cx = ext.cx; e->cy = ext.cy;
    int pad = e->size / 2 + 4, W = ext.cx + 2 * pad, H = ext.cy + 2 * pad;
    if (n == 0 || ext.cx <= 0 || W > 8192 || H > 2048) { SelectObject(mdc, of); return 1; }   // nothing to stamp
    BITMAPINFO bi; memset(&bi, 0, sizeof bi);
    bi.bmiHeader.biSize = sizeof bi.bmiHeader; bi.bmiHeader.biWidth = W; bi.bmiHeader.biHeight = -H;
    bi.bmiHeader.biPlanes = 1; bi.bmiHeader.biBitCount = 32; bi.bmiHeader.biCompression = BI_RGB;
    void *bits = NULL;
    HBITMAP bm = CreateDIBSection(mdc, &bi, DIB_RGB_COLORS, &bits, NULL, 0);
    if (!bm || !bits) { if (bm) DeleteObject(bm); SelectObject(mdc, of); return 0; }
    HGDIOBJ ob = SelectObject(mdc, bm);
    memset(bits, 0, (size_t)W * H * 4);
    SetBkMode(mdc, TRANSPARENT); SetTextColor(mdc, RGB(255, 255, 255)); SetTextAlign(mdc, TA_LEFT | TA_TOP);
    TextOutA_t out = o_TextOutA ? o_TextOutA : TextOutA;
    out(mdc, pad, pad, str, n);
    GdiFlush();
    const uint32_t *px = bits;
    int x0 = W, y0 = H, x1 = -1, y1 = -1;
    for (int yy = 0; yy < H; yy++) for (int xx = 0; xx < W; xx++) if (px[(size_t)yy * W + xx] & 0xffffff) {
        if ((px[(size_t)yy * W + xx] & 0xffffff) != 0xffffff) e->aa = 1;      // antialiased anyway: GDI draws it
        if (xx < x0) x0 = xx;
        if (xx > x1) x1 = xx;
        if (yy < y0) y0 = yy;
        if (yy > y1) y1 = yy;
    }
    int ok = 1;
    if (x1 >= 0) {
        e->ox = x0 - pad; e->oy = y0 - pad; e->w = x1 - x0 + 1; e->h = y1 - y0 + 1;
        if (!(e->m = malloc((size_t)e->w * e->h))) ok = 0;
        else for (int yy = 0; yy < e->h; yy++) for (int xx = 0; xx < e->w; xx++)
            e->m[(size_t)yy * e->w + xx] = (px[(size_t)(y0 + yy) * W + x0 + xx] & 0xffffff) != 0;
    }
    SelectObject(mdc, ob); DeleteObject(bm); SelectObject(mdc, of);
    return ok;
}
static tc_ent *tc_get(const char *face, int size, int bold, const char *str, int n) {
    uint32_t h = fnv(2166136261u, face, strlen(face));
    h = fnv(h, &size, sizeof size); h = fnv(h, &bold, sizeof bold); h = fnv(h, str, (size_t)n);
    tc_ent *set = g_tc[h % TC_SETS], *v = &set[0];
    for (int k = 0; k < TC_WAYS; k++) {
        tc_ent *e = &set[k];
        if (e->str && e->hash == h && e->size == size && e->bold == bold && e->n == n && !memcmp(e->str, str, (size_t)n) && !strcmp(e->face, face)) {
            e->used = ++g_tc_clock; g_tc_hits++; return e;
        }
        if (!e->str) { v = e; break; }
        if (e->used < v->used) v = e;
    }
    tc_free(v);
    v->hash = h; v->size = size; v->bold = bold; v->n = n; snprintf(v->face, sizeof v->face, "%s", face);
    v->str = malloc((size_t)n + 1);
    HFONT f = font_get(face, size, bold);
    if (!v->str || !f) { tc_free(v); return NULL; }
    memcpy(v->str, str, (size_t)n); v->str[n] = 0;
    if (!tc_render(v, f, str, n)) { tc_free(v); return NULL; }
    v->used = ++g_tc_clock; g_tc_miss++;
    return v;
}
static int tc_dilate(tc_ent *e) {
    if (e->d || !e->m) return e->d != NULL;
    e->dw = e->w + 2; e->dh = e->h + 2;
    if (!(e->d = calloc((size_t)e->dw * e->dh, 1))) return 0;
    for (int yy = 0; yy < e->h; yy++) for (int xx = 0; xx < e->w; xx++) if (e->m[(size_t)yy * e->w + xx])
        for (int dy = 0; dy < 3; dy++) memset(e->d + (size_t)(yy + dy) * e->dw + xx, 1, 3);
    return 1;
}
static void stamp(const bbl_t *b, const uint8_t *m, int mw, int mh, int x, int y, uint32_t pix) {
    for (int j = 0; j < mh; j++) {
        int yy = y + j; if (yy < 0 || yy >= b->h) continue;
        uint8_t *row = b->p + (size_t)yy * b->pitch;
        const uint8_t *mr = m + (size_t)j * mw;
        int i0 = x < 0 ? -x : 0, i1 = x + mw > b->w ? b->w - x : mw;
        if (b->bypp == 2) { uint16_t *q = (uint16_t *)row; for (int i = i0; i < i1; i++) if (mr[i]) q[x + i] = (uint16_t)pix; }
        else if (b->bypp == 3) {
            uint8_t c0 = (uint8_t)pix, c1 = (uint8_t)(pix >> 8), c2 = (uint8_t)(pix >> 16);
            for (int i = i0; i < i1; i++) if (mr[i]) { uint8_t *q = row + (size_t)(x + i) * 3; q[0] = c0; q[1] = c1; q[2] = c2; }
        }
        else for (int i = i0; i < i1; i++) if (mr[i]) px_put(b, row + (size_t)(x + i) * b->bypp, pix);
    }
}
static int l_text(lua_State *L) {
    if (!on_engine()) { lua_pushnil(L); lua_pushstring(L, "engine thread only"); return 2; }
    int x = (int)luaL_checkinteger(L, 1), y = (int)luaL_checkinteger(L, 2);
    size_t n; const char *str = luaL_checklstring(L, 3, &n);
    int r = 255, g = 255, bl = 255, size = 14, bold = 1, outline = 1, align = 0, measure = 0, cache = 1;
    const char *face = "Tahoma";
    if (lua_istable(L, 4)) {
        lua_getfield(L, 4, "r"); if (lua_isnumber(L, -1)) r = (int)lua_tointeger(L, -1); lua_pop(L, 1);
        lua_getfield(L, 4, "g"); if (lua_isnumber(L, -1)) g = (int)lua_tointeger(L, -1); lua_pop(L, 1);
        lua_getfield(L, 4, "b"); if (lua_isnumber(L, -1)) bl = (int)lua_tointeger(L, -1); lua_pop(L, 1);
        lua_getfield(L, 4, "size"); if (lua_isnumber(L, -1)) size = (int)lua_tointeger(L, -1); lua_pop(L, 1);
        lua_getfield(L, 4, "bold"); if (!lua_isnil(L, -1)) bold = lua_toboolean(L, -1); lua_pop(L, 1);
        lua_getfield(L, 4, "outline"); if (!lua_isnil(L, -1)) outline = lua_toboolean(L, -1); lua_pop(L, 1);
        lua_getfield(L, 4, "measure"); if (!lua_isnil(L, -1)) measure = lua_toboolean(L, -1); lua_pop(L, 1);
        lua_getfield(L, 4, "cache"); if (!lua_isnil(L, -1)) cache = lua_toboolean(L, -1); lua_pop(L, 1);
        lua_getfield(L, 4, "face"); if (lua_isstring(L, -1)) face = lua_tostring(L, -1); lua_pop(L, 1);
        lua_getfield(L, 4, "align");
        if (lua_isstring(L, -1)) { const char *a = lua_tostring(L, -1); align = a[0] == 'c' ? 1 : a[0] == 'r' ? 2 : 0; }
        lua_pop(L, 1);
    }
    r &= 255; g &= 255; bl &= 255;
    if (cache && n < 4096) {
        tc_ent *e = tc_get(face, size, bold, str, (int)n);
        if (e && !(e->aa && !measure)) {
            if (!measure && e->m) {
                bbl_t b;
                if (!bb_lock(&b)) { lua_pushnil(L); lua_pushstring(L, "no back buffer"); return 2; }
                int tx = align == 1 ? x - e->cx / 2 : align == 2 ? x - e->cx : x;
                if (outline && tc_dilate(e))
                    stamp(&b, e->d, e->dw, e->dh, tx + e->ox - 1, y + e->oy - 1, ch_put(&b, 16, 0) | ch_put(&b, 12, 1) | ch_put(&b, 8, 2));
                stamp(&b, e->m, e->w, e->h, tx + e->ox, y + e->oy, ch_put(&b, r, 0) | ch_put(&b, g, 1) | ch_put(&b, bl, 2));
                bb_unlock();
            }
            lua_pushinteger(L, e->cx);
            lua_pushinteger(L, e->cy);
            return 2;
        }
    }
    refresh_bb();
    if (!g_bb) { lua_pushnil(L); lua_pushstring(L, "no back buffer"); return 2; }
    HFONT font = font_get(face, size, bold);
    HDC dc = NULL;
    HRESULT hr = o_GetDC ? o_GetDC(g_bb, &dc) : g_bb->lpVtbl->GetDC(g_bb, &dc);
    if (FAILED(hr) || !dc) { lua_pushnil(L); lua_pushstring(L, "GetDC failed"); return 2; }
    HGDIOBJ old = SelectObject(dc, font);
    SIZE ext = {0, 0}; GetTextExtentPoint32A(dc, str, (int)n, &ext);
    if (!measure) {
        TextOutA_t out = o_TextOutA ? o_TextOutA : TextOutA;
        int tx = align == 1 ? x - ext.cx / 2 : align == 2 ? x - ext.cx : x;
        SetBkMode(dc, TRANSPARENT);
        if (outline) {
            SetTextColor(dc, RGB(16, 12, 8));
            static const int o8[8][2] = {{-1,0},{1,0},{0,-1},{0,1},{-1,-1},{1,-1},{-1,1},{1,1}};
            for (int k = 0; k < 8; k++) out(dc, tx + o8[k][0], y + o8[k][1], str, (int)n);
        }
        SetTextColor(dc, RGB(r, g, bl));
        out(dc, tx, y, str, (int)n);
    }
    SelectObject(dc, old);
    if (o_ReleaseDC) o_ReleaseDC(g_bb, dc); else g_bb->lpVtbl->ReleaseDC(g_bb, dc);
    lua_pushinteger(L, ext.cx);
    lua_pushinteger(L, ext.cy);
    return 2;
}
void gfx_push_lua(struct lua_State *L) {
    lua_newtable(L);
    lua_pushcfunction(L, l_info); lua_setfield(L, -2, "info");
    lua_pushcfunction(L, l_gdifast); lua_setfield(L, -2, "gdifast");
    lua_pushcfunction(L, l_apply); lua_setfield(L, -2, "apply");
    lua_pushcfunction(L, ddp_lua_monitor); lua_setfield(L, -2, "monitor");
    lua_pushcfunction(L, l_trace); lua_setfield(L, -2, "trace");
    lua_pushcfunction(L, l_dump); lua_setfield(L, -2, "dump");
    lua_pushcfunction(L, l_vclock); lua_setfield(L, -2, "vclock");
    lua_pushcfunction(L, l_dump_frames); lua_setfield(L, -2, "dump_frames");
    lua_pushcfunction(L, l_blit); lua_setfield(L, -2, "blit");
    lua_pushcfunction(L, l_fill); lua_setfield(L, -2, "fill");
    lua_pushcfunction(L, l_image); lua_setfield(L, -2, "image");
    lua_pushcfunction(L, l_text); lua_setfield(L, -2, "text");
}
