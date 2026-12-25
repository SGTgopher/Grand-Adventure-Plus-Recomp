/* Pictures between the game's frames (FPS above 60); part of gpu.c.
   The game still runs 60 times a second.  Instead of drawing as the commands arrive, the renderer writes down each
   frame's work: the transformed vertices, the graphics state of every batch, the texture copies and clears.  A picture
   for any moment between two game frames is that list played again with each vertex moved part of the way from where
   the same draw had it the frame before.  The renderer thread only records (and decodes textures); a second thread
   with its own GL context does all the drawing, so the game never waits for the extra pictures.  Draws that have no
   partner (or jumped too far: a camera cut, a teleport, another sprite in the same slot) are shown where the newer frame
   has them.  The picture lags one game frame.
   The graphics card moves the vertices (card_blends): it gets each game frame's once, and with each vertex the place of its
   partner in the frame before, which it still has.  On cards that cannot do that, replay() moves them and sends them all again. */

enum { OP_DRAW, OP_COPY, OP_CLEAR, OP_MESH };
typedef struct {
    int kind, state, first, count;               /* draw */
    GLuint tex;                                  /* copy */
    GLint swizzle[4];
    int rect[4], pw, ph;                         /* copy, clear */
    float rgba[4];
    double depth;
} Op;
typedef struct { uint64_t key; int first, count, from, stored; } Sub;    /* one draw call: its vertices, and its partner's */
typedef struct { uint64_t key; int at[4], was[4], kind[3], first, count, prims; float view[3], some[8][3]; } MeshDraw;      /* mesh.h */
#define MAPN (1 << 15)
typedef struct {
    Out* v; int nv, capv;
    Op* op; int nop, capop;
    State* st; int nst, capst;
    Sub* sub; int nsub, capsub;
    int sides;                                   /* only43, see present() */
    int show[4];                                 /* the part of the frame buffer that goes to the screen */
    int map[MAPN];                               /* key -> sub + 1 */
    GLsync uploaded;                             /* the textures decoded for this frame have arrived */
    float* from; int capfrom;                    /* for each vertex: 1 + its partner's place in the frame before, or 0 */
    unsigned serial, sent;                       /* which frame this is / which one the card has in buf (drawing thread) */
    GLuint buf[5];                               /* vertices, partners, dyn, xf, num */
    MeshDraw* mesh; int nmesh, capmesh;
    uint32_t* dyn; int ndyn, capdyn;             /* meshes that are new or change, as mesh_unpack leaves them */
    uint32_t* num; int nnum, capnum;             /* their triangles */
    uint32_t* xf; int nxf, capxf;                /* copies of XF memory */
    unsigned number;                             /* of the recording */
} List;
#define NLIST 5                                  /* newest, the one before, being recorded, and two being drawn from */
static List lists[NLIST], *rec = &lists[0], *last = &lists[1], *prev = &lists[2], *held_last, *held_prev;
static pthread_mutex_t list_mu = PTHREAD_MUTEX_INITIALIZER;
static int frames_done, frames_from = 2;          /* the drawing thread starts at this one: it needs two */
static int drawer_stop, drawing, drawer_runs;      /* under list_mu */
static struct { uint64_t key; int n; } seen[MAPN];           /* how often a draw has come up this frame */

#define GROW(l, what, n, cap, more) \
    if ((l)->n + (more) > (l)->cap) { (l)->cap = ((l)->n + (more)) * 2; (l)->what = realloc((l)->what, (size_t)(l)->cap * sizeof *(l)->what); \
        if (!(l)->what) { puts("STOPPED: out of memory"); exit(1); } }

static uint64_t mix(uint64_t h, const void* p, size_t n) {
    const uint8_t* b = p;
    uint64_t v;
    for (; n >= 8; n -= 8, b += 8) { memcpy(&v, b, 8); h = (h ^ v) * 0x100000001b3u; }
    while (n--) h = (h ^ *b++) * 0x100000001b3u;
    return h;
}

/* the batch gpu.c has collected: vertices and the state they are drawn with */
static void rec_batch(const Out* v, int n, const State* s) {
    GROW(rec, st, nst, capst, 1);
    if (!rec->nst || memcmp(&rec->st[rec->nst - 1], s, sizeof *s)) rec->st[rec->nst++] = *s;
    GROW(rec, v, nv, capv, n);
    memcpy(rec->v + rec->nv, v, (size_t)n * sizeof *v);
    GROW(rec, op, nop, capop, 1);
    rec->op[rec->nop++] = (Op){.kind = OP_DRAW, .state = rec->nst - 1, .first = rec->nv, .count = n};
    rec->nv += n;
}

/* how often this draw has come up this frame */
static int nth_draw(uint64_t key) {
    unsigned i = (unsigned)(key >> 20) & (MAPN - 1);
    for (int tries = 0; seen[i].n && seen[i].key != key && tries < MAPN; tries++) i = (i + 1) & (MAPN - 1);
    seen[i].key = key;
    return seen[i].n++;
}

/* one draw call inside the batch being collected: `at` is where its vertices start in the batch */
static void rec_draw(uint64_t key, int at, int n, int stored) {
    if (!n) return;
    int nth = nth_draw(key);
    GROW(rec, sub, nsub, capsub, 1);
    rec->sub[rec->nsub++] = (Sub){mix(key, &nth, sizeof nth), rec->nv + at, n, -1, stored};
}

static void rec_op(Op o) {
    GROW(rec, op, nop, capop, 1);
    rec->op[rec->nop++] = o;
}

static void rec_restart(void);
static void drawer_pause(int on);
#include "mesh.h"

static int found(const List* l, uint64_t key) {
    for (unsigned i = (unsigned)(key >> 24) & (MAPN - 1), tries = 0; l->map[i] && tries < MAPN; i = (i + 1) & (MAPN - 1), tries++)
        if (l->sub[l->map[i] - 1].key == key) return l->map[i] - 1;
    return -1;
}

static void pair_up(List* now, const List* before) {
    memset(now->map, 0, sizeof now->map);
    for (int k = 0; k < now->nsub && k < MAPN * 3 / 4; k++) {
        unsigned i = (unsigned)(now->sub[k].key >> 24) & (MAPN - 1);
        while (now->map[i]) i = (i + 1) & (MAPN - 1);
        now->map[i] = k + 1;
    }
    int paired = 0, jumped = 0;
    for (int k = 0; k < now->nsub; k++) {
        Sub* s = &now->sub[k];
        int j = found(before, s->key);
        if (j < 0 || before->sub[j].count != s->count) continue;
        const Out *a = before->v + before->sub[j].first, *b = now->v + s->first;
        int far = 0, near = 0;                    /* corners that moved a lot, corners that did not */
        for (int i = 0; i < s->count; i++) {
            float aw = a[i].pos[3], bw = b[i].pos[3];
            int f = aw < 1e-3f || bw < 1e-3f ? fabsf(aw - bw) > 0.25f * (fabsf(aw) + fabsf(bw)) + 1
                  : fabsf(a[i].pos[0] / aw - b[i].pos[0] / bw) > 0.25f || fabsf(a[i].pos[1] / aw - b[i].pos[1] / bw) > 0.25f;
            if (f) far = 1; else near = 1;
            if (far && (near || !s->stored)) break;
        }
        /* A stored mesh is certain to be the same one, and corners close to the camera swing widely by themselves.  It
           counts as moved away only if all of it did: neighbouring floor pieces must be blended alike or gaps open. */
        if (far) jumped++;
        if (far && !(s->stored && near)) continue;
        if (!far) paired++;
        s->from = before->sub[j].first;
    }
    if (card_geometry) mesh_pairs(now, before, &paired, &jumped);
    if (jumped > paired) {                        /* a cut: nothing from the frame before belongs to this one */
        for (int k = 0; k < now->nsub; k++) now->sub[k].from = -1;
        for (int k = 0; k < now->nmesh; k++) now->mesh[k].kind[2] = 0;
    }
}

/* the game has finished a frame: it becomes the newest one, and recording starts over in the oldest list */
static uint64_t arrived;                          /* when the newest frame belongs on the clock, smoothed */
static void replay(List* l, List* before, float a);
static void rec_present(int x, int y, int w, int h) {
    rec->show[0] = x, rec->show[1] = y, rec->show[2] = hidden || gpu_frames % show_every ? 0 : w, rec->show[3] = h, rec->sides = only43;
    pair_up(rec, last);
    if (card_blends) {
        static unsigned serial;
        GROW(rec, from, nv * 0, capfrom, rec->nv);
        memset(rec->from, 0, (size_t)rec->nv * sizeof *rec->from);
        for (int k = 0; k < rec->nsub; k++) {
            const Sub* s = &rec->sub[k];
            if (s->from >= 0) for (int i = 0; i < s->count; i++) rec->from[s->first + i] = (float)(s->from + i + 1);
        }
        rec->serial = ++serial;
    }
    if (rec->uploaded) glDeleteSync(rec->uploaded);
    rec->uploaded = glFenceSync(GL_FENCE, 0);     /* the drawing thread waits for the textures decoded for this frame */
    glFlush();
    uint64_t now = now_ns(), period = 1000000000u / 60, want = arrived + period;
    int64_t late = (int64_t)(now - want);
    pthread_mutex_lock(&list_mu);
    prev = last;
    last = rec;
    arrived = late > (int64_t)period || late < -(int64_t)period ? now : want + late / 8;
    for (int i = 0; i < NLIST; i++)
        if (&lists[i] != last && &lists[i] != prev && &lists[i] != held_last && &lists[i] != held_prev) rec = &lists[i];
    frames_done++;
    pthread_mutex_unlock(&list_mu);
    static unsigned number;
    rec->nv = rec->nop = rec->nst = rec->nsub = rec->nmesh = rec->ndyn = rec->nnum = rec->nxf = 0;
    rec->number = ++number;
    vtx_epoch++;
    memset(seen, 0, sizeof seen);
    if (!interp) replay(last, prev, 1);           /* no pictures in between: this thread draws the frame itself */
    if (card_geometry && (arena_used > ARENA_TEXELS / 4 * 3 || numbers_used > ARENA_NUMBERS / 4 * 3 || nmeshes > NMESH / 2)) {        /* start the kept meshes over */
        drawer_pause(1);
        glFinish();
        arena_used = numbers_used = nmeshes = 0;
        arena_gen++;
        memset(meshes, 0, NMESH * sizeof *meshes);
        rec_restart();
        drawer_pause(0);
    }
}

/* the card gets a frame's vertices once, however many pictures are made from them */
static void send(List* l) {
    if (l->sent == l->serial && l->buf[0]) return;
    if (!l->buf[0]) glGenBuffers(5, l->buf);
    glBindBuffer(GL_ARRAY_BUFFER, l->buf[1]);
    glBufferData(GL_ARRAY_BUFFER, l->nv * sizeof *l->from, l->from, GL_STREAM_DRAW);
    if (card_geometry) {
        glBindBuffer(GL_ARRAY_BUFFER, l->buf[2]);
        glBufferData(GL_ARRAY_BUFFER, l->ndyn ? l->ndyn * 4 : 16, l->ndyn ? l->dyn : 0, GL_STREAM_DRAW);
        glBindBuffer(GL_ARRAY_BUFFER, l->buf[4]);
        glBufferData(GL_ARRAY_BUFFER, l->nnum ? l->nnum * 4 : 16, l->nnum ? l->num : 0, GL_STREAM_DRAW);
        glBindBuffer(GL_ARRAY_BUFFER, l->buf[3]);
        glBufferData(GL_ARRAY_BUFFER, l->nxf ? l->nxf * 4 : 16, l->nxf ? l->xf : 0, GL_STREAM_DRAW);
    }
    glBindBuffer(GL_ARRAY_BUFFER, l->buf[0]);
    glBufferData(GL_ARRAY_BUFFER, l->nv * sizeof *l->v, l->v, GL_STREAM_DRAW);
    l->sent = l->serial;
}
static void card_blend(List* l, List* before, float a) {
    static GLuint view;
    send(before);
    send(l);
    if (!view) glGenTextures(1, &view);
    glActiveTexture(GL_TEXTURE0 + 9);
    glBindTexture(0x8C2A /* GL_TEXTURE_BUFFER */, view);
    glTexBuffer(0x8C2A, 0x8814 /* GL_RGBA32F */, before->buf[0]);
    for (int k = 0; k < 2; k++) { glUseProgram(progs[k].id); glUniform1f(progs[k].part, a); }
    if (card_geometry) mesh_send(l, before, a);
    glBindBuffer(GL_ARRAY_BUFFER, l->buf[1]);
    glEnableVertexAttribArray(7);
    glVertexAttribPointer(7, 1, GL_FLOAT, 0, 0, 0);
    glBindBuffer(GL_ARRAY_BUFFER, l->buf[0]);
    vertex_layout();
}

/* the same on the processor */
static Out* blended(const List* l, const List* p_, float a) {
    static Out* blend;
    static int cap;
    if (l->nv > cap) { cap = l->nv * 2; blend = realloc(blend, (size_t)cap * sizeof *blend); if (!blend) exit(1); }
    memcpy(blend, l->v, (size_t)l->nv * sizeof *blend);
    if (a < 1)
        for (int k = 0; k < l->nsub; k++) {
            const Sub* s = &l->sub[k];
            if (s->from < 0) continue;
            const float* p = (const float*)(p_->v + s->from);
            float* o = (float*)(blend + s->first);
            const int stride = sizeof(Out) / sizeof(float);
            for (int i = 0; i < s->count; i++, p += stride, o += stride) {
                for (int c = 0; c < 12; c++) o[c] = p[c] + (o[c] - p[c]) * a;                  /* position, colours */
                for (int c = 12; c < stride; c++)                                             /* scrolling textures */
                    if (fabsf(o[c] - p[c]) < 0.25f) o[c] = p[c] + (o[c] - p[c]) * a;
            }
        }
    return blend;
}

/* frame l with its vertices `a` of the way (0..1) from the frame before */
static void replay(List* l, List* before, float a) {
    Out* blend = 0;
    if (card_blends) card_blend(l, before, a);
    else blend = blended(l, before, a);
    if (l->uploaded) glWaitSync(l->uploaded, 0, ~0ull);
    glBindFramebuffer(GL_FRAMEBUFFER, fbo);
    int applied = -1, mesh = 0;                   /* the state that is set, and for which kind */
    #define KIND(m) if (mesh != (m)) { if (!mesh != !(m)) applied = -1; mesh = m; glBindVertexArray(mesh ? mesh_vao[mesh - 1] : 0); }
    for (int i = 0; i < l->nop; i++) {
        const Op* o = &l->op[i];
        if (o->kind == OP_DRAW) {
            KIND(0)
            if (o->state != applied) apply_state(&l->st[applied = o->state], 0);
            if (!card_blends) upload(blend + o->first, o->count);
            glDrawArrays(GL_TRIANGLES, card_blends ? o->first : 0, o->count);
        } else if (o->kind == OP_MESH) {
            KIND(1 + l->mesh[o->first].at[3])
            const State* s = &l->st[o->state];
            if (o->state != applied) apply_state(s, 1), applied = o->state;
            mesh_show(&l->mesh[o->first], &progs[2 + (s->ztype != 0)]);
        } else if (o->kind == OP_COPY) {
            copy_to_texture(o->tex, o->swizzle, o->rect, o->pw, o->ph);
            applied = -1;
        } else {
            clear_rect(o->rect, o->rgba, o->depth);
            applied = -1;
        }
    }
    KIND(0)
    #undef KIND
    if (l->show[2]) present(l->show[0], l->show[1], l->show[2], l->show[3], l->sides);
}

#ifdef _WIN32                                     /* interp is only ever set there */
/* the drawing thread: a new picture whenever the screen is ready for one */
static void* drawer(void* unused) {
    (void)unused;
    plat_drawing_current();
    uint64_t due = 0;
    int sent_frame = -1, complete = 0;
    for (;;) {
        pthread_mutex_lock(&front_mu);
        int waiting = front_ready >= 0;
        pthread_mutex_unlock(&front_mu);
        uint64_t now = now_ns();
        pthread_mutex_lock(&list_mu);
        if (drawer_stop || !interp || waiting || now < due || frames_done < frames_from || (sent_frame == frames_done && complete)) {
            pthread_mutex_unlock(&list_mu);       /* the screen is busy, or there is nothing new to show */
            plat_sleep_us(500);
            continue;
        }
        float a = (float)((int64_t)(now - arrived) / (1e9 / 60));
        a = a < 0 ? 0 : a > 1 ? 1 : a;
        if (!last->show[2]) a = 1;                /* unseen (startup): once each.  Again and again, with no screen to wait for, piled up
                                                     tens of thousands of them at the card, and the first real picture came seconds late */
        sent_frame = frames_done, complete = a >= 1;
        held_last = last, held_prev = prev;
        drawing = 1;
        pthread_mutex_unlock(&list_mu);
        make_fbos();
        due = due + step_ns < now ? now + step_ns : due + step_ns;
        replay(held_last, held_prev, a);
        pthread_mutex_lock(&list_mu);
        drawing = 0;
        pthread_mutex_unlock(&list_mu);
    }
    return 0;
}
void start_drawer(void) {
    pthread_t t;
    if (drawer_runs++) return;
    if (pthread_create(&t, 0, drawer, 0)) exit(2);
}
#endif

/* settings_apply: the drawing thread stops between two pictures and goes on with frames recorded from now on */
static void drawer_pause(int on) {
#ifdef _WIN32
    pthread_mutex_lock(&list_mu);
    drawer_stop = on;
    while (on && drawing) { pthread_mutex_unlock(&list_mu); plat_sleep_us(300); pthread_mutex_lock(&list_mu); }
    pthread_mutex_unlock(&list_mu);
    if (!on && interp) start_drawer();
#endif
}
static void rec_restart(void) {
    rec->nv = rec->nop = rec->nst = rec->nsub = rec->nmesh = rec->ndyn = rec->nnum = rec->nxf = 0;
    last->nmesh = 0;                              /* nobody's partners */
    memset(seen, 0, sizeof seen);
    memset(last->map, 0, sizeof last->map);
    frames_from = frames_done + 2;
}
