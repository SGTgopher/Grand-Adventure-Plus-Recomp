"""Keep big files that are mostly alike once: what a file shares with the ones before it is only pointed at, the rest goes into
one pool file.  A stored file is a list of pieces [name of the file it lies in, place there, size]; library.py keeps the lists
and writes them out for the game (runtime.c reads a disc made of such pieces), read() and copy() put them together again."""
import array, hashlib, os

BLOCK = 2048                                                 # files inside the game's archives start on such borders
SHORT = 32                                                   # a stretch shorter than this (64 KB) is not worth a jump: stored again


class Store:
    def __init__(self, root, pool):
        """root = folder of the names, pool = name of the pool file (made new)"""
        self.root, self.pool, self.first, self.hashes = root, pool, {}, {pool: array.array('Q')}
        self.out, self.size = open(os.path.join(root, pool), 'wb'), 0

    def _blocks(self, name):
        with open(os.path.join(self.root, name), 'rb') as f:
            while data := f.read(BLOCK << 11):
                for i in range(0, len(data), BLOCK):
                    yield data[i:i + BLOCK]

    @staticmethod
    def _hash(block):
        return int.from_bytes(hashlib.blake2b(block, digest_size=8).digest(), 'little')

    def base(self, name):
        """a file that stays as it is, for others to point at"""
        marks = self.hashes[name] = array.array('Q', map(self._hash, self._blocks(name)))
        for i, h in enumerate(marks):
            self.first.setdefault(h, (name, i))

    def add(self, name):
        """the list of pieces for this file; its new parts are written to the pool"""
        size = os.path.getsize(os.path.join(self.root, name))
        marks = array.array('Q', map(self._hash, self._blocks(name)))
        runs, i, n = [], 0, size // BLOCK                    # [name or None, place, first block, blocks]; a last part block is new
        while i < n:
            # going on where the last stretch ended is best, then where the last known one would be by now, then anywhere
            tries = [(r[0], r[1] + i - r[2]) for r in [r for r in runs[-3:] if r[0]][::-1]]
            found = self.first.get(marks[i])
            best = None, 0, 1
            for file, at in tries + ([found] if found else []):
                theirs, k = self.hashes[file], 0
                while i + k < n and at + k < len(theirs) and theirs[at + k] == marks[i + k]:
                    k += 1
                if k >= SHORT and k > best[2]:
                    best = file, at, k
            file, at, k = best
            if runs and runs[-1][0] is None and file is None:
                runs[-1][3] += k
            elif runs and file and runs[-1][0] == file and runs[-1][1] + runs[-1][3] == at:
                runs[-1][3] += k
            else:
                runs.append([file, at, i, k])
            i += k
        if size % BLOCK:
            if runs and runs[-1][0] is None:
                runs[-1][3] += 1
            else:
                runs.append([None, 0, n, 1])
        pieces = []
        with open(os.path.join(self.root, name), 'rb') as f:
            for file, at, start, count in runs:
                length = min(count * BLOCK, size - start * BLOCK)
                f.seek(start * BLOCK)
                if file:                                     # equal marks are not proof: compare
                    if not self._same(f, file, at * BLOCK, length):
                        file = None
                        f.seek(start * BLOCK)
                if file:
                    pieces.append([file, at * BLOCK, length])
                    continue
                self.out.seek(self.size)
                left = length
                while left:
                    data = f.read(min(left, 1 << 22))
                    self.out.write(data)
                    left -= len(data)
                pieces.append([self.pool, self.size, length])
                for k in range(count):
                    if (start + k) * BLOCK + BLOCK <= size:
                        self.hashes[self.pool].append(marks[start + k])
                        self.first.setdefault(marks[start + k], (self.pool, self.size // BLOCK + k))
                self.size += (length + BLOCK - 1) // BLOCK * BLOCK
                if length % BLOCK:                           # keep the marks in step with the places
                    self.hashes[self.pool].append(0)
        self.out.flush()
        return pieces

    def _same(self, f, file, at, length):
        with open(os.path.join(self.root, file), 'rb') as g:
            if file == self.pool:
                self.out.flush()
            g.seek(at)
            while length:
                a, b = f.read(min(length, 1 << 22)), g.read(min(length, 1 << 22))
                if a != b or not a:
                    return False
                length -= len(a)
        return True

    def close(self):
        self.out.close()


def read(root, pieces):
    """the file's bytes, in portions"""
    for name, at, size in pieces:
        with open(os.path.join(root, name), 'rb') as f:
            f.seek(at)
            while size:
                data = f.read(min(size, 1 << 22))
                if not data:
                    raise ValueError(f'{name} is incomplete')
                yield data
                size -= len(data)


def md5(root, pieces):
    h = hashlib.md5()
    for data in read(root, pieces):
        h.update(data)
    return h.hexdigest()
