/* Pictures between the game's frames (FPS above 60); part of gpu.c.
   The game still runs 60 times a second.  Instead of drawing as the commands arrive, the renderer writes down each
   frame's work: the transformed vertices, the graphics state of every batch, the texture copies and clears.  A picture
   for any moment between two game frames is that list played again with each vertex moved part of the way from where
   the same draw had it the frame before.  The renderer thread only records (and decodes textures); a second thread
   with its own GL context does all the drawing, so the game never waits for the extra pictures.  Draws that have no
   partner (or jumped too far: a camera cut, a teleport, another sprite in the same slot) are shown where the newer frame
   has them.  The picture lags one game frame. */

enum { OP_DRAW, OP_COPY, OP_CLEAR };
typedef struct {
    int kind, state, first, count;               /* draw */
    GLuint tex;                                  /* copy */
    GLint swizzle[4];
    int rect[4], pw, ph;                         /* copy, clear */
    float rgba[4];
    double depth;
} Op;
typedef struct { uint64_t key; int first, count, from, stored; } Sub;    /* one draw call: its vertices, and its partner's */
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
} List;
#define NLIST 5                                  /* newest, the one before, being recorded, and two being drawn from */
static List lists[NLIST], *rec = &lists[0], *last = &lists[1], *prev = &lists[2], *held_last, *held_prev;
static pthread_mutex_t list_mu = PTHREAD_MUTEX_INITIALIZER;
static int frames_done;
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

/* one draw call inside the batch being collected: `at` is where its vertices start in the batch */
static void rec_draw(uint64_t key, int at, int n, int stored) {
    if (!n) return;
    unsigned i = (unsigned)(key >> 20) & (MAPN - 1);
    for (int tries = 0; seen[i].n && seen[i].key != key && tries < MAPN; tries++) i = (i + 1) & (MAPN - 1);
    seen[i].key = key;
    int nth = seen[i].n++;
    GROW(rec, sub, nsub, capsub, 1);
    rec->sub[rec->nsub++] = (Sub){mix(key, &nth, sizeof nth), rec->nv + at, n, -1, stored};
}

static void rec_op(Op o) {
    GROW(rec, op, nop, capop, 1);
    rec->op[rec->nop++] = o;
}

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
    if (jumped > paired)                          /* a cut: nothing from the frame before belongs to this one */
        for (int k = 0; k < now->nsub; k++) now->sub[k].from = -1;
}

/* the game has finished a frame: it becomes the newest one, and recording starts over in the oldest list */
static uint64_t arrived;                          /* when the newest frame belongs on the clock, smoothed */
static void rec_present(int x, int y, int w, int h) {
    rec->show[0] = x, rec->show[1] = y, rec->show[2] = hidden ? 0 : w, rec->show[3] = h, rec->sides = only43;
    pair_up(rec, last);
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
    rec->nv = rec->nop = rec->nst = rec->nsub = 0;
    memset(seen, 0, sizeof seen);
}

/* frame l with its vertices `a` of the way (0..1) from the frame before, p */
static void replay(const List* l, const List* p_, float a) {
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
    if (l->uploaded) glWaitSync(l->uploaded, 0, ~0ull);
    glBindFramebuffer(GL_FRAMEBUFFER, fbo);
    int applied = -1;
    for (int i = 0; i < l->nop; i++) {
        const Op* o = &l->op[i];
        if (o->kind == OP_DRAW) {
            if (o->state != applied) apply_state(&l->st[applied = o->state]);
            upload(blend + o->first, o->count);
            glDrawArrays(GL_TRIANGLES, 0, o->count);
        } else if (o->kind == OP_COPY) {
            copy_to_texture(o->tex, o->swizzle, o->rect, o->pw, o->ph);
            applied = -1;
        } else {
            clear_rect(o->rect, o->rgba, o->depth);
            applied = -1;
        }
    }
    if (l->show[2]) present(l->show[0], l->show[1], l->show[2], l->show[3], l->sides);
}

#ifdef _WIN32                                     /* interp is only ever set there */
/* the drawing thread: a new picture whenever the screen is ready for one */
static void* drawer(void* unused) {
    (void)unused;
    plat_drawing_current();
    make_fbos();
    uint64_t due = 0;
    int sent_frame = -1, complete = 0;
    for (;;) {
        pthread_mutex_lock(&front_mu);
        int waiting = front_ready >= 0;
        pthread_mutex_unlock(&front_mu);
        uint64_t now = now_ns();
        pthread_mutex_lock(&list_mu);
        if (waiting || now < due || frames_done < 2 || (sent_frame == frames_done && complete)) {
            pthread_mutex_unlock(&list_mu);       /* the screen is busy, or there is nothing new to show */
            plat_sleep_us(500);
            continue;
        }
        float a = (float)((int64_t)(now - arrived) / (1e9 / 60));
        a = a < 0 ? 0 : a > 1 ? 1 : a;
        sent_frame = frames_done, complete = a >= 1;
        held_last = last, held_prev = prev;
        pthread_mutex_unlock(&list_mu);
        due = due + step_ns < now ? now + step_ns : due + step_ns;
        replay(held_last, held_prev, a);
    }
    return 0;
}
void start_drawer(void) {
    pthread_t t;
    if (pthread_create(&t, 0, drawer, 0)) exit(2);
}
#endif
