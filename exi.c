/* The expansion bus (EXI): a memory card in slot A and the small battery-backed SRAM with its clock.  The game's own
   SDK code drives both through the hardware registers, so nothing in the game is replaced.

   The card is a raw card image, the same layout as Dolphin's MemoryCardA.USA.raw, named by MEMCARD.  Without MEMCARD
   the slot is empty.  A missing file is made as a blank formatted card of 251 blocks. */
#include <time.h>
#include "out/funcs.h"
#include "runtime.h"

#define BLOCK 0x2000u
#define CARD_MAX (128u << 17)                /* 128 Mbit */

static uint8_t* card;
static uint32_t card_size;
static FILE* card_file;
static uint8_t sram[64];
static struct {
    int cs;                                  /* selected device bits, 0 = none */
    uint32_t n;                              /* bytes written in this command */
    uint8_t cmd[8];
    uint32_t addr;                           /* where the next data byte goes or comes from */
    int changed_lo, changed_hi;              /* card bytes to write back when the command ends */
} ch[3];
static int card_interrupt;                   /* the card may signal that a write or erase is done */

static void put16(uint8_t* p, uint32_t v) { p[0] = v >> 8; p[1] = v; }
static void checksum(const uint8_t* p, uint32_t len, uint8_t* out) {
    uint32_t a = 0, b = 0;
    for (uint32_t i = 0; i < len; i += 2) {
        uint32_t w = p[i] << 8 | p[i + 1];
        a = (a + w) & 0xffff;
        b = (b + (w ^ 0xffff)) & 0xffff;
    }
    put16(out, a == 0xffff ? 0 : a);
    put16(out + 2, b == 0xffff ? 0 : b);
}

static void format_card(void) {              /* header, directory twice, block table twice */
    memset(card, 0xff, card_size);
    memset(card, 0, 0x24);                   /* serial, format time, settings, device */
    put16(card + 0x22, card_size >> 17);     /* size in megabits */
    put16(card + 0x24, 0);                   /* Western text */
    put16(card + 0x1fa, 0);
    checksum(card, 0x1fc, card + 0x1fc);
    for (int k = 0; k < 2; k++) {
        uint8_t* d = card + (1 + k) * BLOCK;
        put16(d + 0x1ffa, k);
        checksum(d, 0x1ffc, d + 0x1ffc);
        uint8_t* t = card + (3 + k) * BLOCK;
        memset(t, 0, BLOCK);
        put16(t + 4, k);
        put16(t + 6, card_size / BLOCK - 5);
        put16(t + 8, 4);
        checksum(t + 4, BLOCK - 4, t);
    }
}

/* The console remembers each card's identity in SRAM and checks the card against it: derive it from the card itself. */
static void sram_from_card(void) {
    uint64_t r = 0;
    for (int i = 0; i < 8; i++) r = r << 8 | card[0x0c + i];
    uint8_t sum = 0;
    for (int i = 0; i < 12; i++) {
        r = (r * 0x41c64e6dull + 0x3039) >> 16;
        sum += sram[0x14 + i] = card[i] - (uint8_t)r;
        r = ((r * 0x41c64e6dull + 0x3039) >> 16) & 0x7fff;
    }
    sram[0x3a] = sum ^ 0xff;
}

void exi_init(const char* path) {
    sram[0x13] = 0x04;                        /* console settings: stereo sound */
    if (!path || !*path) return;
    card = malloc(CARD_MAX);
    card_file = fopen(path, "r+b");
    if (card_file) {
        card_size = fread(card, 1, CARD_MAX, card_file);
        if (card_size < 64 * BLOCK || card_size % (64 * BLOCK)) {
            printf("[host] memory card: %s is not a card image; the slot is left empty\n", path);
            fclose(card_file);
            free(card);
            card = 0;
            return;
        }
    } else {
        card_size = 16 << 17;
        format_card();
        card_file = fopen(path, "w+b");
        if (!card_file || fwrite(card, 1, card_size, card_file) != card_size || fflush(card_file)) {
            printf("[host] memory card: error, cannot create %s\n", path);
            free(card);
            card = 0;
            return;
        }
        printf("[host] memory card: made a new one\n");
    }
    sram_from_card();
}

static void changed(uint32_t at, uint32_t len) {
    int lo = at, hi = at + len;
    if (!ch[0].changed_hi || lo < ch[0].changed_lo) ch[0].changed_lo = lo;
    if (hi > ch[0].changed_hi) ch[0].changed_hi = hi;
}

static void end_command(int k) {
    if (k == 0 && ch[0].cs == 1 && card && ch[0].n) {
        uint8_t op = ch[0].cmd[0];
        int done = 0;
        if (op == 0xf1 && ch[0].n >= 3) {                        /* erase a block */
            uint32_t at = ((uint32_t)ch[0].cmd[1] << 17 | (uint32_t)ch[0].cmd[2] << 9) & (card_size - 1) & ~(BLOCK - 1);
            memset(card + at, 0xff, BLOCK);
            changed(at, BLOCK);
            done = 1;
        } else if (op == 0xf4) {                                 /* erase everything */
            memset(card, 0xff, card_size);
            changed(0, card_size);
            done = 1;
        } else if (op == 0xf2)
            done = 1;
        if (ch[0].changed_hi) {
            if (fseek(card_file, ch[0].changed_lo, SEEK_SET) ||
                fwrite(card + ch[0].changed_lo, 1, ch[0].changed_hi - ch[0].changed_lo, card_file) !=
                    (size_t)(ch[0].changed_hi - ch[0].changed_lo) ||
                fflush(card_file))
                printf("[host] memory card: write error, the save is not on disk\n");
            ch[0].changed_lo = ch[0].changed_hi = 0;
        }
        if (done && card_interrupt) {
            mmio[0x6803] |= 0x02;
            raise_irq(9);
        }
    }
    ch[k].n = 0;
}

/* follow the chip select lines: a command lasts as long as its device stays selected */
static void follow(int k) {
    uint8_t* csr = mmio + 0x6800 + 0x14 * k;
    int cs = (csr[3] >> 7 | (csr[2] & 3) << 1) & 7;
    if (cs != ch[k].cs) {
        end_command(k);
        ch[k].cs = cs;
    }
    if (k == 0 && card) csr[2] |= 0x10;       /* something is plugged in */
}
void exi_select(int k) { follow(k); }

static void write_byte(int k, uint8_t v) {
    uint32_t n = ch[k].n++;
    if (n < sizeof ch[k].cmd) ch[k].cmd[n] = v;
    uint8_t* c = ch[k].cmd;
    if (k == 0 && ch[0].cs == 1 && card) {
        if (c[0] == 0x81 && n == 1) card_interrupt = v & 1;
        if ((c[0] == 0x52 || c[0] == 0xf2) && n == 4)
            ch[0].addr = ((uint32_t)c[1] << 17 | (uint32_t)c[2] << 9 | (c[3] & 3) << 7 | (c[4] & 0x7f)) & (card_size - 1);
        else if (c[0] == 0xf2 && n > 4) {
            card[ch[0].addr] = v;
            changed(ch[0].addr, 1);
            ch[0].addr = (ch[0].addr & ~0x1ffu) | ((ch[0].addr + 1) & 0x1ff);
        }
    } else if (k == 0 && ch[0].cs == 2) {     /* SRAM and clock: a 32-bit command, then data */
        if (n == 3) ch[0].addr = ((uint32_t)c[0] << 24 | c[1] << 16 | c[2] << 8 | c[3]);
        else if (n > 3 && (c[0] & 0xa0) == 0xa0) {
            uint32_t at = ((ch[0].addr & 0x7fffffff) - 0x20000100) >> 6;
            if (at + (n - 4) < sizeof sram) sram[at + (n - 4)] = v;
        }
    }
}

static uint8_t read_byte(int k, uint32_t i) {       /* i = byte number within this transfer */
    uint8_t* c = ch[k].cmd;
    if (k == 0 && ch[0].cs == 1 && card) {
        switch (c[0]) {
        case 0x00: { uint32_t id = card_size >> 17; return id >> (24 - 8 * (i & 3)); }
        case 0x52: { uint8_t v = card[ch[0].addr]; ch[0].addr = (ch[0].addr + 1) & (card_size - 1); return v; }
        case 0x83: return 0x41;                      /* unlocked, ready */
        case 0x85: return i ? 0x1f : 0xc2;
        }
    } else if (k == 0 && ch[0].cs == 2) {
        uint32_t cmd = ch[0].addr;
        if (cmd >= 0x20000100 && cmd < 0x20000100 + (sizeof sram << 6)) {
            uint32_t at = (cmd - 0x20000100) >> 6;
            ch[0].addr += 64;
            return at < sizeof sram ? sram[at] : 0;
        }
        if (cmd == 0x20000000) {                     /* the clock: seconds since 2000 */
            uint32_t now = (uint32_t)(time(0) - 946684800);
            return now >> (24 - 8 * (i & 3));
        }
    }
    return 0;
}

/* a transfer was started: it finishes at once */
void exi_transfer(int k) {
    uint8_t* r = mmio + 0x6800 + 0x14 * k;
    follow(k);
    if (!(r[15] & 1)) return;
    int dma = r[15] & 2, rw = r[15] >> 2 & 3;
    if (dma) {
        uint32_t at = ((uint32_t)r[4] << 24 | r[5] << 16 | r[6] << 8 | r[7]) & 0x03ffffff;
        uint32_t len = (uint32_t)r[8] << 24 | r[9] << 16 | r[10] << 8 | r[11];
        if (at + len <= RAM_SIZE)
            for (uint32_t i = 0; i < len; i++) {
                if (rw == 1) write_byte(k, ram[at + i]);
                else ram[at + i] = read_byte(k, i);
            }
    } else {
        int len = (r[15] >> 4 & 3) + 1;
        if (rw != 0)
            for (int i = 0; i < len; i++) write_byte(k, r[16 + i]);
        if (rw != 1) {
            memset(r + 16, 0, 4);
            for (int i = 0; i < len; i++) r[16 + i] = read_byte(k, i);
        }
    }
    r[15] &= ~1;
    int tc = 10 + 3 * k;                             /* interrupt only if the game is waiting for one */
    uint32_t masked = 0;
    for (int o = 0xc4; o <= 0xc8; o += 4)
        masked |= (uint32_t)ram[o] << 24 | ram[o + 1] << 16 | ram[o + 2] << 8 | ram[o + 3];
    if (k == 0 && !(masked & (0x80000000u >> tc))) raise_irq(tc);
}
