/* The sound on its way from the game to the PC's or Mac's output; included by the one file that opens that (plat_win.c, plat_mac.m).
   The game thread puts its 5 ms blocks in, the output takes 10 ms pieces.  The clocks of the two never agree, and the game is a little early or late:
   so it is read a trace faster or slower (at most 0.4 %, between the samples, without a cut), which keeps about `goal` waiting.  When it does
   run out, the sound is faded, not cut, and from then on more is kept: where a machine has hitches of a tenth of a second (a fight that loads),
   the next one is not heard. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define STORE 32768                              /* samples of each side, about a second */
#define STORE_GOAL (32 * 45)                     /* 45 ms to begin with, */
#define STORE_MOST (32 * 145)                    /* this much at most */
static short store[STORE][2];
static int store_in, store_out;                  /* running numbers, the place is the lower bits */

static void store_put(const short* lr, int n) {
    if (store_in - __atomic_load_n(&store_out, __ATOMIC_ACQUIRE) > STORE - 2 * n) return;
    for (int i = 0; i < n; i++) memcpy(store[(store_in + i) & (STORE - 1)], lr + 2 * i, 4);
    __atomic_store_n(&store_in, store_in + n, __ATOMIC_RELEASE);
}
/* always fills n samples of each side */
static void store_take(short* to, int n, int silent) {
    static int goal = STORE_GOAL;
    static double at, level = STORE_GOAL, seconds;           /* at: between store_out and the next sample */
    static float gain;                           /* 0 while there is nothing to play, else 1; goes over in 5 ms */
    static int filling = 1, dry, skipped, recent;            /* recent: how loud it was lately */
    int have = __atomic_load_n(&store_in, __ATOMIC_ACQUIRE) - store_out, peak = 0;
    level += (have - level) / 50;                /* over about half a second */
    if (filling && have >= goal) filling = 0, level = have;
    if (have > goal + 32 * 200) {          /* far behind (the machine slept, or the game raced): on to the present */
        __atomic_store_n(&store_out, store_out + have - goal, __ATOMIC_RELEASE);
        have = goal, level = have, gain = 0, skipped++;
        printf("[sound] after %.1f s: too much waiting, some skipped (%d times now)\n", seconds, skipped);
    }
    double step = 1 + (level - goal) / goal * 0.004;
    step = step < 0.996 ? 0.996 : step > 1.004 ? 1.004 : step;
    int from = store_out;
    for (int k = 0; k < n; k++) {
        int left = __atomic_load_n(&store_in, __ATOMIC_ACQUIRE) - from;
        if (left < 200 && !filling) {            /* 6 ms to go: fade out */
            if (recent > 100 && !menu_get(SET_PAUSED)) {     /* silence is not missed */
                if (goal < STORE_MOST) goal += 32 * 25;
                printf("[sound] after %.1f s: ran out (%d times now); %d ms are kept waiting from now on\n", seconds, ++dry, goal / 32);
            }
            filling = 1;
        }
        float want = filling ? 0 : 1;
        gain += gain < want ? 1.0f / 160 : gain > want ? -1.0f / 160 : 0;
        gain = gain < 0 ? 0 : gain > 1 ? 1 : gain;
        float s[2] = {0, 0};
        if (gain > 0 && left >= 4) {
            double x = at;
            for (int c = 0; c < 2; c++) {        /* a curve through four samples */
                double a = store[from & (STORE - 1)][c], b = store[(from + 1) & (STORE - 1)][c], d = store[(from + 2) & (STORE - 1)][c], e = store[(from + 3) & (STORE - 1)][c];
                s[c] = (float)(b + 0.5 * x * (d - a + x * (2 * a - 5 * b + 4 * d - e + x * (3 * (b - d) + e - a))));
            }
            at += step;
            while (at >= 1) at -= 1, from++;
        }
        for (int c = 0; c < 2; c++) {
            float v = s[c] * gain;
            int o = (int)(v < 0 ? v - 0.5f : v + 0.5f);
            o = o > 32767 ? 32767 : o < -32768 ? -32768 : o;
            if (abs(o) > peak) peak = abs(o);
            to[2 * k + c] = silent ? 0 : o;
        }
    }
    __atomic_store_n(&store_out, from, __ATOMIC_RELEASE);
    recent = peak > recent ? peak : recent - recent / 8;
    seconds += n / 32000.0;
}
