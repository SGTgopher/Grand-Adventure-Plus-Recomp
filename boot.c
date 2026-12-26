/* Run the lifted game from its entry point and report where it stops. */
#include <setjmp.h>
#include <signal.h>
#include <unistd.h>
#if defined _WIN32 || defined PLAT
#include "plat.h"
#else
#include <execinfo.h>
#endif
#include "out/funcs.h"
#include "out/addrs.h"
#include "runtime.h"
void gx_thread_start(void);

uint8_t ram[RAM_SIZE];
static CPU cpu;
static jmp_buf out;

static void stats(void) {
    printf("  disc reads %lu (%lu bytes)\n", stat_reads, stat_read_bytes);
    printf("  audio memory copies %lu\n", stat_aram);
    { extern unsigned long stat_dsp, stat_voices, stat_voice_ends, stat_audio_peak;
      printf("  sound frames %lu, voice-milliseconds %lu, voices ended %lu, peak %lu\n", stat_dsp, stat_voices, stat_voice_ends, stat_audio_peak); }
    printf("  frames finished %lu\n", stat_frames);
    printf("  threads started %lu, thread switches %lu, alarms %lu, interrupts:", stat_threads, stat_switches, stat_alarms);
    for (int i = 0; i < 32; i++) if (stat_irq[i]) printf(" #%d x%lu", i, stat_irq[i]);
    printf("\n");
}
static void backtrace_ring(void) {
    printf("  last functions entered (%u calls in total):\n", trace_n);
    uint32_t n = trace_n < 24 ? trace_n : 24;
    for (uint32_t i = trace_n - n; i < trace_n; i++) {
        uint32_t a = trace_ring[i & 0xfffff];
        printf("    %08X %s\n", a, guest_name(a) ? guest_name(a) : "?");
    }
}
void trap(CPU* c, uint32_t pc, const char* why) {
    (void)c;
    printf("STOPPED: %s (address %#x)\n", why, pc);
    backtrace_ring();
    stats();
    fflush(stdout);
    _exit(1);
    longjmp(out, 1);
}
#if defined _WIN32 || defined PLAT
#include <pthread.h>
static void on_crash(unsigned code, unsigned long long place) {      /* the program itself failed, not the game's own checks */
    printf("STOPPED: the program crashed (signal %u, memory address %#llx; the lines above say where)\n", code, place);
    printf("  last hardware register %#x\n", mmio_last);
    backtrace_ring();
    stats();
    dump_threads();
    fflush(stdout);
}
/* Says so when the game stops making pictures, and when it goes on: the launcher keeps a log if it never does. */
static void* watch(void* unused) {
    (void)unused;
    unsigned long last = 0;
    int still = 0;
    for (;; plat_sleep_us(500000)) {
        unsigned long now = __atomic_load_n(&stat_frames, __ATOMIC_RELAXED);
        extern int paused;
        if (now != last || paused) {
            if (still >= 20) printf("[host] going on again\n");
            last = now;
            still = 0;
        } else if (now && ++still == 20) {
            printf("[host] not responding: no new picture for 10 seconds; last hardware register %#x\n", mmio_last);
            backtrace_ring();
            stats();
            dump_threads();
        }
    }
    return 0;
}
#else
static void where(void) {                    /* the chain of guest functions running right now (innermost first) */
    void* p[40];
    int n = backtrace(p, 40);
    char** s = backtrace_symbols(p, n);
    printf("  inside:");
    for (int i = 0; s && i < n; i++) {
        char* f = strstr(s[i], "(f_");
        if (f) { uint32_t a = strtoul(f + 3, 0, 16); printf(" %s@%08X", guest_name(a) ? guest_name(a) : "?", a); }
    }
    printf("\n");
}
static void on_alarm(int sig) {
    (void)sig;
    where();
    dump_threads();
    printf("STOPPED: time limit reached, still running ; last hardware register %#x\n", mmio_last);
    backtrace_ring();
    stats();
    fflush(stdout);
    _exit(1);
}
#endif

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

int variant;
#ifdef PLAT
int game_main(int argc, char** argv) {       /* called on a thread of its own: a Mac wants the first one for the window */
#else
int main(int argc, char** argv) {
#endif
    if (getenv("VARIANT")) variant = atoi(getenv("VARIANT"));
#if defined _WIN32 || defined PLAT
    plat_init();
    setvbuf(stdout, 0, _IONBF, 0);
    plat_on_crash(on_crash);
#else
    setvbuf(stdout, 0, _IOLBF, 0);
#endif
    load_dol(argc > 1 ? argv[1] : "main.dol");
    /* values the console's boot ROM and apploader leave in low memory */
    w32(&cpu, 0x80000020, 0x0d15ea5e);
    w32(&cpu, 0x80000028, RAM_SIZE);
    w32(&cpu, 0x8000002c, 0x00000003);       /* retail console */
    w32(&cpu, 0x80000034, 0x81700000);       /* top of arena */
    w32(&cpu, 0x80000038, 0x81700000);       /* disc file table (empty) */
    w32(&cpu, 0x800000f0, RAM_SIZE);
    w32(&cpu, 0x800000f8, 162000000);        /* bus clock */
    w32(&cpu, 0x800000fc, 486000000);        /* CPU clock */
    runtime_init(&cpu);
    if (argc > 2) disc_open(argv[2]);
    { void exi_init(const char*); exi_init(getenv("MEMCARD")); }
#if defined _WIN32 || defined PLAT
    if (getenv("PLAY")) {
        pthread_t t;
        gx_thread_start();
        pthread_create(&t, 0, watch, 0);
    }
#else
    signal(SIGALRM, on_alarm);
    if (getenv("PLAY")) gx_thread_start();
    else alarm(getenv("BOOT_SECONDS") ? atoi(getenv("BOOT_SECONDS")) : 10);
#endif
    if (!setjmp(out)) {
        dispatch(&cpu, A___start);
        puts("STOPPED: the entry point returned");
        backtrace_ring();
    }
    return 0;
}
