"""Up to five named memory card images in saves/ (the card's name is its file name).  They are ordinary raw card images,
as Dolphin makes them, so they can be copied to and from other tools."""
import os, shutil, struct, time

import gamesetup

FOLDER = os.path.join(gamesetup.HERE, 'saves')
LIMIT = 5
BLOCK = 0x2000


def path(name):
    return os.path.join(FOLDER, name + '.raw')


def cards():
    if not os.path.isdir(FOLDER):
        return []
    return sorted((f[:-4] for f in os.listdir(FOLDER) if f.lower().endswith('.raw')), key=str.lower)


def check_name(name, renaming=None):
    """the cleaned-up name, or ValueError saying what is wrong with it"""
    name = name.strip().rstrip('.')
    if not name or len(name) > 32 or any(ch in '\\/:*?"<>|' or ord(ch) < 32 for ch in name):
        raise ValueError('a name needs 1 to 32 characters, without \\ / : * ? " < > |')
    if any(c.lower() == name.lower() and c != renaming for c in cards()):
        raise ValueError(f'there is already a save file called "{name}"')
    return name


def _room():
    if len(cards()) >= LIMIT:
        raise ValueError(f'there are already {LIMIT} save files; delete one first')


def _checksum(data):
    a = b = 0
    for (word,) in struct.iter_unpack('>H', data):
        a, b = (a + word) & 0xffff, (b + (word ^ 0xffff)) & 0xffff
    return struct.pack('>HH', 0 if a == 0xffff else a, 0 if b == 0xffff else b)


def blank():
    """a freshly formatted card of 251 blocks (the same as exi.c makes)"""
    size = 16 << 17
    card = bytearray(b'\xff' * size)
    card[:0x24] = bytes(0x24)
    struct.pack_into('>HH', card, 0x22, size >> 17, 0)
    struct.pack_into('>H', card, 0x1fa, 0)
    card[0x1fc:0x200] = _checksum(card[:0x1fc])
    for k in range(2):
        d = (1 + k) * BLOCK
        struct.pack_into('>H', card, d + 0x1ffa, k)
        card[d + 0x1ffc:d + 0x2000] = _checksum(card[d:d + 0x1ffc])
        t = (3 + k) * BLOCK
        card[t:t + BLOCK] = bytes(BLOCK)
        struct.pack_into('>HHH', card, t + 4, k, size // BLOCK - 5, 4)
        card[t:t + 4] = _checksum(card[t + 4:t + BLOCK])
    return bytes(card)


def create(name):
    _room()
    name = check_name(name)
    os.makedirs(FOLDER, exist_ok=True)
    with open(path(name), 'xb') as f:
        f.write(blank())
    return name


def check_image(source):
    size = os.path.getsize(source)
    with open(source, 'rb') as f:
        head = f.read(0x24)
    if not (64 * BLOCK <= size <= 128 << 17) or size % (64 * BLOCK) or struct.unpack_from('>H', head, 0x22)[0] != size >> 17:
        raise ValueError('not a memory card image (.raw); single saves (.gci) cannot be imported')


def import_image(source, name):
    """copies the image: the file you picked is not changed"""
    _room()
    check_image(source)
    name = check_name(name)
    os.makedirs(FOLDER, exist_ok=True)
    shutil.copyfile(source, path(name))
    return name


def read_save(source):
    """a .gci file: the 64-byte directory entry and the blocks it describes"""
    with open(source, 'rb') as f:
        data = f.read((2043 + 1) * BLOCK)
    blocks = (len(data) - 64) // BLOCK
    if blocks < 1 or (len(data) - 64) % BLOCK or struct.unpack_from('>H', data, 0x38)[0] != blocks:
        raise ValueError('not a .gci save, or the file is damaged')
    return data[:64], data[64:]


def import_save(source, name):
    """a new card holding just the .gci save; the .gci is not changed"""
    _room()
    entry, data = read_save(source)
    blocks = len(data) // BLOCK
    card = bytearray(blank())
    free = len(card) // BLOCK - 5
    if blocks > free:
        raise ValueError(f'the save needs {blocks} blocks and a card here holds {free}')
    name = check_name(name)
    new = bytearray(entry)
    struct.pack_into('>H', new, 0x36, 5)                         # the save starts at the first data block
    card[5 * BLOCK:(5 + blocks) * BLOCK] = data
    for copy in (0, 1):                                          # both copies of the directory and block table
        d, t = (1 + copy) * BLOCK, (3 + copy) * BLOCK
        card[d:d + 64] = new
        card[d + 0x1ffc:d + 0x2000] = _checksum(card[d:d + 0x1ffc])
        for i in range(blocks):
            struct.pack_into('>H', card, t + 0x0a + 2 * i, 6 + i if i + 1 < blocks else 0xffff)
        struct.pack_into('>HH', card, t + 6, free - blocks, 4 + blocks)
        card[t:t + 4] = _checksum(card[t + 4:t + BLOCK])
    os.makedirs(FOLDER, exist_ok=True)
    with open(path(name), 'xb') as f:
        f.write(card)
    return name


# ---- one save for every build.  The stock game and Grand Adventure+ keep the same data in it (the added characters have no
# records); each only looks for its own game code, so the save is given the code of the build about to start.
CODES = {True: b'GOQEAF', False: b'GOXEAF'}                      # stock?


def _tables(card):
    """([places of the good copies of the directory], [the same for the block table]), the newest first.  The console
    writes the two at different times, so the newest of each need not lie side by side"""
    dirs = [(struct.unpack_from('>H', card, d + 0x1ffa)[0], d) for d in (BLOCK, 2 * BLOCK)
            if card[d + 0x1ffc:d + 0x2000] == _checksum(card[d:d + 0x1ffc])]
    bats = [(struct.unpack_from('>H', card, t + 4)[0], t) for t in (3 * BLOCK, 4 * BLOCK)
            if card[t:t + 4] == _checksum(card[t + 4:t + BLOCK])]
    if not dirs or not bats:
        raise ValueError('the card is damaged or not formatted')
    return [d for _, d in sorted(dirs, reverse=True)], [t for _, t in sorted(bats, reverse=True)]


def _find(card, d, t, code):
    """(place of the save's directory entry, its blocks, time it was written) or None"""
    for at in range(d, d + 127 * 64, 64):
        if card[at:at + 6] == code:
            when, first, count = struct.unpack_from('>I', card, at + 0x28)[0], *struct.unpack_from('>HH', card, at + 0x36)
            blocks = [first]
            while len(blocks) < count and 5 <= blocks[-1] < len(card) // BLOCK:
                blocks.append(struct.unpack_from('>H', card, t + 0x0a + 2 * (blocks[-1] - 5))[0])
            if len(set(blocks)) != count or not all(5 <= b < len(card) // BLOCK for b in blocks):
                raise ValueError('the save on this card is damaged')
            return at, blocks, when
    return None


def _write(name, card):
    with open(path(name) + '.new', 'wb') as f:
        f.write(card)
    os.replace(path(name) + '.new', path(name))


def two_saves(name):
    """None, or for a card with a stock and a Grand Adventure+ save: (when the stock one was written, when the other was)"""
    with open(path(name), 'rb') as f:
        card = f.read()
    (d, *_), (t, *_) = _tables(card)
    one, other = (_find(card, d, t, CODES[k]) for k in (True, False))
    return (one[2], other[2]) if one and other else None


def fit(name, stock):
    """make the card's save the one this build looks for; a card with one save for each is left as it is"""
    with open(path(name), 'rb') as f:
        card = bytearray(f.read())
    (d, *_), (t, *_) = _tables(card)
    if _find(card, d, t, CODES[stock]) or not _find(card, d, t, CODES[not stock]):
        return False
    for d in _tables(card)[0]:                                   # in both copies of the directory
        for at in range(d, d + 127 * 64, 64):
            if card[at:at + 6] == CODES[not stock]:
                card[at:at + 6] = CODES[stock]
        card[d + 0x1ffc:d + 0x2000] = _checksum(card[d:d + 0x1ffc])
    _write(name, card)
    return True


def keep_one(name, stock):
    """a card with two saves: keep the stock one or the other for every build.  Returns where the card as it was is kept"""
    with open(path(name), 'rb') as f:
        card = bytearray(f.read())
    (d, *_), (t, *_) = _tables(card)
    at, blocks, _ = _find(card, d, t, CODES[not stock])
    aside = _aside(name)
    shutil.copyfile(path(name), aside)
    card[at:at + 64] = b'\xff' * 64
    for b in blocks:
        struct.pack_into('>H', card, t + 0x0a + 2 * (b - 5), 0)
    struct.pack_into('>H', card, t + 6, struct.unpack_from('>H', card, t + 6)[0] + len(blocks))
    count = struct.unpack_from('>H', card, d + 0x1ffa)[0], struct.unpack_from('>H', card, t + 4)[0]
    for copy in (0, 1):                                          # both copies say the same now
        struct.pack_into('>H', card, d + 0x1ffa, (count[0] + copy) & 0xffff)
        struct.pack_into('>H', card, t + 4, (count[1] + copy) & 0xffff)
        card[d + 0x1ffc:d + 0x2000] = _checksum(card[d:d + 0x1ffc])
        card[t:t + 4] = _checksum(card[t + 4:t + BLOCK])
        if copy == 0:
            d2, t2 = 3 * BLOCK - d, 7 * BLOCK - t
            card[d2:d2 + BLOCK], card[t2:t2 + BLOCK] = card[d:d + BLOCK], card[t:t + BLOCK]
    _write(name, card)
    return aside


def _aside(name):
    folder = os.path.join(FOLDER, 'deleted')
    os.makedirs(folder, exist_ok=True)
    return os.path.join(folder, f'{name} {time.strftime("%Y-%m-%d %H%M%S")}.raw')


def rename(old, new):
    new = check_name(new, renaming=old)
    if new != old:
        os.rename(path(old), path(new))
    return new


def delete(name):
    """moved aside, not destroyed: returns where it went"""
    target = _aside(name)
    os.rename(path(name), target)
    return target
