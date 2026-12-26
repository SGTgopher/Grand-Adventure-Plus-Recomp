/* A graphics layer other than OpenGL.  gpu.c writes every frame down first (interp.h) and plays it back through these calls; OpenGL is
   built into gpu.c, the others are a table each: card_d3d11.c, card_vulkan.c.  No <windows.h> here: it must not meet the lifted code. */
#include <stdint.h>

/* a finished vertex */
typedef struct { float pos[4], col[2][4], tc[4][2]; } Out;
/* everything a batch of triangles is drawn with */
typedef struct {
    int nstage, alogic, atest[4], cin[16][4], ain[16][4], cop[16][4], aop[16][4], ord[16][4];
    float kc[16][4], creg[4][4];
    unsigned tex[8];
    uint32_t mode[8], src[8], z, cm;
    int cull, sc[4], ztype;                      /* ztype: 0 depth as drawn, else (operation << 2 | format) of the depth texture */
    float zbias;
} State;

/* what a recorded frame needs on the card; slot = which of the lists it is, serial = changes when its contents do */
typedef struct {
    int slot; unsigned serial, number;
    const Out* v; int nv; const float* from;
    const uint32_t *dyn, *num, *xf; int ndyn, nnum, nxf;
} CardList;
typedef struct { int w, h; const uint32_t* px; int fresh, x, y, pw, ph; float u, v; } CardLabel;      /* the frame counter; x, y from the top left */

typedef struct {
    const char* name;
    int (*open)(void);                           /* 0 = this PC cannot */
    void (*window)(void* hwnd);                  /* shows it black */
    void (*targets)(int w, int h, int samples, int win_w, int win_h);
    /* any thread */
    unsigned (*texture)(int w, int h, void* px, int mips);              /* px 0: something to copy into; mips: takes px over and frees it */
    void (*drop)(unsigned id, unsigned number);  /* not used by any list recorded after this one */
    void (*arena)(unsigned at, unsigned texels, const void* data);      /* these two before the next begin() */
    void (*numbers)(unsigned at, unsigned n, const void* data);
    /* the thread that draws, one at a time */
    void (*begin)(const CardList* now, const CardList* before, float part);
    void (*state)(const State* s, int mesh);
    void (*draw)(int first, int count);
    void (*mesh)(const int* at, const int* was, const int* kind, const float* view, int first, int count);
    void (*copy)(unsigned id, const int* swizzle, const int* rect, int pw, int ph);
    void (*clear)(const int* rect, const float* rgba, float depth);
    void (*rescale)(unsigned from, unsigned to, int w, int h);
    int (*ready)(int ms);                        /* the screen takes another picture */
    void (*compose)(const int* src, const int* dst, int sides);         /* the finished picture, win_w x win_h; sides: draw its edge columns out */
    void (*read)(uint8_t* rgb);                  /* that picture, bottom row first */
    int (*show)(int client_w, int client_h, const CardLabel* label);    /* 0 = not shown, the screen was busy */
    void (*finish)(void);
    void (*report)(char* text, int max);         /* for the log, since the last one */
} Card;
extern const Card card_d3d11, card_vulkan;
