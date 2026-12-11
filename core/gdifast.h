// core/gdifast.h — faster GDI paths for Wine / Proton: the magic circles' wide-pen Arc as a ring fill.  See gdifast.c.
#ifndef OSS_GDIFAST_H
#define OSS_GDIFAST_H

void gdifast_early_init(void);               // loader thread, before the game boots; gdi_fastarc=on|off (default on)
void gdifast_counts(long *fast, long *slow, long *direct);  // wide Arcs filled by FillRgn / passed to the real Arc / written into the DIB

void gdifast_polyline_counts(long *direct, long *slow);  // wide Polylines written as spans / passed to GDI

#include <windows.h>
#ifdef __cplusplus
extern "C" {
#endif
// A DirectDraw surface's GetDC gave the game `dc`, untouched (no origin shift) / NULL at ReleaseDC (core/gfx.c).
void gdifast_session(HDC dc);
void gdifast_gdi_drew(void);   // GDI drew on the session's DC outside our hooks (text)
// Dev A/B (tests/bench/circles.lua): the mode live — 0 GDI, 1 fast paths asking GDI per stroke, 2 per session (default),
// -1 = query; returns it, -1 = not hooked (gdi_fastarc=off).  Time and count per kind of call, in every mode.
enum { GDI_ARC_WIDE, GDI_ARC_THIN, GDI_LINE_WIDE, GDI_LINE_THIN, GDI_DC, GDI_TEXT, GDI_NKIND };
int gdifast_live(int mode);
double gdifast_ms(int kind, long *n);
long long gdifast_clock(void);
void gdifast_took(int kind, long long t0);
#ifdef __cplusplus
}
#endif
#endif
