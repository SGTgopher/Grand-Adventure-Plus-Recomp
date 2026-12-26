/* Geometry on the graphics card; part of gpu.c (included by interp.h).
   The game's models are thousands of short strips a frame, in long runs inside its display lists; a run is one mesh here.
   A mesh the game keeps in memory is given to the card as it is, unpacked but not transformed; most never change, so they stay there
   (the arena) and are not looked at again but for a hash of their bytes.  A draw is then: this mesh, with these matrices and lights
   (a copy of the graphics chip's XF memory), and the same two things a frame ago.  The vertex shader does transform(), lit() and the
   blending between the two frames.
   Stays on the processor (draw() returns finished vertices): 2D, up to 4 corners, geometry written out in the command stream, and the
   weather sheets: the widescreen rules read their finished positions.  All passes over one mesh go the same way, so their depths agree.
   Needs OpenGL 3.3; without it, or with CARD_GEOMETRY=0, everything goes through draw() as before. */

#define XF_WORDS 568                             /* of a copy: matrices 0-0xff, normal matrices 0x400-0x45f, lights 0x600-0x67f, 0x1000-0x1057 */
#define ARENA_TEXELS (4 << 20)                   /* 64 MB */
#define ARENA_NUMBERS (6 << 20)                  /* 24 MB: the triangles, as vertex numbers inside their mesh */
static const char* VS_MESH =
    "uniform usamplerBuffer arena, dyn0, dyn1, xf0, xf1;\n"
    "uniform ivec4 now, was;\n"                  /* first texel of the mesh, of the XF copy, default matrix numbers, 1 = lies in dyn, not in the arena */
    "uniform ivec3 kind;\n"                      /* texels a vertex, has normals, has a `was` */
    "uniform float part; uniform vec3 view;\n"
    "centroid out vec4 c0; centroid out vec4 c1; centroid out vec2 t0; centroid out vec2 t1; centroid out vec2 t2; centroid out vec2 t3;\n"
    "invariant gl_Position;\n"
    "int src, xb, which;\n"
    "uvec4 raw(int i) { return src == 0 ? texelFetch(arena, i) : which == 0 ? texelFetch(dyn0, i) : texelFetch(dyn1, i); }\n"
    "uvec4 xt(int i) { return which == 0 ? texelFetch(xf0, xb + i) : texelFetch(xf1, xb + i); }\n"
    "vec4 xv(int i) { return uintBitsToFloat(xt(i)); }\n"
    "uint reg(int i) { return xt(120 + (i >> 2))[i & 3]; }\n"             /* 0x1000 + i */
    "float regf(int i) { return uintBitsToFloat(reg(i)); }\n"
    "vec4 rgba(uint v) { return vec4(uvec4(v >> 24, v >> 16, v >> 8, v) & 255u); }\n"
    "vec4 light(int chan, int alpha, vec4 own, vec3 eye, vec3 n) {\n"
    "  uint ctl = reg(14 + chan + 2 * alpha);\n"
    "  vec4 m = (ctl & 1u) != 0u ? own : rgba(reg(12 + chan));\n"
    "  if ((ctl >> 1 & 1u) == 0u) return m;\n"
    "  vec4 sum = (ctl >> 6 & 1u) != 0u ? own : rgba(reg(10 + chan));\n"
    "  uint mask = (ctl >> 2 & 15u) | (ctl >> 11 & 15u) << 4;\n"
    "  for (int l = 0; l < 8; l++) {\n"
    "    if ((mask >> l & 1u) == 0u) continue;\n"
    "    uvec4 a = xt(88 + 4 * l); vec4 b = xv(89 + 4 * l), c = xv(90 + 4 * l), e = xv(91 + 4 * l);\n"
    "    vec3 d = vec3(c.zw, e.x) - eye; float len = sqrt(dot(d, d)) + 1e-9, ndl = dot(d, n) / len, att = 1.0;\n"
    "    uint fn = ctl >> 7 & 3u; float diff = fn == 0u ? 1.0 : fn == 2u ? max(ndl, 0.0) : ndl;\n"
    "    if ((ctl >> 9 & 3u) == 3u) {\n"
    "      float s = -dot(d, e.yzw) / len, ca = b.x + b.y * s + b.z * s * s, k = b.w + c.x * len + c.y * len * len;\n"
    "      att = k != 0.0 ? max(ca, 0.0) / k : 0.0; }\n"
    "    sum += diff * att * rgba(a.w); }\n"
    "  return m * clamp(sum, 0.0, 255.0) / 255.0; }\n"
    "void run(ivec4 at, int w, out vec4 p, out vec4 a, out vec4 b, out vec4 u, out vec4 v) {\n"
    "  src = at.w; which = w; xb = at.y;\n"
    "  int i = at.x + gl_VertexID * kind.x; uvec4 r0 = raw(i), r1 = raw(i + 1), r2 = raw(i + 2);\n"
    "  vec3 pos = uintBitsToFloat(r0.xyz), nrm = uintBitsToFloat(r1.xyz); uint def = uint(at.z);\n"
    "  int m[5]; m[0] = int(r0.w & 255u); m[1] = int(r0.w >> 8 & 255u); m[2] = int(r0.w >> 16 & 255u); m[3] = int(r0.w >> 24); m[4] = int(r2.y & 255u);\n"
    "  for (int k = 0; k < 5; k++) if (m[k] == 255) m[k] = int(def >> 6 * k & 63u);\n"
    "  vec4 h = vec4(pos, 1.0); int pn = m[0];\n"
    "  vec3 eye = vec3(dot(xv(pn & 63), h), dot(xv(pn + 1 & 63), h), dot(xv(pn + 2 & 63), h));\n"
    "  float p0 = regf(32), p1 = regf(33), p2 = regf(34), p3 = regf(35), p4 = regf(36), p5 = regf(37), wc = -eye.z;\n"
    "  float x = (p0 * eye.x + p1 * eye.z) * regf(26) + (regf(29) - 342.0) * wc, y = (p2 * eye.y + p3 * eye.z) * regf(27) + (regf(30) - 342.0) * wc;\n"
    "  float z = ((p4 * eye.z + p5) * regf(28) + regf(31) * wc) * (2.0 / 16777215.0) - wc;\n"
    "  p = vec4(x * view.x + view.y * wc - wc, y * view.z - wc, z, wc);\n"
    "  vec3 n = vec3(0.0, 0.0, 1.0);\n"
    "  if (kind.y != 0) { int o = 3 * (pn & 31); float q[9];\n"
    "    for (int k = 0; k < 9; k++) q[k] = uintBitsToFloat(xt(64 + (o + k >> 2))[o + k & 3]);\n"
    "    n = vec3(dot(vec3(q[0], q[1], q[2]), nrm), dot(vec3(q[3], q[4], q[5]), nrm), dot(vec3(q[6], q[7], q[8]), nrm)); n /= sqrt(dot(n, n)) + 1e-9; }\n"
    "  a = rgba(r1.w); b = rgba(r2.x); int nchan = int(reg(9) & 3u);\n"
    "  if (nchan > 0) a = vec4(light(0, 0, a, eye, n).rgb, light(0, 1, a, eye, n).a);\n"
    "  if (nchan > 1) b = vec4(light(1, 0, b, eye, n).rgb, light(1, 1, b, eye, n).a);\n"
    "  vec2 tc[8]; tc[0] = uintBitsToFloat(r2.zw);\n"
    "  for (int k = 1; k < 8; k += 2) { vec4 q = 3 + (k >> 1) < kind.x ? uintBitsToFloat(raw(i + 3 + (k >> 1))) : vec4(0.0); tc[k] = q.xy; if (k < 7) tc[k + 1] = q.zw; }\n"
    "  int ntex = int(reg(63) & 15u); vec2 o[4];\n"
    "  for (int k = 0; k < 4; k++) {\n"
    "    if (k >= ntex) { o[k] = tc[k]; continue; }\n"
    "    uint info = reg(64 + k); int type = int(info >> 4 & 7u), row = int(info >> 7 & 31u);\n"
    "    if (type >= 2) { o[k] = (type == 3 ? b : a).xy / 255.0; continue; }\n"
    "    vec4 s = vec4(0.0, 0.0, 1.0, 1.0);\n"
    "    if (row == 0) s.xyz = pos; else if (row == 1) s.xyz = nrm; else if (row >= 5) s.xy = tc[row - 5 > 7 ? 0 : row - 5];\n"
    "    int g = m[1 + k]; vec3 t = vec3(dot(xv(g & 63), s), dot(xv(g + 1 & 63), s), 1.0);\n"
    "    if ((info >> 1 & 1u) != 0u) { t.z = dot(xv(g + 2 & 63), s); if (t.z != 0.0) t.xy /= t.z; }\n"
    "    o[k] = t.xy; }\n"
    "  u = vec4(o[0], o[1]); v = vec4(o[2], o[3]); }\n"
    "void main() {\n"
    "  vec4 p, a, b, u, v; run(now, 0, p, a, b, u, v);\n"
    "  if (part < 1.0 && kind.z != 0) {\n"
    "    vec4 q, c, d, s, w; run(was, 1, q, c, d, s, w);\n"
    "    p = q + (p - q) * part; a = c + (a - c) * part; b = d + (b - d) * part;\n"
    "    vec4 e = u - s; u = mix(u, s + e * part, vec4(lessThan(abs(e), vec4(0.25)))); e = v - w; v = mix(v, w + e * part, vec4(lessThan(abs(e), vec4(0.25)))); }\n"
    "  gl_Position = p; c0 = a; c1 = b; t0 = u.xy; t1 = u.zw; t2 = v.xy; t3 = v.zw; }\n";

static GLuint arena, numbers;                    /* the meshes that stay: vertices, triangles */
static unsigned arena_used, numbers_used, arena_gen = 1;
static int xf_dirty = 1;                         /* XF memory changed since the last copy */
static unsigned vtx_epoch = 1;                   /* the game may have rewritten vertex data: hashes are taken again.  Fighters are reshaped between
                                                    their shadow and themselves, without a word to the graphics chip: so after every copy, too */
static unsigned long mesh_drawn, mesh_kept, mesh_new, mesh_hashed;        /* vertices, bytes, for the log */

typedef struct { uint64_t key; uint64_t hash; uint32_t at[12], len[12]; int n, bad, stride; unsigned epoch, since, gen, base, tri, dyn_frame, dyn_base, dyn_tri; int ntri; float some[8][3]; uint8_t some_pn[8]; } Mesh;
#define NMESH (1 << 15)
static Mesh* meshes;
static int nmeshes;

static void mesh_setup(void) {                   /* the renderer's context; buffers are shared with the drawing thread's */
    meshes = calloc(NMESH, sizeof *meshes);
    if (card) return;
    glGenBuffers(1, &arena);
    glBindBuffer(0x8C2A, arena);
    glBufferData(0x8C2A, (long)ARENA_TEXELS * 16, 0, 0x88E4 /* GL_STATIC_DRAW */);
    glGenBuffers(1, &numbers);
    glBindBuffer(GL_ARRAY_BUFFER, numbers);
    glBufferData(GL_ARRAY_BUFFER, (long)ARENA_NUMBERS * 4, 0, 0x88E4);
}

/* a part of the game's memory; the same part is asked for by many meshes */
static uint64_t bytes_hash(uint32_t at, uint32_t len) {
    static struct { uint32_t at, len; unsigned epoch; uint64_t h; } known[4096];
    unsigned i = (at * 2654435761u ^ len * 40503u) >> 20 & 4095;
    if (known[i].at != at || known[i].len != len || known[i].epoch != vtx_epoch) { known[i].at = at, known[i].len = len, known[i].epoch = vtx_epoch, known[i].h = xxh64(ram + at, len), mesh_hashed += len; }
    return known[i].h;
}

/* a run of primitives of one vertex format, as it stands in the display list */
typedef struct { const uint8_t* p; size_t len; int count, vsize, prims, nattr, ntri; Attr lay[32]; } Run;
/* its primitives, one after the other: for (RUN_EACH(r, op, c, q)), c vertices from q on */
static const uint8_t* run_next(const Run* r, const uint8_t* q, int* op, int* c) {
    while (q < r->p + r->len && !*q) q++;        /* padding */
    if (q >= r->p + r->len) return 0;
    *op = q[0] & 0xf8, *c = be16(q + 1);
    return q + 3;
}
#define RUN_EACH(r, op, c, q) const uint8_t* q = run_next(r, (r)->p, &op, &c); q; q = run_next(r, q + (size_t)c * (r)->vsize, &op, &c)

/* which bytes of the arrays a mesh uses */
static void mesh_ranges(Mesh* m, const Run* r) {
    int off = 0, top = -1, op, c;
    for (int j = 0; j < r->nattr; j++) {
        const Attr* a = &r->lay[j];
        if (a->what >= A_TEX0 && a->what - A_TEX0 > top) top = a->what - A_TEX0;
        if (a->how != 1 && a->what > A_TIDX) {
            uint32_t lo = 0xffffffff, hi = 0, step = cp[a->breg + 0x10] & 0xff, base = cp[a->breg] & 0x1ffffff;
            for (RUN_EACH(r, op, c, q))
                for (int i = 0; i < c; i++) {
                    const uint8_t* s = q + (size_t)i * r->vsize + off;
                    uint32_t x = a->how == 2 ? s[0] : be16(s);
                    if (x < lo) lo = x;
                    if (x > hi) hi = x;
                }
            uint64_t from = (uint64_t)base + lo * step, to = (uint64_t)base + hi * step + a->size;
            if (to > RAM_SIZE || m->n == 12) m->bad = 1;
            else m->at[m->n] = from, m->len[m->n++] = to - from;
        }
        off += a->how == 1 ? a->size : a->how - 1;
    }
    m->stride = top < 1 ? 3 : 4 + (top - 1) / 2;
    m->ntri = r->ntri;
}

/* the triangles, as numbers of the run's vertices */
static void run_triangles(const Run* r, uint32_t* t) {
    int op, c;
    uint32_t v = 0;
    #define T3(a, b, d) (*t++ = v + (a), *t++ = v + (b), *t++ = v + (d))
    for (RUN_EACH(r, op, c, q)) {
        if (op == 0x80) for (int i = 0; i + 3 < c; i += 4) T3(i, i + 1, i + 2), T3(i, i + 2, i + 3);
        else if (op == 0x90) for (int i = 0; i + 2 < c; i += 3) T3(i, i + 1, i + 2);
        else if (op == 0x98) for (int i = 0; i + 2 < c; i++) T3(i + (i & 1), i + !(i & 1), i + 2);
        else for (int i = 1; i + 1 < c; i++) T3(0, i, i + 1);
        v += c;
    }
    #undef T3
}

/* unpacked, 3 texels and one for every two texture coordinates after the first: x y z, matrix numbers | normal, colour 0 | colour 1, matrix
   number, tc 0 | tc 1, tc 2 | ...   255 = no number of its own */
static void mesh_unpack(Mesh* m, uint32_t* o, const Run* r) {
    const int words = m->stride * 4;
    int op, c, n = 0;
    for (RUN_EACH(r, op, c, q)) {
        const uint8_t* p = q;
        for (int i = 0; i < c; i++, n++, o += words) {
            float* f = (float*)o;
            memset(o, 0, words * 4);
            uint8_t num[5] = {255, 255, 255, 255, 255};
            o[7] = o[8] = 0xffffffff;
            for (int j = 0; j < r->nattr; j++) {
                const Attr* a = &r->lay[j];
                const uint8_t* s;
                if (a->how == 1) { s = p; p += a->size; }
                else {
                    uint32_t idx = a->how == 2 ? p[0] : be16(p);
                    p += a->how - 1;
                    if (a->what <= A_TIDX) continue;
                    s = ram + (cp[a->breg] & 0x1ffffff) + idx * (cp[a->breg + 0x10] & 0xff);
                }
                switch (a->what) {
                case A_PNIDX: num[0] = s[0] & 63; break;
                case A_TIDX: if (a->slot < 4) num[1 + a->slot] = s[0] & 63; break;
                case A_POS: for (int k = 0; k < a->n; k++) f[k] = comp(s + k * CSIZE[a->f], a->f, a->shift); break;
                case A_NRM: for (int k = 0; k < 3; k++) f[4 + k] = comp(s + k * CSIZE[a->f], a->f, a->shift); break;
                case A_COL0: case A_COL1: {
                    float w[4];
                    colour(s, a->f, w);
                    o[7 + a->what - A_COL0] = (uint32_t)w[0] << 24 | (uint32_t)w[1] << 16 | (uint32_t)w[2] << 8 | (uint32_t)w[3];
                    break;
                }
                default: for (int k = 0; k < a->n; k++) f[10 + 2 * (a->what - A_TEX0) + k] = comp(s + k * CSIZE[a->f], a->f, a->shift);
                }
            }
            o[3] = num[0] | num[1] << 8 | num[2] << 16 | (uint32_t)num[3] << 24;
            o[9] = num[4];
            for (int k = 0; k < 8; k++)          /* a few corners the processor can follow, for mesh_pairs */
                if (n == (int)((int64_t)k * (r->count - 1) / 7)) memcpy(m->some[k], f, 12), m->some_pn[k] = num[0];
        }
    }
}

static void xf_copy(uint32_t* o) {
    memcpy(o, xf, 256 * 4);
    memcpy(o + 256, xf + 0x400, 96 * 4);
    memcpy(o + 352, xf + 0x600, 128 * 4);
    memcpy(o + 480, xf + 0x1000, 88 * 4);
}

/* the primitives at p go to the card: how many bytes of the stream that was; 0 = not these, draw() does them */
static size_t mesh_run(const uint8_t* p, size_t n) {
    static Run r;
    if (xf[0x1026] & 1) return 0;
    r.nattr = layout(p[0] & 7, r.lay, &r.vsize);
    int stored = 0, first_pn = cp[0x30] & 63, off = 0, in_ram = p >= ram && p < ram + RAM_SIZE;
    for (int j = 0; j < r.nattr; j++) {
        if (r.lay[j].what == A_POS && r.lay[j].how != 1) stored = 1;
        if (r.lay[j].what == A_PNIDX && n > 3u + off) first_pn = p[3 + off] & 63;
        off += r.lay[j].how == 1 ? r.lay[j].size : r.lay[j].how - 1;
    }
    if (!stored) return 0;
    r.p = p, r.len = 0, r.count = r.prims = r.ntri = 0;
    for (size_t at = 0; at < n;) {
        int o = p[at], c;
        if (!o && r.prims) { at++; continue; }
        if (!(o & 0x80) || (o & 7) != (p[0] & 7) || (o & 0xf8) > 0xa0 || (o & 0xf8) == 0x88 || n - at < 3) break;
        c = be16(p + at + 1);
        if (n - at < 3 + (size_t)c * r.vsize || r.count + c > 60000) break;
        at += 3 + (size_t)c * r.vsize;
        r.count += c, r.prims++, r.len = at;
        r.ntri += (o & 0xf8) == 0x80 ? c / 4 * 2 : (o & 0xf8) == 0x90 ? c / 3 : c > 2 ? c - 2 : 0;
        if (!in_ram) break;                      /* in the stream it may not all be there yet: one by one, or the runs would differ each time */
    }
    if (!r.prims || !r.ntri || (r.prims == 1 && r.count <= 4)) return 0;
    int wider = 0;                               /* the same rules as in draw() */
    if (margin > 0 && !only43 && bpr[0xee] && bpr[0xee] < 3 && xff(0x101a) >= copy_w / 2 - 1.0f) wider = bpr[0xee] == 2;
    if (margin > 0 && !wider && !only43 && (bpr[0x41] & 1) && !(bpr[0x40] & 0x10)) {
        float m[12];
        for (int i = 0; i < 12; i++) m[i] = xff((first_pn * 4 + i) & 0xff);
        if (fabsf(m[1]) < 1e-3f && fabsf(m[2]) < 1e-3f && fabsf(m[3]) < 1e-3f && fabsf(m[7]) < 1e-3f && fabsf(m[6]) > 0.05f && m[11] < -1 && m[11] > -5) return 0;
    }
    /* the mesh: its vertex numbers and where they point */
    uint64_t own = xxh64(p, r.len), key = own;
    for (int j = 0; j < r.nattr; j++) {
        uint32_t where[4] = {0, 0, 0, 0};
        memcpy(&where[0], &r.lay[j], 8);
        if (r.lay[j].how != 1 && r.lay[j].breg) where[2] = cp[r.lay[j].breg], where[3] = cp[r.lay[j].breg + 0x10];
        key = mix(key, where, sizeof where);
    }
    key |= 1;
    unsigned slot = key >> 40 & (NMESH - 1);
    while (meshes[slot].key && meshes[slot].key != key) slot = (slot + 1) & (NMESH - 1);
    Mesh* m = &meshes[slot];
    if (!m->key) {
        if (nmeshes > NMESH * 3 / 4) return 0;   /* the table is made empty after this frame */
        nmeshes++;
        memset(m, 0, sizeof *m);
        m->key = key;
        mesh_ranges(m, &r);
    }
    if (m->bad) return 0;
    if (wider != spread) { flush(); spread = wider; dirty = 1; }
    if (one_picture) { one_picture = 0; dirty = 1; }
    flush();
    if (dirty) { set_state(); dirty = 0; }

    if (m->epoch != vtx_epoch) {
        uint64_t h = 0x9e3779b97f4a7c15u;
        for (int k = 0; k < m->n; k++) h = (h ^ bytes_hash(m->at[k], m->len[k])) * 0x100000001b3u, h ^= h >> 31;
        if (h != m->hash) m->hash = h, m->gen = 0, m->since = gpu_frames, m->dyn_frame = 0;
        m->epoch = vtx_epoch;
    }
    unsigned size = (unsigned)r.count * m->stride, nums = m->ntri * 3;
    int in_dyn = m->gen != arena_gen;
    if (in_dyn && (unsigned)gpu_frames - m->since > 3 && arena_used + size <= ARENA_TEXELS && numbers_used + nums <= ARENA_NUMBERS) {      /* has not changed for a while: it stays */
        static uint32_t* room;
        static unsigned have;
        if (size + nums > have) room = realloc(room, (have = size + nums) * 16);
        mesh_unpack(m, room, &r);
        if (card) card->arena(arena_used, size, room);
        else {
            glBindBuffer(0x8C2A, arena);
            glBufferSubData(0x8C2A, (long)arena_used * 16, (long)size * 16, room);
        }
        run_triangles(&r, room);
        if (card) card->numbers(numbers_used, nums, room);
        else {
            glBindBuffer(GL_ARRAY_BUFFER, numbers);
            glBufferSubData(GL_ARRAY_BUFFER, (long)numbers_used * 4, (long)nums * 4, room);
        }
        m->base = arena_used, m->tri = numbers_used, m->gen = arena_gen, arena_used += size, numbers_used += nums, in_dyn = 0;
        mesh_new += r.count;
    }
    if (in_dyn && m->dyn_frame != rec->number) {
        GROW(rec, dyn, ndyn, capdyn, (int)size * 4);
        mesh_unpack(m, rec->dyn + rec->ndyn, &r);
        GROW(rec, num, nnum, capnum, (int)nums);
        run_triangles(&r, rec->num + rec->nnum);
        m->dyn_tri = rec->nnum, rec->nnum += nums;
        m->dyn_base = rec->ndyn / 4, m->dyn_frame = rec->number;
        rec->ndyn += size * 4;
        mesh_new += r.count;
    }
    if (xf_dirty || !rec->nxf) {
        GROW(rec, xf, nxf, capxf, XF_WORDS);
        xf_copy(rec->xf + rec->nxf);
        rec->nxf += XF_WORDS;
        xf_dirty = 0;
    }
    GROW(rec, st, nst, capst, 1);
    if (!rec->nst || memcmp(&rec->st[rec->nst - 1], &st, sizeof st)) rec->st[rec->nst++] = st;
    float stretch = wider ? 1 + 2 * margin / (copy_w * kx) : 1, shift = wider ? 0 : margin;
    MeshDraw d = {.at = {in_dyn ? m->dyn_base : m->base, (rec->nxf - XF_WORDS) / 4, cp[0x30] & 0x3fffffff, in_dyn}, .kind = {m->stride, cp[0x50] >> 11 & 3, 0},
                  .view = {kx * stretch * 2 / fb_w, shift * 2 / fb_w, ky * 2 / fb_h}, .first = in_dyn ? m->dyn_tri : m->tri, .count = nums, .prims = r.prims};
    for (int k = 0; k < 8; k++) {                /* where some of its corners are: did it move or jump? */
        int pn = m->some_pn[k] == 255 ? cp[0x30] & 63 : m->some_pn[k];
        const float* s = m->some[k];
        float e[3];
        for (int r = 0; r < 3; r++) { int b = pn * 4 + 4 * r; e[r] = xff(b & 0xff) * s[0] + xff(b + 1 & 0xff) * s[1] + xff(b + 2 & 0xff) * s[2] + xff(b + 3 & 0xff); }
        d.some[k][2] = -e[2];
        d.some[k][0] = ((xff(0x1020) * e[0] + xff(0x1021) * e[2]) * xff(0x101a) - (xff(0x101d) - 342) * e[2]) * d.view[0] - d.view[1] * e[2] + e[2];
        d.some[k][1] = ((xff(0x1022) * e[1] + xff(0x1023) * e[2]) * xff(0x101b) - (xff(0x101e) - 342) * e[2]) * d.view[2] + e[2];
    }
    int head[4] = {r.prims, r.count, (int)st.z, (int)st.cm};
    uint64_t same = mix(mix(mix(0xcbf29ce484222325u, st.src, sizeof st.src), head, sizeof head), &own, 8);
    d.key = mix(same, &(int){nth_draw(same)}, 4);
    GROW(rec, mesh, nmesh, capmesh, 1);
    rec_op((Op){.kind = OP_MESH, .state = rec->nst - 1, .first = rec->nmesh});
    rec->mesh[rec->nmesh++] = d;
    gpu_draws++;
    mesh_drawn += r.count;
    if (!in_dyn) mesh_kept += r.count;
    return r.len;
}

/* the partner of each in the frame before */
static void mesh_pairs(List* now, const List* before, int* paired, int* jumped) {
    static int map[MAPN];
    memset(map, 0, sizeof map);
    for (int k = 0; k < before->nmesh && k < MAPN * 3 / 4; k++) {
        unsigned i = (unsigned)(before->mesh[k].key >> 24) & (MAPN - 1);
        while (map[i]) i = (i + 1) & (MAPN - 1);
        map[i] = k + 1;
    }
    for (int k = 0; k < now->nmesh; k++) {
        MeshDraw* d = &now->mesh[k];
        const MeshDraw* b = 0;
        for (unsigned i = (unsigned)(d->key >> 24) & (MAPN - 1); map[i]; i = (i + 1) & (MAPN - 1))
            if (before->mesh[map[i] - 1].key == d->key) { b = &before->mesh[map[i] - 1]; break; }
        if (!b || b->count != d->count || b->kind[0] != d->kind[0]) continue;
        int far = 0, near = 0;
        for (int i = 0; i < 8; i++) {
            const float *p = b->some[i], *q = d->some[i];
            int f = p[2] < 1e-3f || q[2] < 1e-3f ? fabsf(p[2] - q[2]) > 0.25f * (fabsf(p[2]) + fabsf(q[2])) + 1
                  : fabsf(p[0] / p[2] - q[0] / q[2]) > 0.25f || fabsf(p[1] / p[2] - q[1] / q[2]) > 0.25f;
            if (f) far = 1; else near = 1;
        }
        if (far) *jumped += d->prims; else *paired += d->prims;
        if (!near) continue;
        memcpy(d->was, b->at, sizeof d->was);
        d->kind[2] = 1;
    }
}

/* ---- drawing (whichever thread replays) */
static __thread GLuint mesh_vao[2];              /* triangles from the arena / from the list's own */
static void mesh_send(List* l, List* before, float a) {
    static GLuint views[5];
    if (!views[0]) glGenTextures(5, views);
    const GLuint from[5] = {arena, l->buf[2], before->buf[2], l->buf[3], before->buf[3]};
    for (int i = 0; i < 5; i++) {
        glActiveTexture(GL_TEXTURE0 + 10 + i);
        glBindTexture(0x8C2A, views[i]);
        glTexBuffer(0x8C2A, 0x8D70 /* GL_RGBA32UI */, from[i]);
    }
    for (int k = 2; k < 4; k++) { glUseProgram(progs[k].id); glUniform1f(progs[k].part, a); }
    if (!mesh_vao[0]) glGenVertexArrays(2, mesh_vao);
    for (int i = 0; i < 2; i++) {
        glBindVertexArray(mesh_vao[i]);
        glBindBuffer(GL_ARRAY_BUFFER, arena);    /* the shader takes nothing from it; some drivers want an array */
        glEnableVertexAttribArray(0);
        glVertexAttribPointer(0, 1, GL_FLOAT, 0, 16, 0);
        glBindBuffer(0x8893 /* GL_ELEMENT_ARRAY_BUFFER */, i ? l->buf[4] : numbers);
    }
    glBindVertexArray(plain_vao);
}
static void mesh_show(const MeshDraw* d, const Prog* p) {
    glUniform4iv(p->now, 1, d->at);
    if (d->kind[2]) glUniform4iv(p->was, 1, d->was);
    glUniform3iv(p->kind, 1, d->kind);
    glUniform3fv(p->view, 1, d->view);
    glDrawElements(GL_TRIANGLES, d->count, 0x1405 /* GL_UNSIGNED_INT */, (const void*)((size_t)d->first * 4));
}
