"""Copy the program, the packaged patcher, and nothing made from a game, into one new folder that works on its own.

  python -I package.py [folder]        default: dist/GA+ Recomp

The copy holds our own source, the list of function names and sizes (symbols.txt), GA+ Recomp.exe and the patcher as it is
released.  Game code and data are made on each PC from the player's own discs (library.py), so none of that is copied."""
import glob, os, re, shutil, subprocess, sys, tempfile

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import gamesetup, library
MAC = 'mac'                                                  # the Mac program's own files, a folder

HERE = os.path.dirname(os.path.abspath(__file__))
FILES = ['lift.py', 'hle.txt', 'gpu.c', 'plat_win.c', 'card_d3d11.c', 'card_vulkan.c', 'card_vulkan.glsl', *gamesetup.SOURCES, *gamesetup.HEADERS, 'run.sh', 'gamesetup.py', 'library.py', 'pieces.py', 'macfolder.py', 'games_ui.py', 'look.py', 'gui_art.py', 'memcard.py',
         'launcher.py', 'gcadapter.py', 'speaker.py', 'sharp.py', 'helpline.py', 'Play.bat', 'README.md', 'TECHNICAL.md',
         'build_exe.py', 'GA_Recomp.ico', 'GA_Game.ico']


def compiler_parts(gcc):
    """the files of the compiler that building a game uses, found by asking it; the whole kit is 950 MB, this is a small part"""
    top = os.path.dirname(os.path.dirname(gcc))
    out = next(iter(glob.glob(os.path.join(HERE, 'builds', '*', 'out'))), None)
    if not out:
        sys.exit('STOPPED: install a game here first; its code is needed to see which headers it uses.')
    inner = os.path.join(top, 'x86_64-w64-mingw32', 'bin')
    kit = os.path.dirname(glob.glob(os.path.join(top, 'libexec', 'gcc', '*', '*', 'cc1.exe'))[0])
    parts = {gcc, os.path.join(inner, 'as.exe'), os.path.join(inner, 'ld.exe'), *(os.path.join(kit, n) for n in ('cc1.exe', 'collect2.exe', 'liblto_plugin.dll'))}
    objdump = os.path.join(inner, 'objdump.exe')
    todo = list(parts)
    while todo:                                              # the DLLs each needs, which lie beside it
        file = todo.pop()
        for name in re.findall(r'DLL Name: (\S+)', subprocess.run([objdump, '-p', file], capture_output=True, text=True).stdout):
            dll = os.path.join(os.path.dirname(file), name)
            if os.path.exists(dll) and dll not in parts:
                parts.add(dll)
                todo.append(dll)
    flags = [*gamesetup.FLAGS.replace('-I.', '').split(), '-I' + HERE, '-I' + os.path.dirname(out)]
    sources = [os.path.join(HERE, f) for f in [*gamesetup.SOURCES, 'plat_win.c', 'card_d3d11.c', 'card_vulkan.c', 'gpu.c']] + [os.path.join(out, 'code00.c'), os.path.join(out, 'table.c')]
    with tempfile.TemporaryDirectory() as folder:
        src = os.path.join(folder, 'src')
        shutil.copytree(out, os.path.join(src, 'out'), ignore=shutil.ignore_patterns('*.c'))
        shutil.copy(os.path.join(HERE, 'ppc.h'), src)
        for file in sources:
            for extra in ([], ['-O3', '-march=x86-64-v4', '-ffast-math']):       # -march=native on any PC: every header it may take
                r = subprocess.run([gcc, *flags, *extra, '-I' + src, '-H', '-E', file, '-o', os.devnull], capture_output=True, text=True)
                if r.returncode:
                    sys.exit(r.stderr[-1500:])
                parts.update(os.path.abspath(line.split(' ', 1)[1]) for line in r.stderr.splitlines() if re.match(r'\.+ ', line))
        with open(os.path.join(folder, 'a.c'), 'w') as f:
            f.write('int main(void) { return 0; }')
        r = subprocess.run([gcc, os.path.join(folder, 'a.c'), '-o', os.path.join(folder, 'a.exe'), *gamesetup.LINK, '-ffast-math', '-Wl,--verbose'],
                           capture_output=True, text=True)
        parts.update(os.path.abspath(m) for m in re.findall(r'attempt to open (.+?) succeeded', r.stdout))
    # gcc adds this file if it is there, and forgets the quotes: with a space in the folder's name ("GA+ Recomp") linking would fail
    parts = {f for f in parts if os.path.basename(f) != 'default-manifest.o'}
    here = os.path.normcase(top) + os.sep
    return top, sorted({os.path.normcase(f): f for f in parts if os.path.normcase(f).startswith(here)}.values())


NOTICE = """This folder is a small part of the winlibs build of GCC (https://winlibs.com), enough for GA+ Recomp to turn the game on
your own disc into a Windows program.  GA+ Recomp only runs it; it is a program of its own.

GCC and the GNU Binutils: GNU General Public License 3 (gpl.7 beside this file; also https://www.gnu.org/licenses/gpl-3.0.html).
The parts of GCC that end up in the built program: the same with the GCC Runtime Library Exception 3.1
(https://www.gnu.org/licenses/gcc-exception-3.1.html).
MinGW-w64 headers, libraries and winpthreads: free licences of their own (https://www.mingw-w64.org, COPYING files).
GMP, MPFR, MPC, isl, zlib, zstd, libiconv and gettext (the DLLs): see their projects.
Source code: https://gcc.gnu.org, https://sourceware.org/binutils, https://www.mingw-w64.org, and https://github.com/brechtsanders/winlibs_mingw
for how this version was built:

"""


def copy_compiler(out):
    top, parts = compiler_parts(gamesetup.compiler())
    folder = os.path.join(out, 'mingw64')
    shutil.rmtree(folder, ignore_errors=True)
    for file in parts:
        target = os.path.join(folder, os.path.relpath(file, top))
        os.makedirs(os.path.dirname(target), exist_ok=True)
        shutil.copy2(file, target)
    shutil.copy2(os.path.join(top, 'share', 'man', 'man7', 'gpl.7'), folder)
    with open(os.path.join(top, 'version_info.txt'), encoding='utf-8', errors='replace') as f, open(os.path.join(folder, 'NOTICE.txt'), 'w', encoding='utf-8') as g:
        g.write(NOTICE + f.read())
    return len(parts), sum(os.path.getsize(f) for f in parts)


def main(out):
    if os.path.exists(os.path.join(out, 'installed')) or os.path.exists(os.path.join(out, 'builds')):
        sys.exit(f'STOPPED: {out} has been played from and holds game files. Choose another folder.')
    os.makedirs(out, exist_ok=True)
    for name in [*FILES, 'GA+ Recomp.exe']:
        shutil.copy2(os.path.join(HERE, name), os.path.join(out, name))
    shutil.rmtree(os.path.join(out, 'textures'), ignore_errors=True)       # no pictures an older version had
    shutil.copytree(os.path.join(HERE, 'textures'), os.path.join(out, 'textures'), dirs_exist_ok=True)
    shutil.rmtree(os.path.join(out, 'mac'), ignore_errors=True)
    shutil.copytree(os.path.join(HERE, 'mac'), os.path.join(out, 'mac'))
    shutil.copy2(gamesetup.symbols_file(), os.path.join(out, 'symbols.txt'))
    source = os.path.dirname(library.patcher())              # its folder name tells the round
    folder = os.path.join(out, 'patcher', os.path.basename(source))
    shutil.rmtree(os.path.join(out, 'patcher'), ignore_errors=True)
    os.makedirs(folder)
    for name in ('GA_Patcher.exe', 'README.txt'):
        shutil.copy2(os.path.join(source, name), folder)
    count, size = copy_compiler(out)
    print(f'compiler: {count} files, {size / 1e6:.0f} MB')
    print(f'{sum(len(f) for _, _, f in os.walk(out))} files in {out}, with {os.path.basename(source)}')


if __name__ == '__main__':
    main(os.path.abspath(sys.argv[1] if len(sys.argv) > 1 else os.path.join(HERE, 'dist', 'GA+ Recomp')))
