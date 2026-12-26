/* The graphics FIFO port: everything the game writes to it ends up here.
   With the window open (PLAY=1) gpu.c draws it as it arrives. With GX_FRAMES=10,300 the whole stream plus RAM is saved
   into frames/ at those frames for render.py, and the run ends after the last one. */
#include <pthread.h>
#include <signal.h>
#include "out/funcs.h"
#define FIFO_MAX (256u << 20)
extern int gpu_on;
size_t gpu_run(const uint8_t* p, size_t n);
void gpu_later(void);
extern size_t gpu_need;                      /* bytes the next command still needs */
static uint8_t* fifo;
static size_t len, done;
static const char* next;
static int started;

/* ---------------------------------------------------------------- the renderer's own thread
   The game hands over the stream in small chunks and carries on; like the console, it only waits at GXDrawDone for
   the drawing to be finished.  Putting the picture on screen is a third thread (gpu.c). */
#define CHUNK (8u << 10)
#define SLOTS 1024
void gpu_init(void);
void gpu_events(void);
static uint8_t slot[SLOTS][CHUNK];
static uint32_t slot_len[SLOTS], fill;
static unsigned head, tail;                  /* chunks handed over / finished */
static int threaded, ready;
static pthread_mutex_t mu = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t more = PTHREAD_COND_INITIALIZER, moved = PTHREAD_COND_INITIALIZER;

static void* render(void* unused) {
    (void)unused;
    static uint8_t* acc;
    size_t have = 0, at = 0;
#if !defined _WIN32 && !defined PLAT
    sigset_t block;                          /* timers belong to the game thread */
    sigemptyset(&block);
    sigaddset(&block, SIGALRM);
    pthread_sigmask(SIG_BLOCK, &block, 0);
#endif
    acc = malloc(FIFO_MAX);
    if (!acc) exit(2);
#if defined _WIN32 || defined PLAT
    void plat_urgent(void);                  /* the game waits for this thread after every frame, and its sound with it */
    plat_urgent();
#endif
    gpu_init();
    pthread_mutex_lock(&mu);
    ready = 1;
    pthread_cond_broadcast(&moved);
    for (;;) {
        if (tail == head) {
            pthread_mutex_unlock(&mu);
            gpu_events();
            pthread_mutex_lock(&mu);
            if (tail == head) {
                struct timespec t;
                clock_gettime(CLOCK_REALTIME, &t);
                if ((t.tv_nsec += 4000000) >= 1000000000) t.tv_sec++, t.tv_nsec -= 1000000000;
                pthread_cond_timedwait(&more, &mu, &t);
            }
            continue;
        }
        unsigned k = tail % SLOTS;
        pthread_mutex_unlock(&mu);
        if (have + slot_len[k] > FIFO_MAX) { puts("STOPPED: graphics stream buffer full"); fflush(stdout); _exit(1); }
        memcpy(acc + have, slot[k], slot_len[k]);
        have += slot_len[k];
        at += gpu_run(acc + at, have - at);
        if (at == have) have = at = 0;
        else if (at > (1u << 20)) { memmove(acc, acc + at, have - at); have -= at; at = 0; }
        pthread_mutex_lock(&mu);
        tail++;
        pthread_cond_broadcast(&moved);
        pthread_mutex_unlock(&mu);
        gpu_later();                         /* the game goes on; now the frame it finished is drawn */
        pthread_mutex_lock(&mu);
    }
    return 0;
}

static void hand_over(void) {
    if (!fill) return;
    pthread_mutex_lock(&mu);
    slot_len[head % SLOTS] = fill;
    head++;
    pthread_cond_signal(&more);
    while (head - tail >= SLOTS) pthread_cond_wait(&moved, &mu);
    pthread_mutex_unlock(&mu);
    fill = 0;
}

void gx_drain(void) {                        /* wait until everything so far is drawn */
    if (!threaded) return;
    hand_over();
    pthread_mutex_lock(&mu);
    while (head != tail) pthread_cond_wait(&moved, &mu);
    pthread_mutex_unlock(&mu);
}

void gx_thread_start(void) {                 /* PLAY=1 */
    pthread_t t;
    threaded = 1;
    if (pthread_create(&t, 0, render, 0)) exit(2);
    pthread_mutex_lock(&mu);
    while (!ready) pthread_cond_wait(&moved, &mu);
    pthread_mutex_unlock(&mu);
}

static void start(void) {
    started = 1;
    next = getenv("GX_FRAMES");
    fifo = malloc(FIFO_MAX);
    if (!fifo) exit(2);
}

/* draw what has arrived; unless frames are being captured, forget it afterwards */
void gx_pump(void) {
    if (threaded) {                          /* keep the renderer fed while it has nothing else */
        if (fill && __atomic_load_n(&tail, __ATOMIC_RELAXED) == head) hand_over();
        return;
    }
    if (!gpu_on || len == done) return;
    done += gpu_run(fifo + done, len - done);
    if (!next && done > (1u << 20)) {
        memmove(fifo, fifo + done, len - done);
        len -= done;
        done = 0;
    }
}

void gx_fifo(uint32_t v, int n) {
    if (threaded) {
        if (fill + 4 > CHUNK) hand_over();
        uint8_t* p = slot[head % SLOTS];
        while (n--) p[fill++] = v >> (8 * n);
        return;
    }
    if (!started) start();
    if (len + 4 > FIFO_MAX) {
        if (gpu_on) gx_pump();
        else if (!next) len = 0;                 /* nobody is looking: discard */
        if (len + 4 > FIFO_MAX) { puts("STOPPED: graphics stream buffer full"); exit(1); }
    }
    while (n--) fifo[len++] = v >> (8 * n);
    if (gpu_on && len - done >= gpu_need) gx_pump();   /* draw at once, while the data it points to is still there */
}

static void save(const char* kind, unsigned long frame, const void* p, size_t n) {
    char name[64];
    snprintf(name, sizeof name, "frames/%06lu.%s", frame, kind);
    FILE* f = fopen(name, "wb");
    if (!f || fwrite(p, 1, n, f) != n) { puts("cannot save the frame"); exit(2); }
    fclose(f);
}

void gx_frame(unsigned long frame) {
    if (!started) start();
    if (threaded) {                          /* GXDrawDone: wait until everything sent so far is drawn */
        hand_over();
        pthread_mutex_lock(&mu);
        while (tail != head) pthread_cond_wait(&moved, &mu);
        pthread_mutex_unlock(&mu);
        return;
    }
    gx_pump();
    if (!next || strtoul(next, 0, 10) != frame) return;
    save("fifo", frame, fifo, len);
    save("ram", frame, ram, RAM_SIZE);
    printf("[host] saved frame %lu (%zu bytes of drawing commands)\n", frame, len);
    next = strchr(next, ',');
    if (!next++) { fflush(stdout); exit(0); }
}
