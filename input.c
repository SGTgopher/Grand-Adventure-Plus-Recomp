/* Controller 1, replacing the SDK's PADRead. Sources: the window's keyboard (gpu.c), lines on stdin from the launcher
   ("P buttons stickx sticky cx cy ltrig rtrig" for controller 1, "C port ..." or "C port -" (unplugged) for ports 1-3,
   "S ..." settings (gpu.c), "Q" to quit) and, for tests, PAD_SCRIPT="300:100,360:0" (frame:hex buttons).  Rumble goes back as "[rumble] port cmd".
   PADLOG=1 prints what the game is given, when it changes. */
#include <unistd.h>
#if defined _WIN32 || defined PLAT
#include "plat.h"
#else
#include <fcntl.h>
#endif
#include "out/funcs.h"
#include "input.h"
extern unsigned long stat_frames;
PadState pad_keys, pad_host;
PadState others[3];                         /* ports 2-4 */
int plugged[3];

void read_launcher(void) {
    static char buf[512];
    static int n;
#if !defined _WIN32 && !defined PLAT
    static int set;
    if (!set) { set = 1; fcntl(0, F_SETFL, fcntl(0, F_GETFL) | O_NONBLOCK); }
#endif
    for (;;) {
#if defined _WIN32 || defined PLAT
        int got = plat_stdin(buf + n, sizeof buf - 1 - n);
#else
        int got = read(0, buf + n, sizeof buf - 1 - n);
#endif
        if (got <= 0) return;
        n += got;
        buf[n] = 0;
        char* nl;
        while ((nl = strchr(buf, '\n'))) {
            *nl = 0;
            if (buf[0] == 'Q') { fflush(stdout); _exit(0); }   /* other threads are drawing: no tidy-up */
            if (buf[0] == 'S') { void gpu_settings(const char*); gpu_settings(buf + 1); }
            unsigned b; int v[6];
            if (sscanf(buf, "P %x %d %d %d %d %d %d", &b, v, v + 1, v + 2, v + 3, v + 4, v + 5) == 7)
                pad_host = (PadState){b, v[0], v[1], v[2], v[3], v[4], v[5]};
            int port;
            char word[4];
            if (sscanf(buf, "C %d %x %d %d %d %d %d %d", &port, &b, v, v + 1, v + 2, v + 3, v + 4, v + 5) == 8 && port >= 1 && port <= 3) {
                others[port - 1] = (PadState){b, v[0], v[1], v[2], v[3], v[4], v[5]};
                plugged[port - 1] = 1;
            } else if (sscanf(buf, "C %d %1s", &port, word) == 2 && *word == '-' && port >= 1 && port <= 3)
                plugged[port - 1] = 0;
            n -= nl + 1 - buf;
            memmove(buf, nl + 1, n + 1);
        }
        if (n == sizeof buf - 1) n = 0;
    }
}

static unsigned scripted(void) {
    const char* s = getenv("PAD_SCRIPT");
    unsigned b = 0;
    while (s) {
        unsigned long frame; unsigned v;
        if (sscanf(s, "%lu:%x", &frame, &v) != 2 || frame > stat_frames) break;
        b = v;
        s = strchr(s, ',');
        if (s) s++;
    }
    return b;
}

void hle_PADRead(CPU* c) {
    if (getenv("PLAY")) read_launcher();
    uint32_t p = c->r[3];
    PadState k = pad_keys, h = pad_host;
    if (hidden) {                               /* starting up unseen (runtime.c): "Cancel load?" is answered with Yes */
        static unsigned n;
        unsigned at = n++ % 60;
        k = (PadState){at < 4 ? 0x0001 : at >= 30 && at < 34 ? 0x0100 : 0};
        h = (PadState){0};
    }
    w16(c, p, k.buttons | h.buttons | scripted());
    int8_t axis[4] = {k.sx ? k.sx : h.sx, k.sy ? k.sy : h.sy, k.cx ? k.cx : h.cx, k.cy ? k.cy : h.cy};
    for (int i = 0; i < 4; i++) w8(c, p + 2 + i, (uint8_t)axis[i]);
    w8(c, p + 6, k.lt > h.lt ? k.lt : h.lt);
    w8(c, p + 7, k.rt > h.rt ? k.rt : h.rt);
    w16(c, p + 8, 0);
    w16(c, p + 10, 0);                          /* err 0: controller connected */
    for (int port = 1; port < 4; port++) {
        uint32_t q = p + 12 * port;
        PadState o = plugged[port - 1] ? others[port - 1] : (PadState){0};
        w16(c, q, o.buttons);
        w8(c, q + 2, (uint8_t)o.sx), w8(c, q + 3, (uint8_t)o.sy), w8(c, q + 4, (uint8_t)o.cx), w8(c, q + 5, (uint8_t)o.cy);
        w8(c, q + 6, o.lt), w8(c, q + 7, o.rt);
        w16(c, q + 8, 0);
        w16(c, q + 10, plugged[port - 1] ? 0 : 0xff00);       /* err -1: nothing plugged in */
    }
    if (getenv("PADLOG")) {
        static uint8_t last[48];
        uint8_t now[48];
        for (int i = 0; i < 48; i++) now[i] = r8(c, p + i);
        if (memcmp(now, last, 48)) {
            memcpy(last, now, 48);
            printf("[pad]");
            for (int i = 0; i < 4; i++)
                printf(" %d: %04x stick %d,%d trig %d,%d err %d |", i + 1, r16(c, p + 12 * i), (int8_t)now[12 * i + 2],
                       (int8_t)now[12 * i + 3], now[12 * i + 6], now[12 * i + 7], (int8_t)now[12 * i + 10]);
            printf("\n");
        }
    }
    c->r[3] = 0;
}

void hle_PADControlMotor(CPU* c) {           /* port, command: 0 stop, 1 rumble, 2 stop hard */
    static int motor[4];
    uint32_t port = c->r[3];
    int on = c->r[4] == 1;
    if (port < 4 && motor[port] != on && getenv("PLAY")) {
        motor[port] = on;
#ifdef PLAT
        plat_rumble(port, on);
#else
        printf("[rumble] %u %d\n", port, on);
#endif
    }
}
