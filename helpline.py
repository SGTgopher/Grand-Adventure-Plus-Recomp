"""The help line of the Widescreen setting on Grand Adventure+'s Options screen says "Stretch 2D elements." here (what the setting does
on the PC).  Its letters are cut from the menu texts of the player's own installed game: this file only knows where they are.

make(oga2.apf, file) writes 232 x 24 pixels, one byte of coverage each (HELPLINE, texture_for in gpu.c)."""
import struct
import zlib

WIDTH, HEIGHT, SPACE = 232, 24, 7
OPTIONS = 'OPTION_STR.PAC', 'ENG_STR_HELP.TPL'
STAGES = 'STAGE_SEL_MAIN.PAC', 'ENG_STR_STAGESEL_HELP.TPL'
TEXT = 'Stretch 2D elements.'
# letter: (picture of the Options texts, x, width)
LETTERS = {'S': (1, 60, 10), 't': (0, 214, 6), 'r': (5, 225, 6), 'e': (5, 57, 9), 'c': (1, 37, 9), 'h': (5, 149, 10), '2': (3, 295, 10),
           'l': (2, 245, 5), 'm': (5, 462, 12), 'n': (5, 86, 9), 's': (5, 106, 8), '.': (5, 626, 4)}
CAPITAL_D = 10, 338, 5, 10, 13                               # no D there: from the stage texts (picture, x, y, width, height), made 14 high


def unlz(src):
    """the game's own packing of directories"""
    out, at = bytearray(), 2
    flags, left = src[0] | src[1] << 8, 16

    def bit():
        nonlocal flags, left, at
        b, flags, left = flags & 1, flags >> 1, left - 1
        if not left:
            flags, left = (src[at] | src[at + 1] << 8 if at + 1 < len(src) else 0), 16
            at += 2
        return b
    while True:
        if bit():
            out.append(src[at])
            at += 1
            continue
        if not bit():
            n = bit() * 2
            n += 2 + bit()
            back = -src[at]
            at += 1
        else:
            a, b = src[at], src[at + 1]
            at += 2
            back, n = -(a | b >> 3 << 8), (b & 7) + 2
            if b & 7 == 0:
                n = src[at] + 1
                at += 1
                if n == 1:
                    return bytes(out)
                if n == 2:
                    continue
        for _ in range(n):
            out.append(out[back])


def directory(data, at):
    size, packed = struct.unpack_from('<2I', data, at + 4)
    d = unlz(data[at + 32:at + 32 + packed])
    if len(d) != size:
        raise ValueError('unexpected archive')
    return d, packed


def member(apf, pack, name):
    """one file of a pack in the archive, unpacked"""
    with open(apf, 'rb') as f:
        d, _ = directory(f.read(0x5800), 0x800)
        k = d.index(pack.encode() + b'\0')
        sector, size = struct.unpack_from('>2I', d, k - 8)
        f.seek(0x5800 + sector * 0x800)
        p = f.read(size)
    d, _ = directory(p, 0x20)
    k = d.index(name.encode() + b'\0') - 28
    at = 0x20 + (struct.unpack_from('<I', p, 0x18)[0] + 31) // 32 * 32 + 32 * struct.unpack_from('<I', d, k)[0]
    return zlib.decompress(p[at + 32:at + 32 + struct.unpack_from('<I', p, at + 8)[0]])


def picture(tpl, n):
    """(width, rows of coverage) of a 16-colour picture"""
    ih, ph = struct.unpack_from('>2I', tpl, struct.unpack_from('>I', tpl, 8)[0] + 8 * n)
    h, w, fmt, at = struct.unpack_from('>2H2I', tpl, ih)
    count, _, _, kind, pal = struct.unpack_from('>HBBII', tpl, ph)
    if fmt != 8 or kind != 2:
        raise ValueError('unexpected picture')
    alpha = [255 if v >> 15 else (v >> 12 & 7) * 255 // 7 for v in struct.unpack_from(f'>{count}H', tpl, pal)] + [0] * 16
    rows = [bytearray((w + 7) // 8 * 8) for _ in range((h + 7) // 8 * 8)]
    for ty in range(0, h, 8):
        for tx in range(0, w, 8):
            for y in range(8):
                for x in range(0, 8, 2):
                    rows[ty + y][tx + x], rows[ty + y][tx + x + 1] = alpha[tpl[at] >> 4], alpha[tpl[at] & 15]
                    at += 1
    return rows


def taller(rows, w, h, height):
    """a letter w x h made `height` high, the width with it"""
    width = round(w * height / h)

    def at(i, n, m):
        p = min(max((i + .5) * m / n - .5, 0), m - 1)
        return int(p), min(int(p) + 1, m - 1), p - int(p)
    out = []
    for y in range(height):
        a, b, v = at(y, height, h)
        line = []
        for x in range(width):
            c, d, u = at(x, width, w)
            line.append(round((rows[a][c] * (1 - u) + rows[a][d] * u) * (1 - v) + (rows[b][c] * (1 - u) + rows[b][d] * u) * v))
        out.append(bytes(line))
    return out


def make(apf, target):
    options = member(apf, *OPTIONS)
    pictures = {n: picture(options, n) for n in {v[0] for v in LETTERS.values()}}
    glyph = {c: [row[x:x + w] for row in pictures[n][:HEIGHT]] for c, (n, x, w) in LETTERS.items()}
    n, x, y, w, h = CAPITAL_D
    rows = [row[x:x + w] for row in picture(member(apf, *STAGES), n)[y:y + h]]
    d = taller(rows, w, h, 14)
    glyph['D'] = [bytes(len(d[0]))] * 5 + d + [bytes(len(d[0]))] * 5
    out, x = [bytearray(WIDTH) for _ in range(HEIGHT)], 3
    for c in TEXT:
        if c == ' ':
            x += SPACE
            continue
        for row, line in zip(out, glyph[c]):
            row[x:x + len(line)] = line
        x += len(glyph[c][0]) + 1
    with open(target, 'wb') as f:
        f.write(b''.join(out))
