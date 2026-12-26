/* The live window: decodes the graphics command stream as the game produces it and draws it with OpenGL.
   The C/GL counterpart of render.py (same approximations). Vertices are transformed and lit on the CPU; the TEV
   combiner, alpha test, depth and blending run on the graphics card. Window keys feed controller 1.
   Environment: PLAY=1 turns it on, SCALE internal resolution (1-6), SHOW_FPS 60|30, WINDOW window scale (1-3),
   COUNTER frame counter in a corner (1-4), SHOTS="300,900" also saves those frames to frames/shot_NNNNNN.ppm. */
#include "out/funcs.h"
#include "input.h"
#include "player_gl.h"
#include "card.h"
#if defined _WIN32 && !defined PLAT
#define WINDOWS_CARDS                            /* Direct3D and Vulkan (card_d3d11.c, card_vulkan.c) */
#endif
static const Card* card;                         /* the graphics layer that draws; 0 = OpenGL, which is built in here */
#include "texpack.h"
#include "diffs.h"

/* the help line of Grand Adventure+'s Widescreen setting: this picture is replaced by the one in the file HELPLINE, which the
   launcher makes from the player's own game (helpline.py; 232 x 24, one byte of coverage each, black) */
#define HELP_OLD 0x5dadcb457eef4802u
static uint8_t help_line[232 * 24];
static int help_have;

static void help_open(const char* path) {
    FILE* f = path && *path ? fopen(path, "rb") : 0;
    if (!f) return;
    help_have = fread(help_line, 1, sizeof help_line, f) == sizeof help_line;
    fclose(f);
}
#include <stdarg.h>
#include <time.h>
#include <pthread.h>
#include <signal.h>
#include <unistd.h>

#if !defined _WIN32 && !defined PLAT
typedef void* GLXContextPtr;
static Display* dpy;
static GLXContextPtr main_context;
static XVisualInfo* visual;
static XID win;
static unsigned long wm_delete;
#endif
static GLuint front[2];
static int front_ready = -1, front_shown = -1;    /* waiting to be shown / being shown */
/* The threads only hand their commands to the driver; the card carries them out later, and in no promised order between threads.
   So each leaves a fence behind its work on a shared picture, and the card finishes that before the other thread's work on it.
   Without them a picture could be shown half cleared. */
static GLsync front_drawn[2], front_free[2];      /* the picture is complete / the screen is done with it; under front_mu */
#define GL_FENCE 0x9117                           /* GL_SYNC_GPU_COMMANDS_COMPLETE */
static void after(GLsync* s) {                    /* what follows in this thread runs once *s is reached */
    if (*s) { glWaitSync(*s, 0, ~0ull); glDeleteSync(*s); *s = 0; }
}
static pthread_mutex_t front_mu = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t front_new = PTHREAD_COND_INITIALIZER;
static void* presenter(void* unused);
static int interp;                               /* FPS above 60: record frames and draw between them (interp.h) */
static uint64_t step_ns;                        /* the least time between two pictures */
static int win_w, win_h, show_every = 1, shown_rate = 60;
static volatile int client_w, client_h;           /* the window as it is now; the picture is scaled to fit */
/* console pixel -> picture pixel is (margin + x * kx, y * ky); margin > 0 adds view on both sides (widescreen) */
static float kx = 1, ky = 1, margin = 0;
int only43;                                      /* always 4:3: 1 the company logos, their background colour at the sides; 2 the opening movie */
static int spread;                               /* 2D of this draw is stretched over the width (setting in the game, hle.c) */
static int fb_w, fb_h, copy_w = 512, wide, dirty = 1;
static uint64_t ns_gpu;
static uint64_t now_ns(void);
size_t gpu_need = 1;
static GLuint vbo, fbo_color, fbo_depth, ms_color;
static __thread GLuint fbo, copy_fbo, solid_fbo;               /* edge smoothing: drawn with several samples a pixel, solid_fbo gets the average */
static int samples, counter_place, diffs_on;
static int fbo_serial = 1;                       /* goes up when what they are made of was made again */
static __thread int fbo_made;
/* the shader, and the same with depth taken from a texture (which costs the card its early depth test) */
typedef struct { GLuint id; GLint nstage, cin, ain, cop, aop, ord, kc, creg, atest, alogic, tex, ztex, zw, before, part, now, was, kind, view, arena, dyn0, dyn1, xf0, xf1; } Prog;
static Prog progs[4];                            /* finished vertices, the same with depth from a texture; the two for meshes (mesh.h) */
static int card_geometry;                        /* the vertex shader also transforms and lights */
/* Without pictures in between, too, a frame can be written down first: the game then only waits until its memory has been read, and goes
   on while this thread hands the frame to the graphics driver (gpu_later).  Apple's OpenGL takes several milliseconds for that. */
static int later;
#define RECORDS (interp || card_geometry || later)       /* a frame is written down first and drawn from that (interp.h) */
/* of these, the simplest: finished vertices, each once, straight into the frame's list, and triangles as vertex numbers */
#define PLAIN (later && !interp && !card_geometry && !card_blends)
static void drop_texture(GLuint id);
static int card_blends;                          /* the vertex shader moves things between two game frames (interp.h), not the processor */
int window_up;                                   /* the window has shown its first (black) picture */
unsigned long gpu_frames, gpu_draws, gpu_shown;
static const char* VS_MESH;
static int xf_dirty, nmeshes;
static unsigned vtx_epoch, arena_used;
static unsigned long mesh_drawn, mesh_kept, mesh_new, mesh_hashed;
static void mesh_setup(void);
static void special_open(void);

#define EFB_W 640
#define EFB_H 528

/* ------------------------------------------------------------------ console state */
static uint32_t cp[256], bpr[256], xf[0x1100], bpmask = 0xffffff;
static float creg[4][4], kreg[4][4];
static uint16_t tlut_mem[1024 * 16 * 2];       /* indexed by 16-entry tmem line */
static unsigned tex_epoch = 1;

static inline float xff(int i) { float f; memcpy(&f, &xf[i], 4); return f; }
static inline uint32_t be32(const uint8_t* p) { return (uint32_t)p[0] << 24 | p[1] << 16 | p[2] << 8 | p[3]; }
static inline uint32_t be16(const uint8_t* p) { return p[0] << 8 | p[1]; }

/* ------------------------------------------------------------------ window */
static const char* VS =
    "in vec4 pos; in vec4 col0; in vec4 col1; in vec2 tc0; in vec2 tc1; in vec2 tc2; in vec2 tc3;\n"
    "centroid out vec4 c0; centroid out vec4 c1; centroid out vec2 t0; centroid out vec2 t1; centroid out vec2 t2; centroid out vec2 t3;\n"
    "#ifdef BLEND\n"                            /* before: the vertices of the frame before; from: 1 + this one's place there, or 0 */
    "uniform samplerBuffer before; uniform float part; in float from;\n"
    "#endif\n"
    "void main() {\n"
    "  vec4 p = pos, a = col0, b = col1, u = vec4(tc0, tc1), w = vec4(tc2, tc3);\n"
    "#ifdef BLEND\n"
    "  if (part < 1.0 && from > 0.5) {\n"
    "    int i = (int(from + 0.5) - 1) * 5;\n"
    "    vec4 q = texelFetch(before, i); p = q + (p - q) * part;\n"
    "    q = texelFetch(before, i + 1); a = q + (a - q) * part;\n"
    "    q = texelFetch(before, i + 2); b = q + (b - q) * part;\n"
    "    q = texelFetch(before, i + 3); vec4 d = u - q; u = mix(u, q + d * part, vec4(lessThan(abs(d), vec4(0.25))));\n"      /* scrolling textures */
    "    q = texelFetch(before, i + 4); d = w - q; w = mix(w, q + d * part, vec4(lessThan(abs(d), vec4(0.25))));\n"
    "  }\n"
    "#endif\n"
    "  gl_Position = p; c0 = a; c1 = b; t0 = u.xy; t1 = u.zw; t2 = w.xy; t3 = w.zw; }\n";
static const char* FS =                          /* shader() puts the version, and for the second program ZTEX, in front */
    "centroid in vec4 c0; centroid in vec4 c1; centroid in vec2 t0; centroid in vec2 t1; centroid in vec2 t2; centroid in vec2 t3; out vec4 frag;\n"
    "uniform int nstage, alogic; uniform ivec4 cin[16], ain[16], cop[16], aop[16], ord[16], atest;\n"
    "uniform vec4 kc[16], creg[4]; uniform sampler2D tex[8]; uniform vec2 ztex; uniform vec4 zw;\n"
    "vec4 samp(int m, vec2 u) {\n"
    "  if (m == 0) return texture(tex[0], u); if (m == 1) return texture(tex[1], u);\n"
    "  if (m == 2) return texture(tex[2], u); if (m == 3) return texture(tex[3], u);\n"
    "  if (m == 4) return texture(tex[4], u); if (m == 5) return texture(tex[5], u);\n"
    "  if (m == 6) return texture(tex[6], u); return texture(tex[7], u); }\n"
    "vec4 r[4]; vec4 tc, rc, k;\n"
    "vec3 carg(int i) {\n"
    "  if (i < 8) { vec4 v = r[i / 2]; return (i & 1) == 0 ? v.rgb : v.aaa; }\n"
    "  if (i == 8) return tc.rgb; if (i == 9) return tc.aaa; if (i == 10) return rc.rgb; if (i == 11) return rc.aaa;\n"
    "  if (i == 12) return vec3(255.0); if (i == 13) return vec3(128.0); if (i == 14) return k.rgb; return vec3(0.0); }\n"
    "float aarg(int i) {\n"
    "  if (i < 4) return r[i].a; if (i == 4) return tc.a; if (i == 5) return rc.a; if (i == 6) return k.a; return 0.0; }\n"
    "bool cmpf(int f, int a, int b) {\n"
    "  if (f == 0) return false; if (f == 1) return a < b; if (f == 2) return a == b; if (f == 3) return a <= b;\n"
    "  if (f == 4) return a > b; if (f == 5) return a != b; if (f == 6) return a >= b; return true; }\n"
    "void main() {\n"
    "  for (int i = 0; i < 4; i++) r[i] = creg[i];\n"
    "  for (int s = 0; s < nstage; s++) {\n"
    "    ivec4 o = ord[s];\n"
    "    vec2 u = o.y == 0 ? t0 : o.y == 1 ? t1 : o.y == 2 ? t2 : t3;\n"
    "    tc = o.z != 0 ? samp(o.x, u) * 255.0 : vec4(255.0);\n"
    "    rc = o.w == 0 ? c0 : o.w == 1 ? c1 : vec4(0.0);\n"
    "    k = kc[s];\n"
    "    ivec4 ci = cin[s], ai = ain[s], co = cop[s], ao = aop[s];\n"
    "    vec3 a = carg(ci.x), b = carg(ci.y), c = carg(ci.z), d = carg(ci.w), col;\n"
    "    float aa = aarg(ai.x), ab = aarg(ai.y), ac = aarg(ai.z), ad = aarg(ai.w), alp;\n"
    "    if (co.x == 3) col = d + mix(vec3(0.0), c, vec3(greaterThan(a, b)));\n"
    "    else { vec3 m = a + (b - a) * c / 255.0; col = co.y != 0 ? d - m : d + m;\n"
    "      col = (col + (co.x == 1 ? 128.0 : co.x == 2 ? -128.0 : 0.0)) * (co.w == 1 ? 2.0 : co.w == 2 ? 4.0 : co.w == 3 ? 0.5 : 1.0); }\n"
    "    if (ao.x == 3) alp = ad + (aa > ab ? ac : 0.0);\n"
    "    else { float m = aa + (ab - aa) * ac / 255.0; alp = ao.y != 0 ? ad - m : ad + m;\n"
    "      alp = (alp + (ao.x == 1 ? 128.0 : ao.x == 2 ? -128.0 : 0.0)) * (ao.w == 1 ? 2.0 : ao.w == 2 ? 4.0 : ao.w == 3 ? 0.5 : 1.0); }\n"
    "    int dc = ci.w, da = ai.w; dc = cop[s].z >> 1; da = aop[s].z >> 1;\n"
    "    r[dc].rgb = (cop[s].z & 1) != 0 ? clamp(col, 0.0, 255.0) : clamp(col, -1024.0, 1023.0);\n"
    "    r[da].a = (aop[s].z & 1) != 0 ? clamp(alp, 0.0, 255.0) : clamp(alp, -1024.0, 1023.0);\n"
    "  }\n"
    "  vec4 out_ = clamp(r[0], 0.0, 255.0);\n"
    "  int a = int(out_.a + 0.5);\n"
    "  bool p = cmpf(atest.x, a, atest.y), q = cmpf(atest.z, a, atest.w);\n"
    "  bool keep = alogic == 0 ? p && q : alogic == 1 ? p || q : alogic == 2 ? p != q : p == q;\n"
    "  if (!keep) discard;\n"
    "  frag = out_ / 255.0;\n"
    "#ifdef ZTEX\n"                             /* depth from the last stage's texture (ztex: operation, bias; zw: weights) */
    "  float z = dot(floor(tc + 0.5), zw) + ztex.y + (ztex.x == 1.0 ? floor(gl_FragCoord.z * 16777215.0 + 0.5) : 0.0);\n"
    "  gl_FragDepth = mod(z, 16777216.0) / 16777215.0;\n"
    "#endif\n"
    "}\n";

static GLuint shader(GLenum kind, const char* head, const char* src) {
    GLuint s = glCreateShader(kind);
    const char* parts[2] = {head, src};
    glShaderSource(s, 2, parts, 0);
    glCompileShader(s);
    GLint ok;
    glGetShaderiv(s, GL_COMPILE_STATUS, &ok);
    if (!ok) {
        char log[2000];
        glGetShaderInfoLog(s, sizeof log, 0, log);
        printf("STOPPED: shader error: %s\n", log);
        exit(1);
    }
    return s;
}

static GLuint new_texture(int w, int h, const void* px) {
    if (card) return card->texture(w, h, (void*)px, 0);
    GLuint t;
    glGenTextures(1, &t);
    glActiveTexture(GL_TEXTURE0 + 8);
    glBindTexture(GL_TEXTURE_2D, t);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, px);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    return t;
}

static void drop_texture(GLuint id);
/* frame buffer objects belong to a GL context (what is in them is shared): every drawing thread makes its own */
static __thread GLuint plain_vao;                /* what "no vertex array object" is elsewhere; each context (thread) has its own */
static void own_vao(void) {
#ifdef GL_CORE
    if (!plain_vao) glGenVertexArrays(1, &plain_vao);
    glBindVertexArray(plain_vao);
#endif
}
static void make_fbos(void) {
    own_vao();
    if (fbo_made == fbo_serial) return;
    if (fbo_made) { glDeleteFramebuffers(1, &fbo); glDeleteFramebuffers(1, &copy_fbo); if (solid_fbo) glDeleteFramebuffers(1, &solid_fbo); solid_fbo = 0; }
    fbo_made = fbo_serial;
    glGenFramebuffers(1, &fbo);
    glGenFramebuffers(1, &copy_fbo);
    if (samples > 1) {
        glGenFramebuffers(1, &solid_fbo);
        glBindFramebuffer(GL_FRAMEBUFFER, solid_fbo);
        glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, fbo_color, 0);
    }
    glBindFramebuffer(GL_FRAMEBUFFER, fbo);
    if (samples > 1) glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, ms_color);
    else glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, fbo_color, 0);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_RENDERBUFFER, fbo_depth);
    if (glCheckFramebufferStatus(GL_FRAMEBUFFER) != 0x8CD5) { puts("STOPPED: the graphics driver refused the frame buffer (try Edge smoothing: Off)"); exit(1); }
}

/* make the part of the picture inside x0..x1, y0..y1 readable: averages the samples if there are several */
static void read_picture(int x0, int y0, int x1, int y1) {
    glBindFramebuffer(GL_READ_FRAMEBUFFER, fbo);
    if (samples < 2) return;
    x0 = x0 < 0 ? 0 : x0, y0 = y0 < 0 ? 0 : y0, x1 = x1 > fb_w ? fb_w : x1, y1 = y1 > fb_h ? fb_h : y1;
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, solid_fbo);
    glDisable(GL_SCISSOR_TEST);
    glColorMask(1, 1, 1, 1);
    glBlitFramebuffer(x0, y0, x1, y1, x0, y0, x1, y1, GL_COLOR_BUFFER_BIT, GL_NEAREST);
    glBindFramebuffer(GL_READ_FRAMEBUFFER, solid_fbo);
}

static int env_int(const char* name, int def, int lo, int hi) {
    const char* s = getenv(name);
    int v = s ? atoi(s) : def;
    return v < lo ? lo : v > hi ? hi : v;
}

/* What the launcher's Graphics page and Textures choose.  It can change while the game runs: gpu_settings, settings_apply */
typedef struct { int scale, wide, w, h, full, aa, fps, show, counter, look, volume, native; } Settings;      /* look: 0 the game's textures, 1 recoloured, 2 and pictures;
   native: above 60 the game draws every picture itself, in fights (realdraw.c); else pictures are made in between (interp.h) */
static Settings now_set, new_set;
static int set_waiting;
static pthread_mutex_t set_mu = PTHREAD_MUTEX_INITIALIZER;
static int window_size[2] = {1280, 720};         /* the last one that was not full screen */
static int shot_wanted;
extern int volume, paused, pause_steps;          /* audio.c, runtime.c */

static void set_look(int look) {
    static int recolour, pictures;
    if (look > 0 && !recolour++) diffs_open(getenv("RECOLOUR"));
    if (look > 1 && !pictures++) pics_open(getenv("TEXTURES"));
    diffs_on = look > 0;
    pics_on = look > 1;
}

/* the sizes everything is drawn at */
static void set_sizes(const Settings* s) {
    int scale = s->scale;
    win_w = s->w, win_h = s->h, wide = s->wide;
    float aspect = (float)win_w / win_h;
    if (aspect < 4.0f / 3) wide = 0;
    ky = scale ? scale : win_h / 448.0f;
    kx = scale ? scale : (win_h * 4.0f / 3 < win_w ? win_h * 4.0f / 3 : win_w) / 512.0f;
    if (!scale && !wide && win_h * 4 / 3 > win_w) ky = win_w * 3 / 4 / 448.0f;
    margin = wide ? floorf((448 * ky * aspect - 512 * kx) / 2 + 0.5f) : 0;
    fb_w = (int)(EFB_W * kx + 2 * margin + 0.5f);
    fb_h = (int)(EFB_H * ky + 0.5f);
}

extern volatile int real_cap;                    /* realdraw.c: pictures a second, 0 = off */
static int later_always;                         /* the game never waits for the drawing (LATER) */
/* FPS: the most pictures a second; 0 = the monitor's rate */
static void set_rate(const Settings* s) {
    show_every = s->show <= 30 ? 2 : 1, shown_rate = 60, step_ns = 0;
#if defined _WIN32 || defined PLAT
    int refresh = plat_refresh_rate(), cap = s->fps;
    if (!cap || cap > refresh) cap = refresh;
    interp = cap > 60 && !s->native;
    real_cap = cap > 60 && s->native ? cap : 0;
    if (real_cap) shown_rate = cap;
    later = later_always || real_cap;                       /* the game goes on as soon as its picture is written down */
    if (interp) {
        show_every = 1;
        shown_rate = cap;
        /* at the monitor's own rate it sets the pace; but one that is asleep takes pictures without end */
        step_ns = cap < refresh ? 1000000000u / cap : 800000000u / refresh;
    }
#endif
}

/* what is drawn into; the sizes and samples may be other than before */
static void set_targets(void) {
    if (card) { card->targets(fb_w, fb_h, samples, win_w, win_h); return; }
    static int made_w, made_h;
    if (!fbo_color) { fbo_color = new_texture(fb_w, fb_h, 0); glGenRenderbuffers(1, &fbo_depth); }
    else {
        glActiveTexture(GL_TEXTURE0 + 8);
        glBindTexture(GL_TEXTURE_2D, fbo_color);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, fb_w, fb_h, 0, GL_RGBA, GL_UNSIGNED_BYTE, 0);
    }
    glBindRenderbuffer(GL_RENDERBUFFER, fbo_depth);
    if (samples > 1) {
        glRenderbufferStorageMultisample(GL_RENDERBUFFER, samples, GL_DEPTH_COMPONENT24, fb_w, fb_h);
        if (!ms_color) glGenRenderbuffers(1, &ms_color);
        glBindRenderbuffer(GL_RENDERBUFFER, ms_color);
        glRenderbufferStorageMultisample(GL_RENDERBUFFER, samples, GL_RGBA8, fb_w, fb_h);
    } else glRenderbufferStorage(GL_RENDERBUFFER, GL_DEPTH_COMPONENT24, fb_w, fb_h);
    fbo_serial++;
    make_fbos();
    if (made_w == win_w && made_h == win_h) return;
    made_w = win_w, made_h = win_h;
    for (int i = 0; i < 2; i++) {
        if (front[i]) glDeleteTextures(1, &front[i]);
        front[i] = new_texture(win_w, win_h, 0);
    }
}

/* "S scale wide w h full aa fps show counter look volume native" from the launcher (game thread); w = 0: the screen's size */
static void settings_take(const Settings* s) {
    pthread_mutex_lock(&set_mu);
    new_set = *s;
    set_waiting = 1;
    if (!s->full) window_size[0] = s->w, window_size[1] = s->h;
    pthread_mutex_unlock(&set_mu);
    volume = s->volume;
}
void gpu_settings(const char* line) {
    Settings s = {0};
    if (sscanf(line, "%d %d %d %d %d %d %d %d %d %d %d %d", &s.scale, &s.wide, &s.w, &s.h, &s.full, &s.aa, &s.fps, &s.show, &s.counter, &s.look, &s.volume, &s.native) < 11) return;
#if defined _WIN32 || defined PLAT
    if (s.w < 1 || s.h < 1) plat_screen(&s.w, &s.h);
#endif
    if (s.w < 1 || s.h < 1 || s.scale < 0 || s.scale > 8 || s.aa < 0 || s.aa > 8 || s.volume < 0 || s.volume > 100) return;
    settings_take(&s);
}
int gpu_waiting(void) { return __atomic_load_n(&set_waiting, __ATOMIC_RELAXED) || __atomic_load_n(&shot_wanted, __ATOMIC_RELAXED); }

#if defined _WIN32 || defined PLAT
static Settings settings_copy(void) {
    pthread_mutex_lock(&set_mu);
    Settings s = new_set;
    pthread_mutex_unlock(&set_mu);
    return s;
}
static int shape_of(int w, int h) { return w * 3 <= h * 4 + 3 ? 0 : w * 9 <= h * 16 + 9 ? 1 : 2; }       /* 4:3, 16:9, wider */
int menu_get(int what) {
    Settings s = settings_copy();
    switch (what) {
    case SET_SCALE: return s.scale;
    case SET_SHAPE: return !s.wide ? 0 : s.full ? 3 : shape_of(s.w, s.h);
    case SET_SIZE: return s.full ? 0 : s.w << 16 | s.h;
    case SET_FULL: return s.full;
    case SET_AA: return s.aa;
    case SET_RATE: return s.show <= 30 ? 30 : s.fps == 60 ? 60 : s.fps | (s.native ? RATE_NATIVE : 0);
    case SET_COUNTER: return s.counter;
    case SET_LOOK: return s.look;
    case SET_VOLUME: return s.volume;
    case SET_PAUSED: return paused;
    }
    return 0;
}
int menu_can(int what, int value) {
    int full = settings_copy().full;
    if (what == SET_SIZE) return !full;
    if (what == SET_SHAPE) return full ? value == 0 || value == 3 : value < 3;
    if (what == SET_LOOK) return !value || (getenv("RECOLOUR") && (value == 1 || getenv("TEXTURES")));
    return 1;
}
void menu_set(int what, int value) {
    static const int first[3][2] = {{1280, 960}, {1280, 720}, {1720, 720}};
    if (what == SET_PAUSED) { __atomic_store_n(&paused, value, __ATOMIC_RELAXED); return; }
    if (what == SET_STEP) { __atomic_store_n(&pause_steps, 1, __ATOMIC_RELAXED); return; }
    if (what == SET_SHOT) { __atomic_store_n(&shot_wanted, 1, __ATOMIC_RELAXED); return; }
    if (!menu_can(what, value)) return;
    Settings s = settings_copy();
    switch (what) {
    case SET_SCALE: s.scale = value; break;
    case SET_SHAPE:
        s.wide = value > 0;
        if (!s.full && shape_of(s.w, s.h) != value) s.w = first[value][0], s.h = first[value][1];
        break;
    case SET_SIZE: s.w = value >> 16, s.h = value & 0xffff, s.wide = shape_of(s.w, s.h) > 0; break;
    case SET_FULL:
        s.full = value;
        if (value) plat_screen(&s.w, &s.h);
        else {
            s.w = window_size[0], s.h = window_size[1];
            if (s.wide != (shape_of(s.w, s.h) > 0)) s.w = first[s.wide][0], s.h = first[s.wide][1];
        }
        break;
    case SET_AA: s.aa = value; break;
    case SET_RATE: s.native = (value & RATE_NATIVE) != 0, value &= ~RATE_NATIVE, s.fps = value == 30 ? 60 : value, s.show = value == 30 ? 30 : 60; break;
    case SET_COUNTER: s.counter = value; break;
    case SET_LOOK: s.look = value; break;
    case SET_VOLUME: s.volume = value; break;
    }
    settings_take(&s);
    printf("[set] %d %d %d %d %d %d %d %d %d %d %d %d\n", s.scale, s.wide, s.w, s.h, s.full, s.aa, s.fps, s.show, s.counter, s.look, s.volume, s.native);   /* the launcher remembers it */
}
#endif

int gpu_on;
void gpu_init(void) {
    gpu_on = 1;
    now_set.look = env_int("LOOK", 2, 0, 2);
    set_look(now_set.look);
    help_open(getenv("HELPLINE"));
    int scale = env_int("SCALE", 2, 0, 8);                      /* 0: draw at the window's own resolution */
    int ws = env_int("WINDOW", 1, 1, 3), full = 0;
    wide = env_int("WIDE", 0, 0, 1);
    win_w = 640 * ws;
    win_h = 480 * ws;
    const char* win_size = getenv("WINDOW");                    /* 1-3: that many times 640x480; "1280x720": a window of that size */
    int size_w, size_h;
    if (win_size && sscanf(win_size, "%dx%d", &size_w, &size_h) == 2 && size_w > 0 && size_h > 0) win_w = size_w, win_h = size_h;
    window_size[0] = win_w, window_size[1] = win_h;
    const char* out_size = getenv("OUT");                       /* "3440x1440": full screen at that size */
    if (out_size && sscanf(out_size, "%dx%d", &win_w, &win_h) == 2) full = 1;
#ifdef PLAT
    if (out_size && !strcmp(out_size, "screen")) { plat_screen(&win_w, &win_h); full = 1; }
#endif
    now_set = (Settings){scale, wide, win_w, win_h, full, env_int("AA", 4, 0, 8), env_int("FPS", 0, 0, 500), env_int("SHOW_FPS", 60, 30, 60),
                         env_int("COUNTER", 0, 0, 4), now_set.look, env_int("VOLUME", 100, 0, 100), env_int("NATIVE", 0, 0, 1)};
    new_set = now_set;
    volume = now_set.volume;
    samples = now_set.aa, counter_place = now_set.counter;
    set_sizes(&now_set);
    set_rate(&now_set);
#if defined _WIN32 || defined PLAT
#ifdef WINDOWS_CARDS
    const char* layer = getenv("RENDERER");                     /* "d3d11", "vulkan"; anything else, or a PC that cannot: OpenGL */
    const Card* want = !layer ? 0 : !strcmp(layer, "d3d11") ? &card_d3d11 : !strcmp(layer, "vulkan") ? &card_vulkan : 0;
    if (want) {
        if (want->open()) card = want;
        else printf("[host] %s cannot be used here: OpenGL instead\n", want->name);
    }
#endif
    void* window = plat_window(win_w, win_h, full, "One Piece Grand Adventure (recompiled)", !card);
    if (card) {
        printf("[host] window: %dx%d%s, picture drawn at %dx%d%s, up to %d pictures per second\n", win_w, win_h, full ? " full screen" : "",
               (int)(512 * kx + 2 * margin), (int)(448 * ky), wide ? " (widescreen)" : "", shown_rate / show_every);
        card_blends = card_geometry = 1;
        mesh_setup();
        set_targets();
        card->window(window);
        __atomic_store_n(&window_up, 1, __ATOMIC_RELEASE);
        if (interp) { void start_drawer(void); start_drawer(); }
        return;
    }
#else
    XInitThreads();
    dpy = XOpenDisplay(0);
    if (!dpy) { puts("STOPPED: cannot open a window (no display)"); exit(1); }
    int attr[] = {4, 5, 12, 24, 0};
    int scr = XDefaultScreen(dpy);
    XVisualInfo* vi = glXChooseVisual(dpy, scr, attr);
    XSetWindowAttributes a = {0};
    a.colormap = XCreateColormap(dpy, XRootWindow(dpy, scr), vi->visual, 0);
    a.event_mask = 1 | 2 | (1 << 17) | (1 << 21);      /* key press, key release, structure, focus */
    win = XCreateWindow(dpy, XRootWindow(dpy, scr), 0, 0, win_w, win_h, 0, vi->depth, 1, vi->visual,
                        1 << 13 | 1 << 11 | 1 << 3, &a);
    if (full) {
        unsigned long state = XInternAtom(dpy, "_NET_WM_STATE", 0), fs = XInternAtom(dpy, "_NET_WM_STATE_FULLSCREEN", 0);
        XChangeProperty(dpy, win, state, 4 /* ATOM */, 32, 0, (const unsigned char*)&fs, 1);
    }
    XStoreName(dpy, win, "One Piece Grand Adventure (recompiled)");
    wm_delete = XInternAtom(dpy, "WM_DELETE_WINDOW", 0);
    XSetWMProtocols(dpy, win, &wm_delete, 1);
    XkbSetDetectableAutoRepeat(dpy, 1, 0);
    XMapWindow(dpy, win);
    visual = vi;
    main_context = glXCreateContext(dpy, vi, 0, 1);
    glXMakeCurrent(dpy, win, main_context);
#endif
    gl_load();
    printf("[host] window: %s, %dx%d%s, picture drawn at %dx%d%s, up to %d pictures per second\n", glGetString(0x1F01),
           win_w, win_h, full ? " full screen" : "", (int)(512 * kx + 2 * margin), (int)(448 * ky),
           wide ? " (widescreen)" : "", shown_rate / show_every);
#if defined _WIN32 || defined PLAT
    if (env_int("CARD_BLEND", 1, 0, 1)) {             /* OpenGL 3.1, and room for a frame of any size we have seen */
        const char* version = (const char*)glGetString(0x1F02);
        GLint most = 0;
        if (version && atof(version) >= 3.1 && glTexBuffer && glUniform1f) glGetIntegerv(0x8C2B /* GL_MAX_TEXTURE_BUFFER_SIZE */, &most);
        card_blends = most >= 5 << 20;
        card_geometry = card_blends && atof(version) >= 3.3 && glGenVertexArrays && glBindVertexArray && glBufferSubData && glUniform3iv && glUniform3fv && env_int("CARD_GEOMETRY", 1, 0, 1);
    }
#ifdef PLAT
#ifdef __APPLE__
    later_always = env_int("LATER", 1, 0, 1);
#else
    later_always = env_int("LATER", 0, 0, 1);                   /* the test on Linux */
#endif
    later = later_always || real_cap;
#endif
    printf("[host] models are transformed and lit by the %s\n", card_geometry ? "graphics card" : "processor");
    printf("[host] in-between pictures are worked out by the %s\n", card_blends ? "graphics card" : "processor");
#endif
    const char* head[2] = {GLSL, GLSL "#define ZTEX\n"}, *head_blend[2] = {GLSL_BLEND, GLSL_BLEND "#define ZTEX\n"};
    for (int k = 0; k < (card_geometry ? 4 : 2); k++) {
        Prog* p = &progs[k];
        p->id = glCreateProgram();
        glAttachShader(p->id, k > 1 ? shader(GL_VERTEX_SHADER, "#version 330\n", VS_MESH) : shader(GL_VERTEX_SHADER, card_blends ? GLSL_BLEND "#define BLEND\n" : head[0], VS));
        glAttachShader(p->id, shader(GL_FRAGMENT_SHADER, k > 1 ? k == 2 ? "#version 330\n" : "#version 330\n#define ZTEX\n" : card_blends ? head_blend[k] : head[k], FS));
        static const char* names[] = {"pos", "col0", "col1", "tc0", "tc1", "tc2", "tc3", "from"};
        for (int i = 0; i < 7 + card_blends && k < 2; i++) glBindAttribLocation(p->id, i, names[i]);
        glLinkProgram(p->id);
        glUseProgram(p->id);
        #define U(v) p->v = glGetUniformLocation(p->id, #v)
        U(nstage); U(cin); U(ain); U(cop); U(aop); U(ord); U(kc); U(creg); U(atest); U(alogic); U(tex); U(ztex); U(zw); U(before); U(part); U(now); U(was); U(kind); U(view); U(arena); U(dyn0); U(dyn1); U(xf0); U(xf1);
        int units[8] = {0, 1, 2, 3, 4, 5, 6, 7};
        glUniform1iv(p->tex, 8, units);
        if (card_blends && k < 2) glUniform1i(p->before, 9);
        if (k > 1) { glUniform1i(p->arena, 10); glUniform1i(p->dyn0, 11); glUniform1i(p->dyn1, 12); glUniform1i(p->xf0, 13); glUniform1i(p->xf1, 14); }
    }

    if (card_geometry) mesh_setup();
    special_open();
    glGenBuffers(1, &vbo);
    glBindBuffer(GL_ARRAY_BUFFER, vbo);
    GLint most = 8;
    glGetIntegerv(0x8D57 /* GL_MAX_SAMPLES */, &most);
    if (samples > most) samples = most;
    set_targets();
    glFlush();
    pthread_t t;
    if (pthread_create(&t, 0, presenter, 0)) exit(2);
#if defined _WIN32 || defined PLAT
    if (interp) { void start_drawer(void); start_drawer(); }
#endif
}

/* ------------------------------------------------------------------ keyboard */
static void key(unsigned long sym, int down) {
    static const struct { unsigned long sym; unsigned bit; } map[] = {
        {0xff51, PAD_LEFT}, {0xff52, PAD_UP}, {0xff53, PAD_RIGHT}, {0xff54, PAD_DOWN}, {0xff0d, PAD_START},
        {'j', PAD_A}, {'k', PAD_B}, {'i', PAD_Y}, {'l', PAD_X}, {'h', PAD_Z}, {'u', PAD_L}, {'o', PAD_R}};
    static int held[4];                       /* stick: a d w s */
    for (int i = 0; i < (int)(sizeof map / sizeof *map); i++)
        if (map[i].sym == sym) pad_keys.buttons = down ? pad_keys.buttons | map[i].bit : pad_keys.buttons & ~map[i].bit;
    static const char stick[] = "adws";
    const char* s = sym && sym < 128 ? strchr(stick, (int)sym) : 0;
    if (s) held[s - stick] = down;
    pad_keys.sx = 100 * (held[1] - held[0]);
    pad_keys.sy = 100 * (held[2] - held[3]);
    if (sym == 'u') pad_keys.lt = down ? 200 : 0;
    if (sym == 'o') pad_keys.rt = down ? 200 : 0;
    if (sym == 0xff1b && down) (fflush(stdout), _exit(0));   /* Esc */
}

#if defined _WIN32 || defined PLAT
void plat_key(unsigned long sym, int down) { key(sym, down); }
void plat_focus_lost(void) { pad_keys = (PadState){0}; }
void plat_resized(int w, int h) { client_w = w; client_h = h; }
void gpu_events(void) { if (gpu_on) plat_events(); }
#else
void gpu_events(void) {
    if (!dpy) return;
    while (XPending(dpy)) {
        XEvent e;
        XNextEvent(dpy, &e);
        if (e.type == 2 || e.type == 3) key(XLookupKeysym(&e, 0), e.type == 2);
        else if (e.type == 10) pad_keys = (PadState){0};            /* lost focus: let go of everything */
        else if (e.type == 22) { client_w = e.configure.width; client_h = e.configure.height; }
        else if (e.type == 33 || e.type == 17) (fflush(stdout), _exit(0));                     /* window closed */
    }
}
#endif

/* ------------------------------------------------------------------ vertex formats */
static const int CSIZE[8] = {1, 1, 2, 2, 4, 0, 0, 0}, COLSIZE[8] = {2, 3, 4, 2, 3, 4, 0, 0};
enum { A_PNIDX, A_TIDX, A_POS, A_NRM, A_COL0, A_COL1, A_TEX0 };
typedef struct { uint8_t what, how, size, n, f, shift, breg, slot; } Attr;

static int layout(int fmt, Attr* out, int* vsize) {
    uint32_t lo = cp[0x50], hi = cp[0x60], a = cp[0x70 + fmt], b = cp[0x80 + fmt], c = cp[0x90 + fmt];
    int n = 0, total = 0;
    for (int i = 0; i < 9; i++)
        if (lo >> i & 1) out[n++] = (Attr){i ? A_TIDX : A_PNIDX, 1, 1, 0, 0, 0, 0, (uint8_t)(i ? i - 1 : 0)};
    int how = lo >> 9 & 3;
    if (how) { int cnt = 2 + (a & 1), f = a >> 1 & 7; out[n++] = (Attr){A_POS, how, cnt * CSIZE[f], cnt, f, a >> 4 & 31, 0xa0, 0}; }
    how = lo >> 11 & 3;
    if (how) {
        int cnt = a >> 9 & 1 ? 9 : 3, f = a >> 10 & 7, idx3 = cnt == 9 && a >> 31 && how > 1;
        for (int k = 0; k < (idx3 ? 3 : 1); k++)
            out[n++] = (Attr){k ? A_TIDX : A_NRM, how, cnt * CSIZE[f], 3, f, f == 1 ? 6 : f == 3 ? 14 : 0, 0xa1, 9};
    }
    for (int k = 0; k < 2; k++) {
        how = lo >> (13 + 2 * k) & 3;
        if (how) { int f = a >> (14 + 4 * k) & 7; out[n++] = (Attr){A_COL0 + k, how, COLSIZE[f], 0, f, 0, 0xa2 + k, 0}; }
    }
    uint32_t tex[8] = {a >> 21, b, b >> 9, b >> 18, (b >> 27 & 31) | (c & 31) << 5, c >> 5, c >> 14, c >> 23};
    for (int k = 0; k < 8; k++) {             /* each entry: count bit, 3 format bits, 5 shift bits */
        how = hi >> (2 * k) & 3;
        if (how) {
            int cnt = 1 + (tex[k] & 1), f = tex[k] >> 1 & 7;
            out[n++] = (Attr){A_TEX0 + k, how, cnt * CSIZE[f], cnt, f, tex[k] >> 4 & 31, 0xa4 + k, 0};
        }
    }
    for (int i = 0; i < n; i++) total += out[i].how == 1 ? out[i].size : out[i].how - 1;
    *vsize = total;
    return n;
}

static float comp(const uint8_t* p, int f, int shift) {
    float v;
    switch (f) {
    case 0: v = p[0]; break;
    case 1: v = (int8_t)p[0]; break;
    case 2: v = be16(p); break;
    case 3: v = (int16_t)be16(p); break;
    default: { uint32_t u = be32(p); memcpy(&v, &u, 4); return v; }
    }
    return v / (float)(1u << shift);
}

/* n (1 to 3) of them at once.  May read up to 16 bytes from p on. */
#ifdef __SSE4_1__
#include <immintrin.h>
static inline void comps(const uint8_t* p, int f, int shift, int n, float* o) {
    __m128i v;
    __m128 r;
    switch (f) {
    case 0: v = _mm_cvtepu8_epi32(_mm_loadl_epi64((const __m128i*)p)); break;
    case 1: v = _mm_cvtepi8_epi32(_mm_loadl_epi64((const __m128i*)p)); break;
    case 2: case 3: {
        const __m128i turn = _mm_setr_epi8(1, 0, 3, 2, 5, 4, 7, 6, -1, -1, -1, -1, -1, -1, -1, -1);
        v = _mm_shuffle_epi8(_mm_loadl_epi64((const __m128i*)p), turn);
        v = f == 2 ? _mm_cvtepu16_epi32(v) : _mm_cvtepi16_epi32(v);
        break;
    }
    default:
        r = _mm_castsi128_ps(_mm_shuffle_epi8(_mm_loadu_si128((const __m128i*)p), _mm_setr_epi8(3, 2, 1, 0, 7, 6, 5, 4, 11, 10, 9, 8, 15, 14, 13, 12)));
        goto out;
    }
    /* times 2^-shift: exactly the division in comp() */
    r = _mm_mul_ps(_mm_cvtepi32_ps(v), _mm_castsi128_ps(_mm_set1_epi32((127 - shift) << 23)));
out:
    if (n == 1) _mm_store_ss(o, r);
    else {
        _mm_storel_pi((__m64*)o, r);
        if (n == 3) _mm_store_ss(o + 2, _mm_movehl_ps(r, r));
    }
}
#else
static inline void comps(const uint8_t* p, int f, int shift, int n, float* o) { for (int c = 0; c < n; c++) o[c] = comp(p + c * CSIZE[f], f, shift); }
#endif

static void colour(const uint8_t* p, int f, float* o) {
    uint32_t v;
    switch (f) {
    case 0: v = be16(p); o[0] = (v >> 11) * 255 / 31; o[1] = (v >> 5 & 63) * 255 / 63; o[2] = (v & 31) * 255 / 31; o[3] = 255; break;
    case 1: case 2: o[0] = p[0]; o[1] = p[1]; o[2] = p[2]; o[3] = 255; break;
    case 3: o[0] = (p[0] >> 4) * 17; o[1] = (p[0] & 15) * 17; o[2] = (p[1] >> 4) * 17; o[3] = (p[1] & 15) * 17; break;
    case 4: v = p[0] << 16 | p[1] << 8 | p[2];
        for (int i = 0; i < 4; i++) o[i] = (v >> (18 - 6 * i) & 63) * 255 / 63;
        break;
    default: for (int i = 0; i < 4; i++) o[i] = p[i];
    }
}

/* ------------------------------------------------------------------ textures */
typedef struct { uint32_t addr; uint16_t w, h; uint8_t fmt, copy; uint16_t tlut; uint64_t hash; unsigned epoch; GLuint id; int pic; /* replacement picture + 1 (texpack.h) */
                 int pw, ph, whole; /* a copy: its size in pixels, and whether it is of the whole width */ } Tex;
#define NTEX 4096
static Tex texs[NTEX];
static int ntexs;
static uint32_t pix[1024 * 1024];

static uint32_t rgba(int r, int g, int b, int a) { return r | g << 8 | b << 16 | (uint32_t)a << 24; }
static uint32_t c565(int v) { return rgba((v >> 11) * 255 / 31, (v >> 5 & 63) * 255 / 63, (v & 31) * 255 / 31, 255); }
static uint32_t c5a3(int v) {
    if (v & 0x8000) return rgba((v >> 10 & 31) * 255 / 31, (v >> 5 & 31) * 255 / 31, (v & 31) * 255 / 31, 255);
    return rgba((v >> 8 & 15) * 17, (v >> 4 & 15) * 17, (v & 15) * 17, (v >> 12 & 7) * 255 / 7);
}
static uint32_t ia8(int v) { return rgba(v & 255, v & 255, v & 255, v >> 8); }
static uint32_t blend3(uint32_t a, uint32_t b, int wa, int wb) {
    uint32_t o = 0;
    for (int s = 0; s < 32; s += 8) o |= (((a >> s & 255) * wa + (b >> s & 255) * wb) / (wa + wb)) << s;
    return o;
}

static const struct { int bw, bh, bpp; } TF[16] = {{8, 8, 4}, {8, 4, 8}, {8, 4, 8}, {4, 4, 16}, {4, 4, 16}, {4, 4, 16}, {4, 4, 32},
    {0, 0, 0}, {8, 8, 4}, {8, 4, 8}, {4, 4, 16}, {0, 0, 0}, {0, 0, 0}, {0, 0, 0}, {8, 8, 4}};

static void decode(const uint8_t* src, int w, int h, int fmt, int tlut, int tfmt) {
    int bw = TF[fmt].bw, bh = TF[fmt].bh;
    for (int ty = 0; ty < h; ty += bh)
        for (int tx = 0; tx < w; tx += bw, src += bw * bh * TF[fmt].bpp / 8) {
            uint32_t tile[64];
            if (fmt == 14) {
                for (int s = 0; s < 4; s++) {
                    const uint8_t* q = src + 8 * s;
                    int c0 = be16(q), c1 = be16(q + 2);
                    uint32_t pal[4] = {c565(c0), c565(c1)};
                    if (c0 > c1) { pal[2] = blend3(pal[0], pal[1], 2, 1); pal[3] = blend3(pal[0], pal[1], 1, 2); }
                    else { pal[2] = blend3(pal[0], pal[1], 1, 1); pal[3] = pal[2] & 0xffffff; }
                    for (int y = 0; y < 4; y++)
                        for (int x = 0; x < 4; x++) tile[(s / 2 * 4 + y) * 8 + s % 2 * 4 + x] = pal[q[4 + y] >> (6 - 2 * x) & 3];
                }
            } else
                for (int i = 0; i < bw * bh; i++) {
                    int v;
                    if (fmt == 6) { tile[i] = rgba(src[2 * i + 1], src[32 + 2 * i], src[33 + 2 * i], src[2 * i]); continue; }
                    if (TF[fmt].bpp == 4) v = i & 1 ? src[i / 2] & 15 : src[i / 2] >> 4;
                    else if (TF[fmt].bpp == 8) v = src[i];
                    else v = be16(src + 2 * i);
                    switch (fmt) {
                    case 0: tile[i] = rgba(v * 17, v * 17, v * 17, v * 17); break;
                    case 1: tile[i] = rgba(v, v, v, v); break;
                    case 2: tile[i] = rgba((v & 15) * 17, (v & 15) * 17, (v & 15) * 17, (v >> 4) * 17); break;
                    case 3: tile[i] = ia8(v); break;
                    case 4: tile[i] = c565(v); break;
                    case 5: tile[i] = c5a3(v); break;
                    default: {
                        int e = tlut_mem[(tlut * 16 + (v & 0x3fff)) & 0x7fff];
                        tile[i] = tfmt == 0 ? ia8(e) : tfmt == 1 ? c565(e) : c5a3(e);
                    }
                    }
                }
            for (int y = 0; y < bh && ty + y < h; y++)
                for (int x = 0; x < bw && tx + x < w; x++) pix[(ty + y) * w + tx + x] = tile[y * bw + x];
        }
}

static Tex* tex_slot(uint32_t addr, int w, int h, int fmt, int tlut) {
    for (int i = 0; i < ntexs; i++)
        if (texs[i].addr == addr && texs[i].w == w && texs[i].h == h && texs[i].fmt == fmt && texs[i].tlut == tlut) return &texs[i];
    if (ntexs == NTEX) {                        /* full: start over */
        for (int i = 0; i < ntexs; i++) drop_texture(texs[i].id);
        ntexs = 0;
    }
    texs[ntexs] = (Tex){addr, w, h, fmt, 0, tlut, 0, 0, 0};
    return &texs[ntexs++];
}

static State st;
static void apply_state(const State* s, int mesh);

static uint64_t pic_spent;                       /* time put into replacement pictures this frame */
#define PIC_BUDGET 3000000                       /* ns; the rest of them wait for the next frames, or the game would stutter */
static uint8_t mipmapped[65536];                /* by GL texture: a replacement picture, which has smaller versions of itself */

/* the GL texture of a replacement picture, 0 while it is not ready */
static GLuint pic_texture(int i) {
    Pic* p = &pics[i];
    if (p->id) return p->id;
    pthread_mutex_lock(&pic_lock);
    int ready = p->state == 2;
    if (p->state == 0 && pic_nwant < 256) {      /* unpack it next */
        int have = 0;
        for (int k = 0; k < pic_nwant; k++) have |= pic_want[k] == i;
        if (!have) pic_want[pic_nwant++] = i;
    }
    pthread_mutex_unlock(&pic_lock);
    if (!ready || pic_spent > PIC_BUDGET) return 0;
    uint64_t t0 = now_ns();
    pic_blend(p);
    if (card) p->id = card->texture(p->pw, p->ph, p->px, 1);
    else {
        p->id = new_texture(p->pw, p->ph, p->px);
        glGenerateMipmap(GL_TEXTURE_2D);
        if (p->id < sizeof mipmapped) mipmapped[p->id] = 1;
        free(p->px);
    }
    p->px = 0;
    p->state = 3;
    pic_spent += now_ns() - t0;
    return p->id;
}

/* the GL texture for texture map m, decoded and uploaded if need be; 0 if there is none */
static GLuint texture_for(int m, uint32_t* mode_out, uint32_t* src_out) {
    int r = (m < 4 ? 0x80 : 0xa0) + (m & 3);
    uint32_t mode = bpr[r], img = bpr[r + 8], tl = bpr[r + 0x18];
    int w = (img & 1023) + 1, h = (img >> 10 & 1023) + 1, fmt = img >> 20 & 15;
    uint32_t addr = (bpr[r + 0x14] << 5) & 0x1ffffff;
    Tex* t = 0;
    for (int i = 0; i < ntexs; i++)            /* something the game rendered into this address */
        if (texs[i].copy && texs[i].addr == addr) { t = &texs[i]; break; }
    if (!t) {
        if (!TF[fmt].bpp) return 0;
        int palette = fmt >= 8 && fmt <= 10 ? tl & 0xfff : 0;
        t = tex_slot(addr, w, h, fmt, palette);
        if (t->epoch != tex_epoch) {
            size_t size = (size_t)((w + TF[fmt].bw - 1) / TF[fmt].bw) * ((h + TF[fmt].bh - 1) / TF[fmt].bh)
                          * TF[fmt].bw * TF[fmt].bh * TF[fmt].bpp / 8;
            if (addr + size > RAM_SIZE) return 0;
            uint64_t hash = 0xcbf29ce484222325u, v;
            for (size_t i = 0; i + 8 <= size; i += 8) { memcpy(&v, ram + addr + i, 8); hash = (hash ^ v) * 0x100000001b3u; }
            if (fmt >= 8 && fmt <= 10)                /* only these use a palette */
                for (int i = 0; i < (fmt == 8 ? 16 : fmt == 9 ? 256 : 16384); i++)
                    hash = (hash ^ tlut_mem[((tl & 1023) * 16 + i) & 0x7fff]) * 0x100000001b3u;
            if (!t->id || hash != t->hash) {
                int base = (tl & 1023) * 16;
                const Diff* d = diffs_on && ndiffs ? diff_find(ram + addr, size, w, h, fmt, tlut_mem, base) : 0;
                decode(d ? diff_apply(d, ram + addr, tlut_mem, base) : ram + addr, w, h, fmt, tl & 1023, tl >> 10 & 3);
                if (d) diff_apply(d, ram + addr, tlut_mem, base);              /* the palette as it was */
                if (help_have && fmt == 9 && w == 232 && h == 24) {   /* the Widescreen setting's help line? */
                    uint64_t data = 0xcbf29ce484222325u;
                    for (size_t i = 0; i + 8 <= size; i += 8) { memcpy(&v, ram + addr + i, 8); data = (data ^ v) * 0x100000001b3u; }
                    if (data == HELP_OLD)
                        for (int i = 0; i < 232 * 24; i++) pix[i] = (uint32_t)help_line[i] << 24;
                }
                if (t->id && later && !interp) drop_texture(t->id), t->id = 0;      /* what is written down but not drawn yet needs the old one */
                if (!t->id) t->id = new_texture(w, h, pix);
                else if (card) { drop_texture(t->id); t->id = new_texture(w, h, pix); }      /* the old one stays as it is for the frames that use it */
                else {
                    glActiveTexture(GL_TEXTURE0 + 8);
                    glBindTexture(GL_TEXTURE_2D, t->id);
                    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, pix);
                }
                t->hash = hash;
                t->pic = pics_on && npics ? pic_find(ram + addr, size, w, h, fmt, tlut_mem, (tl & 1023) * 16) + 1 : 0;
                if (t->pic) pic_under(&pics[t->pic - 1], pix);
            }
            t->epoch = tex_epoch;
        }
    }
    *mode_out = mode;
    *src_out = addr;
    GLuint picture = t->pic ? pic_texture(t->pic - 1) : 0;
    return picture ? picture : t->id;
}

static void bind_texture(GLuint id, uint32_t mode, int unit) {
    glActiveTexture(GL_TEXTURE0 + unit);
    glBindTexture(GL_TEXTURE_2D, id);
    static const GLint wrap[4] = {0x812F, 0x2901, 0x8370, 0x812F};
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, wrap[mode & 3]);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, wrap[mode >> 2 & 3]);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, mode >> 4 & 1 ? GL_LINEAR : GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, mode >> 7 & 1 ? (id < sizeof mipmapped && mipmapped[id] ? 0x2703 /* GL_LINEAR_MIPMAP_LINEAR */ : GL_LINEAR) : GL_NEAREST);
}

/* ------------------------------------------------------------------ vertices */
typedef struct { float pos[3], nrm[3], col[2][4], tc[8][2]; int pn, tm[8]; } In;

static void lit(const In* v, const float* eye, const float* n, int chan, int alpha, float* result) {
    uint32_t ctl = xf[0x100e + chan + 2 * alpha], mat = xf[0x100c + chan], amb = xf[0x100a + chan];
    int lo = alpha ? 3 : 0, hi = alpha ? 4 : 3;
    for (int i = lo; i < hi; i++) {
        float m = ctl & 1 ? v->col[chan][i] : (mat >> (24 - 8 * i) & 255);
        if (ctl >> 1 & 1) {
            float sum = ctl >> 6 & 1 ? v->col[chan][i] : (amb >> (24 - 8 * i) & 255);
            unsigned mask = (ctl >> 2 & 15) | (ctl >> 11 & 15) << 4;
            for (int l = 0; l < 8; l++) {
                if (!(mask >> l & 1)) continue;
                int b = 0x600 + 16 * l;
                float d[3] = {xff(b + 10) - eye[0], xff(b + 11) - eye[1], xff(b + 12) - eye[2]};
                float len = sqrtf(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]) + 1e-9f;
                float ndl = (d[0] * n[0] + d[1] * n[1] + d[2] * n[2]) / len;
                int fn = ctl >> 7 & 3;
                float diff = fn == 0 ? 1.0f : fn == 2 ? fmaxf(ndl, 0) : ndl, att = 1.0f;
                if (ctl >> 9 & 1 && ctl >> 10 & 1) {
                    float c = -(d[0] * xff(b + 13) + d[1] * xff(b + 14) + d[2] * xff(b + 15)) / len;
                    float ca = xff(b + 4) + xff(b + 5) * c + xff(b + 6) * c * c, k = xff(b + 7) + xff(b + 8) * len + xff(b + 9) * len * len;
                    att = k ? fmaxf(ca, 0) / k : 0;
                }
                sum += diff * att * (xf[b + 3] >> (24 - 8 * i) & 255);
            }
            m = m * fminf(fmaxf(sum, 0), 255) / 255.0f;
        }
        result[i] = m;
    }
}

static struct { float p[6], sx, sy, sz, ox, oy, oz; int ortho, nchan, ntex, nrm; } td;
static void transform_setup(void) {
    for (int i = 0; i < 6; i++) td.p[i] = xff(0x1020 + i);
    td.sx = xff(0x101a), td.sy = xff(0x101b), td.sz = xff(0x101c), td.ox = xff(0x101d), td.oy = xff(0x101e), td.oz = xff(0x101f);
    td.ortho = xf[0x1026] & 1;
    td.nchan = xf[0x1009] & 3;
    td.ntex = xf[0x103f] & 15;
    td.nrm = cp[0x50] >> 11 & 3;
}
static inline void transform(const In* v, Out* o) {
    int pn = v->pn;
    float m[12], eye[3];
    if (pn * 4 + 12 <= 0x100) memcpy(m, &xf[pn * 4], sizeof m);
    else for (int i = 0; i < 12; i++) m[i] = xff((pn * 4 + i) & 0xff);
    for (int r = 0; r < 3; r++) eye[r] = m[4 * r] * v->pos[0] + m[4 * r + 1] * v->pos[1] + m[4 * r + 2] * v->pos[2] + m[4 * r + 3];
    const float* p = td.p;
    float xc, yc, zc, wc;
    if (td.ortho) { xc = p[0] * eye[0] + p[1]; yc = p[2] * eye[1] + p[3]; zc = p[4] * eye[2] + p[5]; wc = 1; }
    else { xc = p[0] * eye[0] + p[1] * eye[2]; yc = p[2] * eye[1] + p[3] * eye[2]; zc = p[4] * eye[2] + p[5]; wc = -eye[2]; }
    /* console viewport: homogeneous frame-buffer pixels for now (draw() turns them into clip space); row 0 = top */
    o->pos[0] = xc * td.sx + (td.ox - 342) * wc;
    o->pos[1] = yc * td.sy + (td.oy - 342) * wc;
    o->pos[2] = (zc * td.sz + td.oz * wc) * (2.0f / 16777215.0f) - wc;
    o->pos[3] = wc;
    float n[3] = {0, 0, 1};
    if (td.nrm) {
        int base = 0x400 + 3 * (pn & 31);
        for (int r = 0; r < 3; r++) n[r] = xff(base + 3 * r) * v->nrm[0] + xff(base + 3 * r + 1) * v->nrm[1] + xff(base + 3 * r + 2) * v->nrm[2];
        float len = sqrtf(n[0] * n[0] + n[1] * n[1] + n[2] * n[2]) + 1e-9f;
        for (int r = 0; r < 3; r++) n[r] /= len;
    }
    for (int ch = 0; ch < 2; ch++)
        if (ch < td.nchan) { lit(v, eye, n, ch, 0, o->col[ch]); lit(v, eye, n, ch, 1, o->col[ch]); }
        else memcpy(o->col[ch], v->col[ch], sizeof o->col[ch]);

    int ntex = td.ntex;
    for (int k = 0; k < 4; k++) {
        if (k >= ntex) { o->tc[k][0] = v->tc[k][0]; o->tc[k][1] = v->tc[k][1]; continue; }
        uint32_t info = xf[0x1040 + k];
        int type = info >> 4 & 7, row = info >> 7 & 31;
        if (type >= 2) {                                  /* texture coordinate from a colour (toon ramps) */
            o->tc[k][0] = o->col[type == 3][0] / 255.0f;
            o->tc[k][1] = o->col[type == 3][1] / 255.0f;
            continue;
        }
        float s[3] = {0, 0, 1};
        if (row == 0) memcpy(s, v->pos, sizeof s);
        else if (row == 1) memcpy(s, v->nrm, sizeof s);
        else if (row >= 5) { s[0] = v->tc[row - 5 > 7 ? 0 : row - 5][0]; s[1] = v->tc[row - 5 > 7 ? 0 : row - 5][1]; }
        int base = (v->tm[k] * 4) & 0xff;
        float t[3] = {0, 0, 1};
        /* written out: as a loop the compiler makes AVX2 "gather" loads of it, which Intel's Downfall fix made very slow */
        #define ROW(r) (xff(base + 4 * (r)) * s[0] + xff(base + 4 * (r) + 1) * s[1] + xff(base + 4 * (r) + 2) * s[2] + xff(base + 4 * (r) + 3))
        t[0] = ROW(0);
        t[1] = ROW(1);
        if (info >> 1 & 1) t[2] = ROW(2);
        #undef ROW
        if (info >> 1 & 1 && t[2] != 0) { t[0] /= t[2]; t[1] /= t[2]; }
        o->tc[k][0] = t[0];
        o->tc[k][1] = t[1];
    }
}

/* ------------------------------------------------------------------ one draw call */
static uint64_t mix(uint64_t h, const void* p, size_t n);
#include "special.h"
static void apply_state(const State* s, int mesh) {
    const Prog* p = special_on && !interp && !mesh ? special_for(s) : &progs[2 * mesh + (s->ztype != 0)];
    glUseProgram(p->id);
    if (p->nstage == -2) glUniform4fv(p->kc, s->nstage, s->kc[0]);
    else {
    glUniform1i(p->nstage, s->nstage);
    glUniform4iv(p->cin, s->nstage, s->cin[0]); glUniform4iv(p->ain, s->nstage, s->ain[0]);
    glUniform4iv(p->cop, s->nstage, s->cop[0]); glUniform4iv(p->aop, s->nstage, s->aop[0]);
    glUniform4iv(p->ord, s->nstage, s->ord[0]); glUniform4fv(p->kc, s->nstage, s->kc[0]);
    glUniform1i(p->alogic, s->alogic);
    }
    glUniform4fv(p->creg, 4, s->creg[0]);
    glUniform4i(p->atest, s->atest[0], s->atest[1], s->atest[2], s->atest[3]);
    if (s->ztype) {
        static const float weights[4][4] = {{0, 0, 0, 1}, {1, 0, 0, 256}, {65536, 256, 1, 0}, {0}};      /* Z8, Z16, Z24X8 */
        glUniform2f(p->ztex, (float)(s->ztype >> 2), s->zbias);
        glUniform4fv(p->zw, 1, weights[s->ztype & 3]);
    }
    for (int m = 0; m < 8; m++)
        if (s->tex[m]) bind_texture(s->tex[m], s->mode[m], m);

    uint32_t z = s->z, cm = s->cm;
    if (z & 1) { glEnable(GL_DEPTH_TEST); glDepthFunc(0x200 + (z >> 1 & 7)); } else glDisable(GL_DEPTH_TEST);
    glDepthMask(z >> 4 & 1);
    glColorMask(cm >> 3 & 1, cm >> 3 & 1, cm >> 3 & 1, cm >> 4 & 1);
    static const GLenum sf[8] = {0, 1, 0x306, 0x307, 0x302, 0x303, 0x304, 0x305}, df[8] = {0, 1, 0x300, 0x301, 0x302, 0x303, 0x304, 0x305};
    if (cm >> 11 & 1) { glEnable(GL_BLEND); glBlendEquation(0x800B); glBlendFunc(1, 1); }          /* subtract */
    else if (cm & 1) { glEnable(GL_BLEND); glBlendEquation(0x8006); glBlendFunc(sf[cm >> 8 & 7], df[cm >> 5 & 7]); }
    else glDisable(GL_BLEND);
    int cull = s->cull;
    if (cull) { glEnable(GL_CULL_FACE); glFrontFace(GL_CCW); glCullFace(cull == 1 ? GL_BACK : cull == 2 ? GL_FRONT : GL_FRONT_AND_BACK); }
    else glDisable(GL_CULL_FACE);
    glViewport(0, 0, fb_w, fb_h);
    glEnable(GL_SCISSOR_TEST);
    glScissor(s->sc[0], s->sc[1], s->sc[2], s->sc[3]);
}

static int one_picture;                          /* flat draw that shows its textures at most once: nothing repeats */
static void set_state(void) {
    memset(&st, 0, sizeof st);
    int nstage = (bpr[0] >> 10 & 15) + 1;
    GLint (*cin)[4] = st.cin, (*ain)[4] = st.ain, (*cop)[4] = st.cop, (*aop)[4] = st.aop, (*ord)[4] = st.ord;
    float (*kc)[4] = st.kc;
    unsigned used = 0;
    for (int i = 0; i < nstage; i++) {
        uint32_t o = bpr[0x28 + i / 2] >> (12 * (i & 1)), ce = bpr[0xc0 + 2 * i], ae = bpr[0xc1 + 2 * i];
        uint32_t ks = bpr[0xf6 + i / 2] >> (4 + 10 * (i & 1));
        int map = o & 7, chan = o >> 7 & 7;
        ord[i][0] = map; ord[i][1] = o >> 3 & 7; ord[i][2] = o >> 6 & 1; ord[i][3] = chan;
        if (o >> 6 & 1) used |= 1u << map;
        for (int k = 0; k < 4; k++) cin[i][k] = ce >> (12 - 4 * k) & 15;
        for (int k = 0; k < 4; k++) ain[i][k] = ae >> (13 - 3 * k) & 7;
        cop[i][0] = ce >> 16 & 3; cop[i][1] = ce >> 18 & 1; cop[i][2] = (ce >> 22 & 3) << 1 | (ce >> 19 & 1); cop[i][3] = ce >> 20 & 3;
        aop[i][0] = ae >> 16 & 3; aop[i][1] = ae >> 18 & 1; aop[i][2] = (ae >> 22 & 3) << 1 | (ae >> 19 & 1); aop[i][3] = ae >> 20 & 3;
        for (int part = 0; part < 2; part++) {            /* konst colour and alpha selectors */
            int sel = ks >> (5 * part) & 31;
            for (int c = part ? 3 : 0; c < (part ? 4 : 3); c++)
                kc[i][c] = sel < 8 ? (8 - sel) * 255 / 8 : sel >= 16 ? kreg[(sel - 16) & 3][(sel - 16) >> 2]
                         : sel >= 12 && !part ? kreg[sel - 12][c] : 255;
        }
    }
    st.nstage = nstage;
    memcpy(st.creg, creg, sizeof st.creg);
    uint32_t ac = bpr[0xf3];
    st.atest[0] = ac >> 16 & 7, st.atest[1] = ac & 255, st.atest[2] = ac >> 19 & 7, st.atest[3] = ac >> 8 & 255;
    st.alogic = ac >> 22 & 3;
    for (int m = 0; m < 8; m++)
        if (used >> m & 1) {
            st.tex[m] = texture_for(m, &st.mode[m], &st.src[m]);
            if (one_picture) {                              /* repeat would blend the far edge in along the border */
                if ((st.mode[m] & 3) == 1) st.mode[m] &= ~3u;
                if ((st.mode[m] >> 2 & 3) == 1) st.mode[m] &= ~12u;
            }
        }
    st.z = bpr[0x40], st.cm = bpr[0x41];
    if (bpr[0xf5] >> 2 & 3) st.ztype = bpr[0xf5] & 15, st.zbias = bpr[0xf4] & 0xffffff;
    st.cull = bpr[0] >> 14 & 3;                             /* 1 back faces, 2 front faces, 3 all */
    int y0 = (bpr[0x20] & 0x7ff) - 342, x0 = (bpr[0x20] >> 12 & 0x7ff) - 342;
    int y1 = (bpr[0x21] & 0x7ff) - 342, x1 = (bpr[0x21] >> 12 & 0x7ff) - 342;
    int left = (int)(margin + x0 * kx + 0.5f), right = (int)(margin + (x1 + 1) * kx + 0.5f);
    if (spread) { float s = kx + 2 * margin / copy_w; left = (int)(x0 * s + 0.5f), right = (int)((x1 + 1) * s + 0.5f); }
    if (x0 <= 0 && x1 >= copy_w - 1) { left = 0; right = (int)(copy_w * kx + 2 * margin + 0.5f); }   /* whole width */
    if (bpr[0xee] == 3 && margin > 0) {                     /* 4:3 only, see hle.c */
        int l = (int)(margin + 0.5f), r = (int)(margin + copy_w * kx + 0.5f);
        left = left < l ? l : left, right = right > r ? r : right;
    }
    int top = (int)(y0 * ky + 0.5f), bottom = (int)((y1 + 1) * ky + 0.5f);
    st.sc[0] = left, st.sc[1] = top, st.sc[2] = right > left ? right - left : 0, st.sc[3] = bottom > top ? bottom - top : 0;
    if (!RECORDS) apply_state(&st, 0);
}

#define BATCH_MAX (65536 * 3)
static Out* tri;
static int ntri;

static void vertex_layout(void) {                /* of the buffer that is bound */
    static const int size[7] = {4, 4, 4, 2, 2, 2, 2};
    static const size_t at[7] = {offsetof(Out, pos), offsetof(Out, col[0]), offsetof(Out, col[1]), offsetof(Out, tc[0]),
                                 offsetof(Out, tc[1]), offsetof(Out, tc[2]), offsetof(Out, tc[3])};
    for (int i = 0; i < 7; i++) {
        glEnableVertexAttribArray(i);
        glVertexAttribPointer(i, size[i], GL_FLOAT, 0, sizeof(Out), (const void*)at[i]);
    }
}
static void upload(const Out* v, int n) {
    glBindBuffer(GL_ARRAY_BUFFER, vbo);
    glBufferData(GL_ARRAY_BUFFER, n * sizeof *v, v, GL_STREAM_DRAW);
    vertex_layout();
}

/* a whole frame's vertices and their numbers: into one of four pairs of buffers in turn, which stay.  Asking for fresh memory every
   frame (glBufferData) costs Apple's driver several milliseconds. */
static void upload_frame(const Out* v, int n, const uint32_t* num, int nn) {
    static struct { GLuint id[2]; long size[2]; GLsync used; } ring[4];
    static int at;
    if (ring[at].id[0]) ring[at].used = glFenceSync(GL_FENCE, 0);   /* everything drawn from the last ones is behind this */
    at = (at + 1) % 4;
    if (!ring[at].id[0]) glGenBuffers(2, ring[at].id);
    if (ring[at].used) { glClientWaitSync(ring[at].used, 1, ~0ull); glDeleteSync(ring[at].used); ring[at].used = 0; }
    for (int k = 0; k < 2; k++) {
        const GLenum kind = k ? 0x8893 /* GL_ELEMENT_ARRAY_BUFFER */ : GL_ARRAY_BUFFER;
        const long size = k ? (long)nn * sizeof *num : (long)n * sizeof *v;
        const void* from = k ? (const void*)num : v;
        glBindBuffer(kind, ring[at].id[k]);
        if (ring[at].size[k] < size || !ring[at].size[k]) glBufferData(kind, ring[at].size[k] = size * 3 / 2 + 65536, 0, GL_STREAM_DRAW);
        void* to = size ? glMapBufferRange(kind, 0, size, 0x0002 | 0x0004 | 0x0020 /* write, invalidate range, unsynchronized */) : 0;
        if (to) { memcpy(to, from, size); glUnmapBuffer(kind); }
        else if (size) glBufferSubData(kind, 0, size, from);
    }
    vertex_layout();
}

static void rec_batch(const Out* v, int n, const State* s);
static void rec_draw(uint64_t key, int at, int n, int stored);
static uint64_t mix(uint64_t h, const void* p, size_t n);

static int npending;                              /* PLAIN: vertex numbers of the batch being collected */
static void* plain_room(int vertices, uint32_t** numbers_, int more, int* first);
static void plain_took(int vertices, int numbers_);
static void plain_batch(int n, const State* s);
static void flush(void) {
    if (npending) { plain_batch(npending, &st); npending = 0; gpu_draws++; }
    if (!ntri) return;
    if (RECORDS) rec_batch(tri, ntri, &st);
    else {
        upload(tri, ntri);
        glDrawArrays(GL_TRIANGLES, 0, ntri);
    }
    ntri = 0;
    gpu_draws++;
}

static size_t mesh_run(const uint8_t* p, size_t n);
static void draw(int op, int count, const uint8_t* p, const Attr* lay, int nattr) {
    static In* in;
    static Out* own;
    Out* out;
    if (!in) { in = malloc(65536 * sizeof *in); own = malloc(65536 * sizeof *own); tri = malloc(BATCH_MAX * sizeof *tri); }
    Out ends[4];
    #define BAR_MOST 128                                    /* pieces of the captains' bar */
    const int plain_ = PLAIN;
    uint32_t* num = 0;
    int base = 0, nnum = 0, nout = count;
    out = plain_ ? plain_room(count + 4 * BAR_MOST, &num, 3 * count + 6 * BAR_MOST, &base) : own;
    transform_setup();
    const uint8_t* start = p;
    for (int i = 0; i < count; i++) {
        In* v = &in[i];
        memset(v->pos, 0, sizeof v->pos), memset(v->nrm, 0, sizeof v->nrm), memset(v->tc, 0, sizeof v->tc);
        v->pn = cp[0x30] & 63;
        for (int k = 0; k < 4; k++) v->tm[k] = cp[0x30] >> (6 + 6 * k) & 63;
        for (int k = 0; k < 2; k++) for (int c = 0; c < 4; c++) v->col[k][c] = 255;
        for (int j = 0; j < nattr; j++) {
            const Attr* a = &lay[j];
            const uint8_t* s;
            if (a->how == 1) { s = p; p += a->size; }
            else {
                uint32_t idx = a->how == 2 ? p[0] : be16(p);
                p += a->how - 1;
                if (a->what <= A_TIDX) continue;
                uint32_t at = (cp[a->breg] & 0x1ffffff) + idx * (cp[a->breg + 0x10] & 0xff);
                if (at + a->size > RAM_SIZE) continue;
                s = ram + at;
            }
            switch (a->what) {
            case A_PNIDX: v->pn = s[0] & 63; break;
            case A_TIDX: if (a->slot < 4) v->tm[a->slot] = s[0] & 63; break;
            case A_POS: comps(s, a->f, a->shift, a->n, v->pos); break;
            case A_NRM: comps(s, a->f, a->shift, 3, v->nrm); break;
            case A_COL0: case A_COL1: colour(s, a->f, v->col[a->what - A_COL0]); break;
            default: comps(s, a->f, a->shift, a->n, v->tc[a->what - A_TEX0]);
            }
        }
        transform(v, &out[i]);
    }
    /* pixels to clip space. In widescreen, 3D simply shows more at the sides; 2D stays in the 4:3 middle, except
       things that already span the whole width (fades, full-screen effects), which are stretched across it. */
    float stretch = 1, shift = margin, bar_lo = 0, bar_hi = 0;
    int bar = 0, outward = 0;
    int flat = xf[0x1026] & 1;
    if (!flat && count == 4) {                              /* one rectangle facing the camera in the 3D view (fades, logos) */
        flat = 1;
        for (int i = 1; i < 4; i++) if (fabsf(out[i].pos[3] - out[0].pos[3]) > 1e-3f * fabsf(out[0].pos[3])) flat = 0;
        if (out[0].pos[3] < 1e-3f) flat = 0;
    }
    int wider = 0;
    if (margin > 0 && !only43 && bpr[0xee] && bpr[0xee] < 3 && xff(0x101a) >= copy_w / 2 - 1.0f) wider = bpr[0xee] == 2 || (xf[0x1026] & 1);
    if (wider != spread) { flush(); spread = wider; dirty = 1; }
    if (spread) { stretch = 1 + 2 * margin / (copy_w * kx); shift = 0; }
    else if (margin > 0 && flat && !only43) {
        float lo = 1e9f, hi = -1e9f, top = 1e9f, bottom = -1e9f;
        int plain = td.ortho && count <= 5;                 /* one colour: every corner takes the same spot of the texture */
        for (int i = 0; i < count; i++) {
            float x = out[i].pos[0] / out[i].pos[3], y = out[i].pos[1] / out[i].pos[3];
            lo = fminf(lo, x); hi = fmaxf(hi, x); top = fminf(top, y); bottom = fmaxf(bottom, y);
            if (out[i].tc[0][0] != out[0].tc[0][0] || out[i].tc[0][1] != out[0].tc[0][1]) plain = 0;
        }
        int whole = lo <= 0.5f && hi >= copy_w - 0.5f, tw = (bpr[0x88] & 1023) + 1, th = (bpr[0x88] >> 10 & 1023) + 1;
        if (td.ortho && whole && top > 380 && bottom - top < 32) whole = 0;        /* the help line, when it is that long */
        /* the captains' bar in Grand Adventure: its hollows belong behind the portraits, so only its ends go on to the sides */
        if (td.ortho && whole && tw == 512 && th == 80 && top > 300 && count >= 4 && count <= 5) { whole = 0; bar = 1; bar_lo = lo; bar_hi = hi; }
        /* the sky's colour: the game only paints the outer 32 pixels (the rest is cleared to it).  They go on to the sides */
        if (plain && !whole && top <= 0.5f && bottom >= 2 * fabsf(xff(0x101b)) - 0.5f) outward = 1;
        if (whole) { stretch = 1 + 2 * margin / (copy_w * kx); shift = 0; }
    }
    else if (margin > 0 && !td.ortho && !only43 && (bpr[0x41] & 1) && !(bpr[0x40] & 0x10)) {
        /* weather (the haze of the desert's sun, the storm's rain): sheets that hang tilted right in front of the camera, 4:3 wide.
           The matrix tells: no turn or shift sideways, tilted, about 3 away (the menus' fire is upright and 9 away) */
        float m[12];
        for (int i = 0; i < 12; i++) m[i] = xff((in[0].pn * 4 + i) & 0xff);
        int sheet = fabsf(m[1]) < 1e-3f && fabsf(m[2]) < 1e-3f && fabsf(m[3]) < 1e-3f && fabsf(m[7]) < 1e-3f && fabsf(m[6]) > 0.05f
                    && m[11] < -1 && m[11] > -5;
        for (int i = 0; i < count && sheet; i++) if (in[i].pn != in[0].pn || out[i].pos[3] < 0.5f || out[i].pos[3] > 8) sheet = 0;
        if (sheet) { stretch = 1 + 2 * margin / (copy_w * kx); shift = 0; }
    }
    if (bar) memcpy(ends, out, sizeof ends);
    for (int i = 0; i < count; i++) {
        float* p4 = out[i].pos, was = p4[0];
        p4[0] = (p4[0] * kx * stretch + shift * p4[3]) * (2.0f / fb_w) - p4[3];
        p4[1] = p4[1] * ky * (2.0f / fb_h) - p4[3];
        if (outward && was <= 0.5f) p4[0] = -p4[3];
        if (outward && was >= copy_w - 0.5f) p4[0] = p4[3];
    }
    int once = flat && td.ntex > 0;
    for (int i = 0; i < count && once; i++)
        for (int k = 0; k < td.ntex && k < 4; k++)
            if (!(out[i].tc[k][0] > -1e-3f && out[i].tc[k][0] < 1.001f && out[i].tc[k][1] > -1e-3f && out[i].tc[k][1] < 1.001f)) once = 0;
    if (once != one_picture) { one_picture = once; dirty = 1; }
    if (dirty || ntri + 3 * count + 6 * 64 > BATCH_MAX) { flush(); set_state(); dirty = 0; }
    #define TRI(a, b, c) if (plain_) num[nnum++] = base + (a), num[nnum++] = base + (b), num[nnum++] = base + (c); else (ntri + 3 <= BATCH_MAX ? (tri[ntri++] = out[a], tri[ntri++] = out[b], tri[ntri++] = out[c]) : out[0])
    int from = ntri;
    switch (op & 0xf8) {
    case 0x80: for (int i = 0; i + 3 < count; i += 4) { TRI(i, i + 1, i + 2); TRI(i, i + 2, i + 3); } break;
    case 0x90: for (int i = 0; i + 2 < count; i += 3) TRI(i, i + 1, i + 2); break;
    case 0x98: for (int i = 0; i + 2 < count; i++) { if (i & 1) { TRI(i + 1, i, i + 2); } else { TRI(i, i + 1, i + 2); } } break;
    case 0xa0: for (int i = 1; i + 1 < count; i++) TRI(0, i, i + 1); break;
    default: return;                                        /* lines and points: not drawn */
    }
    if (bar) {                                              /* the plain BAR_END pixels at each end, to and fro, out to the edge */
        #define BAR_END 24
        float u0 = 1e9f, u1 = -1e9f;
        for (int i = 0; i < 4; i++) u0 = fminf(u0, ends[i].tc[0][0]), u1 = fmaxf(u1, ends[i].tc[0][0]);
        float du = (u1 - u0) * BAR_END / (bar_hi - bar_lo);
        for (int side = 0; side < 2; side++)
            for (int k = 0; k * BAR_END * kx < margin; k++) {
                float a = side ? bar_hi + k * BAR_END : bar_lo - (k + 1) * BAR_END, edge = side ? u1 - du : u0;
                Out q[4];
                for (int i = 0; i < 4; i++) {
                    int right = ends[i].pos[0] > (bar_lo + bar_hi) / 2;
                    q[i] = out[i];
                    q[i].pos[0] = ((a + right * BAR_END) * kx + margin) * (2.0f / fb_w) - 1;
                    q[i].tc[0][0] = edge + ((right ^ (k & 1) ^ 1) ? du : 0);
                }
                if (plain_) {
                    if (nout + 4 > count + 4 * BAR_MOST) break;
                    memcpy(out + nout, q, sizeof q);
                    static const int two[6] = {0, 1, 2, 0, 2, 3};
                    for (int i = 0; i < 6; i++) num[nnum++] = base + nout + two[i];
                    nout += 4;
                    continue;
                }
                if (ntri + 6 > BATCH_MAX) break;
                tri[ntri++] = q[0], tri[ntri++] = q[1], tri[ntri++] = q[2], tri[ntri++] = q[0], tri[ntri++] = q[2], tri[ntri++] = q[3];
            }
    }
    if (plain_) { if (nnum) plain_took(nout, nnum), npending += nnum; return; }
    if (interp || card_geometry) {
        /* what marks this as the same object next frame: its textures and, for stored meshes, its vertex indices (the
           bytes themselves are in the stream); geometry written out in the stream changes every frame, so only its shape */
        uint64_t key = mix(0xcbf29ce484222325u, st.src, sizeof st.src);
        int head[4] = {op, count, (int)st.z, (int)st.cm}, direct = 0;
        for (int j = 0; j < nattr; j++)
            if (lay[j].what == A_POS && lay[j].how == 1) direct = 1;
        key = mix(key, head, sizeof head);
        if (!direct) key = mix(key, start, (size_t)(p - start));
        rec_draw(key, from, ntri - from, !direct);
    }
}

/* ------------------------------------------------------------------ frame buffer copies */
/* A copy keeps only what its format holds: an R8 copy of a shadow map, sampled, is that red value on all four channels
   (its alpha is what the shadow pass blends with).  Set the texture up to read back that way. */
static void copy_swizzle(uint32_t v, GLint* out) {
    enum { R = 0x1903, G = 0x1904, B = 0x1905, A = 0x1906, ONE = 1 };
    GLint s[4] = {R, G, B, A};
    int fmt = (v >> 4 & 7) | (v >> 3 & 1) << 3, grey = v >> 15 & 1 ? G : R;       /* intensity copies: green for luma */
    if ((bpr[0x43] & 7) != 3)                                                     /* depth copies are left alone */
        switch (fmt) {
        case 0: case 1: s[0] = s[1] = s[2] = s[3] = grey; break;                  /* R4 / I4, R8 / I8 */
        case 8: s[0] = s[1] = s[2] = s[3] = R; break;
        case 9: s[0] = s[1] = s[2] = s[3] = G; break;
        case 10: s[0] = s[1] = s[2] = s[3] = B; break;
        case 7: s[0] = s[1] = s[2] = s[3] = A; break;                             /* A8 */
        case 2: case 3: s[0] = s[1] = s[2] = grey; break;                         /* RA4 / IA4, RA8 / IA8 */
        case 4: s[3] = ONE; break;                                                /* RGB565 */
        }
    memcpy(out, s, sizeof s);
}

#define PX(x) ((int)((x) * kx + 0.5f))
#define PY(y) ((int)((y) * ky + 0.5f))
/* The frame counter (COUNTER=1-4: top left, top right, bottom left, bottom right), drawn on the window itself in the presenter
   thread.  GAME is what the game finishes a second; the second line counts the pictures that reach the screen, when that is
   something else: TOTAL with the ones made in between (interp.h), SHOWN with a cap of 30.  With realdraw.c the game does finish them all: NATIVE. */
static const CardLabel* counter_label(int cw, int ch) {
    static const struct { char c; uint8_t row[7]; } font[] = {        /* 5 x 7, bit 4 = left */
        {'0', {14, 17, 19, 21, 25, 17, 14}}, {'1', {4, 12, 4, 4, 4, 4, 14}}, {'2', {14, 17, 1, 2, 4, 8, 31}}, {'3', {31, 2, 4, 2, 1, 17, 14}},
        {'4', {2, 6, 10, 18, 31, 2, 2}}, {'5', {31, 16, 30, 1, 1, 17, 14}}, {'6', {6, 8, 16, 30, 17, 17, 14}}, {'7', {31, 1, 2, 4, 8, 8, 8}},
        {'8', {14, 17, 17, 14, 17, 17, 14}}, {'9', {14, 17, 17, 15, 1, 2, 12}}, {'A', {14, 17, 17, 31, 17, 17, 17}}, {'E', {31, 16, 16, 30, 16, 16, 31}},
        {'F', {31, 16, 16, 30, 16, 16, 16}}, {'G', {14, 17, 16, 23, 17, 17, 15}}, {'H', {17, 17, 17, 31, 17, 17, 17}}, {'L', {16, 16, 16, 16, 16, 16, 31}},
        {'M', {17, 27, 21, 21, 17, 17, 17}}, {'N', {17, 17, 25, 21, 19, 17, 17}}, {'O', {14, 17, 17, 17, 17, 17, 14}}, {'P', {30, 17, 17, 30, 16, 16, 16}},
        {'I', {14, 4, 4, 4, 4, 4, 14}}, {'V', {17, 17, 17, 17, 17, 10, 4}},
        {'S', {15, 16, 16, 14, 1, 1, 30}}, {'T', {31, 4, 4, 4, 4, 4, 4}}, {'W', {17, 17, 17, 21, 21, 21, 10}}};
    enum { W = 96, H = 20 };
    static int wide_px, high_px;
    int place = counter_place;
    static uint32_t px[20][96];
    static CardLabel out = {96, 20, px[0]};
    static struct { uint64_t t; unsigned long game, shown; } was[2];    /* a second ago, half a second ago */
    if (!place) return 0;
    uint64_t now = now_ns();
    if (!was[1].t || now - was[1].t >= 500000000u) {
        char text[2][24] = {"", ""};
        int two = interp || show_every > 1;
        if (was[0].t) {
            double s = (now - was[0].t) / 1e9;
            snprintf(text[0], 24, two ? "GAME %.0f FPS" : real_cap ? "NATIVE %.0f FPS" : "%.0f FPS", (gpu_frames - was[0].game) / s);
            if (two) snprintf(text[1], 24, interp ? "TOTAL %.0f FPS" : "SHOWN %.0f FPS", (gpu_shown - was[0].shown) / s);
        }
        was[0] = was[1];
        was[1].t = now, was[1].game = gpu_frames, was[1].shown = gpu_shown;
        static uint8_t ink[H][W];
        memset(ink, 0, sizeof ink);
        wide_px = 0;
        high_px = two ? 18 : 9;
        for (int l = 0; l < 2; l++) {                                   /* lines on the right end at the right */
            int len = (int)strlen(text[l]), other = (int)strlen(text[!l]), pad = place % 2 ? 0 : other > len ? other - len : 0;
            if (6 * (len + pad) + 1 > wide_px) wide_px = 6 * (len + pad) + 1;
            for (int i = 0; i < len; i++)
                for (int f = 0; f < (int)(sizeof font / sizeof *font); f++)
                    if (font[f].c == text[l][i])
                        for (int y = 0; y < 7; y++)
                            for (int x = 0; x < 5; x++) ink[1 + 9 * l + y][1 + 6 * (i + pad) + x] = font[f].row[y] >> (4 - x) & 1;
        }
        for (int y = 0; y < H; y++)
            for (int x = 0; x < W; x++) {                               /* white with a black edge */
                int edge = 0;
                for (int b = -1; b < 2; b++) for (int a = -1; a < 2; a++)
                    if (y + b >= 0 && y + b < H && x + a >= 0 && x + a < W) edge |= ink[y + b][x + a];
                px[y][x] = ink[y][x] ? 0xffffffffu : edge ? 0xff000000u : 0;
            }
        out.fresh = 1;
    }
    if (!wide_px) return 0;
    int size = ch > 480 ? (ch + 240) / 360 : ch > 300 ? 2 : 1, gap = 4 * size, w = wide_px * size, h = high_px * size;
    out.x = place % 2 ? gap : cw - gap - w, out.y = place < 3 ? gap : ch - gap - h, out.pw = w, out.ph = h;
    out.u = (float)wide_px / W, out.v = (float)high_px / H;
    return &out;
}
static void counter(int cw, int ch) {
    static GLuint tex;
    CardLabel* o = (CardLabel*)counter_label(cw, ch);
    if (!o) return;
    if (!tex) {
        tex = new_texture(o->w, o->h, o->px);
        glActiveTexture(GL_TEXTURE0);
        glBindTexture(GL_TEXTURE_2D, tex);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
#ifndef GL_CORE
        glTexEnvi(0x2300 /* GL_TEXTURE_ENV */, 0x2200 /* .._MODE */, 0x1E01 /* GL_REPLACE */);
#endif
    } else if (o->fresh) glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, o->w, o->h, 0, GL_RGBA, GL_UNSIGNED_BYTE, o->px);
    o->fresh = 0;
    float l = 2.0f * o->x / cw - 1, r = 2.0f * (o->x + o->pw) / cw - 1, t = 1 - 2.0f * o->y / ch, b = 1 - 2.0f * (o->y + o->ph) / ch, u = o->u, v = o->v;
    glViewport(0, 0, cw, ch);
#ifdef GL_CORE
    static GLuint prog, corners;
    if (!prog) {
        prog = glCreateProgram();
        glAttachShader(prog, shader(GL_VERTEX_SHADER, GLSL, "in vec4 at; out vec2 uv; void main() { gl_Position = vec4(at.xy, 0.0, 1.0); uv = at.zw; }\n"));
        glAttachShader(prog, shader(GL_FRAGMENT_SHADER, GLSL, "in vec2 uv; out vec4 frag; uniform sampler2D pic; void main() { frag = texture(pic, uv); }\n"));
        glBindAttribLocation(prog, 0, "at");
        glLinkProgram(prog);
        glGenBuffers(1, &corners);
    }
    float quad[6][4] = {{l, b, 0, v}, {r, b, u, v}, {r, t, u, 0}, {l, b, 0, v}, {r, t, u, 0}, {l, t, 0, 0}};
    glUseProgram(prog);
    glUniform1i(glGetUniformLocation(prog, "pic"), 0);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, tex);
    glBindBuffer(GL_ARRAY_BUFFER, corners);
    glBufferData(GL_ARRAY_BUFFER, sizeof quad, quad, GL_STREAM_DRAW);
    glEnableVertexAttribArray(0);
    glVertexAttribPointer(0, 4, GL_FLOAT, 0, 16, 0);
    glEnable(GL_BLEND);
    glBlendFunc(0x302, 0x303);
    glDrawArrays(GL_TRIANGLES, 0, 6);
    glDisable(GL_BLEND);
#else
    glEnable(GL_TEXTURE_2D);
    glEnable(GL_BLEND);
    glBlendFunc(0x302, 0x303);
    glBegin(7 /* GL_QUADS */);
    glTexCoord2f(0, v), glVertex2f(l, b), glTexCoord2f(u, v), glVertex2f(r, b), glTexCoord2f(u, 0), glVertex2f(r, t), glTexCoord2f(0, 0), glVertex2f(l, t);
    glEnd();
    glDisable(GL_BLEND);
    glDisable(GL_TEXTURE_2D);
#endif
}

/* Showing a picture waits for the graphics driver for several milliseconds, so a third thread does it, with its own
   GL context. The renderer leaves the picture in one of two textures; if the screen is still busy with the last one,
   this one is simply not shown, and the game never waits. */
static void* presenter(void* unused) {
    (void)unused;
#if defined _WIN32 || defined PLAT
    plat_present_current();
    plat_swap_interval(1);
#else
    sigset_t block;
    sigemptyset(&block);
    sigaddset(&block, SIGALRM);
    pthread_sigmask(SIG_BLOCK, &block, 0);
    glXMakeCurrent(dpy, win, glXCreateContext(dpy, visual, main_context, 1));
    void (*swap_interval)(int) = (void (*)(int))glXGetProcAddress((const unsigned char*)"glXSwapIntervalMESA");
    if (swap_interval) swap_interval(0);
#endif
    glClearColor(0, 0, 0, 1);                    /* the window is there, black, before the game starts to play (startup_hide) */
    glClear(GL_COLOR_BUFFER_BIT);
#if defined _WIN32 || defined PLAT
    plat_swap();
#else
    glXSwapBuffers(dpy, win);
#endif
    glFinish();
    __atomic_store_n(&window_up, 1, __ATOMIC_RELEASE);
    own_vao();
    GLuint read;
    glGenFramebuffers(1, &read);
    for (;;) {
        pthread_mutex_lock(&front_mu);
        while (front_ready < 0) pthread_cond_wait(&front_new, &front_mu);
        front_shown = front_ready;
        front_ready = -1;
        after(&front_drawn[front_shown]);
        pthread_mutex_unlock(&front_mu);
        glBindFramebuffer(GL_READ_FRAMEBUFFER, read);
        glFramebufferTexture2D(GL_READ_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, front[front_shown], 0);
        glBindFramebuffer(GL_DRAW_FRAMEBUFFER, 0);
        int cw = client_w > 0 ? client_w : win_w, ch = client_h > 0 ? client_h : win_h, w = cw, h = ch;
        if ((int64_t)cw * win_h > (int64_t)ch * win_w) w = (int)((int64_t)ch * win_w / win_h);
        else h = (int)((int64_t)cw * win_h / win_w);
        if (w != cw || h != ch) { glClearColor(0, 0, 0, 1); glClear(GL_COLOR_BUFFER_BIT); }
        glBlitFramebuffer(0, 0, win_w, win_h, (cw - w) / 2, (ch - h) / 2, (cw - w) / 2 + w, (ch - h) / 2 + h, GL_COLOR_BUFFER_BIT,
                          w == win_w && h == win_h ? GL_NEAREST : GL_LINEAR);
        counter(cw, ch);
        GLsync used = glFenceSync(GL_FENCE, 0);
#if defined _WIN32 || defined PLAT
        plat_swap();
        if (interp) glFinish();                  /* no queue of pictures waiting at the driver */
#else
        glXSwapBuffers(dpy, win);
#endif
        pthread_mutex_lock(&front_mu);
        front_free[front_shown] = used;
        front_shown = -1;
        gpu_shown++;
        pthread_mutex_unlock(&front_mu);
    }
    return 0;
}
static void read_shown(uint8_t* px) {            /* the finished picture, bottom row first */
    if (card) { card->read(px); return; }
    glBindFramebuffer(GL_READ_FRAMEBUFFER, copy_fbo);
    glPixelStorei(GL_PACK_ALIGNMENT, 1);
    glReadPixels(0, 0, win_w, win_h, GL_RGB, GL_UNSIGNED_BYTE, px);
}
static void save_shots(void) {
    static const char* shots;
    static int asked;
    if (!asked) { shots = getenv("SHOTS"); asked = 1; }
    if (shots && strtoul(shots, 0, 10) <= gpu_frames) {
        uint8_t* px = malloc((size_t)win_w * win_h * 3);
        read_shown(px);
        char name[64];
        snprintf(name, sizeof name, "frames/shot_%06lu.ppm", strtoul(shots, 0, 10));
        FILE* f = fopen(name, "wb");
        if (f) {
            fprintf(f, "P6 %d %d 255\n", win_w, win_h);
            for (int row = win_h - 1; row >= 0; row--) fwrite(px + (size_t)row * win_w * 3, 1, (size_t)win_w * 3, f);
            fclose(f);
        }
        free(px);
        shots = strchr(shots, ',');
        if (shots) shots++;
    }
    if (__atomic_exchange_n(&shot_wanted, 0, __ATOMIC_RELAXED)) {      /* the menu's: the launcher makes a PNG of it */
        size_t n = (size_t)win_w * win_h * 3;
        uint8_t* px = malloc(n);
        char name[80];
        static int number;
        time_t now = time(0);
        strftime(name, sizeof name - 8, "screenshots/GA_%Y-%m-%d_%H-%M-%S", localtime(&now));
        sprintf(name + strlen(name), "_%d", ++number);
        read_shown(px);
#ifdef __APPLE__
        plat_shot(name, win_w, win_h, px);
        int ok = 1;
        free(px);
#else
        FILE* f = fopen(name, "wb");
        int ok = f && fwrite(px, 1, n, f) == n;
        if (f) fclose(f);
        free(px);
#endif
        if (ok) printf("[shot] %d %d %s\n", win_w, win_h, name);
        else printf("[host] the screenshot could not be written\n");
    }
}
static void present(int x, int y, int w, int h, int sides) {
    int vw = win_w, vh = win_w * 3 / 4;                     /* 4:3, centred; widescreen fills the window */
    if (vh > win_h) { vh = win_h; vw = win_h * 4 / 3; }
    int left = 0, right = (int)(2 * margin);
    if (sides) left = (int)(margin + 0.5f), right = left;
    else if (wide) { vw = win_w; vh = win_h; }
    int dx = (win_w - vw) / 2, dy = (win_h - vh) / 2;
    if (card) {
        int src[4] = {PX(x) + left, PY(y), PX(x + w) + right, PY(y + h)}, dst[4] = {dx, dy, dx + vw, dy + vh};
        int cw = client_w > 0 ? client_w : win_w, ch = client_h > 0 ? client_h : win_h;
        card->compose(src, dst, sides == 1 && dx > 0);
        save_shots();
        static int busy;                                    /* the game's thread: a short wait for the screen, none while it takes nothing (covered, asleep) */
        if (!interp) busy = !card->ready(busy ? 0 : 8);
        if (card->show(cw, ch, counter_label(cw, ch))) gpu_shown++;
        return;
    }
    read_picture(PX(x), PY(y), PX(x + w) + (int)(2 * margin), PY(y + h));
    pthread_mutex_lock(&front_mu);
    int slot = front_shown == 0 ? 1 : 0;                    /* not the one on its way to the screen */
    if (front_ready == slot) front_ready = -1;              /* an unshown older picture: replace it */
    after(&front_free[slot]);
    if (front_drawn[slot]) { glDeleteSync(front_drawn[slot]); front_drawn[slot] = 0; }
    pthread_mutex_unlock(&front_mu);
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, copy_fbo);
    glFramebufferTexture2D(GL_DRAW_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, front[slot], 0);
    glDisable(GL_SCISSOR_TEST);
    glColorMask(1, 1, 1, 1);
    glClearColor(0, 0, 0, 1);
    glClear(GL_COLOR_BUFFER_BIT);
    glBlitFramebuffer(PX(x) + left, PY(y), PX(x + w) + right, PY(y + h), dx, dy + vh, dx + vw, dy, GL_COLOR_BUFFER_BIT, GL_LINEAR);
    if (sides == 1 && dx > 0) {                                  /* the column at each edge, drawn out to the side of the screen */
        int a = PX(x) + left + 2, b = PX(x + w) + right - 3;
        glBlitFramebuffer(a, PY(y), a + 1, PY(y + h), 0, dy + vh, dx, dy, GL_COLOR_BUFFER_BIT, GL_NEAREST);
        glBlitFramebuffer(b, PY(y), b + 1, PY(y + h), dx + vw, dy + vh, win_w, dy, GL_COLOR_BUFFER_BIT, GL_NEAREST);
    }
    save_shots();
    GLsync drawn = glFenceSync(GL_FENCE, 0);
    glFlush();
    pthread_mutex_lock(&front_mu);
    front_drawn[slot] = drawn;
    front_ready = slot;
    pthread_cond_signal(&front_new);
    pthread_mutex_unlock(&front_mu);
    glBindFramebuffer(GL_FRAMEBUFFER, fbo);
}

static void copy_to_texture(GLuint id, const GLint* swizzle, const int* r, int pw, int ph) {
    glActiveTexture(GL_TEXTURE0 + 8);
    glBindTexture(GL_TEXTURE_2D, id);
    for (int i = 0; i < 4; i++) glTexParameteri(GL_TEXTURE_2D, 0x8E42 + i /* GL_TEXTURE_SWIZZLE_R.. */, swizzle[i]);
    read_picture(r[0], r[1], r[2], r[3]);
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, copy_fbo);
    glFramebufferTexture2D(GL_DRAW_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, id, 0);
    glDisable(GL_SCISSOR_TEST);
    glColorMask(1, 1, 1, 1);
    glBlitFramebuffer(r[0], r[1], r[2], r[3], 0, 0, pw, ph, GL_COLOR_BUFFER_BIT, GL_LINEAR);
    glBindFramebuffer(GL_FRAMEBUFFER, fbo);
}
static void clear_rect(const int* r, const float* c, double depth) {
    glEnable(GL_SCISSOR_TEST);
    glScissor(r[0], r[1], r[2] - r[0], r[3] - r[1]);
    glColorMask(1, 1, 1, 1);
    glDepthMask(1);
    glClearColor(c[0], c[1], c[2], c[3]);
    glClearDepth(depth);
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
}
#include "interp.h"

/* A frame is finished: take over what the launcher changed.  The threads that draw and show pause meanwhile. */
static void settings_apply(void) {
    draw_due();
    pthread_mutex_lock(&set_mu);
    Settings s = new_set, was = now_set;
    set_waiting = 0;
    pthread_mutex_unlock(&set_mu);
    now_set = s;
    counter_place = s.counter;
    if (s.look != was.look) {
        set_look(s.look);
        for (int i = 0; i < ntexs; i++) if (!texs[i].copy) texs[i].hash = 0, texs[i].epoch = 0;
        tex_epoch++;
    }
    int window = s.w != was.w || s.h != was.h || s.full != was.full;
    int targets = window || s.scale != was.scale || s.wide != was.wide || s.aa != was.aa, rate = s.fps != was.fps || s.show != was.show || s.native != was.native;
    if (targets || rate) {
        drawer_pause(1);
        pthread_mutex_lock(&front_mu);
        front_ready = -1;
        while (!card && front_shown >= 0) {                              /* the presenter is showing one */
            pthread_mutex_unlock(&front_mu);
#if defined _WIN32 || defined PLAT
            plat_sleep_us(300);
#else
            usleep(300);
#endif
            pthread_mutex_lock(&front_mu);
        }
        if (!card) glFinish();
        for (int i = 0; i < 2 && !card; i++) {
            if (front_drawn[i]) glDeleteSync(front_drawn[i]);
            if (front_free[i]) glDeleteSync(front_free[i]);
            front_drawn[i] = front_free[i] = 0;
        }
        pthread_mutex_unlock(&front_mu);
    }
    if (rate) set_rate(&s);
    if (targets) {
        samples = s.aa;
        set_sizes(&s);
#if defined _WIN32 || defined PLAT
        if (window) plat_resize(s.w, s.h, s.full);
#endif
        set_targets();
        GLuint two[2];                                          /* pictures the game copied earlier and may still use: to the new size */
        if (!card) {
            glGenFramebuffers(2, two);
            glDisable(GL_SCISSOR_TEST);
            glColorMask(1, 1, 1, 1);
        }
        for (int i = 0; i < ntexs; i++) {
            Tex* t = &texs[i];
            if (!t->copy || !t->id || !t->pw) continue;
            int half = t->whole && t->w < copy_w, pw = t->whole ? (PX(copy_w) + (int)(2 * margin)) >> half : (int)(t->w * kx + 0.5f), ph = (int)(t->h * ky + 0.5f);
            GLuint id = new_texture(pw, ph, 0);
            if (card) {
                card->rescale(t->id, id, pw, ph);
                drop_texture(t->id);
                t->id = id, t->pw = pw, t->ph = ph;
                continue;
            }
            glBindFramebuffer(GL_READ_FRAMEBUFFER, two[0]);
            glFramebufferTexture2D(GL_READ_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, t->id, 0);
            glBindFramebuffer(GL_DRAW_FRAMEBUFFER, two[1]);
            glFramebufferTexture2D(GL_DRAW_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, id, 0);
            glBlitFramebuffer(0, 0, t->pw, t->ph, 0, 0, pw, ph, GL_COLOR_BUFFER_BIT, GL_LINEAR);
            GLint swizzle;
            glBindTexture(GL_TEXTURE_2D, t->id);
            GLint keep[4];
            for (int k = 0; k < 4; k++) { glGetTexParameteriv(GL_TEXTURE_2D, 0x8E42 + k, &swizzle); keep[k] = swizzle; }
            glBindTexture(GL_TEXTURE_2D, id);
            for (int k = 0; k < 4; k++) glTexParameteri(GL_TEXTURE_2D, 0x8E42 + k, keep[k]);
            glDeleteTextures(1, &t->id);
            t->id = id, t->pw = pw, t->ph = ph;
        }
        if (!card) {
            glDeleteFramebuffers(2, two);
            glBindFramebuffer(GL_FRAMEBUFFER, fbo);
        }
    }
    if (targets || rate) {
        Op o = {.kind = OP_CLEAR, .rect = {0, 0, fb_w, fb_h}, .depth = 1,
                .rgba = {(bpr[0x4f] & 255) / 255.0f, (bpr[0x50] >> 8 & 255) / 255.0f, (bpr[0x50] & 255) / 255.0f, (bpr[0x4f] >> 8 & 255) / 255.0f}};
        if (card) card->clear(o.rect, o.rgba, 1);
        else {
            glBindFramebuffer(GL_FRAMEBUFFER, fbo);
            clear_rect(o.rect, o.rgba, o.depth);
        }
        rec_restart();
        if (RECORDS) rec_op(o);
        if (!card) glFinish();
        drawer_pause(0);
    }
    dirty = 1;
    printf("[host] settings changed: %dx%d%s%s, picture %dx%d, %d samples, up to %d pictures per second%s, textures %d\n", win_w, win_h, s.full ? " full screen" : "",
           wide ? " wide" : "", (int)(512 * kx + 2 * margin), (int)(448 * ky), samples, shown_rate / show_every, real_cap ? " (native)" : interp ? " (interpolated)" : "", s.look);
}

static void efb_copy(uint32_t v) {
    if (v >> 14 & 1 && bpr[0xef] == 0x5ea1) return;          /* realdraw.c has drawn this step's pictures itself */
    vtx_epoch++;
    int x = bpr[0x49] & 1023, y = bpr[0x49] >> 10 & 1023, w = (bpr[0x4a] & 1023) + 1, h = (bpr[0x4a] >> 10 & 1023) + 1;
    flush();
    dirty = 1;
    /* a copy of the whole width takes the side margins with it */
    int x_left = (int)(margin + x * kx + 0.5f), x_right = (int)(margin + (x + w) * kx + 0.5f);
    if (x == 0 && w >= copy_w) { x_left = 0; x_right = PX(w) + (int)(2 * margin); }
    if (v >> 14 & 1) {                                      /* to the screen */
        copy_w = w;
        if (++gpu_frames % show_every == 0 && !RECORDS && !hidden) present(x, y, w, h, only43);
        if (RECORDS) rec_present(x, y, w, h);
        static time_t last;
        static unsigned long last_frames, last_draws;
        time_t now = time(0);
        if (now >= last + 5) {                              /* how fast it is really going */
            static unsigned long last_shown;
            if (last) printf("[host] frame %lu: %lu frames/s (%lu shown), %lu draw calls/s, renderer busy %lu%%\n", gpu_frames,
                             (gpu_frames - last_frames) / (unsigned long)(now - last), (gpu_shown - last_shown) / (unsigned long)(now - last), (gpu_draws - last_draws) / (unsigned long)(now - last),
                             (unsigned long)(ns_gpu / 10000000 / (unsigned long)(now - last)));
            if (card && last) { char text[400]; card->report(text, sizeof text); puts(text); }
            if (card_geometry && last && getenv("MESHLOG")) printf("[mesh] vertices a frame: %lu by the card, %lu of them kept there, %lu unpacked, %lu KB checked; arena %u of 64 MB, %d meshes\n",
                mesh_drawn / (gpu_frames - last_frames + 1), mesh_kept / (gpu_frames - last_frames + 1), mesh_new / (gpu_frames - last_frames + 1), mesh_hashed / 1024 / (gpu_frames - last_frames + 1), arena_used >> 16, nmeshes);
            mesh_drawn = mesh_kept = mesh_new = mesh_hashed = 0;
            if (nspecial && special_ns) printf("[host] %d materials so far; new shaders took %.0f ms, the slowest %.0f ms\n", nspecial, special_ns / 1e6, special_most / 1e6);
            special_ns = special_most = 0;
            ns_gpu = 0;
            last_shown = gpu_shown;
            last = now;
            last_frames = gpu_frames;
            last_draws = gpu_draws;
        }
        tex_epoch++;
        pic_spent = 0;
    } else {                                                /* into a texture */
        uint32_t addr = (bpr[0x4b] << 5) & 0x1ffffff;
        int half = v >> 9 & 1, tw = w >> half, th = h >> half;
        if (tw > 0 && th > 0) {
            Tex* t = 0;
            for (int i = 0; i < ntexs; i++)
                if (texs[i].copy && texs[i].addr == addr) t = &texs[i];
            if (!t) { t = tex_slot(addr, 0, 0, 255, 0); t->copy = 1; }
            int pw = (x_right - x_left) >> half, ph = (PY(y + h) - PY(y)) >> half;
            if (t->w != tw || t->h != th || t->pw != pw || t->ph != ph) {
                if (t->id) drop_texture(t->id);
                t->id = new_texture(pw, ph, 0);
                t->pw = pw, t->ph = ph, t->whole = x == 0 && w >= copy_w;
                t->w = tw;
                t->h = th;
            }
            Op o = {.kind = OP_COPY, .tex = t->id, .rect = {x_left, PY(y), x_right, PY(y + h)}, .pw = pw, .ph = ph};
            copy_swizzle(v, o.swizzle);
            if (RECORDS) rec_op(o);
            else copy_to_texture(o.tex, o.swizzle, o.rect, o.pw, o.ph);
        }
    }
    if (v >> 11 & 1) {                                      /* clear what was copied */
        Op o = {.kind = OP_CLEAR, .rect = {x_left, PY(y), x_right, PY(y + h)},
                .rgba = {(bpr[0x4f] & 255) / 255.0f, (bpr[0x50] >> 8 & 255) / 255.0f, (bpr[0x50] & 255) / 255.0f, (bpr[0x4f] >> 8 & 255) / 255.0f},
                .depth = (bpr[0x51] & 0xffffff) / 16777215.0};
        if (RECORDS) rec_op(o);
        else clear_rect(o.rect, o.rgba, o.depth);
    }
    if (v >> 14 & 1 && __atomic_load_n(&set_waiting, __ATOMIC_RELAXED)) settings_apply();
}

/* ------------------------------------------------------------------ command stream */
static void bp_write(int r, uint32_t v) {
    if (r == 0xfe) bpmask = v;
    else { v = (bpr[r] & ~bpmask) | (v & bpmask); bpmask = 0xffffff; }
    if (r != 0xfe && r != 0x52 && (v != bpr[r] || r == 0x65 || r == 0x66)) { flush(); dirty = 1; }
    bpr[r] = v;
    if (r >= 0xe0 && r <= 0xe7) {
        int i = (r - 0xe0) / 2, lo = v & 0x7ff, hi = v >> 12 & 0x7ff;
        float (*bank)[4] = v >> 23 ? kreg : creg;
        if (v >> 23) { lo &= 255; hi &= 255; }
        else { lo = lo & 1024 ? lo - 2048 : lo; hi = hi & 1024 ? hi - 2048 : hi; }
        if (r & 1) { bank[i][2] = lo; bank[i][1] = hi; }
        else { bank[i][0] = lo; bank[i][3] = hi; }
    } else if (r == 0x65) {
        uint32_t src = (bpr[0x64] << 5) & 0x1ffffff;
        int n = (v >> 10 & 0x7ff) * 16, at = (v & 1023) * 16;
        for (int i = 0; i < n && src + 2 * i + 1 < RAM_SIZE; i++) tlut_mem[(at + i) & 0x7fff] = be16(ram + src + 2 * i);
        tex_epoch++;
    } else if (r == 0x66) tex_epoch++;
    else if (r == 0x52) efb_copy(v);
}

/* one command; returns its length, or 0 if it is not all there yet */
static size_t command(const uint8_t* p, size_t n) {
    int op = p[0];
    if (op == 0x48) vtx_epoch++;                 /* vertex cache made invalid: new vertex data */
    if (op == 0 || op == 0x48) return 1;
    if (op == 0x08) {
        if (n < 6) return 0;
        cp[p[1]] = be32(p + 2);
        return 6;
    }
    if (op == 0x10) {
        if (n < 5) return 0;
        uint32_t h = be32(p + 1);
        int cnt = (h >> 16 & 15) + 1, at = h & 0xffff;
        if (n < 5 + 4u * cnt) return 0;
        for (int i = 0; i < cnt; i++)
            if (at + i < 0x1100) { uint32_t w = be32(p + 5 + 4 * i); if (xf[at + i] != w) xf[at + i] = w, xf_dirty = 1; }
        return 5 + 4 * cnt;
    }
    if (op == 0x20 || op == 0x28 || op == 0x30 || op == 0x38) {
        if (n < 5) return 0;
        uint32_t v = be32(p + 1);
        int idx = v >> 16, cnt = (v >> 12 & 15) + 1, at = v & 0xfff, a = 0xac + (op - 0x20) / 8;
        uint32_t src = (cp[a] & 0x1ffffff) + idx * (cp[a + 0x10] & 0xff);
        for (int i = 0; i < cnt && src + 4 * i + 3 < RAM_SIZE; i++) { uint32_t w = be32(ram + src + 4 * i); if (xf[at + i] != w) xf[at + i] = w, xf_dirty = 1; }
        return 5;
    }
    if (op == 0x61) {
        if (n < 5) return 0;
        bp_write(p[1], p[2] << 16 | p[3] << 8 | p[4]);
        return 5;
    }
    if (op == 0x40) {
        if (n < 9) return 0;
        uint32_t at = be32(p + 1) & 0x1ffffff, len = be32(p + 5);
        if (at + len > RAM_SIZE) return 9;
        for (uint32_t o = at, got; o < at + len; o += got)
            if (!(got = command(ram + o, at + len - o))) break;
        return 9;
    }
    if (op & 0x80) {
        if (n < 3) return 0;
        size_t taken = card_geometry ? mesh_run(p, n) : 0;
        if (taken) return taken;
        Attr lay[32];
        int vsize, nattr = layout(op & 7, lay, &vsize), count = be16(p + 1);
        if (n < 3 + (size_t)count * vsize) { gpu_need = 3 + (size_t)count * vsize; return 0; }
        draw(op, count, p + 3, lay, nattr);
        return 3 + (size_t)count * vsize;
    }
    static int warned;
    if (!warned++) printf("[host] unknown graphics command %#x (skipped)\n", op);
    return 1;
}

static uint64_t now_ns(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec * 1000000000ull + t.tv_nsec;
}
void gpu_later(void) {                           /* gx.c: the game has been told that its frame is read */
    if (!due) return;
    uint64_t t0 = now_ns();
    draw_due();
    ns_gpu += now_ns() - t0;
}
size_t gpu_run(const uint8_t* p, size_t n) {
    size_t off = 0, got;
    uint64_t t0 = now_ns();
    gpu_need = 1;
    while (off < n && (got = command(p + off, n - off))) { off += got; gpu_need = 1; }
    ns_gpu += now_ns() - t0;
    return off;
}
