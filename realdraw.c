/* "Native" frame rates above 60 (experimental; FPS=<pictures a second> NATIVE=1, real_cap): in fights the game's own drawing code draws every picture, for its own moment between two steps.
   The game works in steps of a 60th of a second.  A step leaves every joint, camera and effect as numbers in memory; drawing only reads them (and works out
   skins, shadows and what is in view from them).  So: after a step, look which numbers it changed; for each picture put them where they are at that moment,
   let the game draw, and put them back.  Joints and cameras are matrices: those are turned, not slid.  The game's one drawing a step is left out.
   The picture is one step behind, like the in-between ones of interp.h, which this takes the place of.  Fights only; elsewhere 60. */
#pragma GCC optimize("O3")
#include "out/funcs.h"
#include "out/addrs.h"
#if defined _WIN32 || defined PLAT
#include "plat.h"
#endif
extern int hidden, paused;
extern uint64_t timebase;
extern unsigned long stat_frames;
uint64_t real_clock(uint64_t* retrace);           /* runtime.c: now, and when the screen last came round; 40.5 MHz */
void guest_poll(CPU* c);
void gx_fifo(uint32_t v, int n);
void gx_drain(void);

#define TICKS 675000                             /* a step */
#define WORDS (RAM_SIZE / 4)
#define PAGE 1024                                /* words */
uint8_t is_float[WORDS], float_gen;              /* which picture's drawing loaded it last as a floating point number (ppc.h, rfl).  Only what one of the
                                                    latest did is ever moved: other data can look like a number, and memory is used again for other things */
static uint8_t gen = 1;
#define FLOAT(w) (is_float[w] && (uint8_t)(gen - is_float[w]) < 5)
static int pages;                                /* looked through in the last step */
static uint32_t was[WORDS];                      /* memory after the step before, as it lies there (big endian) */
static uint8_t page_on[WORDS / PAGE];            /* a drawing has read numbers from it */
static uint8_t kind[WORDS];                      /* 0 not looked at, 1 a matrix begins here, 2 a plain number */
typedef struct { uint32_t at, a, b; float x, y; } Num;
typedef struct { uint32_t at, raw[12]; int turned; float a[12], b[12], qa[4], qb[4], la[3], lb[3]; } Mat;
static Num num[1 << 17];
static Mat mat[8192];
static int nnum, nmat, active, cut, jumps;
volatile int real_cap;                           /* pictures a second, 0 = off; gpu.c, set_rate: it can change at any time */
static uint64_t next_pic, cost = 160000;         /* cost: of one picture, for the time plan */
static uint32_t eye_at;

static inline uint32_t sw(uint32_t v) { return __builtin_bswap32(v); }
static inline float fl(uint32_t v) { float f; memcpy(&f, &v, 4); return f; }
static inline uint32_t un(float f) { uint32_t v; memcpy(&v, &f, 4); return v; }
static inline int number(uint32_t v) { uint32_t e = v >> 23 & 255; return (e > 103 && e < 147) || !(v & 0x7fffffff); }

/* three orthogonal columns, whatever their lengths, and a place: rot gets the pure turning */
static int is_matrix(const float* m, float* rot, float* len) {
    float d01 = m[0] * m[1] + m[4] * m[5] + m[8] * m[9], l0 = m[0] * m[0] + m[4] * m[4] + m[8] * m[8], l1 = m[1] * m[1] + m[5] * m[5] + m[9] * m[9];
    if (!(l0 > 1e-6f && l1 > 1e-6f && l0 < 1e6f && l1 < 1e6f) || d01 * d01 > 4e-6f * l0 * l1) return 0;
    float d02 = m[0] * m[2] + m[4] * m[6] + m[8] * m[10], d12 = m[1] * m[2] + m[5] * m[6] + m[9] * m[10], l2 = m[2] * m[2] + m[6] * m[6] + m[10] * m[10];
    if (!(l2 > 1e-6f && l2 < 1e6f) || d02 * d02 > 4e-6f * l0 * l2 || d12 * d12 > 4e-6f * l1 * l2) return 0;
    len[0] = sqrtf(l0), len[1] = sqrtf(l1), len[2] = sqrtf(l2);
    for (int r = 0; r < 3; r++) for (int k = 0; k < 3; k++) rot[3 * r + k] = m[4 * r + k] / len[k];
    float det = rot[0] * (rot[4] * rot[8] - rot[5] * rot[7]) - rot[1] * (rot[3] * rot[8] - rot[5] * rot[6]) + rot[2] * (rot[3] * rot[7] - rot[4] * rot[6]);
    return det > 0.9f;
}
static void quaternion(const float* m, float* q) {
    float t = m[0] + m[4] + m[8], s;
    if (t > 0) s = sqrtf(t + 1) * 2, q[3] = s / 4, q[0] = (m[7] - m[5]) / s, q[1] = (m[2] - m[6]) / s, q[2] = (m[3] - m[1]) / s;
    else if (m[0] > m[4] && m[0] > m[8]) s = sqrtf(1 + m[0] - m[4] - m[8]) * 2, q[3] = (m[7] - m[5]) / s, q[0] = s / 4, q[1] = (m[1] + m[3]) / s, q[2] = (m[2] + m[6]) / s;
    else if (m[4] > m[8]) s = sqrtf(1 + m[4] - m[0] - m[8]) * 2, q[3] = (m[2] - m[6]) / s, q[0] = (m[1] + m[3]) / s, q[1] = s / 4, q[2] = (m[5] + m[7]) / s;
    else s = sqrtf(1 + m[8] - m[0] - m[4]) * 2, q[3] = (m[3] - m[1]) / s, q[0] = (m[2] + m[6]) / s, q[1] = (m[5] + m[7]) / s, q[2] = s / 4;
}
#define JUMP 2.5f                                /* further than this in one step: put there, not moved there (a fast attack: up to 0.9) */
#define TURN 0.5f                                /* cos(half the angle): more than 120 degrees in one step the same */

/* a matrix at word w?  0 no, 1 yes (listed, unless it jumped) */
static int take_matrix(uint32_t w) {
    if (w + 12 > WORDS || nmat == 8192) return 0;
    const uint32_t* now = (const uint32_t*)ram + w;
    Mat* m = &mat[nmat];
    float ra[9], rb[9];
    for (int i = 0; i < 12; i++) {
        uint32_t a = sw(was[w + i]), b = sw(now[i]);
        if (!FLOAT(w + i) || !number(a) || !number(b)) return 0;
        m->a[i] = fl(a), m->b[i] = fl(b), m->raw[i] = now[i];
    }
    if (!is_matrix(m->b, rb, m->lb) || !is_matrix(m->a, ra, m->la)) return 0;
    float dx = m->b[3] - m->a[3], dy = m->b[7] - m->a[7], dz = m->b[11] - m->a[11];
    quaternion(ra, m->qa), quaternion(rb, m->qb);
    float d = m->qa[0] * m->qb[0] + m->qa[1] * m->qb[1] + m->qa[2] * m->qb[2] + m->qa[3] * m->qb[3];
    if (d < 0) { d = -d; for (int i = 0; i < 4; i++) m->qa[i] = -m->qa[i]; }
    if (dx * dx + dy * dy + dz * dz > JUMP * JUMP || d < TURN) { jumps++; return 1; }
    m->at = w, m->turned = d < 0.9998f;          /* below 2 degrees a straight line is as good */
    nmat++;
    return 1;
}

/* The game was given a piece of memory (hle.c, 802BC2C4).  What the drawing read there as numbers belonged to something else: an effect that ended, say, and in
   the same step a new one got its memory.  Its empty links (0) looked like numbers on their way from the old one's to 0; the drawing then went to "address" 1.0 */
void real_new(uint32_t at, uint32_t size) {
    if (!active || at < 0x80000020u || at >= 0x81800000u) return;
    uint32_t from = (at & 0x1ffffff) / 4 - 8, to = ((at & 0x1ffffff) + size + 31) / 32 * 8 + 8;      /* with the heap's own 32 bytes on both sides */
    memset(is_float + from, 0, (to < WORDS ? to : WORDS) - from);
}

/* what the step has changed; memory afterwards is remembered for the next one */
static void look(void) {
    static uint16_t changed[WORDS / PAGE];
    static unsigned turn;
    pages = 0;
    uint32_t* now = (uint32_t*)ram;
    nnum = nmat = jumps = 0;
    turn++;
    for (int p = 0; p < WORDS / PAGE; p++) {
        uint32_t at = p * PAGE;
        /* does a drawing read numbers from here?  Asked of a 16th of the quiet pages each step */
        if (!page_on[p] || !((p + turn) & 63)) {
            if (!page_on[p] && ((p + turn) & 15)) continue;
            uint64_t any = 0;
            for (int i = 0; i < PAGE; i += 8) { uint64_t v; memcpy(&v, is_float + at + i, 8); any |= v; }
            if (!any) { page_on[p] = 0; continue; }
            if (!page_on[p]) { page_on[p] = 1; memcpy(was + at, now + at, PAGE * 4); continue; }     /* how old the difference is, nobody knows */
        }
        if (!memcmp(was + at, now + at, PAGE * 4)) continue;
        changed[pages++] = p;
        for (uint32_t w = at; w < at + PAGE; w++) {
            if (was[w] == now[w] || !FLOAT(w)) continue;
            uint32_t a = sw(was[w]), b = sw(now[w]);
            if (!number(a) || !number(b)) continue;
            int done = 0;
            for (uint32_t s = w > 11 ? w - 11 : 0; s <= w && !done; s++) if (kind[s] == 1) { if (take_matrix(s)) w = s + 11, done = 1; else kind[s] = 0; }
            if (!done && (kind[w] != 2 || !((w + turn) & 63)))
                for (uint32_t s = w > 11 ? w - 11 : 0; s <= w && !done; s++) if (take_matrix(s)) kind[s] = 1, w = s + 11, done = 1;
            if (done) continue;
            kind[w] = 2;
            float x = fl(a), y = fl(b), d = y - x;
            if (fabsf(d) > 3 && fabsf(x) < 6.3f && fabsf(y) < 6.3f) continue;       /* an angle that went once round, or a jump */
            if (nnum < (1 << 17)) num[nnum++] = (Num){w, was[w], now[w], x, y};
        }
    }
    for (int i = 0; i < pages; i++) memcpy(was + changed[i] * PAGE, now + changed[i] * PAGE, PAGE * 4);
}

/* everything to the moment a (0..1) between the two steps */
static uint32_t put_num[1 << 17], put_mat[8192][12];
static void go_to(float a) {
    uint32_t* now = (uint32_t*)ram;
    for (int i = 0; i < nnum; i++) now[num[i].at] = put_num[i] = sw(un(num[i].x + (num[i].y - num[i].x) * a));
    for (int i = 0; i < nmat; i++) {
        const Mat* m = &mat[i];
        float o[12];
        if (!m->turned) for (int k = 0; k < 12; k++) o[k] = m->a[k] + (m->b[k] - m->a[k]) * a;
        else {
            float d = m->qa[0] * m->qb[0] + m->qa[1] * m->qb[1] + m->qa[2] * m->qb[2] + m->qa[3] * m->qb[3], t = acosf(d > 1 ? 1 : d), s = sinf(t), x = sinf((1 - a) * t) / s, y = sinf(a * t) / s, q[4], l[3];
            for (int k = 0; k < 4; k++) q[k] = m->qa[k] * x + m->qb[k] * y;
            for (int k = 0; k < 3; k++) l[k] = m->la[k] + (m->lb[k] - m->la[k]) * a, o[4 * k + 3] = m->a[4 * k + 3] + (m->b[4 * k + 3] - m->a[4 * k + 3]) * a;
            o[0] = (1 - 2 * (q[1] * q[1] + q[2] * q[2])) * l[0], o[1] = 2 * (q[0] * q[1] - q[2] * q[3]) * l[1], o[2] = 2 * (q[0] * q[2] + q[1] * q[3]) * l[2];
            o[4] = 2 * (q[0] * q[1] + q[2] * q[3]) * l[0], o[5] = (1 - 2 * (q[0] * q[0] + q[2] * q[2])) * l[1], o[6] = 2 * (q[1] * q[2] - q[0] * q[3]) * l[2];
            o[8] = 2 * (q[0] * q[2] - q[1] * q[3]) * l[0], o[9] = 2 * (q[1] * q[2] + q[0] * q[3]) * l[1], o[10] = (1 - 2 * (q[0] * q[0] + q[1] * q[1])) * l[2];
        }
        for (int k = 0; k < 12; k++) now[m->at + k] = put_mat[i][k] = sw(un(o[k]));
    }
}
static void go_back(void) {                      /* as the step left it; but where the drawing wrote something, that stays: it may have given the memory to something else */
    uint32_t* now = (uint32_t*)ram;
    for (int i = nmat - 1; i >= 0; i--) for (int k = 0; k < 12; k++) if (now[mat[i].at + k] == put_mat[i][k]) now[mat[i].at + k] = mat[i].raw[k];
    for (int i = nnum - 1; i >= 0; i--) if (now[num[i].at] == put_num[i]) now[num[i].at] = num[i].b;
}

/* The game draws once a step, and some of its drawing spoils what it was given, because the next step works it out again.  The bars above the fighters do: 800AF88C
   leaves "full" as the length of the health bar (+0x1730) when it has less than three layers, 800AF580 "full" or "empty" as that of the ultimate bar (+0x17A8).
   A second picture of the same step showed that.  So these are put back after every picture, in every bar's object that is drawn (the list of 80258EE8). */
#define BARS 0x800af9c4u                         /* draws a fighter's bars */
static struct { uint32_t at, v; } bar[16];
static int nbar;
static void keep_bars(CPU* c) {
    nbar = 0;
    uint32_t list = r32(c, 0x80399568u);
    if (list < 0x80000000u || list >= 0x81800000u) return;
    int n = 0;
    for (uint32_t e = r32(c, list + 4); e >= 0x80000000u && e < 0x817fff00u && n < 256 && nbar < 15; e = r32(c, e + 4), n++) {
        if (r32(c, e + 16) != BARS) continue;
        uint32_t task = r32(c, e + 8), hud = task >= 0x80000000u && task < 0x817fff00u && !r32(c, task + 16) ? r32(c, task + 20) : 0;
        if (hud < 0x80000000u || hud >= 0x817fe000u) continue;
        bar[nbar].at = hud + 0x1730, bar[nbar].v = r32(c, hud + 0x1730), nbar++;
        bar[nbar].at = hud + 0x17a8, bar[nbar].v = r32(c, hud + 0x17a8), nbar++;
    }
}
static void put_bars(CPU* c) { for (int i = 0; i < nbar; i++) w32(c, bar[i].at, bar[i].v); }

/* the main loop's drawing (8007F360..8007F374) and the end of a picture (80259B88, without its waiting) */
static void picture(CPU* c) {
    CPU saved = *c;
    dispatch(c, A_OSDisableScheduler);           /* interrupts for the sound may come, other threads of the game not */
    if (!++gen) gen = 1;
    float_gen = gen;
    static uint32_t swept;                       /* old marks go before the count comes round and they look new again: all memory in 128 pictures */
    for (uint32_t i = swept, end = swept + WORDS / 128; i < end; i++) is_float[i] = (uint8_t)(gen - is_float[i]) < 8 ? is_float[i] : 0;
    swept = (swept + WORDS / 128) % WORDS;
    f_8025A524(c);
    f_80258EE8(c);
    f_8007F4BC(c);
    f_8025A120(c);
    f_8025A504(c);
    c->r[3] = 1, c->r[4] = 7, c->r[5] = 1;
    f_802CFEF8(c);
    c->r[3] = 1;
    f_802CFE60(c);
    c->r[3] = 1;
    f_802CFE2C(c);
    c->r[3] = r32(c, saved.r[13] - 28536u), c->r[4] = 1;
    f_80214390(c);
    float_gen = 0;
    gx_drain();                                  /* its memory has been read */
    dispatch(c, A_OSEnableScheduler);
    *c = saved;
}
static void seen(int on) { gx_fifo(0x61, 1); gx_fifo(0xef000000u | (on ? 0 : 0x5ea1), 4); }      /* gpu.c: whether the game's own copies to the screen count */

int real_drawing;                                /* picture() is running: the hook on 80258EE8 lets it through */
int real_skips(void) { return active && !real_drawing; }

static int fighting(CPU* c) {
    uint32_t scene = r32(c, c->r[13] - 30720u), camera = r32(c, c->r[13] - 30744u);
    if (scene < 0x80400000u || scene >= 0x81800000u || camera < 0x80400000u || camera >= 0x81800000u) return 0;
    eye_at = ((camera & 0x1ffffff) + 64) / 4;
    return 1;
}
/* after every step of the main loop */
void real_step(CPU* c) {
    static unsigned long left_out, steps, pics, sum_num, sum_mat, sum_jumps, cuts;
    static uint64_t t_look, t_draw;
    static int since;                            /* steps since there is a fight */
    int cap = real_cap;
    if (!cap || hidden) { if (active) seen(1), printf("[real] frame %lu: switched off\n", stat_frames); active = since = 0; return; }
    if (!fighting(c)) { if (active) seen(1), printf("[real] frame %lu: the fight is over\n", stat_frames); active = since = 0; return; }
    uint64_t t0 = real_clock(0), back;
    float eye[3];
    static float eye_was[3];
    memcpy(eye, eye_was, sizeof eye);
    look();
    static int still = -1;
    if (still < 0) still = getenv("REAL_STILL") != 0;            /* test: every picture shows the step itself */
    cut = still || nnum > 60000;                          /* so much changes only while something loads */
    for (int i = 0; i < 3; i++) {
        eye_was[i] = fl(sw(((uint32_t*)ram)[eye_at + i]));
        if (fabsf(eye_was[i] - eye[i]) > JUMP) cut = 1;       /* another camera: nothing in between */
    }
    if (!active) {
        if (++since <= 30) return;
        active = 1, since = 0, next_pic = 0;
        memset(is_float, 0, sizeof is_float), memset(page_on, 0, sizeof page_on);         /* the marks of an earlier fight: its memory holds other things now */
        seen(0);
        printf("[real] frame %lu: the fight is drawn for every moment from here, up to %d a second\n", stat_frames, cap);
        return;
    }
    uint64_t now = real_clock(&back), from = back + 160000 /* 4 ms: the step */, step = 40500000 / cap;
    t_look += now - t0;
    if (next_pic + step < from || next_pic > from + TICKS) next_pic = from;
    int here = 0;                                /* pictures of this step */
    keep_bars(c);
    while (next_pic < from + TICKS) {
        if (here && real_clock(0) + cost > back + TICKS + 20000) { next_pic += step, left_out++; continue; }        /* no time: leave it out, the game must not run late */
        for (;;) {                               /* its time; but the next step must not wait for it */
            now = real_clock(0);
            if (now + 20000 >= next_pic || now + cost + 20000 >= back + TICKS) break;
            guest_poll(c);
            uint64_t left = next_pic - now;
            if (left > 60000) plat_sleep_us(500); else if (left > 24000) plat_sleep_us(200);
        }
        float a = cut ? 1 : (float)(int64_t)(next_pic - from) / TICKS;
        uint64_t t = real_clock(0);
        seen(1);
        real_drawing = 1;                        /* no other thread of the game, and no interrupt, while memory is not as the step left it */
        if (cut) picture(c);
        else {
            go_to(a < 0 ? 0 : a);
            picture(c);
            go_back();
        }
        put_bars(c);
        real_drawing = 0;
        seen(0);
        t = real_clock(0) - t;
        cost += ((int64_t)t - (int64_t)cost) / 8;
        t_draw += t;
        next_pic += step;
        here++;
        pics++;
    }
    steps++, sum_num += nnum, sum_mat += nmat, sum_jumps += jumps, cuts += cut;
    if (steps == 300) {
        printf("[real] frame %lu: %.2f pictures a step (%lu left out); looking %.2f ms a step, drawing %.2f ms a picture; %lu joints and cameras, %lu numbers moved, %lu jumped, %lu cuts; %d pages changed\n", stat_frames, pics / 300.0, left_out,
               t_look / 40500.0 / 300, t_draw / 40500.0 / (pics + 1), sum_mat / 300, sum_num / 300, sum_jumps / 300, cuts, pages);
        left_out = steps = pics = sum_num = sum_mat = sum_jumps = cuts = 0, t_look = t_draw = 0;
    }
}
