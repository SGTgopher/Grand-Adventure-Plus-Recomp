#define NO_DEC 0xffffffffu
extern unsigned long stat_switches, stat_threads, stat_irq[32], stat_alarms;
void raise_irq(int n);
void runtime_init(CPU* c);
void disc_open(const char* path);
extern unsigned long stat_reads, stat_read_bytes;
extern unsigned long stat_aram;
void dump_threads(void);
extern unsigned long stat_frames;
