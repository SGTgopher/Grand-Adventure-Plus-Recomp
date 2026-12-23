"""Lift, compile with gcc (in WSL) and run the tests."""
import os, re, subprocess, sys
HERE = os.path.dirname(os.path.abspath(__file__)); os.chdir(HERE)
if '--no-lift' not in sys.argv:
    subprocess.run([sys.executable, '-I', 'lift.py'], check=True)
want = 'sin cos tan atan asin acos log sqrt floor atan2 pow strlen strcpy strcmp strcat strrchr memmove qsort atoi sprintf SelectThread InterruptHandlerTable OSDisableScheduler OSEnableScheduler __OSReschedule DecrementerExceptionCallback PSMTXIdentity PSMTXTrans PSMTXScale PSMTX44Copy PSMTX44Concat __start'.split()
addr = {}
for line in open('../ga_decomp/config/GOQE/symbols.txt'):
    m = re.match(r'(\S+) = \.(?:text|init|sbss|sdata|bss|data):0x(\w+);', line)
    if m and re.sub(r'_[0-9A-F]{8}$', '', m[1]) in want:
        addr[re.sub(r'_[0-9A-F]{8}$', '', m[1])] = m[2]
assert set(want) <= {k.split('_80')[0] for k in addr} | set(addr), sorted(set(want) - set(addr))
open('out/addrs.h', 'w').write(''.join(f'#define A_{k} 0x{v}u\n' for k, v in addr.items()))
sh = ('set -e; mkdir -p ~/ga_lift/out && rm -f ~/ga_lift/*.o ~/ga_lift/out/*.o; O=~/ga_lift; '
      'X="/usr/lib/x86_64-linux-gnu/libX11.so.6 /usr/lib/x86_64-linux-gnu/libGL.so.1"; '
      'F="-O1 -foptimize-sibling-calls -ffp-contract=off -fno-strict-aliasing -U_FORTIFY_SOURCE -w -I."; '
      'ls out/*.c test.c boot.c hle.c runtime.c audio.c gx.c input.c prof.c exi.c | xargs -P 6 -I{} sh -c "nice gcc $F -c {} -o $O/{}.o"; '
      'gcc $F -O3 -march=native -ffast-math -c gpu.c -o $O/gpu.c.o; '
      'gcc $O/out/*.o $O/hle.c.o $O/runtime.c.o $O/audio.c.o $O/gx.c.o $O/input.c.o $O/gpu.c.o $O/prof.c.o $X $O/test.c.o -o $O/test -lm -lpthread; gcc $O/out/*.o $O/hle.c.o $O/runtime.c.o $O/audio.c.o $O/gx.c.o $O/input.c.o $O/gpu.c.o $O/prof.c.o $X $O/boot.c.o -o $O/boot -lpthread -lm -rdynamic; '
      + ('mkdir -p frames; export GX_FRAMES=%s BOOT_SECONDS=120; ' % sys.argv[sys.argv.index('--frames') + 1] if '--frames' in sys.argv else '')
      + ('exit 0; ' if '--build' in sys.argv else '')
      + ('' if '--boot' in sys.argv else '$O/test ../ga_decomp/orig/GOQE/main.dol; ') + '$O/boot ../ga_decomp/orig/GOQE/main.dol "/mnt/e/GA+/Archive/stock_isos/(GC) One Piece - Grand Adventure.iso"')
wsl = '/mnt/' + HERE[0].lower() + HERE[2:].replace('\\', '/')
sys.exit(subprocess.run(['wsl.exe', '--cd', wsl, '-e', 'bash', '-c', sh]).returncode)
