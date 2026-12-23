"""stdin: a boot report. stdout: the same, with function names put next to guest addresses on thread lines."""
import re, sys, bisect
syms = sorted((int(m[2], 16), m[1]) for m in (re.match(r'(\S+) = \.(?:text|init):0x(\w+);', l)
              for l in open('../ga_decomp/config/GOQE/symbols.txt')) if m)
addrs = [a for a, _ in syms]
def name(m):
    a = int(m[0], 16)
    return f'{syms[bisect.bisect_right(addrs, a) - 1][1]}' if 0x80003100 <= a < 0x80360000 else m[0]
files = [(276581848, 163231744, 'eventeng.afs'), (439813592, 111888384, 'movie/e3demo.sfd'), (551701976, 136693760, 'movie/oga2op.sfd'),
         (688395736, 414865607, 'oga2.apf'), (1103261344, 356710400, 'oga_bgm.afs'), (1459971744, 6496, 'opening.bnr')]   # stock US disc
def where(m):
    off = int(m[1], 16)
    return next((f'{n} +{off - o:#x}' for o, l, n in files if o <= off < o + l), m[0])
for line in sys.stdin:
    if line.startswith('[disc]'):
        line = re.sub(r'(0x\w+)$', where, line)
    sys.stdout.write(re.sub(r'\b80[0-9A-F]{6}\b', name, line) if line.startswith('  thread ') else line)
