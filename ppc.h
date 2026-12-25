/* Runtime state and helpers for code produced by lift.py (Gekko / PowerPC 750CL). Big-endian guest memory. */
#include <stdint.h>
#include <string.h>
#include <stdlib.h>
#include <stdio.h>
#include <math.h>
#include <setjmp.h>
#ifdef _WIN32                                /* plain jumps: no unwinding through the lifted code or between fibers */
#undef setjmp
#define setjmp(b) _setjmp((b), 0)
#endif

typedef struct {
    uint32_t r[32];
    double f[32], ps1[32];
    uint32_t cr, lr, ctr, ca, so, msr;
    uint32_t spr[1024];
} CPU;

#define RAM_SIZE 0x01800000u                 /* 24 MB at 0x80000000 */
extern uint8_t ram[];
#define MMIO_SIZE 0x10000u                   /* hardware registers at 0xCC000000: plain storage, no devices */
#define LCACHE_SIZE 0x4000u                  /* locked cache at 0xE0000000 */
extern uint8_t mmio[], lcache[];
extern uint32_t mmio_last, mmio_repeat;
extern uint32_t trace_ring[1 << 20], trace_n;     /* addresses of the last functions entered */
#define ENTER(a) (trace_ring[trace_n++ & 0xfffff] = (a))
#include "devices.h"
extern uint64_t timebase;
extern uint32_t poll_count;
extern int variant;                          /* which of the game versions in this program runs (lift.py) */
extern int show_logos, hidden;                /* startup choices, see runtime.c */
void guest_poll(CPU* c);
#include <setjmp.h>
jmp_buf* thread_savepoint(CPU* c);
void thread_resumed(CPU* c);                     /* interrupts and timers: runtime.c */
#define POLL(c) do { if (!--poll_count) guest_poll(c); } while (0)
static inline uint64_t mftb(void) { return timebase += 97; }
typedef void (*guest_fn)(CPU*);
void dispatch(CPU* c, uint32_t addr);        /* call through a guest address */
void trap(CPU* c, uint32_t pc, const char* why);
const char* guest_name(uint32_t addr);       /* 0 if no function starts there */

static inline uint8_t* mp(CPU* c, uint32_t a, uint32_t n) {
    uint32_t o = a & 0x3fffffffu;            /* cached (0x8...) and uncached (0xC...) mirrors */
    if (o <= RAM_SIZE - n) return ram + o;
    if (a - 0xcc000000u <= MMIO_SIZE - n) {
        mmio_repeat = a == mmio_last ? mmio_repeat + 1 : 0;
        mmio_last = a;
        if (mmio_repeat > 100000) trap(c, a, "polling a hardware register that never changes");
        device_poll(mmio + (a - 0xcc000000u), a - 0xcc000000u);
        return mmio + (a - 0xcc000000u);
    }
    if (a - 0xe0000000u <= LCACHE_SIZE - n) return lcache + (a - 0xe0000000u);
    trap(c, a, "memory access outside RAM");
    return ram;
}
static inline uint32_t r8(CPU* c, uint32_t a) { return *mp(c, a, 1); }
static inline uint32_t r16(CPU* c, uint32_t a) { uint8_t* p = mp(c, a, 2); return (p[0] << 8) | p[1]; }
static inline uint32_t r32(CPU* c, uint32_t a) {
    uint8_t* p = mp(c, a, 4);
    return ((uint32_t)p[0] << 24) | (p[1] << 16) | (p[2] << 8) | p[3];
}
static inline uint64_t r64(CPU* c, uint32_t a) { return ((uint64_t)r32(c, a) << 32) | r32(c, a + 4); }
void gx_fifo(uint32_t v, int n);            /* gx.c */
#define IS_FIFO(a) ((a) - 0xcc008000u < 32)
static inline void w8(CPU* c, uint32_t a, uint32_t v) { if (IS_FIFO(a)) { gx_fifo(v, 1); return; } *mp(c, a, 1) = (uint8_t)v; }
static inline void w16(CPU* c, uint32_t a, uint32_t v) { if (IS_FIFO(a)) { gx_fifo(v, 2); return; } uint8_t* p = mp(c, a, 2); p[0] = v >> 8; p[1] = v; }
static inline void w32(CPU* c, uint32_t a, uint32_t v) {
    if (IS_FIFO(a)) { gx_fifo(v, 4); return; }
    uint8_t* p = mp(c, a, 4);
    p[0] = v >> 24; p[1] = v >> 16; p[2] = v >> 8; p[3] = v;
}
static inline void w64(CPU* c, uint32_t a, uint64_t v) { w32(c, a, v >> 32); w32(c, a + 4, (uint32_t)v); }

/* the CPU's locked-cache DMA (DMA_U = memory address + length high bits, DMA_L = cache address, direction, length low, go) */
static inline void lc_dma(CPU* c) {
    uint32_t u = c->spr[922], l = c->spr[923];
    if (!(l & 2)) return;
    uint32_t n = (u & 31) << 2 | (l >> 2 & 3), mem = u & ~31u, lc = l & ~31u;
    n = (n ? n : 128) * 32;
    if (l & 16) memcpy(mp(c, lc, n), mp(c, mem | 0x80000000u, n), n);
    else memcpy(mp(c, mem | 0x80000000u, n), mp(c, lc, n), n);
    c->spr[923] &= ~2u;
}
static inline double u2d(uint64_t u) { double d; memcpy(&d, &u, 8); return d; }
static inline uint64_t d2u(double d) { uint64_t u; memcpy(&u, &d, 8); return u; }
static inline double u2f(uint32_t u) { float f; memcpy(&f, &u, 4); return f; }
static inline uint32_t f2u(double d) { float f = (float)d; uint32_t u; memcpy(&u, &f, 4); return u; }

static inline uint32_t rotl(uint32_t v, unsigned n) { n &= 31; return n ? (v << n) | (v >> (32 - n)) : v; }
static inline void setcr(CPU* c, int field, uint32_t v) {
    int sh = 28 - 4 * field;
    c->cr = (c->cr & ~(0xFu << sh)) | (v << sh);
}
static inline void cmps(CPU* c, int f, int32_t a, int32_t b) { setcr(c, f, (a < b ? 8 : a > b ? 4 : 2) | c->so); }
static inline void cmpu(CPU* c, int f, uint32_t a, uint32_t b) { setcr(c, f, (a < b ? 8 : a > b ? 4 : 2) | c->so); }
static inline void fcmp(CPU* c, int f, double a, double b) { setcr(c, f, a < b ? 8 : a > b ? 4 : a == b ? 2 : 1); }
static inline uint32_t crbit(CPU* c, int b) { return (c->cr >> (31 - b)) & 1; }
static inline void setbit(CPU* c, int b, uint32_t v) { c->cr = (c->cr & ~(0x80000000u >> b)) | ((v & 1) << (31 - b)); }
static inline void rc(CPU* c, uint32_t v) { cmps(c, 0, (int32_t)v, 0); }
static inline uint32_t cntlz(uint32_t v) { return v ? (uint32_t)__builtin_clz(v) : 32; }
/* a + b + carry, setting XER[CA] */
static inline uint32_t addc(CPU* c, uint32_t a, uint32_t b, uint32_t cin) {
    uint64_t s = (uint64_t)a + b + cin;
    c->ca = (uint32_t)(s >> 32);
    return (uint32_t)s;
}
static inline uint32_t sraw(CPU* c, uint32_t v, uint32_t n) {
    n &= 63;
    int32_t s = (int32_t)v;
    if (n > 31) { c->ca = s < 0; return (uint32_t)(s >> 31); }
    c->ca = s < 0 && n && (v << (32 - n)) != 0;
    return (uint32_t)(s >> n);
}
static inline uint32_t divw(uint32_t a, uint32_t b) {
    if (b == 0 || (a == 0x80000000u && b == 0xffffffffu)) return (int32_t)a < 0 ? 0xffffffffu : 0;
    return (uint32_t)((int32_t)a / (int32_t)b);
}
static inline uint32_t fctiw(double d, int toward_zero) {
    if (d != d) return 0x80000000u;
    if (d >= 2147483647.0) return 0x7fffffffu;
    if (d <= -2147483648.0) return 0x80000000u;
    return (uint32_t)(int32_t)(toward_zero ? d : nearbyint(d));
}
/* paired-single quantized load/store: type 0 float, 4 u8, 5 u16, 6 s8, 7 s16 */
static inline double psq_get(CPU* c, uint32_t a, int type, int scale, int* size) {
    float k = scale > 31 ? (float)(1u << ((64 - scale) & 31)) : 1.0f / (float)(1u << scale);
    switch (type) {
    case 4: *size = 1; return (float)r8(c, a) * k;
    case 5: *size = 2; return (float)r16(c, a) * k;
    case 6: *size = 1; return (float)(int8_t)r8(c, a) * k;
    case 7: *size = 2; return (float)(int16_t)r16(c, a) * k;
    default: *size = 4; return u2f(r32(c, a));
    }
}
static inline int psq_put(CPU* c, uint32_t a, double v, int type, int scale) {
    double s = scale > 31 ? v / (double)(1u << ((64 - scale) & 31)) : v * (double)(1u << scale);
    #define CLAMP(lo, hi) (s != s ? 0 : s < (lo) ? (lo) : s > (hi) ? (hi) : (int32_t)s)
    switch (type) {
    case 4: w8(c, a, CLAMP(0, 255)); return 1;
    case 5: w16(c, a, CLAMP(0, 65535)); return 2;
    case 6: w8(c, a, CLAMP(-128, 127)); return 1;
    case 7: w16(c, a, CLAMP(-32768, 32767)); return 2;
    default: w32(c, a, f2u(v)); return 4;
    }
    #undef CLAMP
}
