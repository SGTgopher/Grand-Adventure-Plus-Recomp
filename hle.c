/* Guest functions replaced by host code (names listed in hle.txt). */
#include "out/funcs.h"

/* OSReport: the game's debug print, so we can read what it says while starting */
void hle_OSReport(CPU* c) {
    uint32_t p = c->r[3];
    int gr = 4, fr = 1;
    fputs("[game] ", stdout);
    for (int ch; (ch = r8(c, p)) != 0; p++) {
        if (ch != '%') { putchar(ch); continue; }
        char spec[32] = "%";
        int n = 1;
        while (n < 30 && (ch = r8(c, ++p)) != 0) {
            if (ch != 'l' && ch != 'h') spec[n++] = ch;
            if (strchr("diuxXcspfge%", ch)) break;
        }
        spec[n] = 0;
        if (ch == '%') putchar('%');
        else if (strchr("fge", ch)) printf(spec, c->f[fr++]);
        else if (ch == 's') {
            char s[256];
            uint32_t a = c->r[gr++], i = 0;
            while (i < 255 && (s[i] = r8(c, a + i)) != 0) i++;
            s[i] = 0;
            printf(spec, s);
        } else printf(spec, c->r[gr++]);
    }
}

/* Wait for the graphics chip to finish: there is none yet (drawing commands are discarded), so it has finished. */
unsigned long stat_frames;
void gx_frame(unsigned long);
/* TRACE="3000,3100": at those frames write which functions ran since the previous frame to frames/trace_N.txt */
static void trace_frame(void) {
    static uint32_t mark;
    const char* t = getenv("TRACE");
    for (; t; t = strchr(t, ','), t = t ? t + 1 : 0)
        if (strtoul(t, 0, 10) == stat_frames) {
            char name[64];
            snprintf(name, sizeof name, "frames/trace_%06lu.txt", stat_frames);
            FILE* f = fopen(name, "w");
            for (uint32_t i = mark; f && i != trace_n; i++) fprintf(f, "%08X\n", trace_ring[i & 0xfffff]);
            if (f) fclose(f);
        }
    mark = trace_n;
}
void prof_frame(unsigned long frame);
void pause_here(void);
void hle_GXDrawDone(CPU* c) { (void)c; gx_frame(++stat_frames); trace_frame(); prof_frame(stat_frames); pause_here(); }

/* The game's opening goes through steps: 0 read the memory card, 1 logos, 2 movie (this makes the step's object). */
void orig_fn_8016CC40(CPU*);
void startup_hide(int on);
void gx_drain(void);
extern int only43;                           /* gpu.c */
void hle_fn_8016CC40(CPU* c) {
    if (c->r[3] == 3 && c->r[4] == 2 && getenv("INTRO") && !strcmp(getenv("INTRO"), "0")) {
        /* no opening movie: a step that has already ended takes its place (the memory card's, with nothing to do) */
        if (only43) { gx_drain(); only43 = 0; }
        c->r[4] = 0;
        orig_fn_8016CC40(c);
        uint32_t task = c->r[3], own = r32(c, task + 20);
        w32(c, own, task);                   /* not 0: ended.  The movie's own ending also looks here, for a task to end */
        w32(c, own + 12, 0);                 /* what to do each frame */
        w32(c, task + 12, 0x801d6ef4);       /* the movie's ending: it is what tells the game to go on to the title */
        return;
    }
    startup_hide(c->r[3] == 3 && c->r[4] == 0);
    int now = c->r[3] == 3 && (c->r[4] == 1 || c->r[4] == 2) ? c->r[4] : 0;
    if (now != only43) { gx_drain(); only43 = now; }
    orig_fn_8016CC40(c);
}

/* Draws a menu sprite: +14 its texture group, +18 the slot in it.  The original looks whether the slot exists, not whether its picture is there yet: a
   thread of the game unpacks them meanwhile, and normally wins.  On a PC that is busy it may not (the portraits of the character select), and
   the game stopped at address 0.  Until the picture is there the sprite is left out. */
void orig_fn_801C8488(CPU*);
void hle_fn_801C8488(CPU* c) {
    int group = (int16_t)r32(c, c->r[3] + 12), slot = (int16_t)r32(c, c->r[3] + 16);
    uint32_t table = group >= 0 && group < 64 ? r32(c, 0x803e3248u + 4 * group) : 0, first = table ? r32(c, table) : 0;
    if (first && !r32(c, first + 24 * slot)) {
        static int told;
        if (!told++) printf("[host] a picture of the menu is not loaded yet: drawn later\n");
        return;
    }
    orig_fn_801C8488(c);
}

/* The main loop's drawing, and the last call of its step: realdraw.c (REAL) draws in between instead */
void orig_fn_80258EE8(CPU*);
void orig_fn_80252030(CPU*);
void real_step(CPU*);
int real_skips(void);
void hle_fn_80258EE8(CPU* c) { if (!real_skips()) orig_fn_80258EE8(c); }
void hle_fn_80252030(CPU* c) {
    int step = c->lr == 0x8007f3bcu;
    orig_fn_80252030(c);
    if (step) real_step(c);
}

/* All the game's memory is given out here (size, heap, label): realdraw.c forgets what it knew about the place */
void orig_fn_802BC2C4(CPU*);
void real_new(uint32_t at, uint32_t size);
void hle_fn_802BC2C4(CPU* c) {
    uint32_t size = c->r[3];
    orig_fn_802BC2C4(c);
    if (c->r[3]) real_new(c->r[3], size);
}

/* GXSetProjection(matrix, type).  Grand Adventure+'s Widescreen setting (bits 3-4 of an options byte) means here "stretch 2D over the
   width"; it goes to the renderer in the stream, in a register the console does not have.  Some 2D is drawn with 3D cameras: the
   patcher's own list (its widescreen.py).  2 = this is one of them, 1 = stretch what is flat, 0 = no; 3 = not stretched, and the menu
   text's camera, which keeps things waiting beyond the edge of 4:3 ("Press START"): nothing of it may show at the sides. */
void orig_thunk_FUN_80411aa8(CPU*);
void gx_fifo(uint32_t v, int n);
void hle_thunk_FUN_80411aa8(CPU* c) {
    static uint32_t sent;
    static const uint32_t cameras[] = {0x8040e31c, 0x8040e35c, 0x8040e34c, 0x8040e33c, 0x8040e30c, 0x8040e2ec, 0x8040e32c, 0x8040e25c};
    uint32_t v = 0, matrix = c->r[3], options = r32(c, c->r[13] - 30640);
    if (r32(c, 0x80216c4c) >> 26 == 18 && options >= 0x80000000u && (r8(c, options + 1832) & 0x18) == 0x10
        && matrix != 0x8040e3b4) {                              /* not the camera that takes the fighters' shadows */
        v = 1;
        for (int i = 0; i < 8; i++) if (cameras[i] == matrix) v = 2;
    }
    if (!v && matrix == 0x8040e34c) v = 3;
    if (v != sent) { gx_fifo(0x61, 1); gx_fifo(0xee000000u | v, 4); sent = v; }
    orig_thunk_FUN_80411aa8(c);
}
