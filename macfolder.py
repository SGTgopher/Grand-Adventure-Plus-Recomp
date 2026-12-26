"""Make a folder to carry to a Mac: the Mac program's sources, the translated game code and the installed games.

  python macfolder.py FOLDER        (in the launcher: Discs tab, "Make a Mac folder...")

An Intel Mac compiles the program from it (mac/build.sh).  The folder holds the player's own game data and is for that player only.
It can be made again over an older one: saves and settings in it are never touched."""
import os, re, shutil, sys

import gamesetup, library, memcard, sharp

HERE = gamesetup.HERE
NAME = 'GA+ Recomp Mac'
MAC = os.path.join(HERE, 'mac')
SHARED = ('boot.c hle.c runtime.c audio.c gx.c input.c prof.c exi.c realdraw.c gpu.c ppc.h devices.h runtime.h input.h player_gl.h plat.h interp.h mesh.h special.h '
          'card.h sound_store.h texpack.h diffs.h xxh64.h').split()
OWN = ('plat_mac.m', 'plat_posix.c', 'plat_posix.h', 'plat_test.c', 'build.sh', 'play.sh', 'settings.sh', 'Info.plist')
TOP = ('Play.command', 'READ ME FIRST.txt')


def unix(source, target):
    """a text file with a Mac's line ends; left alone if it is the same already"""
    with open(source, 'rb') as f:
        data = f.read().replace(b'\r\n', b'\n')
    if os.path.exists(target):
        with open(target, 'rb') as f:
            if f.read() == data:
                return
    os.makedirs(os.path.dirname(target), exist_ok=True)
    with open(target, 'wb') as f:
        f.write(data)


def copy(source, target):
    """only what is new or changed: the game files are large"""
    a = os.stat(source)
    if os.path.exists(target):
        b = os.stat(target)
        if a.st_size == b.st_size and int(a.st_mtime) == int(b.st_mtime):
            return
    os.makedirs(os.path.dirname(target), exist_ok=True)
    shutil.copy2(source, target)


def tree(source, target):
    for folder, _, files in os.walk(source):
        for f in files:
            copy(os.path.join(folder, f), os.path.join(target, os.path.relpath(folder, source), f))


def size(folder):
    return sum(os.path.getsize(os.path.join(d, f)) for d, _, files in os.walk(folder) for f in files)


def sources(program):
    """the Mac program itself, without anything of a game"""
    for f in SHARED:
        unix(os.path.join(HERE, f), os.path.join(program, f))
    for f in OWN:
        unix(os.path.join(MAC, f), os.path.join(program, f))
    for f in os.listdir(os.path.join(MAC, 'launcher')):
        unix(os.path.join(MAC, 'launcher', f), os.path.join(program, 'launcher', f))
    unix(os.path.join(HERE, 'memcard.py'), os.path.join(program, 'launcher', 'memcard.py'))
    copy(os.path.join(MAC, 'GA_Game.icns'), os.path.join(program, 'GA_Game.icns'))
    for f in os.listdir(program):                            # what an older version had
        if f.endswith(('.c', '.h', '.m')) and f not in SHARED and f not in OWN:
            os.remove(os.path.join(program, f))


def make(out, say=print):
    P = lambda *a: os.path.join(out, *a)
    if not library.have_game('stock'):
        raise RuntimeError('Install your games first (Discs tab).')
    games = library.index()['games']
    if not all(gamesetup.is_current(g['code']) for g in games.values()):
        library.build(say)
    if os.path.isdir(out) and os.listdir(out) and not os.path.isdir(P('program')):
        raise RuntimeError(f'{out} holds something else. Choose another place.')
    os.makedirs(out, exist_ok=True)
    installed = os.path.join(library.ROOT, 'files')
    need = size(installed) + (300 << 20) - (size(P('installed')) if os.path.isdir(P('installed')) else 0)
    if shutil.disk_usage(out).free < need:
        raise RuntimeError(f'Not enough space there: about {need / 1e9:.1f} GB more is needed.')

    say('Mac folder: the program...')
    sources(P('program'))
    for f in TOP:
        unix(os.path.join(MAC, f), P(f))
    record = gamesetup._record()
    code = {'STOCK': games['stock']['code'], 'JP': games.get('two_jp', {}).get('code', ''), 'EN': games.get('two_en', {}).get('code', '')}
    for voice in ('jp', 'en'):
        if f'ace_{voice}' in games and games[f'ace_{voice}']['code'] != code[voice.upper()]:
            raise RuntimeError('Saving Ace and Grand Adventure+ are of different rounds. Install again (Discs tab).')
    with open(P('program', 'games.sh'), 'w', newline='\n') as f:
        f.write(' '.join(f'{k}={v}' for k, v in code.items()) + '\n' + ' '.join(f'V{k}={record["variants"].get(v, 0)}' for k, v in code.items())
                + f"\nTWO={games.get('two_jp', {}).get('number', '')} ACE={games.get('ace_jp', {}).get('number', '')}\n")
    with open(P('program', 'code.txt'), 'w', newline='\n') as f:
        f.write(record['code'] + '\n')                       # mac/build.sh compiles the game code again when it changes
    code_from, code_to = os.path.join(gamesetup.GAME, 'out'), P('builds', 'game', 'src', 'out')
    kept = [f for f in os.listdir(code_from) if re.fullmatch(r'(code\d+|table)\.c|(funcs|addrs)\.h', f)]
    for f in kept:
        unix(os.path.join(code_from, f), os.path.join(code_to, f))
    for f in os.listdir(code_to):
        if f.endswith(('.c', '.h')) and f not in kept:
            os.remove(os.path.join(code_to, f))
    shutil.rmtree(P('builds', 'game', 'dol'), ignore_errors=True)
    for c in filter(None, code.values()):
        copy(gamesetup.dol(c), P('builds', 'game', 'dol', c + '.dol'))

    say('Mac folder: the games (about 1.5 GB with everything installed)...')
    tree(installed, P('installed', 'files'))
    for f in os.listdir(P('installed', 'files')):            # of an older round
        if not os.path.exists(os.path.join(installed, f)):
            os.remove(P('installed', 'files', f))
    if library.help_line():
        copy(os.path.join(HERE, library.help_line()), P('installed', 'helpline.bin'))
    copy(os.path.join(HERE, 'textures', 'anime_colors.bin'), P('textures', 'anime_colors.bin'))
    if sharp.have():
        tree(os.path.join(HERE, 'sharp_textures'), P('sharp_textures'))
    for card in memcard.cards():                             # never over one that is there
        if not os.path.exists(P('saves', card + '.raw')):
            copy(memcard.path(card), P('saves', card + '.raw'))

    # every choice of game, voices and opening as a finished disc list
    shutil.rmtree(P('installed', 'discs'), ignore_errors=True)
    os.makedirs(P('installed', 'discs'))
    intros = [i for i in ('gbr', 'gb', 'ga') if library.have_intro(i)]
    choices = [('stock', 'en', 'ga')] + [(e, v, i) for e in ('two', 'ace') for v in library.VOICES if library.have_game(e, v) for i in intros]
    for edition, voice, intro in choices:
        name = 'stock_ga' if edition == 'stock' else f'{edition}_{voice}_{intro}'
        library.compose(edition, voice, intro)
        shutil.copyfile(os.path.join(library.ROOT, 'current.head'), P('installed', 'discs', name + '.head'))
        with open(os.path.join(library.ROOT, 'current.disc')) as f:
            text = f.read().replace('installed/current.head', f'installed/discs/{name}.head')
        with open(P('installed', 'discs', name + '.disc'), 'w', newline='\n') as f:
            f.write(text)
        for line in text.splitlines()[1:]:
            _, length, start, file = line.split(' ', 3)
            if os.path.getsize(P(file)) < int(start) + int(length):
                raise RuntimeError(f'{name}: {file} is incomplete')
    edition, voice, intro = next(c for c in choices if c[0] == choices[-1][0])
    if (edition, voice, intro) != ('ace', 'jp', 'gbr') and not os.path.exists(P('settings.txt')):       # not all is installed: other than mac/settings.sh starts with
        with open(P('settings.txt'), 'w', newline='\n') as f:
            f.write(f'GAME={edition}\nVOICE={voice}\nINTRO={intro}\n')
    say(f'The Mac folder is ready: {out}. Copy all of it to the Mac and follow READ ME FIRST.txt. Keep it to yourself: it holds your games.')


if __name__ == '__main__':
    make(os.path.abspath(sys.argv[1]))
