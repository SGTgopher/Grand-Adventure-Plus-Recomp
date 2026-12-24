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
void plat_sleep_us(int us);                        /* accurate below a millisecond, unlike Sleep */

/* the game window; all of these belong to the renderer thread, except where said */
void plat_window(int w, int h, int full, const char* title);   /* also makes the renderer's GL context current */
void plat_events(void);
void plat_present_current(void);                   /* presenter thread: take its GL context */
void plat_drawing_current(void);                   /* second drawing thread: takes a context sharing textures */
void plat_swap(void);                              /* presenter thread */
void plat_swap_interval(int n);                    /* presenter thread */
int plat_refresh_rate(void);
/* supplied by gpu.c */
void plat_key(unsigned long x11_keysym, int down);
void plat_focus_lost(void);
void plat_resized(int w, int h);
