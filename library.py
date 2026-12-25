"""The installed games.  Discs go in once (Games tab, Install); after that the discs are not needed to play.

installed/index.json    what is there
installed/files/        every disc file, once, named after its contents
installed/stock/ ...    program and file table of each game: stock, two_jp, two_en (0.169.0), ace_jp, ace_en (Saving Ace 0.169.1)
installed/current.*     the disc made up for the game being played: a list of which file lies where (disc_open in runtime.c)

A file that several games share is kept once.  The opening is one file on the disc and nothing else depends on it, so any
opening goes with any patched game.  Only the packaged patcher is run, never its source."""
import glob, hashlib, json, os, re, shutil, struct, subprocess, time, zlib

import gamesetup, pieces
import helpline

HERE = gamesetup.HERE
ROOT = os.path.join(HERE, 'installed')
INDEX = os.path.join(ROOT, 'index.json')
WORK = os.path.join(ROOT, 'work')
FULL = 1459978240                                            # bytes in a full GameCube disc image
DISCS = {'en': 'Grand Adventure (US)', 'jp': 'Grand Battle! Rush (Japan)', 'gb3': 'Grand Battle! 3 (Japan)', 'gb': 'Grand Battle (US)'}
# disc: (game ID, md5 of its main.dol, a file it must have, that file's size, may be an NKit image)
KNOWN = {'en': ('GOQEAF', '477f359686148070da544f37ee999acd', 'oga2.apf', 414865607, False),
         'jp': ('GOPJB2', '4ee3dd9ad3e8bf29c86c85fd3e3795ff', 'movie/op_def.sfd', 96999424, True),
         'gb3': ('GOGJB2', 'b520196e6a4bf24e2f649ab22058d19d', None, 0, False),
         'gb': ('GOPEB2', '3e479f4ad1e8558af6dfd95d73024fe1', 'movie/op_com0.sfd', 38998016, True)}
OTHER = {'GOQEAF': 'Grand Adventure (US)', 'GOQP': 'Grand Adventure (Europe)', 'GOXEAF': 'an already patched Grand Adventure+',
         'GOPJB2': 'Grand Battle! Rush (Japan)', 'GOGJB2': 'Grand Battle! 3 (Japan)', 'GOPEB2': 'Grand Battle (US)'}
OPENING = 'movie/oga2op.sfd'
MD5 = {'oga2.apf': 'd420b9a1d3bf4f30f1430829bd9baa44', 'oga_bgm.afs': '1d3f1faf325ff84378db0361254861ad',      # stock files
       OPENING: 'b1ff97238735e8502bf5abfec0435aed'}
INTROS = {'gbr': ('jp', 'movie/op_def.sfd', '85e2c07dda71af1c238a267f38957a09'),
          'gb': ('gb', 'movie/op_com0.sfd', '7fb6f3fbce3b5f2c2d652eb458aac2c4')}
NEEDS = {'stock': ['en'], 'two': ['en', 'jp'], 'ace': ['en', 'jp', 'gb3']}
VOICES = ('jp', 'en')


# ---- reading a disc image
def read_disc(path):
    """{'head', 'fst', 'fst_at', 'dol', 'dol_at', 'files': {path: (offset, size)}, 'size'} of a plain or NKit image"""
    with open(path, 'rb') as f:
        head = f.read(0x440)
        if len(head) < 0x440 or head[0x1c:0x20] != b'\xc2\x33\x9f\x3d':
            raise ValueError('not a GameCube disc image (.iso)')
        size = f.seek(0, 2)
        dol_at, fst_at, fst_size = struct.unpack_from('>3I', head, 0x420)
        if max(dol_at + 0x100, fst_at + fst_size) > size or not 12 <= fst_size < 0x100000:
            raise ValueError('the image is damaged or incomplete')
        f.seek(dol_at)
        words = struct.unpack('>57I', f.read(0xe4))
        length = max(words[i] + words[36 + i] for i in range(18))
        f.seek(dol_at)
        dol = f.read(length if length < 8 << 20 else 0)
        f.seek(fst_at)
        fst = f.read(fst_size)
    return dict(head=head, fst=fst, fst_at=fst_at, dol=dol, dol_at=dol_at, size=size,
                files={name: at[1:] for name, at in walk(fst).items()})


def walk(fst):
    """{path: (entry number, offset, size)} from a disc's file table"""
    count = struct.unpack_from('>I', fst, 8)[0]
    if count * 12 > len(fst):
        raise ValueError('the image is damaged or incomplete')
    names, files, inside = fst[count * 12:], {}, [(count, '')]
    for n in range(1, count):
        while inside[-1][0] <= n:
            inside.pop()
        name, a, b = struct.unpack_from('>3I', fst, n * 12)
        path = inside[-1][1] + names[name & 0xffffff:].split(b'\0')[0].decode('latin1')
        if name >> 24:
            inside.append((b, path + '/'))
        else:
            files[path] = n, a, b
    return files


seen = {}


def check(key, path):
    """(is it the disc asked for, message).  The game's program and file sizes are compared; the big files when installing"""
    path = path.strip().strip('"')
    if not path:
        return False, ''
    try:
        info = os.stat(path)
        mark = key, path, info.st_size, info.st_mtime
        if mark not in seen:
            seen[mark] = look_at(key, path)
        return seen[mark]
    except OSError:
        return False, 'File not found.'


def look_at(key, path):
    game, dol, need, size, nkit_ok = KNOWN[key]
    try:
        with open(path, 'rb') as f:
            head = f.read(0x204)
        if head[:4] in (b'RVZ\x01', b'WIA\x01') or head[:4] == b'\x01\xc0\x0b\xb1' or head[:4] == b'CISO':
            return False, 'Compressed image: convert it to a plain .iso first (Dolphin: Convert File).'
        if len(head) < 0x204 or head[0x1c:0x20] != b'\xc2\x33\x9f\x3d':
            return False, 'Incorrect: this is not a GameCube disc image (.iso).'
        found = head[:6].decode('ascii', 'replace')
        if found != game:
            name = OTHER.get(found) or OTHER.get(found[:4]) or f'another game ({found})'
            return False, f'Incorrect: this is {name}. {DISCS[key]} is needed here.'
        if head[0x200:0x204] == b'NKIT' and not nkit_ok:
            return False, 'Right game, but an NKit image: convert it to a full .iso first.'
        disc = read_disc(path)
        if disc['size'] < max(a + b for a, b in disc['files'].values()) or key in ('en', 'gb3') and disc['size'] != FULL:
            return False, 'Right game, but the image is incomplete.'
        if hashlib.md5(disc['dol']).hexdigest() != dol or need and disc['files'].get(need, (0, 0))[1] != size:
            return False, 'Right game, but a different version or a modified image.'
    except (ValueError, struct.error) as error:
        return False, f'Incorrect: {error}.'
    return True, f'Correct: {DISCS[key]}.'


# ---- the patcher
def patcher():
    """the packaged patcher: in the program's own folder, or the newest in the project's Patcher folder"""
    version = lambda p: [int(n) for n in re.findall(r'\d+', os.path.basename(os.path.dirname(p)))]
    for folder in (os.path.join(HERE, 'patcher'), os.path.join(HERE, '..', '..', '..', 'Patcher')):
        found = sorted(glob.glob(os.path.join(folder, '*', 'GA_Patcher.exe')), key=version)
        if found:
            return os.path.abspath(found[-1])
    return ''


def number(edition):
    """'0.169.0' / '0.169.1': of the installed game, else of the patcher"""
    made = [g['number'] for k, g in index()['games'].items() if k.startswith(edition + '_')]
    return min(made) if made else patcher_number(edition)


def patcher_number(edition):
    found = re.search(r'(\d+\.\d+)\.\d+', os.path.basename(os.path.dirname(patcher())))
    return f'{found[1]}.{1 if edition == "ace" else 0}' if found else ''


def patcher_mark():
    """changes when the patcher does: games made by an older one are offered again"""
    path = patcher()
    if not path:
        return ''
    info = os.stat(path)
    mark = path, info.st_size, info.st_mtime
    if mark not in seen:
        with open(path, 'rb') as f:
            seen[mark] = hashlib.md5(f.read()).hexdigest()
    return seen[mark]


def run_patcher(args, out, say, started):
    if shutil.disk_usage(ROOT).free < 11 << 30:
        raise ValueError('installing needs about 11 GB of free space on this drive for its temporary files')
    process = subprocess.Popen([patcher(), *args, out], stdout=subprocess.DEVNULL, stderr=subprocess.STDOUT, creationflags=gamesetup.NOWIN)
    started(process)
    log, told, began = os.path.join(WORK, 'ga_patch_log.txt'), 0, time.time()      # it has no console: follow its log
    lines = []
    while True:
        finished = process.poll() is not None
        if os.path.exists(log) and os.path.getmtime(log) >= began - 2:
            with open(log, encoding='utf-8', errors='replace') as f:
                lines = f.read().split('\n')[:-1]
            for line in lines[told:]:
                say(line)
            told = len(lines)
        if finished:
            break
        time.sleep(1)
    shutil.rmtree(os.path.join(WORK, 'ga_patch_work'), ignore_errors=True)
    if process.returncode or not os.path.exists(out):
        raise RuntimeError('the patcher stopped; its last lines above say why')
    if sum('matches the reference build' in line for line in lines) != 4:
        raise RuntimeError('the patched game does not match the reference build, so it was not installed')


# ---- what is installed
def index():
    try:
        with open(INDEX, encoding='utf-8') as f:
            return json.load(f)
    except (OSError, ValueError):
        return {'games': {}, 'intros': {}}


def save(content):
    os.makedirs(ROOT, exist_ok=True)
    with open(INDEX + '.new', 'w', encoding='utf-8') as f:
        json.dump(content, f, indent=1)
    os.replace(INDEX + '.new', INDEX)


def size_of(name):
    try:
        return os.path.getsize(os.path.join(ROOT, name))
    except OSError:
        return -1


def parts(content, name, size):
    """where a file's bytes lie: [[name in installed/, place, size], ...].  One that is kept once with others has several (pieces.py)"""
    return content.get('pieces', {}).get(name) or [[name, 0, size]]


def there(files):
    content = index()
    return all(size_of(name) == size or name in content.get('pieces', {}) and all(size_of(n) >= at + s for n, at, s in parts(content, name, size))
               for name, size, _ in files.values())


def game_key(edition, voice):
    return 'stock' if edition == 'stock' else f'{edition}_{voice}'


def have_game(edition, voice=None):
    """installed, in this voice or in any"""
    games = index()['games']
    keys = ['stock'] if edition == 'stock' else [game_key(edition, v) for v in ([voice] if voice else VOICES)]
    return any(k in games and there(games[k]['files']) for k in keys)


def have_intro(intro):
    entry = index()['intros'].get(intro)
    return have_game('stock') if intro in ('ga', 'none') else bool(entry) and there({'': entry})


def current(edition, voice):
    """installed by the patcher we have now"""
    return have_game(edition, voice) and index()['games'][game_key(edition, voice)]['patcher'] == patcher_mark()


def plan(good):
    """what Install would add, given the discs that are correct.  What is installed already can be built upon without its disc"""
    steps = [('stock', None)] if 'en' in good and not have_game('stock') else []
    steps += [('intro', i) for i, (disc, _, _) in INTROS.items() if disc in good and not have_intro(i)]
    if patcher() and ('en' in good or have_game('stock')):
        for voice in VOICES:                                 # Saving Ace is made from 0.169.0 with the same voices
            two = current('two', voice)
            if 'jp' in good and not two:
                steps.append(('two', voice))
                two = True
            if 'gb3' in good and two and not (current('ace', voice) and steps[-1:] != [('two', voice)]):
                steps.append(('ace', voice))
    return steps


def used_up(disc):
    """everything this disc adds is installed: it is not needed any more"""
    if disc == 'en':
        return have_game('stock')
    if disc == 'gb':
        return have_intro('gb')
    return all(current('two' if disc == 'jp' else 'ace', v) for v in VOICES) and (disc == 'gb3' or have_intro('gbr'))


# ---- installing
def keep_file(image, at, size, name, expect=None):
    """copy one file out of a disc image; returns [its name in installed/, size, md5]"""
    folder = os.path.join(ROOT, 'files')
    os.makedirs(folder, exist_ok=True)
    part = os.path.join(folder, 'part')
    digest, left = hashlib.md5(), size
    with open(image, 'rb') as f, open(part, 'wb') as g:
        f.seek(at)
        while left:
            block = f.read(min(left, 1 << 22))
            if not block:
                raise ValueError(f'{os.path.basename(image)} is incomplete')
            digest.update(block)
            g.write(block)
            left -= len(block)
    md5 = digest.hexdigest()
    if expect and md5 != expect:
        os.remove(part)
        raise ValueError(f'{name} on {os.path.basename(image)} is damaged or modified')
    entry = [f'files/{md5[:8]}_{name}', size, md5]
    if there({'': entry}):                                   # another game has the same file
        os.remove(part)
    else:
        os.replace(part, os.path.join(ROOT, entry[0]))
    return entry


def keep(key, image, skip=(), expect={}):
    """take a disc image apart; returns the game's entry for the index"""
    disc = read_disc(image)
    files = {path: keep_file(image, at, size, os.path.basename(path), expect.get(path))
             for path, (at, size) in disc['files'].items() if path not in skip}
    os.makedirs(os.path.join(ROOT, key), exist_ok=True)
    for name, data in (('head.bin', disc['head']), ('files.bin', disc['fst']), ('main.dol', disc['dol'])):
        with open(os.path.join(ROOT, key, name), 'wb') as f:
            f.write(data)
    return {'files': files, 'code': hashlib.md5(disc['dol']).hexdigest()[:8]}


def layout(key, files, start):
    """(file table with new places, [(place on the disc, size, name in installed/)]) for a game's files packed from start on"""
    with open(os.path.join(ROOT, key, 'files.bin'), 'rb') as f:
        fst = bytearray(f.read())
    at, places = (start + len(fst) + 0x7fff) & ~0x7fff, []
    for path, (n, _, _) in walk(fst).items():
        name, size, _ = files[path]
        struct.pack_into('>2I', fst, n * 12 + 4, at, size)
        places.append((at, size, name))
        at = (at + size + 0x7fff) & ~0x7fff
    return fst, places


def image(key):
    """a disc image of an installed game (with the original opening) for the patcher to work from"""
    content, target = index(), os.path.join(WORK, f'{key}_in.iso')
    files = {OPENING: content['games']['stock']['files'][OPENING], **content['games'][key]['files']}
    read = lambda *name: open(os.path.join(ROOT, *name), 'rb').read()
    head, system, dol = bytearray(read(key, 'head.bin')), read('stock', 'system.bin'), read(key, 'main.dol')
    dol_at = (0x440 + len(system) + 0xff) & ~0xff
    fst_at = (dol_at + len(dol) + 0xff) & ~0xff
    fst, places = layout(key, files, fst_at)
    struct.pack_into('>4I', head, 0x420, dol_at, fst_at, len(fst), len(fst))
    with open(target, 'wb') as f:
        for at, data in ((0, head), (0x440, system), (dol_at, dol), (fst_at, fst)):
            f.seek(at)
            f.write(data)
        for at, size, name in places:
            f.seek(at)
            for data in pieces.read(ROOT, parts(content, name, size)):
                f.write(data)
        f.truncate(FULL)
    return target


def tidy():
    """drop files no installed game uses any more (left by an update or an interrupted install)"""
    content, folder = index(), os.path.join(ROOT, 'files')
    used = {v[0] for g in content['games'].values() for v in g['files'].values()} | {v[0] for v in content['intros'].values()}
    shared = content.get('pieces', {})
    used = {n for name in used for n, _, _ in shared.get(name, [[name, 0, 0]])}
    for name in os.listdir(folder) if os.path.isdir(folder) else ():
        if f'files/{name}' not in used:
            os.remove(os.path.join(folder, name))


def share(say=print):
    """keep what the installed games have in common once: Grand Adventure+'s big files become lists of pieces of the stock
    game's and of one more file that holds what is new in them (4.3 GB become 1.5)"""
    content = index()
    stock = content['games'].get('stock', {}).get('files', {})
    big = sorted({tuple(v) for k, g in content['games'].items() if k != 'stock' for p, v in g['files'].items()
                  if p in ('oga2.apf', 'oga_bgm.afs') and v[0] != stock.get(p, [''])[0]})
    known = content.get('pieces', {})
    if not stock or not big or all(name in known for name, _, _ in big):
        return
    say('Keeping what the games share only once...')
    for name, size, _ in big:
        if size_of(name) != size:                            # shared before: whole again for a moment
            with open(os.path.join(ROOT, name), 'wb') as f:
                f.writelines(pieces.read(ROOT, parts(content, name, size)))
    pool = f'files/shared_{time.strftime("%Y%m%d_%H%M%S")}.bin'
    store = pieces.Store(ROOT, pool)
    try:
        for path in ('oga2.apf', 'oga_bgm.afs'):
            store.base(stock[path][0])
        made = {name: store.add(name) for name, _, _ in big}
    finally:
        store.close()
    for name, _, md5 in big:                                 # the whole files go only when the pieces are proven
        if pieces.md5(ROOT, made[name]) != md5:
            os.remove(os.path.join(ROOT, pool))
            raise ValueError(f'{name} could not be put together again; it is kept whole')
    content['pieces'] = made
    save(content)
    for name, _, _ in big:
        os.remove(os.path.join(ROOT, name))
    tidy()


def install(steps, discs, say=print, step=lambda text: None, started=lambda process: None):
    """do the steps of plan(); each is kept as soon as it is done, so an interrupted install goes on where it stopped"""
    os.makedirs(ROOT, exist_ok=True)
    shutil.rmtree(WORK, ignore_errors=True)
    os.makedirs(WORK)
    names = {'stock': 'Grand Adventure', 'two': f'Grand Adventure+ {patcher_number("two")}', 'ace': f'Saving Ace {patcher_number("ace")}'}
    voices = {'jp': 'Japanese voices', 'en': 'English voices'}
    try:
        for n, (kind, what) in enumerate(steps):
            content = index()
            text = (f'the {"Rush" if what == "gbr" else "Grand Battle"} opening' if kind == 'intro' else
                    names[kind] + (f', {voices[what]}' if what else ''))
            step(f'Installing {n + 1} of {len(steps)}: {text}')
            say(f'---- {n + 1} of {len(steps)}: {text}')
            if kind == 'intro':
                disc, path, md5 = INTROS[what]
                content['intros'][what] = keep_file(discs[disc], *read_disc(discs[disc])['files'][path], os.path.basename(path), md5)
                save(content)
                continue
            if kind == 'stock':
                entry = keep('stock', discs['en'], expect=MD5)
                with open(discs['en'], 'rb') as f:           # disc information and loader, for images made from the library
                    f.seek(0x2440)
                    size = 0x2000 + 0x20 + sum(struct.unpack_from('>2I', f.read(0x20), 0x14))
                    f.seek(0x440)
                    system = f.read(size)
                with open(os.path.join(ROOT, 'stock', 'system.bin'), 'wb') as f:
                    f.write(system)
                entry.update(number='', patcher='')
            else:
                out = os.path.join(WORK, f'{kind}_{what}.iso')
                source = image('stock' if kind == 'two' else f'two_{what}')
                if kind == 'ace':
                    args = ['--upgrade', source, discs['gb3']]
                else:
                    args = ['--cli', *(['--english'] if what == 'en' else []), '--intro', 'ga', source, discs['jp']]
                run_patcher(args, out, say, started)
                os.remove(source)
                entry = keep(f'{kind}_{what}', out, skip=[OPENING])
                os.remove(out)
                entry.update(number=patcher_number(kind), patcher=patcher_mark())
            content['games'][game_key(kind, what)] = entry
            save(content)
        step('Making the game program')
        build(say)
    finally:
        shutil.rmtree(WORK, ignore_errors=True)
        tidy()
    say('Installed. The discs are not needed to play.')


def build(say=print):
    """the program for everything that is installed"""
    share(say)
    games = index()['games']
    gamesetup.build({g['code']: os.path.join(ROOT, k, 'main.dol') for k, g in games.items()}, os.path.join(ROOT, 'stock', 'main.dol'), say)


# ---- playing
def help_line():
    """the new text for the Widescreen setting, made once from the installed game (helpline.py); '' = keep the old one"""
    name = 'installed/helpline.bin'
    target = os.path.join(HERE, name)
    try:
        if not os.path.exists(target):
            helpline.make(os.path.join(ROOT, index()['games']['stock']['files']['oga2.apf'][0]), target)
        return name
    except (OSError, KeyError, ValueError, IndexError, struct.error, zlib.error):
        return ''


def compose(edition, voice, intro):
    """write installed/current.disc for this choice; returns (game code, the list's path seen from the program's folder)"""
    content = index()
    key = game_key(edition, voice)
    game = content['games'][key]
    files = dict(game['files'])
    if edition != 'stock':
        files[OPENING] = content['games']['stock']['files'][OPENING] if intro in ('ga', 'none') else content['intros'][intro]
    with open(os.path.join(ROOT, key, 'head.bin'), 'rb') as f:
        head = bytearray(f.read())
    fst_at = 0x8000
    fst, places = layout(key, files, fst_at)
    struct.pack_into('>3I', head, 0x424, fst_at, len(fst), len(fst))
    lines = [f'0 {len(head)} 0 installed/current.head', f'{fst_at} {len(fst)} {len(head)} installed/current.head',
             *(f'{at + sum(p[2] for p in found[:n])} {length} {start} installed/{file}' for at, size, name in places
               for found in [parts(content, name, size)] for n, (file, start, length) in enumerate(found))]
    with open(os.path.join(ROOT, 'current.head'), 'wb') as f:
        f.write(head + fst)
    with open(os.path.join(ROOT, 'current.disc'), 'w', newline='\n') as f:
        f.write('\n'.join(['GA+ disc 1', *lines, '']))
    return game['code'], 'installed/current.disc'
