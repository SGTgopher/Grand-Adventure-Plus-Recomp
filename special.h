/* A shader for each material; part of gpu.c.
   FS works out any setting of the console's TEV unit, with loops and branches in every pixel.  That costs an integrated graphics chip most
   of its time.  Here each setting that comes up gets a fragment shader of its own, the same arithmetic with the choices already made; one
   without an alpha test also gets back the early depth test.  Colours and the alpha test's two limits stay uniforms.
   The settings seen are kept in the file SHADERS, so that they are ready before the next game starts: making one takes a few milliseconds.
   SPECIAL=0, or a shader the driver refuses: FS draws it, as before. */
typedef struct { uint8_t nstage, alogic, f0, f1, z, stage[16][20]; } Material;
typedef struct { Material m; uint64_t hash; Prog p; } Special;
#define NSPECIAL 2048                             /* a power of two */
static Special* special;
static int nspecial, special_on;
static const char* special_file;
static uint64_t special_ns, special_most;

static int add(char* to, int at, int size, const char* form, ...) {
    va_list a;
    va_start(a, form);
    int n = vsnprintf(to + at, at < size ? size - at : 0, form, a);
    va_end(a);
    return at + n;
}
static const char* test_text(int f, char* to, const char* limit) {      /* 0 never, 7 always */
    static const char* sign[8] = {0, "<", "==", "<=", ">", "!=", ">=", 0};
    if (f == 0) return "false";
    if (f == 7) return "true";
    sprintf(to, "(av %s %s)", sign[f], limit);
    return to;
}
static GLuint special_shader(const Material* m) {
    static char s[32768];
    static const char* rgb[16] = {"r0.rgb", "r0.aaa", "r1.rgb", "r1.aaa", "r2.rgb", "r2.aaa", "r3.rgb", "r3.aaa", "tc.rgb", "tc.aaa", "rc.rgb", "rc.aaa",
                                  "vec3(255.0)", "vec3(128.0)", "k.rgb", "vec3(0.0)"};
    static const char* one[8] = {"r0.a", "r1.a", "r2.a", "r3.a", "tc.a", "rc.a", "k.a", "0.0"};
    static const char* bias[4] = {"", " + 128.0", " - 128.0", ""}, *scale[4] = {"", " * 2.0", " * 4.0", " * 0.5"};
    int n = 0;
    #define ADD(...) (n = add(s, n, sizeof s, __VA_ARGS__))
    ADD("centroid in vec4 c0; centroid in vec4 c1; centroid in vec2 t0; centroid in vec2 t1; centroid in vec2 t2; centroid in vec2 t3; out vec4 frag;\n"
        "uniform ivec4 atest; uniform vec4 kc[16], creg[4]; uniform sampler2D tex[8]; uniform vec2 ztex; uniform vec4 zw;\n"
        "void main() {\n  vec4 r0 = creg[0], r1 = creg[1], r2 = creg[2], r3 = creg[3], tc = vec4(255.0), rc, k; vec3 a, b, c, d, col; float aa, ab, ac, ad, alp;\n");
    for (int i = 0; i < m->nstage; i++) {
        const uint8_t *ci = m->stage[i], *ai = ci + 4, *co = ci + 8, *ao = ci + 12, *o = ci + 16;
        if (o[2]) ADD("  tc = texture(tex[%d], t%d) * 255.0;", o[0], o[1] < 3 ? o[1] : 3);
        else ADD("  tc = vec4(255.0);");
        ADD(" rc = %s; k = kc[%d];\n", o[3] == 0 ? "c0" : o[3] == 1 ? "c1" : "vec4(0.0)", i);
        ADD("  a = %s; b = %s; c = %s; d = %s; aa = %s; ab = %s; ac = %s; ad = %s;\n", rgb[ci[0]], rgb[ci[1]], rgb[ci[2]], rgb[ci[3]], one[ai[0]], one[ai[1]], one[ai[2]], one[ai[3]]);
        if (co[0] == 3) ADD("  col = d + mix(vec3(0.0), c, vec3(greaterThan(a, b)));\n");
        else ADD("  col = (d %c (a + (b - a) * c / 255.0)%s)%s;\n", co[1] ? '-' : '+', bias[co[0]], scale[co[3]]);
        if (ao[0] == 3) ADD("  alp = ad + (aa > ab ? ac : 0.0);\n");
        else ADD("  alp = (ad %c (aa + (ab - aa) * ac / 255.0)%s)%s;\n", ao[1] ? '-' : '+', bias[ao[0]], scale[ao[3]]);
        ADD("  r%d.rgb = clamp(col, %s); r%d.a = clamp(alp, %s);\n", co[2] >> 1, co[2] & 1 ? "0.0, 255.0" : "-1024.0, 1023.0", ao[2] >> 1, ao[2] & 1 ? "0.0, 255.0" : "-1024.0, 1023.0");
    }
    ADD("  vec4 out_ = clamp(r0, 0.0, 255.0);\n");
    int always = m->alogic == 0 ? m->f0 == 7 && m->f1 == 7 : m->alogic == 1 ? m->f0 == 7 || m->f1 == 7 : 0;
    if (!always) {
        static const char* join[4] = {"&&", "||", "!=", "=="};
        char p[40], q[40];
        ADD("  int av = int(out_.a + 0.5);\n  if (!(%s %s %s)) discard;\n", test_text(m->f0, p, "atest.y"), join[m->alogic], test_text(m->f1, q, "atest.w"));
    }
    ADD("  frag = out_ / 255.0;\n");
    if (m->z) ADD("  float z = dot(floor(tc + 0.5), zw) + ztex.y + (ztex.x == 1.0 ? floor(gl_FragCoord.z * 16777215.0 + 0.5) : 0.0);\n"
                  "  gl_FragDepth = mod(z, 16777216.0) / 16777215.0;\n");
    ADD("}\n");
    #undef ADD
    if (n >= (int)sizeof s) return 0;
    GLuint f = glCreateShader(GL_FRAGMENT_SHADER);
    const char* parts[2] = {GLSL, s};
    glShaderSource(f, 2, parts, 0);
    glCompileShader(f);
    GLint ok;
    glGetShaderiv(f, GL_COMPILE_STATUS, &ok);
    if (!ok) {
        char log[600];
        glGetShaderInfoLog(f, sizeof log, 0, log);
        static int said;
        if (!said++) printf("[host] a material's own shader was refused, the general one draws it: %s\n%s", log, s);
        return 0;
    }
    return f;
}

static const Prog* special_make(const Material* m, uint64_t hash) {
    unsigned i = hash >> 40 & (NSPECIAL - 1);
    while (special[i].hash) {
        if (special[i].hash == hash && !memcmp(&special[i].m, m, sizeof *m)) return &special[i].p;
        i = (i + 1) & (NSPECIAL - 1);
    }
    if (nspecial > NSPECIAL * 3 / 4) return &progs[m->z];
    uint64_t t0 = now_ns();
    static GLuint vertex;
    if (!vertex) vertex = shader(GL_VERTEX_SHADER, GLSL, VS);
    nspecial++;
    special[i].m = *m, special[i].hash = hash, special[i].p = progs[m->z];
    GLuint f = special_shader(m);
    if (f) {
        Prog* p = &special[i].p;
        static const char* names[] = {"pos", "col0", "col1", "tc0", "tc1", "tc2", "tc3"};
        p->id = glCreateProgram();
        glAttachShader(p->id, vertex);
        glAttachShader(p->id, f);
        for (int k = 0; k < 7; k++) glBindAttribLocation(p->id, k, names[k]);
        glLinkProgram(p->id);
        glUseProgram(p->id);
        p->kc = glGetUniformLocation(p->id, "kc"), p->creg = glGetUniformLocation(p->id, "creg"), p->atest = glGetUniformLocation(p->id, "atest");
        p->ztex = glGetUniformLocation(p->id, "ztex"), p->zw = glGetUniformLocation(p->id, "zw");
        p->nstage = -2;                          /* one of these */
        int units[8] = {0, 1, 2, 3, 4, 5, 6, 7};
        glUniform1iv(glGetUniformLocation(p->id, "tex"), 8, units);
    }
    uint64_t took = now_ns() - t0;
    special_ns += took;
    if (took > special_most) special_most = took;
    return &special[i].p;
}

/* the program for a state */
static const Prog* special_for(const State* s) {
    Material m = {s->nstage, s->alogic, s->atest[0], s->atest[2], s->ztype != 0};
    for (int i = 0; i < s->nstage; i++)
        for (int k = 0; k < 4; k++) {
            uint8_t* o = m.stage[i];
            o[k] = s->cin[i][k], o[4 + k] = s->ain[i][k], o[8 + k] = s->cop[i][k], o[12 + k] = s->aop[i][k], o[16 + k] = s->ord[i][k];
        }
    uint64_t h = mix(0xcbf29ce484222325u, &m, 5 + 20 * s->nstage) | 1;
    int before = nspecial;
    const Prog* p = special_make(&m, h);
    if (nspecial != before && special_file) {
        FILE* f = fopen(special_file, "ab");
        if (f) { fwrite(&m, sizeof m, 1, f); fclose(f); }
    }
    return p;
}

static void special_open(void) {
    special_on = later && !card_blends && !card_geometry && env_int("SPECIAL", 1, 0, 1);
    if (!special_on || !(special = calloc(NSPECIAL, sizeof *special))) { special_on = 0; return; }
    special_file = getenv("SHADERS");
    FILE* f = special_file ? fopen(special_file, "rb") : 0;
    Material m;
    while (f && fread(&m, sizeof m, 1, f) == 1) {
        int ok = m.nstage >= 1 && m.nstage <= 16 && m.alogic < 4 && m.f0 < 8 && m.f1 < 8 && m.z < 2;
        for (int i = 0; ok && i < m.nstage; i++)
            for (int k = 0; k < 4; k++) {
                const uint8_t* o = m.stage[i];
                if (o[k] > 15 || o[4 + k] > 7 || o[8 + k] > (k == 2 ? 7 : 3) || o[12 + k] > (k == 2 ? 7 : 3) || o[16 + k] > 7) ok = 0;
            }
        if (!ok) break;
        special_make(&m, mix(0xcbf29ce484222325u, &m, 5 + 20 * m.nstage) | 1);
    }
    if (f) fclose(f);
    printf("[host] materials get shaders of their own: %d made ready in %.2f s\n", nspecial, special_ns / 1e9);
    special_ns = special_most = 0;
}
