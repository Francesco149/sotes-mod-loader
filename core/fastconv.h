// core/fastconv.h — the sprite sheets' 8 → 24-bit depth conversion (bs_5b74f0) as a table loop: room-entry stalls.
// See fastconv.c.
#ifndef OSS_FASTCONV_H
#define OSS_FASTCONV_H
void fastconv_init(void);   // after sym_init (loader thread); sprite_fastconv = on (default) | off | verify
void fastconv_stats(long *fast, long *slow, long *px, double *ms, long *bad);
#endif
