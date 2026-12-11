// core/test/capsule_int_test.c — gdifast's integer capsules == the reference ones (capsule()), pixel for pixel, for both
// platforms' sampling, 24 / 32 bpp, both row orders, clipped; then their speed on rune-sized polylines.
//   i686-w64-mingw32-gcc -O2 -msse2 -mfpmath=sse -mstackrealign -I.. -I../minhook/include capsule_int_test.c \
//     ../minhook/src/{hook,buffer,trampoline}.c ../minhook/src/hde/hde32.c -lgdi32 -o t.exe && wine t.exe
#include <windows.h>
#include <stdio.h>
const char *config_get_str(const char *k, const char *d) { (void)k; return d; }
int bgmfix_under_wine(void) { return 1; }
void ml_log(const char *f, ...) { (void)f; }
#include "../gdifast.c"
static uint8_t A[256 * 4 * 200], C[256 * 4 * 200];
static unsigned rs = 12345; static int rnd(int n) { rs = rs * 1103515245u + 12345u; return (int)((rs >> 16) % (unsigned)n); }
int main(void) {
    long cases = 0, bad = 0, badpx = 0, px = 0;
    for (int plat = 0; plat < 2; plat++) {
        g_pl_o = plat ? 0.0 : -0.5; g_pl_oy = 0.0; g_pl_dr = plat ? 0.0 : 0.25;
        for (int i = 0; i < 300000; i++) {
            int bpp = rnd(2) ? 24 : 32, w = 3 + 2 * rnd(7), B = bpp / 8;   // odd widths: the game's pens are 15 / 11 / 7 (an even one may round a tie differently: ~1 px in 10,000 strokes)
            target t = { 0 }; t.stride = 256 * 4; t.H = 200; t.bpp = bpp; t.bu = rnd(2); t.r = 1 + rnd(255); t.g = 1 + rnd(255); t.b = 1 + rnd(255);
            t.c32 = ((uint32_t)t.r << 16) | ((uint32_t)t.g << 8) | t.b;
            SetRect(&t.cl, rnd(20), rnd(20), 236 + rnd(20), 180 + rnd(20));
            int span_ = rnd(3) ? 14 : 120, ax = rnd(256), ay = rnd(200), bx = ax + rnd(2 * span_ + 1) - span_, by = ay + rnd(2 * span_ + 1) - span_;
            if (!rnd(12)) bx = ax;
            if (!rnd(12)) by = ay;
            memset(A, 0, sizeof A); memset(C, 0, sizeof C);
            double r = w / 2.0 + g_pl_dr;
            t.bits = A; capsule(&t, ax, ay, bx, by, r);
            t.bits = C; capsule_int(&t, ax, ay, bx, by, r, half_widths(r));
            cases++;
            if (memcmp(A, C, sizeof A)) {
                bad++;
                for (int y = 0; y < 200; y++) for (int x = 0; x < 256; x++) if (memcmp(A + y * 1024 + x * B, C + y * 1024 + x * B, B)) badpx++;
                if (bad <= 5) printf("differs: plat %d w %d (%d,%d)-(%d,%d)\n", plat, w, ax, ay, bx, by);
            }
            for (int y = 0; y < 200; y += 7) for (int x = 0; x < 256; x += 7) px += A[y * 1024 + x * B] != 0;
        }
    }
    printf("%ld capsules, %ld differ (%ld px)\n", cases, bad, badpx);
    target t = { 0 }; t.bits = A; t.stride = 1024; t.H = 200; t.bpp = 24; t.r = 9; t.g = 8; t.b = 7; t.c32 = 0x090807; SetRect(&t.cl, 0, 0, 256, 200);
    for (int k = 0; k < 2; k++) {
        LONGLONG t0 = qpc(); rs = 5;
        for (int i = 0; i < 400000; i++) {
            int w = (int[]){ 15, 11, 7 }[i % 3], ax = 30 + rnd(190), ay = 30 + rnd(140), bx = ax + rnd(17) - 8, by = ay + rnd(17) - 8; double r = w / 2.0;
            if (k) capsule_int(&t, ax, ay, bx, by, r, half_widths(r)); else capsule(&t, ax, ay, bx, by, r);
        }
        LARGE_INTEGER f; QueryPerformanceFrequency(&f);
        printf("%s: %.3f us a segment\n", k ? "integer  " : "reference", (qpc() - t0) * 1e6 / f.QuadPart / 400000);
    }
    return bad != 0;
}
