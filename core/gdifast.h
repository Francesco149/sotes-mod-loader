// core/gdifast.h — faster GDI paths for Wine / Proton: the magic circles' wide-pen Arc as a ring fill.  See gdifast.c.
#ifndef OSS_GDIFAST_H
#define OSS_GDIFAST_H

void gdifast_early_init(void);               // loader thread, before the game boots; gdi_fastarc=on|off (default on)
void gdifast_counts(long *fast, long *slow, long *direct);  // wide Arcs filled by FillRgn / passed to the real Arc / written into the DIB

void gdifast_polyline_counts(long *direct, long *slow);  // wide Polylines written as spans / passed to GDI

#endif
