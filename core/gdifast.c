// core/gdifast.c — faster GDI paths for Wine / Proton (the Steam Deck).  See gdifast.h.
//
// The game's magic circles (enold 0x48ef40, the character-effect drawer) are full-ellipse Arc() calls with a
// stack of solid pens 15 / 11 / 7 / 1 px wide (the glow; pens made by 0x582d10): 4 rings x 4 pens per circle per
// frame.  Wine's dib engine strokes a wide pen as one polygon region per segment + a round join per vertex, all
// unioned (NtGdiCombineRgn): measured on the Deck in a fight with three casters, NtGdiArcInternal = 43 % of the
// game's main thread (REGION_RegionOp / REGION_Coalesce on top), the frame rate under 60.
//
// The fast paths draw the same strokes as spans written straight into the back buffer's DIB bits: an Arc as a ring
// (the ellipse grown by half the pen width minus the ellipse shrunk by the other half; FillRgn when the DC is not a
// plain DIB — even FillRgn costs Wine a float lp_to_dp per rect), a Polyline as one capsule per segment (the circles'
// pentagram, same glow pens; dibdrv_PolyPolyline was the next 14 %).  Deck A/B, the same fight: off = dips to 40 fps,
// 9.25 W APU; on = 57–60 fps, 7.26 W.  Taken only for a solid pen wider than 1 px, R2_COPYPEN, MM_TEXT, GM_COMPATIBLE, no origin shift
// and a rectangular clip (and for Arc start == end: the full ellipse); everything else goes to GDI.
// gdi_fastarc = on (default, every platform) | off.

#include "gdifast.h"
#include "bgmfix.h"
#include "config.h"
#include "loader_internal.h"
#include "MinHook.h"

#include <windows.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>

typedef BOOL (WINAPI *Arc_t)(HDC, int, int, int, int, int, int, int, int);
static Arc_t o_Arc;
static volatile long g_fast, g_slow, g_direct;
static volatile long g_live = 2;   // see gdifast_live

static struct { COLORREF c; HBRUSH b; } g_br[32];
static int g_nbr;

static HBRUSH brush_for(COLORREF c) {
    for (int i = 0; i < g_nbr; i++) if (g_br[i].c == c) return g_br[i].b;
    HBRUSH b = CreateSolidBrush(c);
    if (!b) return NULL;
    if (g_nbr < (int)(sizeof g_br / sizeof g_br[0])) { g_br[g_nbr].c = c; g_br[g_nbr].b = b; g_nbr++; return b; }
    DeleteObject(g_br[0].b); g_br[0].c = c; g_br[0].b = b;   // full: recycle the first slot (the game uses a handful)
    return b;
}

// The ring of a W x H box and pen w, as region rects relative to the box's top-left (built once per shape: a circle
// redraws the same few sizes every frame; the opening animation walks through the squashed ones).
// Centred on the 1-px outline: ho out, hi in.  Arc's box is inclusive, an elliptic region's right / bottom are not:
// +1.  Against Wine's own wide Arc (core/test/arc_ring_test.c): the same ring but for single pixels on the edge where
// Wine's stroke is faceted (~3 % of the stroke on round rings, more on the opening animation's flat ones).
static HRGN ring_rgn(int l, int t, int r, int b, int w) {
    int ho = w / 2, hi = (w + 1) / 2;
    HRGN ring = CreateEllipticRgn(l - ho, t - ho, r + ho + 1, b + ho + 1);
    if (ring && r - l > 2 * hi && b - t > 2 * hi) {
        HRGN hole = CreateEllipticRgn(l + hi, t + hi, r - hi + 1, b - hi + 1);
        if (hole) { CombineRgn(ring, ring, hole, RGN_DIFF); DeleteObject(hole); }
    }
    return ring;
}
typedef struct { int bw, bh, w, n; RECT *rc; } shape;
static shape g_sh[48];
static int g_nsh, g_shnext;
static const shape *shape_for(int bw, int bh, int w) {
    for (int i = 0; i < g_nsh; i++) if (g_sh[i].bw == bw && g_sh[i].bh == bh && g_sh[i].w == w) return &g_sh[i];
    HRGN rg = ring_rgn(0, 0, bw, bh, w);
    if (!rg) return NULL;
    DWORD sz = GetRegionData(rg, 0, NULL);
    RGNDATA *rd = sz ? (RGNDATA *)malloc(sz) : NULL;
    if (!rd || GetRegionData(rg, sz, rd) != sz) { free(rd); DeleteObject(rg); return NULL; }
    DeleteObject(rg);
    int n = (int)rd->rdh.nCount;
    RECT *rc = (RECT *)malloc(n ? n * sizeof(RECT) : 1);
    if (!rc) { free(rd); return NULL; }
    memcpy(rc, rd->Buffer, n * sizeof(RECT)); free(rd);
    shape *e;
    if (g_nsh < (int)(sizeof g_sh / sizeof g_sh[0])) e = &g_sh[g_nsh++];
    else { e = &g_sh[g_shnext]; g_shnext = (g_shnext + 1) % (int)(sizeof g_sh / sizeof g_sh[0]); free(e->rc); }
    e->bw = bw; e->bh = bh; e->w = w; e->n = n; e->rc = rc;
    return e;
}

// Which memory row holds device row 0: Wine's GetObject reports a top-down DIB's biHeight positive, so probe it once
// per bitmap — write a marker pixel through GDI (inside the clip), see which row it lands in, put the pixel back.
// 1 = bottom-up, 0 = top-down, -1 = no answer (the caller uses FillRgn this time).
static struct { HGDIOBJ bm; void *bits; int bu; } g_ord;
static int row_order(HDC hdc, HGDIOBJ bm, uint8_t *bits, int stride, int H, int bpp, int px, int py) {
    if (g_ord.bm == bm && g_ord.bits == bits) return g_ord.bu;
    if (2 * py == H - 1) return -1;                                        // the middle row: no answer there
    if (GetPixel(hdc, px, py) == CLR_INVALID) return -1;                   // (px, py) inside the clip
    int bu = -1, B = bpp / 8;
    uint8_t *ra = bits + (size_t)py * stride + px * B, *rb = bits + (size_t)(H - 1 - py) * stride + px * B, ka[4], kb[4];
    memcpy(ka, ra, B); memcpy(kb, rb, B);                                  // both candidates, restored byte for byte
    COLORREF marks[2] = { RGB(0x12, 0x34, 0x56), RGB(0x65, 0x43, 0x21) };
    for (int m = 0; m < 2 && bu < 0; m++) {
        COLORREF k = marks[m];
        if (!SetPixelV(hdc, px, py, k)) break;
        GdiFlush();
        uint8_t *top = ra, *bot = rb;
        int at_top = top[0] == GetBValue(k) && top[1] == GetGValue(k) && top[2] == GetRValue(k);
        int at_bot = bot[0] == GetBValue(k) && bot[1] == GetGValue(k) && bot[2] == GetRValue(k);
        if (at_top != at_bot) bu = at_bot;                                 // (both equal: the other row held k already)
    }
    memcpy(ra, ka, B); memcpy(rb, kb, B);
    if (bu >= 0) { g_ord.bm = bm; g_ord.bits = bits; g_ord.bu = bu; }
    return bu;
}

// The DC's DIB as a span target (the game's DirectDraw back buffer: Wine's surface DC is a DIB section).
// 1 = ready (t->empty: clipped away entirely); 0 = not a plain 24 / 32 bpp DIB with no origin shift and a
// rectangular clip — the caller hands the call to GDI.
typedef struct { uint8_t *bits; int stride, H, bpp, bu, empty; RECT cl; uint8_t r, g, b; uint32_t c32; } target;
static HRGN g_clip;
static int target_open(HDC hdc, COLORREF c, target *t) {
    DIBSECTION ds;
    HGDIOBJ bm = GetCurrentObject(hdc, OBJ_BITMAP);
    if (!bm || GetObjectA(bm, sizeof ds, &ds) != sizeof ds || !ds.dsBm.bmBits) return 0;
    int bpp = ds.dsBm.bmBitsPixel;
    if ((bpp != 24 && bpp != 32) || ds.dsBmih.biCompression != BI_RGB) return 0;
    POINT vo, wo;
    if (!GetViewportOrgEx(hdc, &vo) || !GetWindowOrgEx(hdc, &wo) || vo.x || vo.y || wo.x || wo.y) return 0;
    RECT cl = { 0, 0, ds.dsBm.bmWidth, ds.dsBm.bmHeight };
    if (!g_clip) g_clip = CreateRectRgn(0, 0, 0, 0);
    int k = g_clip ? GetClipRgn(hdc, g_clip) : -1;
    if (k < 0) return 0;
    t->empty = 0;
    if (k == 1) {
        RECT cb;
        if (GetRgnBox(g_clip, &cb) != SIMPLEREGION) return 0;              // a complex clip: GDI's job
        if (!IntersectRect(&cl, &cl, &cb)) { t->empty = 1; return 1; }     // clipped away entirely
    }
    GdiFlush();
    t->bits = (uint8_t *)ds.dsBm.bmBits;
    t->stride = ds.dsBm.bmWidthBytes; t->H = ds.dsBm.bmHeight; t->bpp = bpp; t->cl = cl;
    t->bu = row_order(hdc, bm, t->bits, t->stride, t->H, bpp, cl.left, cl.top);
    if (t->bu < 0) return 0;
    t->r = GetRValue(c); t->g = GetGValue(c); t->b = GetBValue(c);
    t->c32 = ((uint32_t)t->r << 16) | ((uint32_t)t->g << 8) | t->b;
    return 1;
}
static void span(const target *t, int y, int x0, int x1) {                // pixels [x0, x1) of row y, clipped
    if (y < t->cl.top || y >= t->cl.bottom) return;
    if (x0 < t->cl.left) x0 = t->cl.left;
    if (x1 > t->cl.right) x1 = t->cl.right;
    if (x0 >= x1) return;
    uint8_t *row = t->bits + (size_t)(t->bu ? t->H - 1 - y : y) * t->stride;
    if (t->bpp == 32) { uint32_t *p = (uint32_t *)row + x0; for (int x = x0; x < x1; x++) *p++ = t->c32; }
    else { uint8_t *p = row + x0 * 3; for (int x = x0; x < x1; x++) { p[0] = t->b; p[1] = t->g; p[2] = t->r; p += 3; } }
}

// ── one DC session (a surface's GetDC … ReleaseDC, core/gfx.c; the SE strokes its circles on a surface of their own) ──
// The game changes nothing on that DC but the selected objects (it imports no clip / origin / map mode / ROP call), so
// the target and the pens' properties are asked once per session instead of ~8 GDI calls (kernel calls on Windows) per
// stroke: a circle is 16 arcs + ~100 short polylines a frame (5900X, Windows 11: ~4 us of queries a stroke, 1 us of
// drawing).  GdiFlush (~1 us) only after GDI drew something itself: a thin stroke, or text (the one call of the game's
// that Windows batches; core/gfx.c reports it).
static struct { HDC dc; int tstate, dirty; target t; int plain; struct { HGDIOBJ h; LOGPEN lp; int wide; } pen[16]; int npen; } S;   // tstate: 0 unknown, 1 ready, -1 not a target
void gdifast_session(HDC dc) { S.dc = g_live == 2 ? dc : NULL; S.tstate = 0; S.npen = 0; S.plain = -1; S.dirty = 0; }
void gdifast_gdi_drew(void) { S.dirty = 1; }
static int target_get(HDC hdc, COLORREF c, target *t) {
    if (!S.dc || hdc != S.dc) return target_open(hdc, c, t);
    if (!S.tstate) S.tstate = target_open(hdc, c, &S.t) ? 1 : -1;         // (flushes GDI's batch)
    else if (S.dirty) GdiFlush();                                         // what GDI still holds goes under this stroke
    S.dirty = 0;
    if (S.tstate < 0) return 0;
    *t = S.t;
    t->r = GetRValue(c); t->g = GetGValue(c); t->b = GetBValue(c);
    t->c32 = ((uint32_t)t->r << 16) | ((uint32_t)t->g << 8) | t->b;
    return 1;
}

// A solid pen wider than 1 px on a plain DC: the only case the fast paths take (else GDI draws it).
static int wide_pen_ask(HDC hdc, HGDIOBJ pen, LOGPEN *lp) {
    if (!pen || GetObjectA(pen, sizeof *lp, lp) != sizeof *lp) return 0;  // (an ExtCreatePen pen: EXTLOGPEN, not ours)
    if ((lp->lopnStyle & PS_STYLE_MASK) != PS_SOLID || lp->lopnWidth.x <= 1) return 0;
    if (S.dc && hdc == S.dc) {
        if (S.plain < 0) S.plain = GetROP2(hdc) == R2_COPYPEN && GetMapMode(hdc) == MM_TEXT && GetGraphicsMode(hdc) == GM_COMPATIBLE;
        return S.plain;
    }
    return GetROP2(hdc) == R2_COPYPEN && GetMapMode(hdc) == MM_TEXT && GetGraphicsMode(hdc) == GM_COMPATIBLE;
}
static int g_wide;                                                        // the last pen asked about was a wide one (the timers)
static int wide_pen(HDC hdc, LOGPEN *lp) {
    HGDIOBJ pen = GetCurrentObject(hdc, OBJ_PEN);
    if (!S.dc || hdc != S.dc) return g_wide = wide_pen_ask(hdc, pen, lp);
    for (int i = 0; i < S.npen; i++) if (S.pen[i].h == pen) { *lp = S.pen[i].lp; return g_wide = S.pen[i].wide; }
    int w = wide_pen_ask(hdc, pen, lp);
    if (S.npen < 16) { S.pen[S.npen].h = pen; S.pen[S.npen].lp = *lp; S.pen[S.npen].wide = w; S.npen++; }
    return g_wide = w;
}

// Live A/B (mod.gfx.gdifast): off = the hooks hand everything to GDI.  The time spent in the game's Arc + Polyline
// calls is summed either way (two QueryPerformanceCounter per call: tens of ns against tens of us a stroke).
// 0 = GDI, 1 = the fast paths with every GDI query per stroke (0.1.x), 2 = queries once per DC session, integer capsules (default).
static LONGLONG g_tk[GDI_NKIND]; static long g_tn[GDI_NKIND];             // the game's thread only
static inline LONGLONG qpc(void) { LARGE_INTEGER q; QueryPerformanceCounter(&q); return q.QuadPart; }
static void took(int kind, LONGLONG t0) { g_tk[kind] += qpc() - t0; g_tn[kind]++; }
double gdifast_ms(int kind, long *n) { LARGE_INTEGER f; QueryPerformanceFrequency(&f); if (n) *n = g_tn[kind]; return (double)g_tk[kind] * 1000.0 / (double)f.QuadPart; }
long long gdifast_clock(void) { return qpc(); }
void gdifast_took(int kind, long long t0) { took(kind, t0); }
int gdifast_live(int mode) { if (mode >= 0) g_live = mode > 2 ? 2 : mode; return o_Arc ? (int)g_live : -1; }

static int fill_direct(HDC hdc, const shape *sh, int x0, int y0, COLORREF c) {
    target t;
    if (!target_get(hdc, c, &t)) return 0;
    if (t.empty) return 1;
    for (int i = 0; i < sh->n; i++)
        for (int y = sh->rc[i].top + y0; y < sh->rc[i].bottom + y0; y++) span(&t, y, sh->rc[i].left + x0, sh->rc[i].right + x0);
    return 1;
}

static BOOL arc_any(HDC hdc, int l, int t, int r, int b, int xs, int ys, int xe, int ye);
static BOOL WINAPI h_Arc(HDC hdc, int l, int t, int r, int b, int xs, int ys, int xe, int ye) {
    LONGLONG t0 = qpc();
    g_wide = 0;
    BOOL ok = arc_any(hdc, l, t, r, b, xs, ys, xe, ye);
    if (!g_live) GdiFlush();                                              // GDI batches: its drawing belongs to this call
    took(g_wide ? GDI_ARC_WIDE : GDI_ARC_THIN, t0);
    return ok;
}
static BOOL arc_any(HDC hdc, int l, int t, int r, int b, int xs, int ys, int xe, int ye) {
    LOGPEN lp;
    if (xs != xe || ys != ye || !wide_pen(hdc, &lp) || !g_live) goto slow;           // a partial arc / not a wide solid pen
    int L = l < r ? l : r, R = l < r ? r : l, T = t < b ? t : b, B = t < b ? b : t;
    int w = lp.lopnWidth.x;
    if (R - L > 4096 || B - T > 4096) goto slow;
    const shape *sh = shape_for(R - L, B - T, w);
    if (sh && fill_direct(hdc, sh, L, T, lp.lopnColor)) { InterlockedIncrement(&g_direct); return TRUE; }
    HRGN ring = ring_rgn(L, T, R, B, w);
    if (!ring) goto slow;
    HBRUSH br = brush_for(lp.lopnColor);
    BOOL ok = br && FillRgn(hdc, ring, br);
    DeleteObject(ring);
    if (!ok) goto slow;
    InterlockedIncrement(&g_fast);
    return TRUE;
slow:
    InterlockedIncrement(&g_slow);
    S.dirty = 1;
    return o_Arc(hdc, l, t, r, b, xs, ys, xe, ye);
}

// ── Polyline: the circles' pentagram, under the same glow pens ──
// A wide solid pen = round caps + round joins: the stroke is the union of one capsule (the segment swept by a disc
// of diameter w) per segment.  A capsule is convex, so each scanline cuts it in one interval: the hull of the
// intervals of its two end discs and its band.  Written as spans (overlaps rewrite the same colour).
// Sampling (pixel centre offset, radius) tuned against Wine's own wide Polyline: core/test/gdifast_direct_test.c.
// Best fits (gdifast_direct_test): Wine x −0.5, r +0.25 → 5.8 % of stroke px differ (Wine rounds its polygons);
// Windows GDI centres, r +0 → 1.7 %.  Wine's are the defaults; gdifast_early_init picks Windows' off Wine.
static double g_pl_o = -0.5, g_pl_oy = 0.0, g_pl_dr = 0.25;
// x87 floor / ceil / (int) flip the FPU control word (fldcw: a pipeline stall each) — measured hot on the Deck with
// hundreds of short polylines a frame; this file is built with SSE2 math (Makefile) and rounds with these instead.
static inline int ifloor(double v) { int i = (int)v; return i - (v < (double)i); }
static inline int iceil(double v) { int i = (int)v; return i + (v > (double)i); }
static int lin_iv(double a, double b, double lo, double hi, double *x0, double *x1) {   // a*x + b in [lo, hi]
    if (a == 0) { if (b < lo || b > hi) return 0; *x0 = -1e30; *x1 = 1e30; return 1; }
    double u = (lo - b) / a, v = (hi - b) / a;
    if (u > v) { double s = u; u = v; v = s; }
    *x0 = u; *x1 = v; return 1;
}
static void capsule(const target *t, double ax, double ay, double bx, double by, double r) {
    double o = g_pl_o, oy = g_pl_oy, dx = bx - ax, dy = by - ay, L2 = dx * dx + dy * dy, Ln = L2 > 0 ? sqrt(L2) : 0;
    int y0 = ifloor((ay < by ? ay : by) - r - 1), y1 = iceil((ay > by ? ay : by) + r + 1);
    if (y0 < t->cl.top) y0 = t->cl.top;
    if (y1 > t->cl.bottom - 1) y1 = t->cl.bottom - 1;
    for (int y = y0; y <= y1; y++) {
        double Y = y + oy, lo = 1e30, hi = -1e30, u, v;
        double ey = Y - ay;
        if (fabs(ey) <= r) { double h = sqrt(r * r - ey * ey); if (ax - h < lo) lo = ax - h; if (ax + h > hi) hi = ax + h; }
        ey = Y - by;
        if (fabs(ey) <= r) { double h = sqrt(r * r - ey * ey); if (bx - h < lo) lo = bx - h; if (bx + h > hi) hi = bx + h; }
        if (L2 > 0) {
            double p0, p1, q0, q1;   // projection in [0, L2]; perpendicular in [-r L, r L]
            if (lin_iv(dx, (Y - ay) * dy - ax * dx, 0, L2, &p0, &p1) && lin_iv(dy, -ax * dy - (Y - ay) * dx, -r * Ln, r * Ln, &q0, &q1)) {
                u = p0 > q0 ? p0 : q0; v = p1 < q1 ? p1 : q1;
                if (u <= v) { if (u < lo) lo = u; if (v > hi) hi = v; }
            }
        }
        if (lo > hi) continue;
        int xa = iceil(lo - o), xb = ifloor(hi - o);                         // pixel x: centre x + o in [lo, hi]
        if (xa <= xb) span(t, y, xa, xb + 1);
    }
}
// The same capsule without a square root or a division per row: the points are whole pixels and oy is 0, so a row's
// distance to an end is a whole number (half-widths from a table per radius) and the band's two edges are straight lines in
// it.  A magic circle's runes are ~280 such polylines a frame: 6.4 us each before (5900X), most of a circle's cost.
#define HW_MAX 24
static const double *half_widths(double r) {                              // hw[k] = half the disc's width k rows off its centre, < 0 = outside
    static struct { double r, hw[HW_MAX + 1]; } c[8]; static int n, next;
    for (int i = 0; i < n; i++) if (c[i].r == r) return c[i].hw;
    int i = n < 8 ? n++ : (next = (next + 1) % 8);
    c[i].r = r;
    for (int k = 0; k <= HW_MAX; k++) c[i].hw[k] = k <= r ? sqrt(r * r - (double)k * k) : -1.0;
    return c[i].hw;
}
static inline void fill_px(const target *t, uint8_t *row, int x0, int x1) {   // [x0, x1), already clipped
    if (t->bpp == 32) { uint32_t *p = (uint32_t *)row + x0; for (int x = x0; x < x1; x++) *p++ = t->c32; return; }
    uint8_t *p = row + x0 * 3, *e = row + x1 * 3;
    uint32_t w0 = t->c32 | ((uint32_t)t->b << 24), w1 = ((uint32_t)t->r << 8) | t->g | ((uint32_t)t->b << 16) | ((uint32_t)t->g << 24),
             w2 = t->r | ((uint32_t)t->b << 8) | ((uint32_t)t->g << 16) | ((uint32_t)t->r << 24);   // b g r b | g r b g | r b g r
    for (; e - p >= 12; p += 12) { memcpy(p, &w0, 4); memcpy(p + 4, &w1, 4); memcpy(p + 8, &w2, 4); }
    for (; p < e; p += 3) { p[0] = t->b; p[1] = t->g; p[2] = t->r; }
}
static void capsule_int(const target *t, int ax, int ay, int bx, int by, double r, const double *hw) {
    if (by < ay) { int q = ax; ax = bx; bx = q; q = ay; ay = by; by = q; }   // a = the upper end
    int R = (int)r, y0 = ay - R, y1 = by + R, dxi = bx - ax, dyi = by - ay;
    if (y0 < t->cl.top) y0 = t->cl.top;
    if (y1 > t->cl.bottom - 1) y1 = t->cl.bottom - 1;
    if (y0 > y1) return;
    double dx = dxi, dy = dyi, L2 = dx * dx + dy * dy, rL = r * sqrt(L2), o = g_pl_o, X = ax;
    // in u = x - ax, on the row e = y - ay:  0 <= dx u + dy e <= L2  (along)  and  |dy u - dx e| <= r L  (across)
    double ps = 0, p0 = -1e30, p1 = 1e30, qs = 0, q0 = -1e30, q1 = 1e30;     // each edge: base + slope * e
    if (dxi) { double k = 1.0 / dx; ps = -dy * k; p0 = dxi > 0 ? 0 : L2 * k; p1 = dxi > 0 ? L2 * k : 0; }
    if (dyi) { double k = 1.0 / dy; qs = dx * k; q0 = -rL * k; q1 = rL * k; }
    ptrdiff_t step = t->bu ? -(ptrdiff_t)t->stride : t->stride;
    uint8_t *row = t->bits + (ptrdiff_t)(t->bu ? t->H - 1 - y0 : y0) * t->stride;
    for (int y = y0; y <= y1; y++, row += step) {
        int ea = y - ay, eb = y - by, ka = ea < 0 ? -ea : ea, kb = eb < 0 ? -eb : eb;
        double lo = 1e30, hi = -1e30;
        if (ka <= R) { double h = hw[ka]; lo = X - h; hi = X + h; }
        if (kb <= R) { double h = hw[kb], c = bx; if (c - h < lo) lo = c - h; if (c + h > hi) hi = c + h; }
        if ((dxi || (ea >= 0 && eb <= 0)) && (dyi || ka <= R) && (dxi || dyi)) {
            double e = ea, u = p0 + ps * e, v = p1 + ps * e, a = q0 + qs * e, b = q1 + qs * e;
            if (a > u) u = a;
            if (b < v) v = b;
            if (u <= v) { u += X; v += X; if (u < lo) lo = u; if (v > hi) hi = v; }
        }
        if (lo > hi) continue;
        int xa = iceil(lo - o), xb = ifloor(hi - o) + 1;                    // pixel x: centre x + o in [lo, hi]
        if (xa < t->cl.left) xa = t->cl.left;
        if (xb > t->cl.right) xb = t->cl.right;
        if (xa < xb) fill_px(t, row, xa, xb);
    }
}
typedef BOOL (WINAPI *Polyline_t)(HDC, const POINT *, int);
static Polyline_t o_Polyline;
static volatile long g_pl_direct, g_pl_slow;
static int polyline_direct(HDC hdc, const POINT *pt, int n, const LOGPEN *lp) {
    target t;
    if (!target_get(hdc, lp->lopnColor, &t)) return 0;
    if (t.empty) return 1;
    double r = lp->lopnWidth.x / 2.0 + g_pl_dr;
    if (g_live == 2 && g_pl_oy == 0.0 && r < HW_MAX) {
        const double *hw = half_widths(r);
        for (int i = 0; i + 1 < n; i++) capsule_int(&t, pt[i].x, pt[i].y, pt[i + 1].x, pt[i + 1].y, r, hw);
        return 1;
    }
    if (n == 1) { capsule(&t, pt[0].x, pt[0].y, pt[0].x, pt[0].y, r); return 1; }
    for (int i = 0; i + 1 < n; i++) capsule(&t, pt[i].x, pt[i].y, pt[i + 1].x, pt[i + 1].y, r);
    return 1;
}
static BOOL WINAPI h_Polyline(HDC hdc, const POINT *pt, int n) {
    LOGPEN lp;
    LONGLONG t0 = qpc();
    BOOL ok;
    g_wide = 0;
    if (pt && n >= 2 && n <= 4096 && wide_pen(hdc, &lp) && g_live && polyline_direct(hdc, pt, n, &lp)) {
        InterlockedIncrement(&g_pl_direct);
        ok = TRUE;
    } else {
        InterlockedIncrement(&g_pl_slow);
        S.dirty = 1;
        ok = o_Polyline(hdc, pt, n);
        if (!g_live) GdiFlush();
    }
    took(g_wide ? GDI_LINE_WIDE : GDI_LINE_THIN, t0);
    return ok;
}

static int hook(HMODULE m, const char *name, void *det, void **orig) {
    void *t = m ? (void *)GetProcAddress(m, name) : NULL;
    return t && MH_CreateHook(t, det, orig) == MH_OK && MH_EnableHook(t) == MH_OK;
}

void gdifast_early_init(void) {
    // On everywhere by default: low-end PCs drop frames on the same circles (owner).  On Windows the surface DC
    // may not be a DIB: Arc then takes the FillRgn ring, Polyline GDI's own path.
    const char *m = config_get_str("gdi_fastarc", "on");
    int wine = bgmfix_under_wine();
    int on = !_stricmp(m, "off") || !strcmp(m, "0") ? 0 : 1;   // on / auto / anything else = on
    if (!on) { ml_log("[gdifast] off (gdi_fastarc=%s, wine=%d)", m, wine); return; }
    MH_STATUS s = MH_Initialize();
    if (s != MH_OK && s != MH_ERROR_ALREADY_INITIALIZED) { ml_log("[gdifast] MH_Initialize failed (%d)", s); return; }
    if (!wine) { g_pl_o = 0.0; g_pl_oy = 0.0; g_pl_dr = 0.0; }
    HMODULE gdi = LoadLibraryA("gdi32.dll");
    int a = hook(gdi, "Arc", (void *)h_Arc, (void **)&o_Arc);
    int p = hook(gdi, "Polyline", (void *)h_Polyline, (void **)&o_Polyline);
    ml_log("[gdifast] on (gdi_fastarc=%s, wine=%d): wide pens drawn as spans — Arc %s, Polyline %s", m, wine,
           a ? "hooked" : "FAILED", p ? "hooked" : "FAILED");
}

void gdifast_polyline_counts(long *direct, long *slow) {
    if (direct) *direct = g_pl_direct;
    if (slow) *slow = g_pl_slow;
}
void gdifast_counts(long *fast, long *slow, long *direct) {
    if (direct) *direct = g_direct;
    if (fast) *fast = g_fast;
    if (slow) *slow = g_slow;
}
