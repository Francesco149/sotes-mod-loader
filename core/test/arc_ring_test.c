// core/test/arc_ring_test.c — gdifast's ring shape (same formula as gdifast.c ring_rgn) vs the real wide-pen Arc, pixel by pixel (run under wine and on
// Windows).  Sizes / widths are the game's magic circles (rings 64 / 76 / 92 / 96 px radius x scale, squashed by the
// opening animation; pens 15 / 11 / 7).  Prints the differing pixels per case; writes arc_<case>_{real,ring}.bmp
// when OUT is given.   i686-w64-mingw32-gcc -O2 arc_ring_test.c -lgdi32 -o arc_ring_test.exe && wine arc_ring_test.exe
#include <windows.h>
#include <stdio.h>

#define W 300
#define H 300

static HDC mkdc(HBITMAP *bm, unsigned **bits) {
    BITMAPINFO bi = { { sizeof(BITMAPINFOHEADER), W, -H, 1, 32, BI_RGB } };
    HDC dc = CreateCompatibleDC(NULL);
    *bm = CreateDIBSection(dc, &bi, DIB_RGB_COLORS, (void **)bits, NULL, 0);
    SelectObject(dc, *bm);
    memset(*bits, 0, W * H * 4);
    return dc;
}

static void ring(HDC hdc, int l, int t, int r, int b, int w, COLORREF c) {   // = gdifast.c h_Arc's fast path
    int ho = w / 2, hi = (w + 1) / 2;
    HRGN rg = CreateEllipticRgn(l - ho, t - ho, r + ho + 1, b + ho + 1);
    if (r - l > 2 * hi && b - t > 2 * hi) {
        HRGN hole = CreateEllipticRgn(l + hi, t + hi, r - hi + 1, b - hi + 1);
        CombineRgn(rg, rg, hole, RGN_DIFF); DeleteObject(hole);
    }
    HBRUSH br = CreateSolidBrush(c); FillRgn(hdc, rg, br); DeleteObject(br); DeleteObject(rg);
}

static void save(const char *fn, unsigned *bits) {
    FILE *f = fopen(fn, "wb"); if (!f) return;
    BITMAPFILEHEADER fh = { 0x4d42, sizeof fh + sizeof(BITMAPINFOHEADER) + W * H * 4, 0, 0, sizeof fh + sizeof(BITMAPINFOHEADER) };
    BITMAPINFOHEADER ih = { sizeof ih, W, -H, 1, 32, BI_RGB };
    fwrite(&fh, sizeof fh, 1, f); fwrite(&ih, sizeof ih, 1, f); fwrite(bits, 4, W * H, f); fclose(f);
}

int main(int argc, char **argv) {
    const char *out = argc > 1 ? argv[1] : NULL;
    int rads[] = { 64, 76, 92, 96, 40 }, widths[] = { 15, 11, 7, 3, 2 }, squash[] = { 500, 350, 120, 20 };
    long tot = 0, totpx = 0; int n = 0;
    for (int ri = 0; ri < 5; ri++) for (int wi = 0; wi < 5; wi++) for (int si = 0; si < 4; si++) {
        int rx = rads[ri], ry = rx * squash[si] / 500, cx = 150, cy = 150, w = widths[wi];
        HBITMAP b1, b2; unsigned *p1, *p2;
        HDC d1 = mkdc(&b1, &p1), d2 = mkdc(&b2, &p2);
        HPEN pen = CreatePen(PS_SOLID, w, RGB(255, 255, 255)); SelectObject(d1, pen);
        Arc(d1, cx - rx, cy - ry, cx + rx, cy + ry, 0, 0, 0, 0);
        ring(d2, cx - rx, cy - ry, cx + rx, cy + ry, w, RGB(255, 255, 255));
        long diff = 0, px = 0;
        for (int i = 0; i < W * H; i++) { diff += (p1[i] & 0xffffff) != (p2[i] & 0xffffff); px += (p1[i] & 0xffffff) != 0; }
        printf("r=%3d ry=%3d w=%2d: real %6ld px, differ %5ld (%.1f%%)\n", rx, ry, w, px, diff, px ? 100.0 * diff / px : 0.0);
        tot += diff; totpx += px; n++;
        if (out && ri == 0 && si <= 2) {
            char fn[MAX_PATH];
            sprintf(fn, "%s\\arc_r%d_s%d_w%d_real.bmp", out, rx, squash[si], w); save(fn, p1);
            sprintf(fn, "%s\\arc_r%d_s%d_w%d_ring.bmp", out, rx, squash[si], w); save(fn, p2);
        }
        DeleteObject(pen); DeleteDC(d1); DeleteDC(d2); DeleteObject(b1); DeleteObject(b2);
    }
    // timing: the game's worst frame-ish (4 rings x 3 wide pens, x 3 circles)
    HBITMAP bt; unsigned *pt; HDC dt = mkdc(&bt, &pt);
    HPEN pens[3] = { CreatePen(PS_SOLID, 15, 0x804030), CreatePen(PS_SOLID, 11, 0xa06040), CreatePen(PS_SOLID, 7, 0xc08060) };
    LARGE_INTEGER f, a, b, c; QueryPerformanceFrequency(&f);
    QueryPerformanceCounter(&a);
    for (int it = 0; it < 20; it++) for (int k = 0; k < 3; k++) for (int p = 0; p < 3; p++) { SelectObject(dt, pens[p]);
        for (int r = 0; r < 4; r++) Arc(dt, 150 - rads[r], 150 - rads[r], 150 + rads[r], 150 + rads[r], 0, 0, 0, 0); }
    QueryPerformanceCounter(&b);
    for (int it = 0; it < 20; it++) for (int k = 0; k < 3; k++) for (int p = 0; p < 3; p++)
        for (int r = 0; r < 4; r++) ring(dt, 150 - rads[r], 150 - rads[r], 150 + rads[r], 150 + rads[r], 15 - 4 * p, 0x804030);
    QueryPerformanceCounter(&c);
    printf("%d cases: %ld of %ld stroke px differ (%.2f%%)\n", n, tot, totpx, 100.0 * tot / totpx);
    printf("per frame (36 wide Arcs): real %.2f ms, ring %.2f ms\n",
           (b.QuadPart - a.QuadPart) * 1000.0 / f.QuadPart / 20, (c.QuadPart - b.QuadPart) * 1000.0 / f.QuadPart / 20);
    return 0;
}
