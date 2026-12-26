/* Sound: the audio processor's job (the MusyX DSP program) done on the PC, plus the output "speaker".
 * Layouts follow the public MusyX decompilation (github.com/AxioDL/musyx: dspvoice.h, hw_dspctrl.c).
 * Each 5 ms the game hands over a command list; every playing voice is decoded from audio memory, mixed into
 * one stereo buffer and written where the list's OUTPUT command says.  No reverb/chorus, ITD or filter yet.
 * AUDIO=2 (Windows): played by the program itself (plat_sound).  AUDIO=1: the played samples (32 kHz, 16-bit stereo) go to file 3 (run.sh: stderr) for the
 * launcher.  WAV=file: also to a file. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <fcntl.h>

#include "ppc.h"
#if defined _WIN32 || defined PLAT
#include "plat.h"
#endif

#define FRAME 160                        /* samples in 5 ms at 32 kHz */
extern uint8_t aram[16 << 20];
int volume = 100;                                /* per cent, the menu's and the launcher's */
unsigned long stat_dsp, stat_voices, stat_voice_ends, stat_audio_peak;

static uint8_t* at(uint32_t a) { return ram + (a & 0x01ffffff); }
static uint32_t g16(uint32_t a) { uint8_t* p = at(a); return p[0] << 8 | p[1]; }
static uint32_t g32(uint32_t a) { return g16(a) << 16 | g16(a + 2); }
static void p16(uint32_t a, uint32_t v) { uint8_t* p = at(a); p[0] = v >> 8; p[1] = v; }

static int clamp16(int v) { return v > 32767 ? 32767 : v < -32768 ? -32768 : v; }

/* The accelerator: the next decoded sample of a voice, or 0 once it has stopped. */
typedef struct { uint32_t pb, addr, end, loop; int fmt, ps, yn1, yn2, stopped; } Src;
static int next_sample(Src* s) {
    if (s->stopped) return 0;
    int v = 0;
    if (s->fmt == 0) {                               /* ADPCM, addresses in half-bytes, 16 to a frame */
        if (!(s->addr & 15)) { s->ps = aram[(s->addr >> 1) & 0xffffff]; s->addr += 2; }
        int b = aram[(s->addr >> 1) & 0xffffff], n = s->addr & 1 ? b & 15 : b >> 4;
        if (n > 7) n -= 16;
        int c = (s->ps >> 4) & 7;
        int c1 = (int16_t)g16(s->pb + 0x7e + 4 * c), c2 = (int16_t)g16(s->pb + 0x7e + 4 * c + 2);
        v = clamp16((((n * (1 << (s->ps & 15))) << 11) + 1024 + c1 * s->yn1 + c2 * s->yn2) >> 11);
    } else if (s->fmt == 0xa) {                      /* 16-bit, addresses in samples */
        uint32_t a = (s->addr << 1) & 0xfffffe;
        v = (int16_t)(aram[a] << 8 | aram[a + 1]);
    } else                                           /* 8-bit */
        v = (int8_t)aram[s->addr & 0xffffff] << 8;
    s->yn2 = s->yn1;
    s->yn1 = v;
    if (s->addr == s->end) {
        if (g16(s->pb + 0x6e)) {                     /* loops */
            s->addr = s->loop;
            if (s->fmt == 0) {
                s->ps = g16(s->pb + 0xb4);
                if (!g16(s->pb + 0x10)) { s->yn1 = (int16_t)g16(s->pb + 0xb6); s->yn2 = (int16_t)g16(s->pb + 0xb8); }
            }
        } else {
            s->stopped = 1;
            stat_voice_ends++;
        }
    } else
        s->addr++;
    return v;
}

/* The menu sounds of the unseen start (its "Cancel load?" is answered in input.c) would ring on into the opening: a voice that
   plays then stays silent until it ends.  Not the looping ones: those are streams, which the game keeps and fills later. */
static int silenced(uint32_t pb) {
    static struct { uint32_t pb; unsigned long seen; } v[64];
    static int n;
    if (!hidden && !n) return 0;
    int i = 0;
    while (i < n && v[i].pb != pb) i++;
    if (hidden) {
        if (g16(pb + 0x6e)) return 0;
        if (i == n) { if (n == 64) return 0; n++; }
        v[i].pb = pb, v[i].seen = stat_dsp;
        return 1;
    }
    if (i == n) return 0;
    if (stat_dsp - v[i].seen <= 1 && g16(pb + 0x0e) == 1) { v[i].seen = stat_dsp; return 1; }
    v[i] = v[--n];                                   /* it had ended: this is a new sound */
    return 0;
}

static void voice(uint32_t pb, int32_t* mix) {
    Src s = { pb };
    int quiet = silenced(pb);
    uint32_t update = g32(pb + 0x4e);                /* list of (word offset, value), per millisecond */
    for (int ms = 0; ms < 5; ms++) {
        for (int n = g16(pb + 0x44 + 2 * ms); n > 0; n--, update += 4) p16(pb + 2 * g16(update), g16(update + 2));
        if (g16(pb + 0x0e) != 1) continue;           /* not playing */
        s.fmt = g16(pb + 0x70);
        s.loop = g32(pb + 0x72), s.end = g32(pb + 0x76), s.addr = g32(pb + 0x7a);
        s.ps = g16(pb + 0xa0), s.yn1 = (int16_t)g16(pb + 0xa2), s.yn2 = (int16_t)g16(pb + 0xa4);
        s.stopped = 0;
        uint32_t ratio = g32(pb + 0xa6), frac = g16(pb + 0xaa);
        int h0 = (int16_t)g16(pb + 0xb0), h1 = (int16_t)g16(pb + 0xb2);          /* last two decoded samples */
        int ve = (int16_t)g16(pb + 0x64) & 0xffff, dve = (int16_t)g16(pb + 0x66);
        int vl = g16(pb + 0x12), dl = (int16_t)g16(pb + 0x14), vr = g16(pb + 0x16), dr = (int16_t)g16(pb + 0x18);
        stat_voices++;
        for (int i = ms * 32; i < ms * 32 + 32; i++) {
            frac += ratio;
            for (; frac >= 0x10000; frac -= 0x10000) h0 = h1, h1 = next_sample(&s);
            int x = h0 + (int)(((int64_t)(h1 - h0) * frac) >> 16);
            x = (int)(((int64_t)x * ve) >> 15);
            if (quiet) x = 0;
            mix[2 * i] += (int)(((int64_t)x * vl) >> 15);
            mix[2 * i + 1] += (int)(((int64_t)x * vr) >> 15);
            ve += dve, vl += dl, vr += dr;
            ve = ve < 0 ? 0 : ve > 0xffff ? 0xffff : ve;
            vl &= 0xffff, vr &= 0xffff;
        }
        p16(pb + 0x64, ve); p16(pb + 0x12, vl); p16(pb + 0x16, vr);
        p16(pb + 0x7a, s.addr >> 16); p16(pb + 0x7c, s.addr);
        p16(pb + 0xa0, s.ps); p16(pb + 0xa2, s.yn1); p16(pb + 0xa4, s.yn2);
        p16(pb + 0xaa, frac); p16(pb + 0xb0, h0); p16(pb + 0xb2, h1);
        if (s.stopped) p16(pb + 0x0e, 0);
    }
}

void dsp_run(uint32_t p) {
    int32_t mix[2 * FRAME] = { 0 };
    uint32_t head = 0;
    if (!(++stat_dsp % 1000) && getenv("SNDLOG"))
        printf("[snd] frames %lu, list %08x (first op %u), voice-ms %lu, ended %lu, peak %lu\n",
               stat_dsp, p, g16(p), stat_voices, stat_voice_ends, stat_audio_peak);
    for (int guard = 0; guard < 2000; guard++) {
        int op = g16(p);
        switch (op) {
        case 0: case 6: case 9: case 17: p += 6; break;
        case 1: p += 12; break;
        case 2: head = g32(p + 2); p += 6; break;
        case 3:
            for (uint32_t pb = head, n = 0; pb && n < 128; pb = g32(pb), n++) voice(pb, mix);
            p += 2; break;
        case 4: case 5: case 16: case 18: p += 10; break;
        case 13: p = g32(p + 2); break;              /* continued elsewhere */
        case 14: {
            uint32_t out = g32(p + 6);
            for (int i = 0; i < FRAME; i++) {        /* the console's order is right, left */
                p16(out + 4 * i, clamp16(mix[2 * i + 1]));
                p16(out + 4 * i + 2, clamp16(mix[2 * i]));
            }
            p += 10; break;
        }
        case 15: return;
        default: {
            static int told;
            if (!told++) printf("[host] sound: unknown DSP command %d\n", op);
            return;
        }
        }
    }
}

/* One 5 ms block leaving the console's audio interface (guest address of 640 bytes). */
void audio_play(uint32_t addr) {
    static int fd = -1, started, own;
    static FILE* wav;
    if (!started++) {
        if (getenv("AUDIO")) {
#if defined _WIN32 || defined PLAT
#ifndef PLAT
            if (atoi(getenv("AUDIO")) == 1) fd = 2;  /* tests: whoever started this reads the sound from here */
            else
#endif
            {
                plat_urgent();
                own = plat_sound_open(getenv("SILENT") != 0);
                if (!own) printf("[sound] there is no sound output to play on\n");
            }
#else
            fd = 3;                                  /* run.sh puts the sound pipe there */
            fcntl(fd, F_SETFL, O_NONBLOCK);          /* never stall the game on the speaker */
#endif
        }
        if (getenv("WAV")) wav = fopen(getenv("WAV"), "wb");
    }
    int16_t out[2 * FRAME];
    for (int i = 0; i < FRAME; i++) {
        out[2 * i] = g16(addr + 4 * i + 2);
        out[2 * i + 1] = g16(addr + 4 * i);
        unsigned long a = abs(out[2 * i]);
        if (a > stat_audio_peak) stat_audio_peak = a;
    }
    if (hidden) return;
    if (wav) fwrite(out, sizeof out, 1, wav);
    if (volume < 100) for (int i = 0; i < 2 * FRAME; i++) out[i] = out[i] * volume / 100;
#if defined _WIN32 || defined PLAT
    if (own) plat_sound(out, FRAME);
#endif
    if (fd >= 0 && write(fd, out, sizeof out) < 0) { }
}
