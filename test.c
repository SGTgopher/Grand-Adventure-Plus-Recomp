/* Runs lifted guest functions and compares the results with the host C library. */
#include <setjmp.h>
#include "out/funcs.h"
#include "out/addrs.h"
#include "runtime.h"

uint8_t ram[RAM_SIZE];
void guest_init(CPU* c);
static CPU cpu;
static jmp_buf out;

void trap(CPU* c, uint32_t pc, const char* why) {
    (void)c;
    printf("    TRAP at %#x: %s\n", pc, why);
    longjmp(out, 1);
}

static void load_dol(const char* path) {
    static uint8_t d[8 << 20];
    FILE* f = fopen(path, "rb");
    if (!f || !fread(d, 1, sizeof d, f)) { puts("cannot read main.dol"); exit(2); }
    fclose(f);
    #define BE(o) (((uint32_t)d[o] << 24) | (d[(o) + 1] << 16) | (d[(o) + 2] << 8) | d[(o) + 3])
    for (int i = 0; i < 18; i++) {
        uint32_t off = BE(4 * i), addr = BE(0x48 + 4 * i), size = BE(0x90 + 4 * i);
        if (size) memcpy(ram + (addr & 0x3fffffff), d + off, size);
    }
}

#define GUEST 0x81000000u
static uint8_t* H(uint32_t a) { return ram + (a & 0x3fffffff); }
static uint32_t call(uint32_t fn, uint32_t a, uint32_t b, uint32_t d) {
    cpu.r[3] = a; cpu.r[4] = b; cpu.r[5] = d;
    dispatch(&cpu, fn);
    return cpu.r[3];
}
static double callf(uint32_t fn, double x, double y) {
    cpu.f[1] = x; cpu.f[2] = y;
    dispatch(&cpu, fn);
    return cpu.f[1];
}

static int64_t ulps(double a, double b) {
    if (a != a && b != b) return 0;
    int64_t i = (int64_t)d2u(a), j = (int64_t)d2u(b);
    if (i < 0) i = INT64_MIN - i;
    if (j < 0) j = INT64_MIN - j;
    return llabs(i - j);
}

static int total_fail;
static void report(const char* name, int n, int bad) {
    printf("  %-22s %7d cases, %d wrong\n", name, n, bad);
    total_fail += bad;
}

static uint64_t seed = 12345;
static uint32_t rnd(void) { seed = seed * 6364136223846793005ull + 1442695040888963407ull; return seed >> 32; }
static double urand(double lo, double hi) { return lo + (hi - lo) * (rnd() / 4294967296.0); }

static void math1(const char* name, uint32_t fn, double (*ref)(double), double lo, double hi) {
    int bad = 0, n = 20000;
    for (int i = 0; i < n; i++) {
        double x = urand(lo, hi);
        if (ulps(callf(fn, x, 0), ref(x)) > 2) bad++;
    }
    report(name, n, bad);
}
static void math2(const char* name, uint32_t fn, double (*ref)(double, double), double lo, double hi) {
    int bad = 0, n = 20000;
    for (int i = 0; i < n; i++) {
        double x = urand(lo, hi), y = urand(lo, hi);
        if (ulps(callf(fn, x, y), ref(x, y)) > 2) bad++;
    }
    report(name, n, bad);
}

static void randstr(uint8_t* p, int len) {
    for (int i = 0; i < len; i++) p[i] = 'a' + rnd() % 26;
    p[len] = 0;
}

static void strings(void) {
    int bad[6] = {0}, n = 5000;
    for (int i = 0; i < n; i++) {
        uint32_t s = GUEST + rnd() % 4, t = GUEST + 0x1000 + rnd() % 4, d = GUEST + 0x2000 + rnd() % 4;
        char ref[512];
        randstr(H(s), rnd() % 80);
        randstr(H(t), rnd() % 80);
        if (call(A_strlen, s, 0, 0) != strlen((char*)H(s))) bad[0]++;
        call(A_strcpy, d, s, 0);
        if (strcmp((char*)H(d), (char*)H(s))) bad[1]++;
        int32_t r = (int32_t)call(A_strcmp, s, t, 0), h = strcmp((char*)H(s), (char*)H(t));
        if ((r < 0) != (h < 0) || (r > 0) != (h > 0)) bad[2]++;
        strcpy(ref, (char*)H(d));
        strcat(ref, (char*)H(t));
        call(A_strcat, d, t, 0);
        if (strcmp((char*)H(d), ref)) bad[3]++;
        int ch = 'a' + rnd() % 26;
        char* q = strrchr((char*)H(s), ch);
        if (call(A_strrchr, s, ch, 0) != (q ? s + (uint32_t)(q - (char*)H(s)) : 0)) bad[4]++;
    }
    report("strlen", n, bad[0]); report("strcpy", n, bad[1]); report("strcmp", n, bad[2]);
    report("strcat", n, bad[3]); report("strrchr", n, bad[4]);
}

static void moves(void) {
    int bad = 0, n = 20000;
    static uint8_t ref[1024];
    for (int i = 0; i < n; i++) {
        for (int k = 0; k < 1024; k++) H(GUEST)[k] = ref[k] = (uint8_t)rnd();
        uint32_t src = rnd() % 400, dst = rnd() % 400, len = rnd() % 500;
        memmove(ref + dst, ref + src, len);
        call(A_memmove, GUEST + dst, GUEST + src, len);
        if (memcmp(ref, H(GUEST), 1024)) bad++;
    }
    report("memmove (overlapping)", n, bad);
}

static int cmp8(const void* a, const void* b) { return strcmp(a, b); }
static void sorting(void) {
    int bad = 0, n = 500;
    static char ref[200][8];
    for (int i = 0; i < n; i++) {
        int count = rnd() % 200;
        for (int k = 0; k < count; k++) randstr((uint8_t*)ref[k], 7);
        memcpy(H(GUEST), ref, sizeof ref);
        qsort(ref, count, 8, cmp8);
        cpu.r[6] = A_strcmp;          /* the comparator is itself a lifted guest function */
        call(A_qsort, GUEST, count, 8);
        if (memcmp(ref, H(GUEST), count * 8)) bad++;
    }
    report("qsort + guest compare", n, bad);
}

static void numbers(void) {
    int bad = 0, sbad = 0, n = 5000;
    for (int i = 0; i < n; i++) {
        int v = (int)rnd() >> (rnd() % 31);
        snprintf((char*)H(GUEST), 32, "  %d", v);
        if ((int)call(A_atoi, GUEST, 0, 0) != v) bad++;
        double x = urand(-1000, 1000);
        char ref[256];
        strcpy((char*)H(GUEST + 0x100), "[%d|%08x|%-6s|%.6f|%c]");
        strcpy((char*)H(GUEST + 0x200), "ab");
        snprintf(ref, sizeof ref, "[%d|%08x|%-6s|%.6f|%c]", v, (unsigned)v, "ab", x, 'Z');
        cpu.r[6] = (uint32_t)v; cpu.r[7] = GUEST + 0x200; cpu.r[8] = 'Z'; cpu.f[1] = x;
        cpu.cr |= 0x02000000;         /* cr bit 6: a float is passed in the variadic call */
        call(A_sprintf, GUEST + 0x300, GUEST + 0x100, (uint32_t)v);
        if (strcmp((char*)H(GUEST + 0x300), ref)) {
            if (!sbad) printf("    first sprintf difference: got %s want %s\n", (char*)H(GUEST + 0x300), ref);
            sbad++;
        }
    }
    report("atoi", n, bad);
    report("sprintf", n, sbad);
}

static void wf(uint32_t a, float v) { w32(&cpu, a, f2u(v)); }
static float rf(uint32_t a) { return (float)u2f(r32(&cpu, a)); }
static void matrices(void) {
    int bad[5] = {0}, n = 3000;
    uint32_t A = GUEST, B = GUEST + 0x100, C = GUEST + 0x200;
    for (int i = 0; i < n; i++) {
        float a[16], b[16], x = urand(-9, 9), y = urand(-9, 9), z = urand(-9, 9);
        for (int k = 0; k < 16; k++) { a[k] = urand(-4, 4); b[k] = urand(-4, 4); wf(A + 4 * k, a[k]); wf(B + 4 * k, b[k]); }
        call(A_PSMTXIdentity, C, 0, 0);
        for (int k = 0; k < 12; k++) if (rf(C + 4 * k) != (k % 5 == 0)) { bad[0]++; break; }
        cpu.f[1] = cpu.ps1[1] = x; cpu.f[2] = cpu.ps1[2] = y; cpu.f[3] = cpu.ps1[3] = z;
        call(A_PSMTXTrans, C, 0, 0);
        for (int k = 0; k < 12; k++) {
            float want = k == 3 ? x : k == 7 ? y : k == 11 ? z : (k % 5 == 0);
            if (rf(C + 4 * k) != want) { bad[1]++; break; }
        }
        cpu.f[1] = cpu.ps1[1] = x; cpu.f[2] = cpu.ps1[2] = y; cpu.f[3] = cpu.ps1[3] = z;
        call(A_PSMTXScale, C, 0, 0);
        for (int k = 0; k < 12; k++) {
            float want = k == 0 ? x : k == 5 ? y : k == 10 ? z : 0;
            if (rf(C + 4 * k) != want) { bad[2]++; break; }
        }
        call(A_PSMTX44Copy, C, A, 0);   /* this one takes (dst, src) */
        for (int k = 0; k < 16; k++) if (rf(C + 4 * k) != a[k]) { bad[3]++; break; }
        call(A_PSMTX44Concat, C, A, B); /* (dst, a, b) */
        for (int k = 0; k < 16; k++) {
            float want = 0;
            for (int m = 0; m < 4; m++) want += a[(k / 4) * 4 + m] * b[m * 4 + k % 4];
            if (fabsf(rf(C + 4 * k) - want) > 1e-3f) { bad[4]++; break; }
        }
    }
    report("PSMTXIdentity", n, bad[0]); report("PSMTXTrans", n, bad[1]); report("PSMTXScale", n, bad[2]);
    report("PSMTX44Copy", n, bad[3]); report("PSMTX44Concat", n, bad[4]);
}

static double r_sqrt(double x) { return sqrt(x); }
#define RUN(x) do { guest_init(&cpu); if (!setjmp(out)) { x; } else total_fail++; } while (0)

int main(int argc, char** argv) {
    load_dol(argc > 1 ? argv[1] : "main.dol");
    runtime_init(&cpu);
    RUN(math1("sin", A_sin, sin, -100, 100));
    RUN(math1("cos", A_cos, cos, -100, 100));
    RUN(math1("tan", A_tan, tan, -100, 100));
    RUN(math1("atan", A_atan, atan, -50, 50));
    RUN(math1("asin", A_asin, asin, -1, 1));
    RUN(math1("acos", A_acos, acos, -1, 1));
    RUN(math1("log", A_log, log, 1e-6, 1e6));
    RUN(math1("sqrt", A_sqrt, r_sqrt, 0, 1e9));
    RUN(math1("floor", A_floor, floor, -1e6, 1e6));
    RUN(math2("atan2", A_atan2, atan2, -100, 100));
    RUN(math2("pow", A_pow, pow, 0.01, 20));
    RUN(strings());
    RUN(moves());
    RUN(sorting());
    RUN(numbers());
    RUN(matrices());
    printf("total wrong: %d\n", total_fail);
    return total_fail != 0;
}
