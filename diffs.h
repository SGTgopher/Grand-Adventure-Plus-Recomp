/* Recoloured textures ("Textures" in the launcher), made from the player's own game: a file of differences (XOR) to the game's
   textures at their own size and format.  A texture is known by the hash of its data and palette; the differences are applied to
   a copy just before it is decoded, so nothing in the game's memory changes.  Environment RECOLOUR=<file>, and RECOLOUR_STOCK=1
   with the stock game (some are not for Grand Adventure+, which has its own look there).  Included by gpu.c only, after texpack.h
   (inflate_to, xxh64).  File: "GATX", size, zlib data = count, Diff[count] sorted by hash, differences. */
#pragma pack(push, 1)
typedef struct { uint64_t hash, pal; uint16_t w, h; uint8_t fmt, stock_only; uint16_t npal; uint32_t at, size, unused; } Diff;
#pragma pack(pop)
static const Diff* diffs;
static const uint8_t* diff_data;
static int ndiffs, diff_stock;

static void diffs_open(const char* path) {
    if (!path || !*path) return;
    FILE* f = fopen(path, "rb");
    if (!f) { printf("[host] textures: no file %s\n", path); return; }
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    rewind(f);
    uint8_t *file = malloc(n + 1), *raw = 0;
    uint32_t size = 0, count = 0;
    int ok = n > 14 && fread(file, 1, n, f) == (size_t)n && !memcmp(file, "GATX", 4);
    fclose(f);
    if (ok) {
        memcpy(&size, file + 4, 4);
        ok = size > 4 && size < 1u << 28 && (raw = malloc(size)) && inflate_to(file + 8, n - 8, raw, size);
    }
    if (ok) {
        memcpy(&count, raw, 4);
        ok = count < 65536 && 4 + count * sizeof(Diff) <= size;
    }
    if (ok) {
        const Diff* d = (const Diff*)(raw + 4);
        size_t blob = size - 4 - count * sizeof(Diff);
        for (uint32_t i = 0; i < count; i++) ok &= (size_t)d[i].at + d[i].size + 2 * d[i].npal <= blob && d[i].npal <= 16384;
        if (ok) { diffs = d; ndiffs = count; diff_data = raw + 4 + count * sizeof(Diff); }
    }
    free(file);
    const char* s = getenv("RECOLOUR_STOCK");
    diff_stock = s && *s == '1';
    printf(ok ? "[host] textures: %d recoloured from the game's own, %s\n" : "[host] textures: cannot use %d %s\n", ndiffs, path);
}

/* the differences for a texture of the game, or 0; its palette starts at tlut[base] (host order) */
static const Diff* diff_find(const uint8_t* data, size_t size, int w, int h, int fmt, const uint16_t* tlut, int base) {
    int any = 0;
    for (int i = 0; i < ndiffs && !any; i++) any = diffs[i].w == w && diffs[i].h == h && diffs[i].fmt == fmt;
    if (!any) return 0;
    uint64_t hash = xxh64(data, size);
    int a = 0, b = ndiffs;
    while (a < b) { int m = (a + b) / 2; if (diffs[m].hash < hash) a = m + 1; else b = m; }
    for (; a < ndiffs && diffs[a].hash == hash; a++) {
        const Diff* d = &diffs[a];
        if (d->w != w || d->h != h || d->fmt != fmt || d->size != size || (d->stock_only && !diff_stock)) continue;
        if (d->npal) {
            static uint8_t be[2 * 16384];
            for (int i = 0; i < d->npal; i++) { int v = tlut[(base + i) & 0x7fff]; be[2 * i] = v >> 8; be[2 * i + 1] = v; }
            if (xxh64(be, 2 * d->npal) != d->pal) continue;
        }
        return d;
    }
    return 0;
}

/* a copy of the texture's data with the differences in it; the palette is changed in place, a second call puts it back */
static const uint8_t* diff_apply(const Diff* d, const uint8_t* data, uint16_t* tlut, int base) {
    static uint8_t* copy;
    static size_t room;
    if (d->size > room) copy = realloc(copy, room = d->size);
    const uint8_t *x = diff_data + d->at, *p = x + d->size;
    for (uint32_t i = 0; i < d->size; i++) copy[i] = data[i] ^ x[i];
    for (int i = 0; i < d->npal; i++) tlut[(base + i) & 0x7fff] ^= p[2 * i] << 8 | p[2 * i + 1];
    return copy;
}
