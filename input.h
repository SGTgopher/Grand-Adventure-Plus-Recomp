typedef struct { unsigned buttons; int sx, sy, cx, cy, lt, rt; } PadState;
extern PadState pad_keys, pad_host;
/* PADStatus button bits */
enum { PAD_LEFT = 1, PAD_RIGHT = 2, PAD_DOWN = 4, PAD_UP = 8, PAD_Z = 0x10, PAD_R = 0x20, PAD_L = 0x40,
       PAD_A = 0x100, PAD_B = 0x200, PAD_X = 0x400, PAD_Y = 0x800, PAD_START = 0x1000 };
