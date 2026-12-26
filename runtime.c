/* Guest threads (one host stack per OSContext), interrupts and timers. */
#include <pthread.h>
#include <setjmp.h>
#include <time.h>
#include <unistd.h>
#if defined _WIN32 || defined PLAT
#include "plat.h"
#else
#include <ucontext.h>
#endif
#include "out/funcs.h"
#include "out/addrs.h"
#include "runtime.h"

/* ---------------------------------------------------------------- threads */
#define MAX_FIBERS 64
#define STACK (8 << 20)
typedef struct {
#if defined _WIN32 || defined PLAT
    void* host;
#else
    ucontext_t host;
#endif
    uint32_t ctx;            /* guest OSContext it runs, 0 = unused */
    jmp_buf resume;          /* where SelectThread saved this thread */
    CPU saved;               /* guest registers at that point */
    char* stack;
    int dead, irq;
} Fiber;
static Fiber fib[MAX_FIBERS];
static int nfib = 1, cur;    /* fiber 0 is the host stack we started on (the game's first thread) */
static CPU* cpu_ptr;
static int in_irq;
static void disc_poll(void);
void aram_dma(void);
static FILE* disc;
unsigned long stat_reads, stat_read_bytes;
unsigned long stat_switches, stat_threads, stat_irq[32], stat_alarms;

static int find(uint32_t ctx) {
    for (int i = 0; i < nfib; i++)
        if (fib[i].ctx == ctx && !fib[i].dead) return i;
    return -1;
}

static void thread_start(int i) {
    CPU* c = cpu_ptr;
    uint32_t ctx = fib[i].ctx;
    for (int k = 0; k < 32; k++) c->r[k] = r32(c, ctx + 4 * k);
    c->cr = r32(c, ctx + 0x80);
    c->lr = r32(c, ctx + 0x84);
    c->ctr = r32(c, ctx + 0x88);
    c->msr = r32(c, ctx + 0x19c);
    uint32_t entry = r32(c, ctx + 0x198), exit_to = c->lr;
    printf("[host] new guest thread: entry %08X %s\n", entry, guest_name(entry) ? guest_name(entry) : "?");
    stat_threads++;
    dispatch(c, entry);
    dispatch(c, exit_to);                   /* OSExitThread: never comes back */
    trap(c, exit_to, "a finished thread was resumed");
}

/* SelectThread calls setjmp on this where it calls OSSaveContext, so resuming a thread returns from there with
   r3 = 1, dropping whatever interrupt or idle loop ran on its host stack meanwhile, as on the console. */
jmp_buf* thread_savepoint(CPU* c) {
    uint32_t ctx = c->r[3];
    int i = find(ctx);
    if (i >= 0 && i != cur) fib[i].ctx = 0;
    /* A thread that has ended (OSThread state 0, or 8 = waiting to be joined) comes through here one last time: its slot is
       free again as soon as another thread runs.  Loading and saving start threads at ever new addresses. */
    uint32_t state = r16(c, ctx + 0x2c8);
    fib[cur].ctx = state == 0 || state == 8 ? 0 : ctx;
    fib[cur].saved = *c;
    return &fib[cur].resume;
}
void thread_resumed(CPU* c) {
    *c = fib[cur].saved;
    c->r[3] = 1;
}

void hle_OSLoadContext(CPU* c) {
    uint32_t ctx = c->r[3];
    /* only the scheduler switches threads; interrupt epilogues "reload" the context they interrupted: just return */
    if (c->lr - A_SelectThread >= 0x228) return;
    int i = find(ctx);
    if (i < 0) {                             /* first run of a thread made by OSInitContext */
        for (i = 1; i < nfib && (i == cur || (!fib[i].dead && fib[i].ctx)); i++) {}
        if (i == MAX_FIBERS) trap(c, ctx, "too many guest threads");
        if (i == nfib) nfib++;
        fib[i].ctx = ctx;
        fib[i].dead = fib[i].irq = 0;
#if defined _WIN32 || defined PLAT
        if (fib[i].host) plat_fiber_free(fib[i].host);
        fib[i].host = plat_fiber_new(thread_start, i, STACK);
#else
        if (!fib[i].stack) fib[i].stack = malloc(STACK);
        getcontext(&fib[i].host);
        fib[i].host.uc_stack.ss_sp = fib[i].stack;
        fib[i].host.uc_stack.ss_size = STACK;
        fib[i].host.uc_link = 0;
        makecontext(&fib[i].host, (void (*)(void))thread_start, 1, i);
#endif
    }
    if (i != cur) {
        stat_switches++;
        int from = cur;
        fib[from].irq = in_irq;
        cur = i;
        in_irq = fib[i].irq;
#if defined _WIN32 || defined PLAT
        if (!fib[from].host) fib[from].host = plat_fiber_main();    /* only the first thread has none yet */
        plat_fiber_switch(fib[i].host);
#else
        swapcontext(&fib[from].host, &fib[i].host);
#endif
    }
    longjmp(fib[cur].resume, 1);             /* someone (maybe we) picked this thread again */
}

/* OSInitContext (unnamed, at 0x801F75E0) makes a context new again: forget any thread that used this memory before. */
void orig_fn_801F75E0(CPU*);
void hle_fn_801F75E0(CPU* c) {
    int i = find(c->r[3]);
    if (i >= 0 && i != cur) fib[i].dead = 1;
    else if (i == cur) fib[cur].ctx = 0;
    orig_fn_801F75E0(c);
}

/* ---------------------------------------------------------------- interrupts and time */
uint64_t timebase;
uint32_t poll_count = 1;
static uint32_t pending;                     /* bit n = __OSInterrupt n is waiting */
static uint64_t next_retrace, dec_due;

void raise_irq(int n) { pending |= 1u << n; }

static void deliver(CPU* c, int n) {
    uint32_t handler = r32(c, r32(c, A_InterruptHandlerTable) + 4 * n);
    if (!handler) return;
    stat_irq[n]++;
    CPU saved = *c;
    uint32_t mark = trace_n;                 /* keep interrupt work out of the call trace */
    c->msr &= ~0x8000u;
    c->r[1] = (c->r[1] - 0x200) & ~15u;
    w32(c, c->r[1], saved.r[1]);
    in_irq = 1;
    dispatch(c, A_OSDisableScheduler);
    if (n == 24) mmio[0x2030] |= 0x80;       /* VI: "display interrupt 0 happened" */
    c->r[3] = n;
    c->r[4] = r32(c, 0x800000d4);        /* the context that was interrupted */
    dispatch(c, handler);
    if (n == 24) mmio[0x2030] &= ~0x80;
    dispatch(c, A_OSEnableScheduler);
    in_irq = 0;
    dispatch(c, A___OSReschedule);           /* may run other threads before coming back here */
    *c = saved;
    trace_n = mark;
}

static void decrementer(CPU* c) {
    stat_alarms++;
    CPU saved = *c;
    c->msr &= ~0x8000u;
    c->r[1] = (c->r[1] - 0x200) & ~15u;
    w32(c, c->r[1], saved.r[1]);
    c->r[3] = 8;
    c->r[4] = r32(c, 0x800000d4);        /* the context that was interrupted */
    in_irq = 1;
    dispatch(c, A_DecrementerExceptionCallback);
    in_irq = 0;
    *c = saved;
}

static int realtime;
/* LOGOS=1: show the company logos before the opening, in any build.
   AUTOLOAD=1: the step that reads the memory card at the start runs as fast as it can, without picture or sound; what it
   asks (no card, no save on it) is answered in input.c.  If it does not finish, it is shown after all. */
int show_logos, hidden;
static uint64_t host_base, hidden_from;
void gx_drain(void);
static uint64_t host_ticks(void) {           /* 40.5 MHz, from zero */
    static struct timespec t0;
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    if (!t0.tv_sec) t0 = t;
    return host_base + (uint64_t)((t.tv_sec - t0.tv_sec) * 40500000.0 + (t.tv_nsec - t0.tv_nsec) * 0.0405);
}
void startup_hide(int on) {
    static int done;
    if (on && (done || !realtime || !getenv("AUTOLOAD"))) return;
    if (on == hidden) return;
    if (on) {
        hidden_from = timebase;
        realtime = 0;
        hidden = 1;
        return;
    }
    done = 1;
    gx_drain();                              /* the renderer has passed the last hidden frame */
#if defined _WIN32 || defined PLAT
    extern int window_up;                    /* no sound before there is a window */
    for (int i = 0; i < 3000 && !__atomic_load_n(&window_up, __ATOMIC_ACQUIRE); i++) plat_sleep_us(1000);
#endif
    hidden = 0;
    realtime = 1;
    uint64_t now = host_ticks();             /* the guest clock ran ahead: go on from there */
    if (timebase > now) host_base += timebase - now;
    printf("[host] memory card read in %.1f s of game time\n", (timebase - hidden_from) / 40500000.0);
}
/* The menu's Pause: the game stands still after a finished frame, and its clock with it.  A setting or screenshot that waits for a
   frame gets a few, `pause_steps` is the menu's "Next frame". */
int paused, pause_steps;
int gpu_waiting(void);
void read_launcher(void);
void pause_here(void) {
#if defined _WIN32 || defined PLAT
    static int run;
    if (!__atomic_load_n(&paused, __ATOMIC_RELAXED) || !realtime || hidden) { run = 0; return; }
    if (run > 0 && --run > 0) return;
    uint64_t before = host_ticks();
    while (__atomic_load_n(&paused, __ATOMIC_RELAXED)) {
        read_launcher();                     /* its settings, and Stop */
        if (__atomic_exchange_n(&pause_steps, 0, __ATOMIC_RELAXED)) { run = 1; break; }
        if (gpu_waiting()) { run = 4; break; }
        plat_sleep_us(5000);
    }
    host_base -= host_ticks() - before;
#endif
}
extern int real_drawing;
uint64_t real_clock(uint64_t* retrace) {     /* realdraw.c */
    if (retrace) *retrace = next_retrace - 675000;
    return host_ticks();
}
void gx_pump(void);
void gpu_events(void);
#define POLL_EVERY 64
#define TICKS_PER_POLL 2000                  /* guest time-base ticks (40.5 MHz) that pass per poll */
#define RETRACE_TICKS 675000                 /* 60 Hz */
/* The audio interface plays the buffer the game gave it and interrupts when it needs the next one. */
void audio_play(uint32_t addr);
static uint64_t next_audio, last_audio;
static void audio_poll(void) {
    uint32_t ctl = mmio[0x5036] << 8 | mmio[0x5037];
    if (!(ctl & 0x8000)) { next_audio = 0; return; }
    if (next_audio && timebase < next_audio) return;
    if (pending >> 5 & 1) return;            /* the game has not seen the last interrupt: its buffer is still the old one.  Wait, then
                                                catch up; playing it again was a click and lost a block (5 ms) of sound */
    uint64_t period = (ctl & 0x7fff) * 32ull * 40500000 / 128000;
    if (timebase - last_audio < period * 2 / 3) return;      /* catch up gently: all at once outruns the game's music decoder */
    last_audio = timebase;
    if (!next_audio || next_audio + 30 * period < timebase) next_audio = timebase;     /* 150 ms behind: give up */
    next_audio += period;
    audio_play(mmio[0x5030] << 24 | mmio[0x5031] << 16 | mmio[0x5032] << 8 | mmio[0x5033]);
    mmio[0x500b] |= 0x08;                    /* DSP control: audio DMA interrupt */
    raise_irq(5);
}
void guest_poll(CPU* c) {
    cpu_ptr = c;
    poll_count = POLL_EVERY;
    if (real_drawing) {                      /* realdraw.c: memory is not as the step left it.  Only the sound goes on, which looks at none of that */
        uint8_t was = float_gen;
        uint64_t now = host_ticks();
        if (now > timebase) timebase = now;
        aram_dma();
        audio_poll();
        float_gen = 0;
        for (int n = 5; n < 8 && !in_irq && (c->msr & 0x8000u); n++)
            if (pending >> n & 1 && !((r32(c, 0x800000c4) | r32(c, 0x800000c8)) & (0x80000000u >> n))) { pending &= ~(1u << n); deliver(c, n); break; }
        float_gen = was;
        return;
    }
    if (realtime) {                          /* playing: the guest clock follows the PC's */
        gx_pump();
        /* No guest thread is runnable: do not spin a CPU core.  But never nap inside an interrupt, which often comes while all
           threads wait: the memory card's checksums run there, and the sound buffer repeated (a buzz) until they were done. */
        int idle = !r32(c, 0x800000e4) && !in_irq && (c->msr & 0x8000u);
#if defined _WIN32 || defined PLAT
        if (idle) plat_sleep_us(300);
#else
        if (idle) usleep(300);
#endif
        uint64_t now = host_ticks();
        if (now > timebase) timebase = now;
        if (next_retrace + 4 * RETRACE_TICKS < timebase) next_retrace = timebase;   /* fell behind: do not race */
    } else {
        timebase += TICKS_PER_POLL;
        if (hidden && timebase - hidden_from > 40 * 40500000ull) startup_hide(0);
    }
    if (c->spr[22] != NO_DEC) {              /* the guest armed the decrementer (OSAlarm) */
        dec_due = timebase + (c->spr[22] & 0x7fffffffu);
        c->spr[22] = NO_DEC;
    }
    disc_poll();
    exi_select(0);
    exi_transfer(0);                         /* a DMA nobody is polling: the game waits for its interrupt */
    aram_dma();
    audio_poll();
    if (timebase >= next_retrace) {
        next_retrace = (realtime && next_retrace ? next_retrace : timebase) + RETRACE_TICKS;
        raise_irq(24);
    }
    if (!(c->msr & 0x8000u) || in_irq) return;
    if (dec_due && timebase >= dec_due) {
        dec_due = 0;
        decrementer(c);
        return;
    }
    uint32_t masked = r32(c, 0x800000c4) | r32(c, 0x800000c8);
    for (int n = 0; n < 32 && pending; n++)
        if ((pending >> n & 1) && !(masked & (0x80000000u >> n))) {
            pending &= ~(1u << n);
            deliver(c, n);
            return;                          /* one per poll */
        }
}

/* ---------------------------------------------------------------- disc drive (DI registers), served from a GameCube ISO or from the
   installed files: a list "GA+ disc 1", then per line: place on the disc, size, place in the file, file (library.py) */
static uint32_t di(int off) { return (uint32_t)mmio[off] << 24 | mmio[off + 1] << 16 | mmio[off + 2] << 8 | mmio[off + 3]; }
static void di_set(int off, uint32_t v) { for (int i = 0; i < 4; i++) mmio[off + i] = v >> (24 - 8 * i); }

typedef struct { uint64_t at; uint32_t size, from; FILE* f; } Piece;
static Piece* piece;                         /* in the order of their places */
static int pieces;

static int disc_read(uint8_t* to, uint64_t off, uint32_t len) {
    if (!pieces) return disc && !fseek(disc, (long)off, SEEK_SET) && fread(to, 1, len, disc) == len;
    memset(to, 0, len);                      /* between two files there is nothing */
    int lo = 0, hi = pieces;                 /* the first that ends after `off` */
    while (lo < hi) { int m = (lo + hi) / 2; if (piece[m].at + piece[m].size > off) hi = m; else lo = m + 1; }
    for (int i = lo; i < pieces && piece[i].at < off + len; i++) {
        Piece* p = &piece[i];
        uint64_t a = off > p->at ? off : p->at, b = off + len < p->at + p->size ? off + len : p->at + p->size;
        if (a >= b) continue;
        if (fseek(p->f, (long)(a - p->at + p->from), SEEK_SET) || fread(to + (a - off), 1, b - a, p->f) != b - a) return 0;
    }
    return 1;
}

static void disc_list(void) {
    char line[512], name[400];
    unsigned long long at;
    static struct { char name[400]; FILE* f; } open_files[64];       /* many pieces lie in the same few files */
    int room = 0;
    rewind(disc);
    if (!fgets(line, sizeof line, disc) || strncmp(line, "GA+ disc 1", 10)) return;      /* an ordinary image */
    while (fgets(line, sizeof line, disc)) {
        Piece p = {0};
        int k = 0, ok = sscanf(line, "%llu %u %u %399[^\r\n]", &at, &p.size, &p.from, name) == 4 && (!pieces || at >= piece[pieces - 1].at + piece[pieces - 1].size);
        while (ok && k < 64 && open_files[k].f && strcmp(open_files[k].name, name)) k++;
        if (ok && k < 64 && !open_files[k].f) { strcpy(open_files[k].name, name); open_files[k].f = fopen(name, "rb"); }
        if (pieces == room) piece = realloc(piece, (room = room * 2 + 64) * sizeof *piece);
        if (!ok || !piece || k == 64 || !(p.f = open_files[k].f)) {
            printf("STOPPED: an installed game file is missing: %s", line);
            exit(2);
        }
        p.at = at;
        piece[pieces++] = p;
    }
}

/* Reads happen on a thread of their own while playing: a drive that takes its time would hold up the game, and with it the sound. */
static struct { uint8_t* to; uint64_t off; uint32_t len; int state, ok; } job;       /* state: 0 none, 1 reading, 2 finished */
static pthread_mutex_t job_mu = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t job_new = PTHREAD_COND_INITIALIZER;
static void* disc_reader(void* unused) {
    (void)unused;
    pthread_mutex_lock(&job_mu);
    for (;;) {
        while (job.state != 1) pthread_cond_wait(&job_new, &job_mu);
        pthread_mutex_unlock(&job_mu);
        int ok = disc_read(job.to, job.off, job.len);
        pthread_mutex_lock(&job_mu);
        job.ok = ok;
        job.state = 2;
    }
    return 0;
}
/* 1 read, 0 failed, -1 not finished yet */
static int disc_fetch(uint8_t* to, uint64_t off, uint32_t len) {
    static int thread;
    if (!thread) {
        pthread_t t;
        thread = realtime && !pthread_create(&t, 0, disc_reader, 0) ? 1 : realtime ? 2 : 0;
    }
    pthread_mutex_lock(&job_mu);
    int state = job.state, ok = job.ok;
    if (state == 2) job.state = 0;
    else if (!state && thread == 1 && realtime) {
        job.to = to, job.off = off, job.len = len, job.state = 1;
        pthread_cond_signal(&job_new);
        state = 1;
    }
    pthread_mutex_unlock(&job_mu);
    return state == 2 ? ok : state ? -1 : disc_read(to, off, len);
}

static void disc_poll(void) {
    if (!(di(0x601c) & 1)) return;           /* no transfer started */
    uint32_t cmd = di(0x6008), dst = di(0x6014) & 0x03ffffff, len = di(0x6018);
    if (cmd >> 24 == 0xa8) {                 /* read */
        uint64_t off = (uint64_t)di(0x600c) << 2;
        len = di(0x6010);
        int got = dst + len > RAM_SIZE ? 0 : disc_fetch(ram + dst, off, len);
        if (got < 0) return;                 /* still reading */
        if (!got)
            trap(cpu_ptr, (uint32_t)off, "disc read failed");
        if (getenv("DISCLOG")) printf("[disc] frame %lu: %u bytes at %#llx\n", stat_frames, len, (unsigned long long)off);
        stat_reads++;
        stat_read_bytes += len;
    } else if (cmd >> 24 == 0x12) {          /* drive inquiry */
        if (dst + len <= RAM_SIZE) memset(ram + dst, 0, len);
    }
    di_set(0x6020, 0);                       /* immediate result: no error */
    di_set(0x6018, 0);
    di_set(0x601c, di(0x601c) & ~1u);
    di_set(0x6000, (di(0x6000) & 0x2a) | 0x10);   /* transfer complete */
    raise_irq(21);
}

/* what the console's apploader does: disc ID and file table into memory */
void disc_open(const char* path) {
    disc = fopen(path, "rb");
    uint8_t h[0x440];
    if (disc) disc_list();
    if (!disc || !disc_read(h, 0, sizeof h)) { puts("cannot read the disc image"); exit(2); }
    memcpy(ram, h, 0x20);
    uint32_t off = (uint32_t)h[0x424] << 24 | h[0x425] << 16 | h[0x426] << 8 | h[0x427];
    uint32_t size = (uint32_t)h[0x428] << 24 | h[0x429] << 16 | h[0x42a] << 8 | h[0x42b];
    uint32_t at = (0x81700000u - size) & ~31u;
    if (size > 0x100000 || !disc_read(ram + (at & 0x3fffffff), off, size)) { puts("bad file table"); exit(2); }
    w32(cpu_ptr, 0x80000034, at);
    w32(cpu_ptr, 0x80000038, at);
    w32(cpu_ptr, 0x8000003c, size);
}

void runtime_init(CPU* c) {
    cpu_ptr = c;
    c->spr[22] = NO_DEC;
#if defined _WIN32 || defined PLAT
    fib[0].host = plat_fiber_main();
#endif
    realtime = getenv("PLAY") != 0;
    show_logos = getenv("LOGOS") ? atoi(getenv("LOGOS")) : 0;
}

/* ---------------------------------------------------------------- audio processor: replies here, mixing in audio.c */
int dsp_mail_waiting;
static void dsp_reply(uint32_t mail) {
    for (int i = 0; i < 4; i++) mmio[0x5004 + i] = mail >> (24 - 8 * i);
    dsp_mail_waiting = 1;
    raise_irq(7);
}
void dsp_run(uint32_t list);
void orig_fn_8024F444(CPU*);                 /* MusyX salStartDsp(command list) */
void hle_fn_8024F444(CPU* c) {
    orig_fn_8024F444(c);                     /* builds the list and mails it */
    dsp_run(r32(c, 0x803f8d10));             /* dspCmdList */
    dsp_reply(0xdcd10001u);                  /* "resumed": this frame is done */
}
void orig_DSPAddTask(CPU*);
void hle_DSPAddTask(CPU* c) {
    orig_DSPAddTask(c);
    dsp_reply(0xdcd10000u);                  /* "task started" */
}

/* ---------------------------------------------------------------- the 16 MB audio memory (ARAM) and its DMA */
uint8_t aram[16 << 20];
unsigned long stat_aram;
void aram_dma(void) {
    uint32_t cnt = di(0x5028), len = cnt & 0x03ffffff;
    if (!len) return;
    uint32_t mem = di(0x5020) & 0x03ffffff, ar = di(0x5024) & 0x03ffffff;
    if (mem + len <= RAM_SIZE && ar + len <= sizeof aram) {
        if (cnt >> 31) memcpy(ram + mem, aram + ar, len);
        else memcpy(aram + ar, ram + mem, len);
    } else if (cnt >> 31 && mem + len <= RAM_SIZE)
        memset(ram + mem, 0, len);            /* beyond 16 MB: no expansion memory there */
    di_set(0x5028, 0);
    stat_aram++;
    raise_irq(6);
}

/* where every guest thread is waiting, from the guest's own stack frames */
void dump_threads(void) {
    CPU* c = cpu_ptr;
    for (int i = 0; i < nfib; i++) {
        if (fib[i].dead || !fib[i].ctx) continue;
        uint32_t sp = i == cur ? c->r[1] : fib[i].saved.r[1];
        printf("  thread %d%s, stack of return addresses:", i, i == cur ? " (running)" : "");
        for (int d = 0; d < 16; d++) {
            if ((sp & 0x3fffffff) >= RAM_SIZE - 8 || !sp) break;
            sp = r32(c, sp);
            if (!sp || (sp & 0x3fffffff) >= RAM_SIZE - 8) break;
            printf(" %08X", r32(c, sp + 4));
        }
        printf("\n");
    }
}
