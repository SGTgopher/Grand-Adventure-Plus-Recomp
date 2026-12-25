/* Replacement textures ("Textures" in the launcher): a folder of PNG pictures named the way Dolphin names custom textures,
   tex1_<w>x<h>_<hash of the texture data>[_<hash of the palette part it uses>]_<format>.png, used in place of the game's texture
   with that data.  Environment TEXTURES=<folder>[,<folder>...].  Threads of their own unpack the pictures from the start on, the ones
   the game asks for first; until one is ready the game's own texture is drawn.  Where a picture is see-through but the game's texture
   is solid, the game's own shows (upscaling left such pixels), and in the rectangle of a name ending in .keep<x>-<y>-<w>-<h>.png (texels).
   Included by gpu.c only. */
#include <dirent.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "xxh64.h"

typedef struct {
    char* path;
    uint64_t hash, pal;
    int w, h, fmt;                 /* of the texture it stands for */
    int state;                     /* 0 waiting, 1 being unpacked, 2 ready in px, 3 in GL, -1 unusable */
    int pw, ph;
    uint8_t* px;                   /* RGBA */
    uint8_t* under;                /* the game's own solid texture, w x h RGBA, until the picture is in GL */
    int keep[4];                   /* x, y, w, h where that stays visible */
    unsigned id;                   /* GL texture */
} Pic;
static Pic* pics;
static int npics, pics_ready, pics_next;
static int pics_on;                /* the pictures are shown (they stay in memory when they are switched off) */
static int pic_want[256], pic_nwant;
static pthread_mutex_t pic_lock = PTHREAD_MUTEX_INITIALIZER;

/* ---------------------------------------------------------------- PNG: 8 bits a channel, not interlaced */
typedef struct { const uint8_t *p, *end; uint64_t bits; int n, bad; } Bits;
static uint32_t get_bits(Bits* b, int n) {
    while (b->n < n) { if (b->p >= b->end && b->n + 8 > 63) { b->bad = 1; return 0; } b->bits |= (uint64_t)(b->p < b->end ? *b->p : (b->bad = 1, 0)) << b->n; b->p++; b->n += 8; }
    uint32_t v = b->bits & ((1u << n) - 1);
    b->bits >>= n;
    b->n -= n;
    return v;
}
typedef struct { uint16_t fast[1024], count[16], sym[320]; } Huff;      /* fast: symbol << 4 | length, 0 = longer than 10 bits */
static int huff_make(Huff* h, const uint8_t* len, int n) {
    uint16_t at[16], code[16];
    memset(h->count, 0, sizeof h->count);
    memset(h->fast, 0, sizeof h->fast);
    for (int i = 0; i < n; i++) h->count[len[i]]++;
    h->count[0] = 0;
    int c = 0, left = 1;
    at[1] = 0;
    for (int i = 1; i < 16; i++) {
        left = left * 2 - h->count[i];
        if (left < 0) return 0;
        c = (c + h->count[i - 1]) << 1;
        code[i] = c;
        if (i < 15) at[i + 1] = at[i] + h->count[i];
    }
    for (int i = 0; i < n; i++) {
        int l = len[i];
        if (!l) continue;
        h->sym[at[l]++] = i;
        int k = code[l]++, r = 0;
        if (l > 10) continue;
        for (int j = 0; j < l; j++) r |= (k >> j & 1) << (l - 1 - j);
        for (; r < 1024; r += 1 << l) h->fast[r] = i << 4 | l;
    }
    return 1;
}
static int huff_get(Bits* b, const Huff* h) {
    while (b->n < 15 && b->p < b->end) { b->bits |= (uint64_t)*b->p++ << b->n; b->n += 8; }
    int f = h->fast[b->bits & 1023];
    if (f) {
        if ((f & 15) > b->n) { b->bad = 1; return -1; }
        b->bits >>= f & 15;
        b->n -= f & 15;
        return f >> 4;
    }
    int code = 0, first = 0, at = 0;
    for (int l = 1; l < 16; l++) {
        if (!b->n) break;
        code |= b->bits & 1;
        b->bits >>= 1;
        b->n--;
        if (code - h->count[l] < first) return h->sym[at + code - first];
        at += h->count[l];
        first = (first + h->count[l]) << 1;
        code <<= 1;
    }
    b->bad = 1;
    return -1;
}
/* zlib data -> exactly size bytes */
static int inflate_to(const uint8_t* src, size_t n, uint8_t* out, size_t size) {
    static const uint16_t LB[] = {3,4,5,6,7,8,9,10,11,13,15,17,19,23,27,31,35,43,51,59,67,83,99,115,131,163,195,227,258};
    static const uint8_t LX[] = {0,0,0,0,0,0,0,0,1,1,1,1,2,2,2,2,3,3,3,3,4,4,4,4,5,5,5,5,0};
    static const uint16_t DB[] = {1,2,3,4,5,7,9,13,17,25,33,49,65,97,129,193,257,385,513,769,1025,1537,2049,3073,4097,6145,8193,12289,16385,24577};
    static const uint8_t DX[] = {0,0,0,0,1,1,2,2,3,3,4,4,5,5,6,6,7,7,8,8,9,9,10,10,11,11,12,12,13,13};
    static const uint8_t ORDER[] = {16,17,18,0,8,7,9,6,10,5,11,4,12,3,13,2,14,1,15};
    if (n < 6) return 0;
    Bits b = {src + 2, src + n, 0, 0, 0};
    size_t at = 0;
    Huff hl, hd;
    uint8_t len[320];
    for (int last = 0; !last && !b.bad;) {
        last = get_bits(&b, 1);
        int type = get_bits(&b, 2);
        if (type == 0) {
            get_bits(&b, b.n & 7);
            unsigned l = get_bits(&b, 16);
            get_bits(&b, 16);
            for (; l && b.n >= 8; l--) { if (at >= size) return 0; out[at++] = get_bits(&b, 8); }
            if (l > (size_t)(b.end - b.p) || l > size - at) return 0;
            memcpy(out + at, b.p, l);
            b.p += l;
            at += l;
            continue;
        }
        if (type == 3) return 0;
        int nl = 288, nd = 30;
        if (type == 1) {
            for (int i = 0; i < 288; i++) len[i] = i < 144 ? 8 : i < 256 ? 9 : i < 280 ? 7 : 8;
            memset(len + 288, 5, 30);
        } else {
            uint8_t cl[19] = {0};
            nl = get_bits(&b, 5) + 257;
            nd = get_bits(&b, 5) + 1;
            int nc = get_bits(&b, 4) + 4;
            if (nl > 286 || nd > 30) return 0;
            for (int i = 0; i < nc; i++) cl[ORDER[i]] = get_bits(&b, 3);
            if (!huff_make(&hl, cl, 19)) return 0;
            for (int i = 0; i < nl + nd;) {
                int s = huff_get(&b, &hl), r = 1, v = s;
                if (s < 0) return 0;
                if (s == 16) { if (!i) return 0; v = len[i - 1]; r = 3 + get_bits(&b, 2); }
                else if (s == 17) { v = 0; r = 3 + get_bits(&b, 3); }
                else if (s == 18) { v = 0; r = 11 + get_bits(&b, 7); }
                if (i + r > nl + nd) return 0;
                while (r--) len[i++] = v;
            }
        }
        if (!huff_make(&hl, len, nl) || !huff_make(&hd, len + nl, nd)) return 0;
        for (;;) {
            int s = huff_get(&b, &hl);
            if (s < 0 || b.bad) return 0;
            if (s < 256) { if (at >= size) return 0; out[at++] = s; continue; }
            if (s == 256) break;
            if ((s -= 257) > 28) return 0;
            size_t l = LB[s] + get_bits(&b, LX[s]);
            int d = huff_get(&b, &hd);
            if (d < 0 || d > 29) return 0;
            size_t back = DB[d] + get_bits(&b, DX[d]);
            if (b.bad || back > at || l > size - at) return 0;
            for (; l; l--, at++) out[at] = out[at - back];
        }
    }
    return at == size && !b.bad;
}

static uint32_t png32(const uint8_t* p) { return (uint32_t)p[0] << 24 | p[1] << 16 | p[2] << 8 | p[3]; }
/* a PNG file -> malloc'd RGBA, or 0 */
static uint8_t* png_read(const char* path, int* pw, int* ph) {
    FILE* f = fopen(path, "rb");
    if (!f) return 0;
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    rewind(f);
    uint8_t *file = n > 57 ? malloc(n) : 0, *z = file ? malloc(n) : 0, *raw = 0, *out = 0, pal[256][4];
    size_t zn = 0, stride = 0;
    uint32_t w = 0, h = 0, type = 0, ch = 0;
    int ok = z && fread(file, 1, n, f) == (size_t)n && !memcmp(file, "\x89PNG\r\n\x1a\n", 8);
    fclose(f);
    for (int i = 0; i < 256; i++) pal[i][0] = pal[i][1] = pal[i][2] = 0, pal[i][3] = 255;
    for (long at = 8; ok && at + 12 <= n;) {
        uint32_t len = png32(file + at);
        const uint8_t *id = file + at + 4, *d = id + 4;
        if (len > (uint32_t)(n - at - 12)) { ok = 0; break; }
        if (!memcmp(id, "IHDR", 4) && len >= 13) {
            w = png32(d); h = png32(d + 4); type = d[9];
            ch = type == 0 ? 1 : type == 2 ? 3 : type == 3 ? 1 : type == 4 ? 2 : type == 6 ? 4 : 0;
            ok = d[8] == 8 && ch && !d[12] && w && h && w <= 8192 && h <= 8192;
        } else if (!memcmp(id, "PLTE", 4)) for (uint32_t i = 0; i < len / 3 && i < 256; i++) memcpy(pal[i], d + 3 * i, 3);
        else if (!memcmp(id, "tRNS", 4) && type == 3) for (uint32_t i = 0; i < len && i < 256; i++) pal[i][3] = d[i];
        else if (!memcmp(id, "IDAT", 4)) { memcpy(z + zn, d, len); zn += len; }
        else if (!memcmp(id, "IEND", 4)) break;
        at += len + 12;
    }
    stride = (size_t)w * ch;
    if (ok && ch) ok = (raw = malloc((stride + 1) * h)) && inflate_to(z, zn, raw, (stride + 1) * h) && (out = malloc((size_t)w * h * 4));
    else ok = 0;
    for (uint32_t y = 0; ok && y < h; y++) {
        uint8_t *r = raw + (stride + 1) * y + 1, *u = y ? r - stride - 1 : 0, *o = out + (size_t)w * 4 * y;
        int filter = r[-1];
        for (size_t x = 0; x < stride; x++) {
            int a = x >= ch ? r[x - ch] : 0, b = u ? u[x] : 0, c = u && x >= ch ? u[x - ch] : 0;
            if (filter == 1) r[x] += a;
            else if (filter == 2) r[x] += b;
            else if (filter == 3) r[x] += (a + b) >> 1;
            else if (filter == 4) {
                int p = a + b - c, pa = abs(p - a), pb = abs(p - b), pc = abs(p - c);
                r[x] += pa <= pb && pa <= pc ? a : pb <= pc ? b : c;
            }
        }
        for (uint32_t x = 0; x < w; x++, o += 4) {
            const uint8_t* s = r + (size_t)x * ch;
            if (type == 3) memcpy(o, pal[*s], 4);
            else if (ch < 3) o[0] = o[1] = o[2] = s[0], o[3] = ch == 2 ? s[1] : 255;
            else o[0] = s[0], o[1] = s[1], o[2] = s[2], o[3] = ch == 4 ? s[3] : 255;
        }
    }
    free(file);
    free(z);
    free(raw);
    if (!ok) { free(out); return 0; }
    *pw = w;
    *ph = h;
    return out;
}

/* ---------------------------------------------------------------- the folder */
static void* pic_thread(void* unused) {
    for (;;) {
        Pic* t = 0;
        pthread_mutex_lock(&pic_lock);
        while (pic_nwant && !t) { t = &pics[pic_want[--pic_nwant]]; if (t->state) t = 0; }
        while (!t && pics_next < npics) { t = &pics[pics_next++]; if (t->state) t = 0; }
        if (t) t->state = 1;
        pthread_mutex_unlock(&pic_lock);
        if (!t) return 0;                       /* every picture has been taken */
        int w = 0, h = 0;
        uint8_t* px = png_read(t->path, &w, &h);
        pthread_mutex_lock(&pic_lock);
        t->px = px;
        t->pw = w;
        t->ph = h;
        t->state = px ? 2 : -1;
        if (++pics_ready == npics) printf("[host] textures: all %d pictures are ready\n", npics);
        pthread_mutex_unlock(&pic_lock);
        if (!px) printf("[host] textures: cannot read %s\n", t->path);
    }
}

static int pic_order(const void* a, const void* b) {
    const Pic *p = a, *q = b;
    return p->hash < q->hash ? -1 : p->hash > q->hash ? 1 : p->pal < q->pal ? -1 : p->pal > q->pal;
}

static void pics_folder(const char* folder) {
    DIR* d = opendir(folder);
    if (!d) { printf("[host] textures: no folder %s\n", folder); return; }
    static int room;
    for (struct dirent* e; (e = readdir(d));) {
        Pic p = {0};
        int used = 0;
        const char* s = e->d_name;
        if (sscanf(s, "tex1_%dx%d_%16llx_%n", &p.w, &p.h, (unsigned long long*)&p.hash, &used) < 3 || !used) continue;
        s += used;
        const char* next = strchr(s, '_');
        if (next) { p.pal = strtoull(s, 0, 16); s = next + 1; }
        used = 0;
        if (sscanf(s, "%d%n", &p.fmt, &used) != 1) continue;
        s += used;
        used = 0;
        if (sscanf(s, ".keep%d-%d-%d-%d%n", &p.keep[0], &p.keep[1], &p.keep[2], &p.keep[3], &used) == 4) s += used;
        else memset(p.keep, 0, sizeof p.keep);
        if (strcmp(s, ".png")) continue;
        if (npics == room) pics = realloc(pics, (room = room ? room * 2 : 1024) * sizeof *pics);
        p.path = malloc(strlen(folder) + strlen(e->d_name) + 2);
        sprintf(p.path, "%s/%s", folder, e->d_name);
        pics[npics++] = p;
    }
    closedir(d);
}

static void pics_open(const char* folders) {
    if (!folders || !*folders) return;
    char* list = strdup(folders);
    for (char* f = strtok(list, ","); f; f = strtok(0, ",")) pics_folder(f);
    free(list);
    qsort(pics, npics, sizeof *pics, pic_order);
    printf("[host] textures: %d pictures in %s\n", npics, folders);
    for (int i = 0; i < 3 && npics; i++) {
        pthread_t t;
        if (!pthread_create(&t, 0, pic_thread, 0)) pthread_detach(t);
    }
}

/* remember the game's texture for a picture that is not in GL yet, if it is solid */
static void pic_under(Pic* p, const uint32_t* game) {
    if (p->id || p->under) return;
    size_t n = (size_t)p->w * p->h;
    for (size_t i = 0; i < n; i++) if (game[i] >> 24 != 255) return;
    if ((p->under = malloc(n * 4))) memcpy(p->under, game, n * 4);
}

/* put it below the picture, enlarged */
static void pic_blend(Pic* p) {
    const uint8_t* g = p->under;
    float sx = (float)p->w / p->pw, sy = (float)p->h / p->ph;
    for (int y = 0; g && y < p->ph; y++) {
        float v = (y + .5f) * sy, gy = fmaxf(v - .5f, 0);
        int y0 = gy, y1 = y0 + 1 < p->h ? y0 + 1 : y0;
        for (int x = 0; x < p->pw; x++) {
            uint8_t* o = p->px + 4 * ((size_t)y * p->pw + x);
            float u = (x + .5f) * sx, a = o[3] / 255.f;
            if (p->keep[2]) {                    /* one texel of transition around the rectangle */
                float d = fmaxf(fmaxf(p->keep[0] - u, u - p->keep[0] - p->keep[2]), fmaxf(p->keep[1] - v, v - p->keep[1] - p->keep[3]));
                a *= fminf(fmaxf(d, 0), 1);
            }
            if (a >= 1) continue;
            float gx = fmaxf(u - .5f, 0);
            int x0 = gx, x1 = x0 + 1 < p->w ? x0 + 1 : x0;
            float fx = gx - x0, fy = gy - y0;
            for (int c = 0; c < 3; c++) {
                float top = g[4 * (y0 * p->w + x0) + c] * (1 - fx) + g[4 * (y0 * p->w + x1) + c] * fx;
                float low = g[4 * (y1 * p->w + x0) + c] * (1 - fx) + g[4 * (y1 * p->w + x1) + c] * fx;
                o[c] = o[c] * a + (top * (1 - fy) + low * fy) * (1 - a) + .5f;
            }
            o[3] = 255;
        }
    }
    free(p->under);
    p->under = 0;
}

/* the picture for a texture of the game, or -1; tlut = its palette (host order), entry i at tlut[(base + i) & 0x7fff] */
static int pic_find(const uint8_t* data, size_t size, int w, int h, int fmt, const uint16_t* tlut, int base) {
    int any = 0;
    for (int i = 0; i < npics && !any; i++) any = pics[i].w == w && pics[i].h == h && pics[i].fmt == fmt;
    if (!any) return -1;
    uint64_t hash = xxh64(data, size), pal = 0;
    if (fmt >= 8 && fmt <= 10) {                 /* only the part of the palette between the lowest and highest entry used */
        int lo = 0xffff, hi = 0;
        for (size_t i = 0; i < size; i += fmt == 10 ? 2 : 1) {
            int a = data[i], b = a;
            if (fmt == 8) { a = data[i] >> 4; b = data[i] & 15; }
            else if (fmt == 10) a = b = (data[i] << 8 | data[i + 1]) & 0x3fff;
            if (a < lo) lo = a;
            if (b < lo) lo = b;
            if (a > hi) hi = a;
            if (b > hi) hi = b;
        }
        static uint8_t be[0x8000];
        for (int i = lo; i <= hi; i++) { int v = tlut[(base + i) & 0x7fff]; be[2 * (i - lo)] = v >> 8; be[2 * (i - lo) + 1] = v; }
        pal = xxh64(be, 2 * (hi - lo + 1));
    }
    int a = 0, b = npics;
    while (a < b) { int m = (a + b) / 2; if (pics[m].hash < hash) a = m + 1; else b = m; }
    for (; a < npics && pics[a].hash == hash; a++)
        if (pics[a].pal == pal && pics[a].w == w && pics[a].h == h && pics[a].fmt == fmt) return a;
    return -1;
}
