/* Linux stand-in for plat_mac.m, only to test the shared parts: an OpenGL 4.1 core window through GLX, sound taken at the right pace
   and thrown away.  X11 and GLX declarations are written out because WSL has no headers. */
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include "plat.h"
#include "plat_posix.h"
typedef struct _XDisplay Display;
typedef unsigned long XID;
typedef struct { void* visual; unsigned long visualid; int screen, depth, class_; unsigned long rm, gm, bm; int cmap, bits; } XVisualInfo;
typedef struct { unsigned long bgp, bg, bdp, bd; int bit, wing, bs; unsigned long planes, pixel; int under; long mask, dont; int over; XID cmap, cursor; } Attrs;
typedef union { int type; long pad[24]; } XEvent;
Display* XOpenDisplay(const char*); int XInitThreads(void); int XDefaultScreen(Display*); XID XRootWindow(Display*, int);
XID XCreateColormap(Display*, XID, void*, int); int XMapWindow(Display*, XID); int XPending(Display*); int XNextEvent(Display*, XEvent*);
XID XCreateWindow(Display*, XID, int, int, unsigned, unsigned, unsigned, int, unsigned, void*, unsigned long, Attrs*); int XSync(Display*, int); int XResizeWindow(Display*, XID, unsigned, unsigned);
void** glXChooseFBConfig(Display*, int, const int*, int*); XVisualInfo* glXGetVisualFromFBConfig(Display*, void*);
int glXMakeCurrent(Display*, XID, void*); void glXSwapBuffers(Display*, XID); void (*glXGetProcAddress(const unsigned char*))(void);
static Display* dpy; static XID win; static void *ctx[3];

void* plat_window(int w, int h, int full, const char* title, int gl) {
    XInitThreads();
    dpy = XOpenDisplay(0);
    if (!dpy) { puts("STOPPED: no display"); exit(1); }
    int scr = XDefaultScreen(dpy), n = 0, want[] = {0x8010, 1, 0x8011, 1, 5, 1, 8, 8, 9, 8, 10, 8, 0};
    void** cfg = glXChooseFBConfig(dpy, scr, want, &n);
    if (!n) { puts("STOPPED: no fbconfig"); exit(1); }
    XVisualInfo* vi = glXGetVisualFromFBConfig(dpy, cfg[0]);
    Attrs a = {0};
    a.cmap = XCreateColormap(dpy, XRootWindow(dpy, scr), vi->visual, 0);
    win = XCreateWindow(dpy, XRootWindow(dpy, scr), 0, 0, w, h, 0, vi->depth, 1, vi->visual, 1 << 13 | 1 << 3, &a);
    if (!getenv("UNSEEN")) XMapWindow(dpy, win);     /* UNSEEN: a test that stays off the screen */
    XSync(dpy, 0);
    void* (*make)(Display*, void*, void*, int, const int*) = (void*)glXGetProcAddress((const unsigned char*)"glXCreateContextAttribsARB");
    int core[] = {0x2091, 4, 0x2092, 1, 0x9126, 1, 0x2094, 2 /* forward compatible: as strict as a Mac */, 0};
    for (int i = 0; i < 3; i++) if (!(ctx[i] = make(dpy, cfg[0], ctx[0], 1, core))) { puts("STOPPED: no 4.1 core context"); exit(1); }
    glXMakeCurrent(dpy, win, ctx[0]);
    return 0;
}
static unsigned (*gl_error)(void);
void plat_events(void) {
    if (!gl_error) gl_error = (void*)glXGetProcAddress((const unsigned char*)"glGetError");
    static int told;
    for (unsigned e; (e = gl_error()) && told < 20; told++) printf("[test] GL error %#x in the renderer\n", e);
    while (XPending(dpy)) { XEvent e; XNextEvent(dpy, &e); }
}
void plat_present_current(void) { glXMakeCurrent(dpy, win, ctx[1]); }
void plat_drawing_current(void) { glXMakeCurrent(dpy, win, ctx[2]); }
void plat_swap(void) {
    static int told;
    for (unsigned e; gl_error && (e = gl_error()) && told < 20; told++) printf("[test] GL error %#x in the presenter\n", e);
    glXSwapBuffers(dpy, win);
}
void plat_swap_interval(int n) {}
int plat_refresh_rate(void) { return getenv("HZ") ? atoi(getenv("HZ")) : 60; }
void plat_resize(int w, int h, int full) { XResizeWindow(dpy, win, w, h); XSync(dpy, 0); plat_resized(w, h); }
void plat_screen(int* w, int* h) { *w = 1440, *h = 900; }
void plat_rumble(int port, int on) { printf("[rumble] %d %d\n", port, on); }

#include "sound_store.h"
static void* card(void* unused) {                  /* 10 ms at a time, like the Mac's */
    char b[1280];
    struct timespec t0, t;
    clock_gettime(CLOCK_MONOTONIC, &t0);
    for (int i = 1;; i++) {                        /* by the clock, so that late wake-ups do not add up */
        clock_gettime(CLOCK_MONOTONIC, &t);
        long left = i * 10000L - ((t.tv_sec - t0.tv_sec) * 1000000L + (t.tv_nsec - t0.tv_nsec) / 1000);
        if (left > 0) plat_sleep_us(left);
        store_take((short*)b, sizeof b / 4, 1);
    }
    return 0;
}
int plat_sound_open(int silent) { pthread_t t; return !pthread_create(&t, 0, card, 0); }
void plat_sound(const short* p, int n) { store_put(p, n); }
void plat_urgent(void) {}
void plat_shot(const char* name, int w, int h, const unsigned char* rgb) {}
int main(int argc, char** argv) {
    start_game(argc, argv);
    for (;;) pause();
}
