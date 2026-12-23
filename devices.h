/* Just enough hardware behaviour to let start-up code proceed: called before every register access. */
extern int dsp_mail_waiting;                 /* a reply from runtime.c is in the mailbox */
void aram_dma(void);
void exi_select(int channel);                /* exi.c: memory card and SRAM */
void exi_transfer(int channel);
static inline void device_poll(uint8_t* reg, uint32_t off) {
    switch (off) {
    case 0x6800: exi_select(0); break;        /* EXI: chip select, then transfers, which finish at once */
    case 0x6814: exi_select(1); break;
    case 0x680c: exi_transfer(0); break;
    case 0x6820: exi_transfer(1); break;
    case 0x6834: reg[3] &= ~1; break;
    case 0x500a:                              /* DSP control: reset and DMA finish at once, ARAM DMA is done */
        aram_dma();
        reg[0] &= ~0x06; reg[1] = (reg[1] & ~0x01) | 0x20;
        break;
    case 0x6c08: if (!++reg[3]) reg[2]++; break;   /* audio sample counter runs */
    case 0x5016: reg[1] |= 0x01; break;       /* ARAM controller: ready */
    case 0x5000: reg[0] &= ~0x80; break;      /* mail to the DSP: taken */
    case 0x5004: if (!dsp_mail_waiting) reg[0] ^= 0x80; break;
    case 0x5006: dsp_mail_waiting = 0; break;       /* mail from the DSP: comes and goes, the code waits for both */
    }
}
