"""Turn a game's main.dol into a Windows program: translate it to C (lift.py), then compile that.  The program ships no game
code or data: library.py takes main.dol from the player's own discs.  All installed versions become one program, builds/game;
which one it plays is told by the main.dol it loads (dol) and a number (variant)."""
import concurrent.futures, hashlib, json, os, re, shutil, subprocess, sys, tempfile

FROZEN = getattr(sys, 'frozen', False)                       # running as GA+ Recomp.exe: the program's files are beside it
HERE = os.path.dirname(os.path.abspath(sys.executable if FROZEN else __file__))
DISTRO = 'Ubuntu-24.04'
NOWIN = getattr(subprocess, 'CREATE_NO_WINDOW', 0)
SOURCES = ['boot.c', 'hle.c', 'runtime.c', 'audio.c', 'gx.c', 'input.c', 'prof.c', 'exi.c', 'realdraw.c']
HEADERS = ['ppc.h', 'devices.h', 'runtime.h', 'input.h', 'player_gl.h', 'plat.h', 'interp.h', 'mesh.h', 'special.h', 'sound_store.h', 'card.h', 'card_shaders.h', 'card_spirv.h', 'card_vk.h', 'texpack.h', 'diffs.h', 'xxh64.h']


def compiler():
    """MinGW gcc for a native Windows build, or '' (then the game is built and run inside WSL)"""
    for folder in (os.path.join(HERE, 'mingw64'), os.path.join(HERE, '..', '..', 'mingw', 'mingw64')):
        gcc = os.path.abspath(os.path.join(folder, 'bin', 'gcc.exe'))
        if os.path.isfile(gcc):
            return gcc
    return ''


def folder_trouble():
    """why games cannot be built where the program lies, or '': the assembler and the linker only know the letters of the PC's own language"""
    if os.name == 'nt':
        for path, what in ((HERE, 'GA+ Recomp is in a folder'), (tempfile.gettempdir(), 'Your Windows temporary folder is one')):
            try:
                same = path.encode('mbcs', 'strict').decode('mbcs') == path
            except UnicodeError:
                same = False
            if not same:
                return f'{what} whose name has letters the compiler cannot read:\n{path}\n\nMove GA+ Recomp to a folder with a plain name, like C:\\Games\\GA+ Recomp.'
    return ''


GAME = os.path.join(HERE, 'builds', 'game')                  # the one program all installed versions share


def program():
    return os.path.join(GAME, 'boot.exe')
FLAGS = '-O1 -foptimize-sibling-calls -ffp-contract=off -fno-strict-aliasing -U_FORTIFY_SOURCE -w -I.'
# for gpu.c.  gcc on Windows keeps the stack on 16-byte borders but writes 32-byte registers there as if on 32: a crash now and then,
# by where a thread's stack happens to begin.  The assembler makes those moves the kind that takes any address.
FAST = ['-O3', '-march=native', '-ffast-math', '-Wa,-muse-unaligned-vector-move']
LINK = ['-static', '-Wl,--stack,16777216', '-lopengl32', '-ld3d11', '-ldxgi', '-ld3dcompiler_47', '-lgdi32', '-luser32', '-lwinmm', '-lpthread', '-lm']
# names the host code needs the addresses of
WANT = ('sin cos tan atan asin acos log sqrt floor atan2 pow strlen strcpy strcmp strcat strrchr memmove qsort atoi '
        'sprintf SelectThread InterruptHandlerTable OSDisableScheduler OSEnableScheduler __OSReschedule '
        'DecrementerExceptionCallback PSMTXIdentity PSMTXTrans PSMTXScale PSMTX44Copy PSMTX44Concat __start').split()


def wsl_path(p):
    p = os.path.abspath(p)
    return '/mnt/' + p[0].lower() + p[2:].replace('\\', '/')


def symbols_file():
    own = os.path.join(HERE, 'symbols.txt')
    return own if os.path.exists(own) else os.path.join(HERE, '..', 'ga_decomp', 'config', 'GOQE', 'symbols.txt')


def write_addrs(out):
    addr = {}
    for line in open(symbols_file(), encoding='utf-8'):
        m = re.match(r'(\S+) = \.(?:text|init|sbss|sdata|bss|data):0x(\w+);', line)
        if m and re.sub(r'_[0-9A-F]{8}$', '', m[1]) in WANT:
            addr[re.sub(r'_[0-9A-F]{8}$', '', m[1])] = m[2]
    with open(os.path.join(out, 'addrs.h'), 'w') as f:
        f.write(''.join(f'#define A_{k} 0x{v}u\n' for k, v in addr.items()))


def stamp():
    """changes when the program itself changes, so that old builds are made again"""
    h = hashlib.md5()
    h.update(f'{FLAGS} {FAST} {WANT} {bool(compiler())}'.encode())
    for name in ['lift.py', 'hle.txt', 'gpu.c', 'plat_win.c', 'card_d3d11.c', 'card_vulkan.c', *SOURCES, *HEADERS, symbols_file()]:
        h.update(open(name if os.path.isabs(name) else os.path.join(HERE, name), 'rb').read())
    return h.hexdigest()


def wsl(script, say):
    p = subprocess.Popen(['wsl.exe', '-d', DISTRO, '-e', 'bash', '-c', script], stdout=subprocess.PIPE,
                         stderr=subprocess.STDOUT, creationflags=NOWIN)
    for raw in p.stdout:
        line = raw.decode('utf-8', 'replace').replace('\0', '').rstrip()
        if line:
            say(line)
    return p.wait()


def dol(code):
    """a game version's main.dol as the program loads it"""
    return os.path.join(GAME, 'dol', code + '.dol')


def _record():
    try:
        with open(os.path.join(GAME, 'built.json')) as f:
            return json.load(f)
    except (OSError, ValueError):
        return {}


def variant(code):
    """which of the versions inside the program this one is"""
    return _record().get('variants', {}).get(code, 0)


def is_current(code):
    made = _record()
    return made.get('stamp') == stamp() and code in made.get('variants', {}) and os.path.isfile(dol(code)) and _have_program()


def _have_program():
    return os.path.isfile(program()) if compiler() else subprocess.run(
        ['wsl.exe', '-d', DISTRO, '-e', 'bash', '-c', 'test -x ~/ga_lift/game/boot'], creationflags=NOWIN).returncode == 0


def build(dols, stock, say=print):
    """One program for all of these versions.  dols = {code: main.dol file}, stock = the stock game's main.dol file.
    What they share is compiled once; versions that differ only in data (the voices) need no compiling of their own."""
    if folder_trouble():
        raise RuntimeError(folder_trouble())
    if all(is_current(code) for code in dols):
        say('Already built.')
        return
    new = GAME + '.new'                                      # the program there is stays usable until this one is finished
    shutil.rmtree(new, ignore_errors=True)
    os.makedirs(os.path.join(new, 'dol'))
    codes, out = sorted(dols, key=lambda c: (dols[c] != stock, c)), os.path.join(new, 'out')
    for code in codes:
        shutil.copy(dols[code], os.path.join(new, 'dol', code + '.dol'))
    say('Translating the game code (half a minute)...')
    lifter = [sys.executable, '--lift'] if FROZEN else [sys.executable, '-I', os.path.join(HERE, 'lift.py')]
    log = os.path.join(new, 'lift.log')
    with open(log, 'w') as f:
        r = subprocess.run(lifter + ['--dol', '|'.join(os.path.join(new, 'dol', c + '.dol') for c in codes), '--own', '--stock', stock, '--out', out],
                           stdout=f, stderr=f, creationflags=NOWIN)
    if r.returncode:
        raise RuntimeError('translation failed:\n' + open(log, errors='replace').read()[-2000:])
    write_addrs(out)
    with open(os.path.join(out, 'variants.txt')) as f:
        made = {'stamp': stamp(), 'variants': dict(zip(codes, map(int, f.read().split())))}
    h = hashlib.md5()
    for name in sorted(os.listdir(out)):
        if name != 'variants.txt':
            with open(os.path.join(out, name), 'rb') as f:
                h.update(name.encode() + f.read())
    made['code'] = h.hexdigest()
    old, gcc = _record(), compiler()
    if (old.get('stamp'), old.get('code')) == (made['stamp'], made['code']) and _have_program():
        say('The program already has this code.')
        if gcc:
            shutil.copy(program(), new)
    else:
        say('Compiling (a few minutes)...')
        native_compile(gcc, new) if gcc else wsl_compile(out, say)
    with open(os.path.join(new, 'built.json'), 'w') as f:
        json.dump(made, f, indent=1)
    shutil.rmtree(GAME, ignore_errors=True)
    os.replace(new, GAME)
    for name in os.listdir(os.path.dirname(GAME)):           # before 0.2.0 every version had a program of its own, named by eight hex digits
        if re.fullmatch('[0-9a-f]{8}', name):
            shutil.rmtree(os.path.join(os.path.dirname(GAME), name), ignore_errors=True)


def wsl_compile(out, say):
    files = ' '.join([*SOURCES, *HEADERS, 'gpu.c'])
    script = (f'set -e; which gcc >/dev/null || {{ echo "STOPPED: gcc is not installed in WSL (sudo apt install gcc)"; exit 1; }}; '
              f'O=$HOME/ga_lift/game; rm -rf $O; mkdir -p $O/src/out; '
              f'cd "{wsl_path(HERE)}"; cp {files} $O/src/; cp "{wsl_path(out)}"/* $O/src/out/; cd $O/src; '
              f'F="{FLAGS}"; ls out/*.c {" ".join(SOURCES)} | xargs -P 6 -I{{}} sh -c "nice gcc $F -c {{}} -o {{}}.o"; '
              f'gcc $F {" ".join(FAST[:3])} -c gpu.c -o gpu.c.o; '
              'gcc out/*.o *.c.o /usr/lib/x86_64-linux-gnu/libX11.so.6 /usr/lib/x86_64-linux-gnu/libGL.so.1 '
              '-o $O/boot -lpthread -lm -rdynamic; rm -rf $O/src')
    if wsl(script, say):
        raise RuntimeError('compiling failed')


def native_compile(gcc, folder):
    obj, out = os.path.join(folder, 'obj'), os.path.join(folder, 'out')
    shutil.rmtree(obj, ignore_errors=True)
    os.makedirs(obj)
    flags = FLAGS.replace('-I.', '').split() + ['-I' + HERE, '-I' + os.path.dirname(out)]
    jobs = [(os.path.join(out, f), []) for f in sorted(os.listdir(out)) if f.endswith('.c')]
    jobs += [(os.path.join(HERE, f), []) for f in [*SOURCES, 'plat_win.c', 'card_d3d11.c', 'card_vulkan.c']] + [(os.path.join(HERE, 'gpu.c'), FAST)]
    # our own sources include "out/funcs.h": give them this build's copy
    src = os.path.join(obj, 'src')
    shutil.copytree(out, os.path.join(src, 'out'), ignore=shutil.ignore_patterns('*.c'))
    for f in [*SOURCES, *HEADERS, 'plat_win.c', 'card_d3d11.c', 'card_vulkan.c', 'gpu.c']:
        shutil.copy(os.path.join(HERE, f), src)
    shutil.copy(os.path.join(HERE, 'ppc.h'), os.path.dirname(obj))        # out/funcs.h includes "../ppc.h"
    jobs = [(os.path.join(src, os.path.basename(p)) if os.path.dirname(p) == HERE else p, e) for p, e in jobs]

    def one(job):
        path, extra = job
        target = os.path.join(obj, os.path.basename(path) + '.o')
        r = subprocess.run([gcc, *flags, *extra, '-I' + src, '-c', path, '-o', target], capture_output=True, text=True,
                           creationflags=NOWIN | getattr(subprocess, 'BELOW_NORMAL_PRIORITY_CLASS', 0))
        if r.returncode:
            raise RuntimeError(f'compiling {os.path.basename(path)} failed:\n{r.stderr[-2000:]}')
        return target

    with concurrent.futures.ThreadPoolExecutor(max(1, min(6, (os.cpu_count() or 2) - 1))) as pool:
        objects = list(pool.map(one, jobs))
    r = subprocess.run([gcc, *objects, '-o', os.path.join(folder, 'boot.exe'), *LINK], capture_output=True, text=True, creationflags=NOWIN)
    if r.returncode:
        raise RuntimeError('linking failed:\n' + r.stderr[-2000:])
    shutil.rmtree(obj, ignore_errors=True)
