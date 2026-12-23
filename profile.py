"""Summarise frames/prof.bin (see prof.c). Run inside WSL: python3 profile.py [rows]"""
import array, bisect, collections, os, re, subprocess, sys
pcs = array.array('Q', open('frames/prof.bin', 'rb').read())
maps = []
for line in open('frames/prof.maps'):
    f = line.split()
    lo, hi = (int(x, 16) for x in f[0].split('-'))
    maps.append((lo, hi, int(f[2], 16), f[5] if len(f) > 5 else '?'))
def table(path):
    syms = []
    for flag in ([], ['-D']):
        for line in subprocess.run(['nm', '-n', '--defined-only', *flag, path], capture_output=True, text=True).stdout.splitlines():
            p = line.split()
            if len(p) == 3 and p[1] in 'tTwWi':
                syms.append((int(p[0], 16), p[2]))
    return sorted(syms)
guest = {}
for line in open('../ga_decomp/config/GOQE/symbols.txt'):
    m = re.match(r'(\S+) = \.\w+:0x(\w+); // type:function', line)
    if m: guest['f_' + m[2]] = m[1]
tables, by_mod, by_fn = {}, collections.Counter(), collections.Counter()
base = {}
for m in maps: base[m[3]] = min(base.get(m[3], 1 << 64), m[0] - m[2])
def resolve(pc):
    for lo, hi, off, path in maps:
        if lo <= pc < hi:
            mod = os.path.basename(path)
            name = '?'
            if path.startswith('/'):
                if path not in tables: tables[path] = table(path)
                t = tables[path]
                at = pc if base[path] == 0x400000 else pc - base[path]
                i = bisect.bisect_right(t, (at, '~')) - 1
                if i >= 0: name = t[i][1]
            if mod == 'boot' and name.startswith('f_'): mod, name = 'game code', guest.get(name, name)
            return mod, name
    return '?', '?'
cache, stacks = {}, collections.Counter()
for s in range(0, len(pcs), 10):
    chain = []
    for pc in pcs[s:s + 10]:
        if not pc: break
        if pc not in cache: cache[pc] = resolve(pc)
        chain.append(cache[pc])
    by_mod[chain[0][0]] += 1
    by_fn[chain[0]] += 1
    if chain[0][1].split('@')[0] in ('poll', 'clock_nanosleep', 'ioctl'):
        stacks[' < '.join(n.split('@')[0][:28] for m, n in chain[:9] if n != '?')] += 1
total = len(pcs) // 10
print(total, 'samples (1 ms each)')
for m, n in by_mod.most_common(12): print(f'{100 * n / total:5.1f}%  {m}')
print()
for (m, name), n in by_fn.most_common(int(sys.argv[1]) if len(sys.argv) > 1 else 40): print(f'{100 * n / total:5.1f}%  {m:22.22} {name}')
print()
for k, v in stacks.most_common(8): print(f'{100 * v / total:5.1f}%  {k}')
