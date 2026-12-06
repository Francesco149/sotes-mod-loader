// core/test/gdifast_direct_test.c — gdifast's direct DIB fill == its FillRgn path, pixel for pixel (24 / 32 bpp,
// top-down / bottom-up, no clip / a clip rect / clipped away: must print "0 fail"); then the wide Polyline spans
// against Wine's own wide Polyline, sweeping the sampling (gdifast.c's g_pl_* defaults = the best line).
// Compiles gdifast.c in with stubs (same flags as the Makefile gives it):
//   i686-w64-mingw32-gcc -O2 -msse2 -mfpmath=sse -mstackrealign -I.. -I../minhook/include gdifast_direct_test.c \
//     ../minhook/src/hook.c ../minhook/src/buffer.c ../minhook/src/trampoline.c ../minhook/src/hde/hde32.c -lgdi32 && wine a.exe
#include <windows.h>
#include <stdio.h>
#include <math.h>
const char *config_get_str(const char *k, const char *d) { (void)k; return d; }
int bgmfix_under_wine(void) { return 1; }
void ml_log(const char *f, ...) { (void)f; }
#include "../gdifast.c"

static HDC mk(int bpp, int td, unsigned char **bits, int *stride) {
    BITMAPINFO bi = { { sizeof(BITMAPINFOHEADER), 320, td ? -240 : 240, 1, (WORD)bpp, BI_RGB } };
    HDC dc = CreateCompatibleDC(NULL);
    HBITMAP bm = CreateDIBSection(dc, &bi, DIB_RGB_COLORS, (void **)bits, NULL, 0);
    SelectObject(dc, bm);
    *stride = ((320 * bpp + 31) / 32) * 4;
    memset(*bits, 0x11, (size_t)*stride * 240);
    return dc;
}
int main(void) {
    int fails = 0, cases = 0;
    int bpps[] = { 24, 32 };
    for (int bi = 0; bi < 2; bi++) for (int td = 0; td < 2; td++) for (int clip = 0; clip < 3; clip++)
    for (int w = 2; w <= 15; w += 4) for (int sq = 1; sq <= 5; sq += 2) {
        unsigned char *a, *b; int sa, sb;
        HDC da = mk(bpps[bi], td, &a, &sa), db = mk(bpps[bi], td, &b, &sb);
        if (clip == 1) { IntersectClipRect(da, 40, 30, 200, 150); IntersectClipRect(db, 40, 30, 200, 150); }
        if (clip == 2) { IntersectClipRect(da, 300, 230, 310, 235); IntersectClipRect(db, 300, 230, 310, 235); }
        int l = 60, t = 120 - 18 * sq, r = 260, bb = 120 + 18 * sq;   // partly off the bitmap's top when sq = 5? no: 30
        l -= 70; r -= 0;                                             // and off its left edge
        const shape *sh = shape_for(r - l, bb - t, w);
        int ok = sh && fill_direct(da, sh, l, t, RGB(200, 100, 50));
        HRGN rg = ring_rgn(l, t, r, bb, w); HBRUSH br = CreateSolidBrush(RGB(200, 100, 50)); FillRgn(db, rg, br);
        int same = ok && !memcmp(a, b, (size_t)sa * 240);
        cases++;
        if (!same) {
            int n = 0, fx = -1, fy = -1, lx = 0, ly = 0, Bp = bpps[bi] / 8;
            for (int y = 0; y < 240; y++) for (int x = 0; x < 320; x++)
                if (memcmp(a + y * sa + x * Bp, b + y * sb + x * Bp, Bp)) { if (fx < 0) { fx = x; fy = y; } lx = x; ly = y; n++; }
            fails++; printf("FAIL bpp=%d td=%d clip=%d w=%d sq=%d direct=%d: %d px, first (%d,%d) last (%d,%d)\n", bpps[bi], td, clip, w, sq, ok, n, fx, fy, lx, ly);
        }
        DeleteObject(rg); DeleteObject(br); DeleteDC(da); DeleteDC(db);
    }
    printf("%d cases, %d fail\n", cases, fails);

    // Polyline: Wine's own wide Polyline vs the capsule spans (pentagrams like the circles', and odd angles)
    double os[] = { -0.5, 0.0, 0.5 }, drs[] = { 0.0, 0.25, 0.5 };
    double best = 1e9, bo = 0, boy = 0, bd = 0;
    for (int oi = 0; oi < 3; oi++) for (int oj = 0; oj < 3; oj++) for (int di = 0; di < 3; di++) {
        g_pl_o = os[oi]; g_pl_oy = os[oj]; g_pl_dr = drs[di];
        long diff = 0, px = 0;
        for (int w = 3; w <= 15; w += 4) for (int sh = 0; sh < 6; sh++) {
            unsigned char *a, *b; int sa, sb;
            HDC da = mk(32, 1, &a, &sa), db = mk(32, 1, &b, &sb);
            POINT pt[12]; int n = 0;
            if (sh < 3) {                                   // a pentagram, rotated
                double R = 60 + sh * 15, ph = sh * 0.37;
                for (int k = 0; k <= 5; k++) { double an = ph + k * 2 * 2 * 3.14159265 / 5; pt[n].x = (LONG)(160 + R * cos(an)); pt[n].y = (LONG)(120 + R * sin(an) * (sh == 2 ? 0.5 : 1)); n++; }
            } else {                                        // zig-zags at odd angles
                for (int k = 0; k < 5; k++) { pt[n].x = 30 + k * 60; pt[n].y = 120 + ((k & 1) ? 1 : -1) * (sh * 13 - 20); n++; }
            }
            HPEN pen = CreatePen(PS_SOLID, w, RGB(200, 100, 50)); SelectObject(da, pen);
            Polyline(da, pt, n);
            LOGPEN lp = { PS_SOLID, { w, 0 }, RGB(200, 100, 50) };
            polyline_direct(db, pt, n, &lp);
            for (int i = 0; i < 320 * 240; i++) { int A = ((unsigned *)a)[i] != 0x11111111u, B = ((unsigned *)b)[i] != 0x11111111u; diff += A != B; px += A; }
            DeleteObject(pen); DeleteDC(da); DeleteDC(db);
        }
        if (diff < best) { best = diff; bo = g_pl_o; boy = g_pl_oy; bd = g_pl_dr; printf("polyline ox=%.2f oy=%.2f dr=%+.2f: %ld of %ld stroke px differ (%.2f%%)\n", g_pl_o, g_pl_oy, g_pl_dr, diff, px, 100.0 * diff / px); }
    }
    printf("best polyline: ox=%.2f oy=%.2f dr=%+.2f\n", bo, boy, bd);

    // timing, a frame with three circles: 36 wide Arcs + 36 wide 6-point pentagrams, GDI vs the direct spans
    {
        unsigned char *a; int sa; HDC d = mk(24, 1, &a, &sa);
        int rads[4] = { 64, 76, 92, 96 }, wd[3] = { 15, 11, 7 };
        HPEN pens[3]; for (int k = 0; k < 3; k++) pens[k] = CreatePen(PS_SOLID, wd[k], RGB(200, 100, 50));
        POINT st[6]; for (int k = 0; k <= 5; k++) { double an = k * 4 * 3.14159265 / 5; st[k].x = (LONG)(160 + 90 * cos(an)); st[k].y = (LONG)(120 + 90 * sin(an)); }
        LARGE_INTEGER f, t0, t1, t2; QueryPerformanceFrequency(&f);
        QueryPerformanceCounter(&t0);
        for (int it = 0; it < 50; it++) for (int c = 0; c < 3; c++) for (int k = 0; k < 3; k++) { SelectObject(d, pens[k]);
            for (int r = 0; r < 4; r++) Arc(d, 160 - rads[r], 120 - rads[r], 160 + rads[r], 120 + rads[r], 0, 0, 0, 0);
            for (int r = 0; r < 4; r++) Polyline(d, st, 6); }
        QueryPerformanceCounter(&t1);
        for (int it = 0; it < 50; it++) for (int c = 0; c < 3; c++) for (int k = 0; k < 3; k++) { SelectObject(d, pens[k]);
            LOGPEN lp = { PS_SOLID, { wd[k], 0 }, RGB(200, 100, 50) };
            for (int r = 0; r < 4; r++) { const shape *sh = shape_for(2 * rads[r], 2 * rads[r], wd[k]); fill_direct(d, sh, 160 - rads[r], 120 - rads[r], lp.lopnColor); }
            for (int r = 0; r < 4; r++) polyline_direct(d, st, 6, &lp); }
        QueryPerformanceCounter(&t2);
        printf("per frame (3 circles: 36 wide Arcs + 36 wide pentagrams): GDI %.2f ms, direct %.2f ms\n",
               (t1.QuadPart - t0.QuadPart) * 1000.0 / f.QuadPart / 50, (t2.QuadPart - t1.QuadPart) * 1000.0 / f.QuadPart / 50);
    }
    return fails != 0;
}
