/* What the native Windows build needs from Windows, kept apart so that <windows.h> never meets the lifted code.
   (The WSL build uses ucontext, X11 and GLX directly instead.) */
#include <stddef.h>
void plat_init(void);
void plat_on_crash(void (*report)(unsigned code, unsigned long long place));   /* place = address - start of the program */
void* plat_fiber_main(void);                       /* the running host stack, as a fiber */
void* plat_fiber_new(void (*fn)(int), int arg, size_t stack);
void plat_fiber_free(void* fiber);
void plat_fiber_switch(void* to);
int plat_stdin(char* buf, int max);                /* what has arrived on the launcher's pipe, without waiting */
int plat_sound_open(int silent);                   /* the PC's own output, 32 kHz stereo, on a thread of its own; 0 = there is none */
void plat_sound(const short* lr, int n);           /* n samples of each side; never waits */
void plat_urgent(void);                            /* this thread goes before ordinary ones: the game thread, which makes the sound */
void plat_sleep_us(int us);                        /* accurate below a millisecond, unlike Sleep */

/* the game window, which lives on a thread of its own; all of these belong to the renderer thread, except where said */
void* plat_window(int w, int h, int full, const char* title, int gl);   /* gl: also makes the renderer's GL context current; the window (HWND) */
void plat_events(void);
void plat_resize(int w, int h, int full);           /* the window's size or kind changes while playing */
void plat_screen(int* w, int* h);
void plat_present_current(void);                   /* presenter thread: take its GL context */
void plat_drawing_current(void);                   /* second drawing thread: takes a context sharing textures */
void plat_swap(void);                              /* presenter thread */
void plat_swap_interval(int n);                    /* presenter thread */
int plat_refresh_rate(void);
void plat_rumble(int port, int on);
void plat_shot(const char* name, int w, int h, const unsigned char* rgb);      /* Mac: writes name.png */
/* the menu's settings, supplied by gpu.c: what one is now, whether a value can be chosen, and choosing it (window thread) */
enum { SET_SCALE, SET_SHAPE, SET_SIZE, SET_FULL, SET_AA, SET_RATE, SET_COUNTER, SET_LOOK, SET_VOLUME, SET_PAUSED, SET_STEP, SET_SHOT };
#define RATE_NATIVE 4096                         /* SET_RATE: a cap, and with this the game draws the pictures itself */
int menu_get(int what);
int menu_can(int what, int value);
void menu_set(int what, int value);
/* supplied by gpu.c */
void plat_key(unsigned long x11_keysym, int down);
void plat_focus_lost(void);
void plat_resized(int w, int h);
