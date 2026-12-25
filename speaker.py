"""Plays the game's sound (32 kHz, 16-bit stereo, read from a pipe) through Windows (winmm waveOut)."""
import collections
import ctypes as C
from ctypes import wintypes as W

RATE, CHUNK = 32000, 2560                    # 20 ms of stereo samples
DONE = 1
GOAL = 4                                     # blocks kept waiting (80 ms): what a slow moment of the game may use up


class Format(C.Structure):
    _fields_ = [('tag', W.WORD), ('channels', W.WORD), ('rate', W.DWORD), ('bytes_per_s', W.DWORD),
                ('align', W.WORD), ('bits', W.WORD), ('extra', W.WORD)]


class Header(C.Structure):
    _fields_ = [('data', C.c_void_p), ('length', W.DWORD), ('recorded', W.DWORD), ('user', C.c_size_t),
                ('flags', W.DWORD), ('loops', W.DWORD), ('next', C.c_void_p), ('reserved', C.c_size_t)]


class Speaker:
    def __init__(self, mute=False):
        self.mute = mute
        self.mm = C.WinDLL('winmm')
        self.h = C.c_void_p()
        f = Format(1, 2, RATE, RATE * 4, 4, 16, 0)
        error = self.mm.waveOutOpen(C.byref(self.h), W.UINT(-1), C.byref(f), None, None, 0)
        if error:
            raise OSError(f'waveOutOpen failed ({error})')
        self.queue = collections.deque()
        self.played = self.dropped = self.dry = 0
        self.depth = float(GOAL)

    def _queue(self, data):
        buf = C.create_string_buffer(data, len(data))
        head = Header(C.cast(buf, C.c_void_p), len(data))
        self.mm.waveOutPrepareHeader(self.h, C.byref(head), C.sizeof(head))
        self.mm.waveOutWrite(self.h, C.byref(head), C.sizeof(head))
        self.queue.append((head, buf))

    def _reap(self):
        while self.queue and self.queue[0][0].flags & DONE:
            head = self.queue.popleft()[0]
            self.mm.waveOutUnprepareHeader(self.h, C.byref(head), C.sizeof(head))

    def play(self, data):
        self._reap()
        if len(self.queue) > 12:             # more than a quarter second behind: skip to stay in step
            self.dropped += 1
            return
        if not self.queue:                   # ran dry: leave a little slack before starting again
            self.dry += self.played > 0
            self.depth = float(GOAL)
            self._queue(bytes(CHUNK * GOAL))
        self.depth += (len(self.queue) - self.depth) / 50        # over about a second
        # The PC's clock and the sound card's never agree exactly: one sample more or less in a block (0.16 %, not heard)
        # keeps the store from slowly running empty (a gap) or full (a skip).
        if self.depth < GOAL:
            data += data[-4:]
        elif self.depth > GOAL + 1 and len(data) > 4:
            data = data[:-4]
        self._queue(bytes(len(data)) if self.mute else data)
        self.played += 1

    def close(self):
        self.mm.waveOutReset(self.h)
        self._reap()
        self.mm.waveOutClose(self.h)

    def pump(self, pipe):
        """Play everything from a binary pipe until it ends, then close."""
        try:
            while True:
                data = pipe.read(CHUNK)
                if not data:
                    break
                self.play(data[:len(data) & ~3])
        finally:
            self.close()
