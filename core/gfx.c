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
#include "lua.h"
#include "lauxlib.h"

#define WMAX 1280            // physical back-buffer width when wide is armed (21:9 at 480 = 1120)
#define POLL_MS 2
#define TIMEOUT_MS 60000

static int g_ed = -1;
static volatile int g_cap;           // the back buffer was created WMAX wide
static volatile int g_vw = 640;      // the logical view width
static volatile int g_hud = 100;
static volatile int g_presenting;    // the takeover presenter shows our crop
static int g_out_w = 640, g_out_h = 480;
static char g_aspect[8] = "16:9";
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

int gfx_wide_capable(void) { return g_cap; }
int gfx_view_w(void) { return (g_cap && g_presenting) ? g_vw : 640; }
int gfx_hud(void) { return g_hud; }
void gfx_set_hud(int p) { g_hud = p < 0 ? 0 : p > 100 ? 100 : p; }
void gfx_set_presenting(int on) { g_presenting = on; }
const char *gfx_aspect(void) { return g_aspect; }

static int width_for(const char *a) {
    double r = 4.0 / 3.0;
    if (!strcmp(a, "16:9")) r = 16.0 / 9.0;
    else if (!strcmp(a, "16:10")) r = 16.0 / 10.0;
    else if (!strcmp(a, "21:9")) r = 21.0 / 9.0;
    else if (!strcmp(a, "auto")) r = g_out_h > 0 ? (double)g_out_w / g_out_h : 4.0 / 3.0;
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
enum { CX_CENTER = 0, CX_WORLD, CX_HUD, CX_STRETCH };
static int g_cx[32], g_depth;
static int g_cx_override = -1;        // one call's mode (a blt_onto we classified by its call site)
static inline void cx_push(int c) { if (g_depth < 32) g_cx[g_depth] = c; g_depth++; }
static inline void cx_pop(void) { if (g_depth > 0) g_depth--; }
static inline int cx_now(void) {
    if (g_cx_override >= 0) return g_cx_override;
    return g_depth > 0 && g_depth <= 32 ? g_cx[g_depth - 1] : CX_CENTER;
}
static inline int on_engine(void) { return GetCurrentThreadId() == exec_main_tid(); }

// the x offset a screen-space rect [l, r) gets now
static int hud_off(int l, int r) {
    int cx = (gfx_view_w() - 640) / 2;
    int edge = cx * g_hud / 100;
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
    int d = mode == CX_HUD ? hud_off(r->left, r->right) : cx;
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
    if (src == g_bb && s != g_bb && src && gfx_view_w() != 640 && on_engine() && cx_now() != CX_WORLD)
        return copy_out(s, dst, src, sr, fl, fx);
    if (s == g_bb && dst && gfx_view_w() != 640 && on_engine()) {
        int mode = cx_now();
        if (mode == CX_WORLD) { InterlockedIncrement(&g_stats_world); return o_Blt(s, dst, src, sr, fl, fx); }
        RECT r = *dst;
        int fill = (fl & DDBLT_COLORFILL) != 0;
        int full = r.left == 0 && r.top == 0 && r.right == 640 && r.bottom == 480;
        remap_rect(&r, mode, fill);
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
    HRESULT hr = o_GetDC(s, out);
    if (SUCCEEDED(hr) && out && *out && s == g_bb && on_engine()) {
        int vw = gfx_view_w(), mode = cx_now(), off = 0;
        if (vw != 640 && mode != CX_WORLD && mode != CX_HUD) off = (vw - 640) / 2;   // GDI text: menus / message boxes (centred)
        g_bb_dc = *out;
        if (off) SetViewportOrgEx(*out, off, 0, NULL);
    }
    return hr;
}
static HRESULT STDMETHODCALLTYPE h_ReleaseDC(IDirectDrawSurface7 *s, HDC dc) {
    if (s == g_bb && dc && dc == g_bb_dc) { SetViewportOrgEx(dc, 0, 0, NULL); g_bb_dc = NULL; }
    return o_ReleaseDC(s, dc);
}

// GDI text in the HUD (the HP / MP numbers): each string by the half it sits in (TextOutA / ExtTextOutA on the DC)
typedef BOOL (WINAPI *TextOutA_t)(HDC, int, int, LPCSTR, int);
typedef BOOL (WINAPI *ExtTextOutA_t)(HDC, int, int, UINT, const RECT *, LPCSTR, UINT, const INT *);
static TextOutA_t o_TextOutA; static ExtTextOutA_t o_ExtTextOutA;
static int text_dx(HDC dc, int x, int n) {
    if (!dc || dc != g_bb_dc || gfx_view_w() == 640 || !on_engine() || cx_now() != CX_HUD) return 0;
    return hud_off(x, x + 7 * (n > 0 ? n : 1));
}
static BOOL WINAPI h_TextOutA(HDC dc, int x, int y, LPCSTR s, int n) { return o_TextOutA(dc, x + text_dx(dc, x, n), y, s, n); }
static BOOL WINAPI h_ExtTextOutA(HDC dc, int x, int y, UINT o, const RECT *r, LPCSTR s, UINT n, const INT *dx) {
    int d = text_dx(dc, x, (int)n);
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
static int g_vp_set;     // the width we last wrote (so a retail write of something else is left alone)
static void view_fix(int32_t *v) {
    if (!v) return;
    int want = gfx_view_w() * 100, cur = v[0x64 / 4];
    if (cur != want && (cur == 64000 || cur == g_vp_set)) {
        int d = (want - cur) / 2;
        v[0x64 / 4] = want;
        v[0x60 / 4] -= d; v[0x6c / 4] -= d;   // keep the picture's centre where it was
        g_vp_set = want;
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
    if (g_cap && on_engine()) view_fix((int32_t *)v);
    return r;
}
typedef void *(__fastcall *snap_t)(void *, void *, void *);
static snap_t o_snap;
static void *__fastcall d_snap(void *t, void *edx, void *a2) {
    if (g_cap && on_engine()) view_fix(view_ptr());
    void *r = o_snap(t, edx, a2);
    if (g_cap && on_engine()) view_fix(view_ptr());
    return r;
}

// the frame render: world passes → WORLD, its own direct blits (letterbox) → STRETCH
static uintptr_t g_frame_va, g_frame_end, g_par_va, g_par_end, g_sky_ret;
typedef int (__fastcall *frame_t)(void *, void *, int, int, int);
static frame_t o_frame;
static int __fastcall d_frame(void *t, void *edx, int a2, int a3, int a4) {
    if (!g_cap || !on_engine()) return o_frame(t, edx, a2, a3, a4);
    view_fix(view_ptr());
    refresh_bb();
    cx_push(CX_CENTER);
    int r = o_frame(t, edx, a2, a3, a4);
    cx_pop();
    return r;
}
typedef int (__fastcall *par_t)(void *, void *, int, void *);
static par_t o_par;
static int __fastcall d_par(void *t, void *edx, int dst, void *view) {
    if (!g_cap || !on_engine()) return o_par(t, edx, dst, view);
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
typedef void (__fastcall *snapr_t)(void *, void *, int);
static snapr_t o_snapr;
static void __fastcall d_snapr(void *t, void *edx, int dst) {
    int32_t *v = (g_cap && on_engine() && gfx_view_w() > 640) ? view_ptr() : NULL;
    if (!v || v[0x64 / 4] != gfx_view_w() * 100) { o_snapr(t, edx, dst); return; }
    int32_t cur = v[0x60 / 4], vp = v[0x64 / 4];
    v[0x60 / 4] = cur + (vp - 64000) / 2; v[0x64 / 4] = 64000;
    o_snapr(t, edx, dst);
    v[0x60 / 4] = cur; v[0x64 / 4] = vp;
}

// blt_onto (thiscall src, dst obj, x, y): classify by call site — the frame render's own (letterbox strips) stretch,
// the sky's 8 strips stretch; a full 640-wide picture is never stretched
typedef int (__fastcall *onto_t)(void *, void *, void *, int, int);
static onto_t o_onto;
static int __fastcall d_onto(void *src, void *edx, void *dst, int x, int y) {
    uintptr_t ret = (uintptr_t)__builtin_return_address(0);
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
            } else x1 += mode == CX_HUD ? hud_off(x1, x1 + w) : cx;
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
    MH_Initialize();
    // only the back buffer's creation is hooked this early: sym_init hashes every function's head later (a
    // detour there would fail the check — camera_follow_step is an edition anchor); the rest arm on the
    // first frame (gfx_late), long before the first room renders
    if (!hook("zdd_create_primary_surface", (void *)d_create, (void **)&o_create, NULL, NULL)) return 0;
    ml_log("[gfx] %s: wide back buffer hook armed; aspect %s → view %d", SYM_EDITIONS[g_ed].tag, g_aspect, g_vw);
    return 0;
}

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
          && hook("gfx_scene_snapshot", (void *)d_snapr, (void **)&o_snapr, NULL, NULL)
          && hook("blt_onto", (void *)d_onto, (void **)&o_onto, NULL, NULL)
          && hook("blt_alpha", (void *)d_alpha, (void **)&o_alpha, NULL, NULL)
          && hook("cam_follow", (void *)d_follow, (void **)&o_follow, NULL, NULL)
          && hook("camera_snap", (void *)d_snap, (void **)&o_snap, NULL, NULL);
    if (!ok) { g_cap = 0; return; }
    g_frame_end = g_frame_va + fsize;
    g_par_end = g_par_va + psize;
    patch_parallax(g_par_va, psize);
    ml_log("[gfx] render hooks armed (frame %08x, parallax %08x)", (unsigned)g_frame_va, (unsigned)g_par_va);
}

void gfx_early_init(void) {
    g_ed = sym_guess_edition();
    const char *a = config_get_str("aspect", NULL);
    const char *m = config_mod_get("display.aspect");
    if (m && *m) a = m;
    gfx_set_aspect(a && *a ? a : "16:9");
    const char *hm = config_mod_get("display.hud");
    gfx_set_hud(hm && *hm ? atoi(hm) : config_get_int("hud", 100));
    if (!config_get_bool("wide", 1)) { ml_log("[gfx] wide=0 — stock 640x480 back buffer"); return; }
    if (g_ed != SYM_ENSE_EN && g_ed != SYM_ENSE_JP) { ml_log("[gfx] widescreen: SE editions only (this is %s)", g_ed >= 0 ? SYM_EDITIONS[g_ed].tag : "?"); return; }
    CreateThread(NULL, 0, gfx_waiter, NULL, 0, NULL);
    exec_defer_fn(gfx_late);
}

// ── mod.gfx (the presenter half lives in ddraw_present.cpp) ──
int ddp_lua_info(struct lua_State *L);      // fills the presenter fields into the table on top
int ddp_lua_apply(struct lua_State *L, int idx, char *msg, int msgn);   // applies presenter keys; 1 ok
int ddp_lua_monitor(struct lua_State *L);

static int l_info(lua_State *L) {
    lua_newtable(L);
    lua_pushstring(L, g_aspect); lua_setfield(L, -2, "aspect");
    lua_pushinteger(L, g_hud); lua_setfield(L, -2, "hud");
    lua_pushinteger(L, gfx_view_w()); lua_setfield(L, -2, "view_w");
    lua_pushinteger(L, 480); lua_setfield(L, -2, "view_h");
    lua_pushboolean(L, gfx_view_w() > 640); lua_setfield(L, -2, "wide");
    lua_pushboolean(L, g_cap); lua_setfield(L, -2, "wide_capable");
    lua_newtable(L);
    lua_pushinteger(L, g_stats_remap); lua_setfield(L, -2, "remapped");
    lua_pushinteger(L, g_stats_stretch); lua_setfield(L, -2, "stretched");
    lua_pushinteger(L, g_stats_world); lua_setfield(L, -2, "world");
    lua_pushinteger(L, g_stats_copyout); lua_setfield(L, -2, "copy_out");
    lua_pushinteger(L, g_stats_save); lua_setfield(L, -2, "side_saves");
    lua_pushinteger(L, g_stats_restore); lua_setfield(L, -2, "side_restores");
    lua_setfield(L, -2, "stats");
    ddp_lua_info(L);
    return 1;
}
static int l_apply(lua_State *L) {
    luaL_checktype(L, 1, LUA_TTABLE);
    char msg[256] = "";
    int ok = 1;
    lua_getfield(L, 1, "aspect");
    if (lua_isstring(L, -1)) { if (!gfx_set_aspect(lua_tostring(L, -1))) { ok = 0; _snprintf(msg, sizeof msg, "bad aspect"); } }
    lua_pop(L, 1);
    lua_getfield(L, 1, "hud");
    if (lua_isnumber(L, -1)) gfx_set_hud((int)lua_tointeger(L, -1));
    lua_pop(L, 1);
    if (ok) ok = ddp_lua_apply(L, 1, msg, sizeof msg);
    lua_pushboolean(L, ok);
    lua_pushstring(L, msg[0] ? msg : "applied");
    return 2;
}
void gfx_push_lua(struct lua_State *L) {
    lua_newtable(L);
    lua_pushcfunction(L, l_info); lua_setfield(L, -2, "info");
    lua_pushcfunction(L, l_apply); lua_setfield(L, -2, "apply");
    lua_pushcfunction(L, ddp_lua_monitor); lua_setfield(L, -2, "monitor");
}
