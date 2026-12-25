"""Static lifter proof of concept: GameCube PowerPC (main.dol) -> C. One C function per guest function.

  python -I lift.py [--dol a.dol[,b.dol...]] [--out out]     lift every function in the DOLs, write the C and print coverage
Several DOLs (stock, Grand Adventure+, its voices) become one program: a function they share is written once, one that differs
once for each version of it, and `variant` (set at the start, see boot.c) picks.  DOLs with the same code are the same variant;
which is which goes to out/variants.txt.
Function boundaries of the stock game come from ga_decomp's symbols.txt; code bytes come from the DOL itself, stock
or patched.  A patched DOL keeps new code outside those functions (added sections, unused space) and hooks into it
with branches: branches are followed there and back, so the hook's code becomes part of the function it patches.
"""
import bisect, collections, os, re, struct, sys

HERE = os.path.dirname(os.path.abspath(__file__))
def arg(name, default):
    return sys.argv[sys.argv.index(name) + 1] if name in sys.argv else default


DOLS = arg('--dol', os.path.join(HERE, '..', 'ga_decomp', 'orig', 'GOQE', 'main.dol')).split('|')
SYMS = os.path.join(HERE, 'symbols.txt')                       # the program's own copy, if it travels without ga_decomp
if not os.path.exists(SYMS):
    SYMS = os.path.join(HERE, '..', 'ga_decomp', 'config', 'GOQE', 'symbols.txt')
OUT = arg('--out', os.path.join(HERE, 'out'))
STOCK = arg('--stock', DOLS[0])                                    # the stock game's main.dol, when --dol is a patched one

# The company logos before the opening movie.  Grand Adventure+ keeps the code and cuts every timer to one frame and every
# brightness to nothing; these are its instructions.  Both versions are compiled, and show_logos (runtime.c) picks one.
LOGOS_CUT = {0x8017a584: 0x2c000001, 0x8017a5fc: 0x2c000001, 0x8017a614: 0xc022b044, 0x8017a620: 0x38c00001, 0x8017a708: 0x38c00001,
             0x8017a70c: 0xc042b044, 0x8017a758: 0x2c000001, 0x8017a770: 0xc022b044, 0x8017a77c: 0x38c00001, 0x8017a818: 0x2c000001,
             0x8017a844: 0x38c00001, 0x8017a848: 0xc042b044, 0x8017a89c: 0x2c000001, 0x8017a8c8: 0xc022b044, 0x8017a8d4: 0x38c00001,
             0x8017a92c: 0x38c00001, 0x8017a930: 0xc042b044, 0x8017a9b4: 0x38000000, 0x8017a9d8: 0x2c000001, 0x8017ac3c: 0xc002b044,
             0x8017ac48: 0x38600000, 0x8017ac80: 0xc002b044, 0x8017aca8: 0xc002b044, 0x8017acb4: 0x38600000}
logos_full = {}                                                # the stock instructions there


def own_widescreen(d):
    """Grand Adventure+ has a Widescreen setting (Off / 3D / 3D+2D) that squeezes the picture for a 16:9 television.  Here the
    launcher's display choice does that, so the setting is made to say only whether 2D is stretched over the width: Off or On
    (gpu.c does it).  d = the main.dol of our own copy; one without the setting (stock) is left alone."""
    word = lambda *v: struct.pack(f'>{len(v)}I', *(x & 0xffffffff for x in v))
    li = lambda r, v: 0x38000000 | r << 21 | v & 0xffff
    edits = [
        (word(li(5, 0), 0x80cd8850), 16, word(0x88a60728, 0x54a5efbe), word(0x88a60728, li(5, 0))),             # never squeeze
        (word(3, 41, 42), 0, word(3, 41, 42), word(3, 3, 2)),                                                   # list value now
        (word(*[0xbe333333] * 3), 0, word(*[0xbe333333] * 3), struct.pack('>3f', *[-0.075 - 0.05] * 3)),        # two choices high
        (word(23, 61, 62), 0, word(23, 61, 62), word(23, 23, 22)),                                              # pictures: Off, On
        (word(li(0, 41)), 0, word(li(0, 41)), word(li(0, 2))), (word(li(0, 42)), 0, word(li(0, 42)), word(li(0, -1))),    # the list
        (word(li(7, 1), 0x2c000029), 0, word(li(7, 1), 0x2c000029), word(li(7, 2), 0x2c000002)),                # what a choice sets
    ]
    here = d.find(edits[1][0])
    if here < 0:
        return d
    d = bytearray(d)
    for mark, skip, old, new in edits:
        at = d.find(mark, here - 64)
        while at >= 0 and d[at + skip:at + skip + len(old)] != old:
            at = d.find(mark, at + 4)
        if not here - 64 <= at < here + 0xc00:
            raise SystemExit('the Widescreen setting is not as expected: ' + mark.hex())
        d[at + skip:at + skip + len(old)] = new
    return bytes(d)


def load(path):
    d = open(STOCK, 'rb').read()
    first, start = struct.unpack_from('>I', d, 4)[0], struct.unpack_from('>I', d, 0x4c)[0]      # its second code section
    logos_full.update({a: struct.unpack_from('>I', d, a - start + first)[0] for a in LOGOS_CUT})
    d = open(path, 'rb').read()
    if '--own' in sys.argv:                                    # this is our own copy, the one that will run: change it for the PC
        d = own_widescreen(d)
        open(path, 'wb').write(d)
    h = struct.unpack('>57I', d[:0xE4])
    secs = [(h[i], h[18 + i], h[36 + i]) for i in range(18) if h[36 + i]]
    words = {}
    for off, addr, size in secs:
        for k in range(0, size & ~3, 4):
            words[addr + k] = struct.unpack_from('>I', d, off + k)[0]
    funcs = {}
    for line in open(SYMS, encoding='utf-8'):
        m = re.match(r'(\S+) = \.(?:init|text):0x(\w+); // type:function size:0x(\w+)', line)
        if m and int(m[3], 16):
            funcs[int(m[2], 16)] = (m[1], int(m[3], 16))
    return words, secs, funcs


def sdata_bases(words):
    """r2/r13 as __init_registers sets them (lis rN; ori rN)."""
    out = {}
    for reg in (2, 13):
        for a, w in words.items():
            n = words.get(a + 4, 0)
            if w >> 16 == 0x3C00 | reg << 5 and n >> 16 == 0x6000 | reg << 5 | reg:
                out[reg] = (w & 0xffff) << 16 | (n & 0xffff)
                break
    return out


class Unsupported(Exception):
    pass


def s16(v):
    return v - 0x10000 if v & 0x8000 else v


def mask(mb, me):
    a, b = 0xffffffff >> mb, (0xffffffff << (31 - me)) & 0xffffffff
    return (a & b) if mb <= me else (a | b)


def translate(pc, w, own, tables):
    """C statements for one instruction."""
    op = w >> 26
    d, a, b = (w >> 21) & 31, (w >> 16) & 31, (w >> 11) & 31
    fc = (w >> 6) & 31
    simm, uimm = s16(w & 0xffff), w & 0xffff
    dot = w & 1
    R, F, P = (lambda i: f'c->r[{i}]'), (lambda i: f'c->f[{i}]'), (lambda i: f'c->ps1[{i}]')
    ra0 = R(a) if a else '0u'
    ea_d = f'({ra0} + {simm}u)' if a else f'{simm & 0xffffffff}u'
    ea_x = f'({ra0} + {R(b)})'
    rcd = lambda reg: f' rc(c, {R(reg)});' if dot else ''

    def target_stmt(t, link):
        if link:
            return f'c->lr = {pc + 4:#x}u; f_{t:08X}(c);'
        if t in own:
            return f'POLL(c); goto L_{t:08X};' if t <= pc else f'goto L_{t:08X};'
        return f'f_{t:08X}(c); return;'

    # ---- branches
    if op == 18:
        li = w & 0x03fffffc
        li -= 0x04000000 if li & 0x02000000 else 0
        t = li if w & 2 else pc + li
        return target_stmt(t & 0xffffffff, w & 1)
    if op in (16, 19) and (op == 16 or (w >> 1) & 0x3ff in (16, 528)):
        bo, bi, lk = d, a, w & 1
        conds = []
        pre = ''
        if not bo & 4:
            pre = 'c->ctr--; '
            conds.append('c->ctr == 0' if bo & 2 else 'c->ctr != 0')
        if not bo & 16:
            conds.append(f'{"" if bo & 8 else "!"}crbit(c, {bi})')
        if op == 16:
            bd = s16(w & 0xfffc)
            body = target_stmt((bd if w & 2 else pc + bd) & 0xffffffff, lk)
        elif (w >> 1) & 0x3ff == 16:          # bclr
            body = f'{{ uint32_t t = c->lr; c->lr = {pc + 4:#x}u; dispatch(c, t); }}' if lk else 'return;'
        elif lk:                              # bcctrl
            body = f'c->lr = {pc + 4:#x}u; dispatch(c, c->ctr);'
        else:                                 # bcctr: jump table or tail call
            cases = ''.join(f' case {t:#x}u: goto L_{t:08X};' for t in tables)
            body = f'switch (c->ctr) {{{cases} default: dispatch(c, c->ctr); return; }}'
        return pre + (f'if ({" && ".join(conds)}) {{ {body} }}' if conds else body)

    # ---- D-form integer
    if op == 14: return f'{R(d)} = {ra0} + {simm}u;'
    if op == 15: return f'{R(d)} = {ra0} + {(uimm << 16) & 0xffffffff:#x}u;'
    if op == 7: return f'{R(d)} = {R(a)} * {simm}u;'
    if op == 8: return f'{R(d)} = addc(c, ~{R(a)}, {simm}u, 1);'
    if op == 12: return f'{R(d)} = addc(c, {R(a)}, {simm}u, 0);'
    if op == 13: return f'{R(d)} = addc(c, {R(a)}, {simm}u, 0); rc(c, {R(d)});'
    if op == 10: return f'cmpu(c, {d >> 2}, {R(a)}, {uimm}u);'
    if op == 11: return f'cmps(c, {d >> 2}, (int32_t){R(a)}, {simm});'
    if op in (24, 25): return f'{R(a)} = {R(d)} | {uimm << (16 if op == 25 else 0):#x}u;'
    if op in (26, 27): return f'{R(a)} = {R(d)} ^ {uimm << (16 if op == 27 else 0):#x}u;'
    if op in (28, 29): return f'{R(a)} = {R(d)} & {uimm << (16 if op == 29 else 0):#x}u; rc(c, {R(a)});'
    if op in (20, 21, 23):
        mb, me = fc, (w >> 1) & 31
        m = mask(mb, me)
        if op == 21: return f'{R(a)} = rotl({R(d)}, {b}) & {m:#x}u;' + rcd(a)
        if op == 23: return f'{R(a)} = rotl({R(d)}, {R(b)}) & {m:#x}u;' + rcd(a)
        return f'{R(a)} = (rotl({R(d)}, {b}) & {m:#x}u) | ({R(a)} & {~m & 0xffffffff:#x}u);' + rcd(a)
    loads = {32: ('r32', 4), 34: ('r8', 1), 40: ('r16', 2), 42: ('s16', 2)}
    if op & ~1 in loads:
        fn, _ = loads[op & ~1]
        val = f'(uint32_t)(int16_t)r16(c, ea)' if fn == 's16' else f'{fn}(c, ea)'
        upd = f' {R(a)} = ea;' if op & 1 else ''
        return f'{{ uint32_t ea = {ea_d}; {R(d)} = {val};{upd} }}'
    stores = {36: 'w32', 38: 'w8', 44: 'w16'}
    if op & ~1 in stores:
        upd = f' {R(a)} = ea;' if op & 1 else ''
        return f'{{ uint32_t ea = {ea_d}; {stores[op & ~1]}(c, ea, {R(d)});{upd} }}'
    if op == 46: return ' '.join(f'c->r[{i}] = r32(c, {ea_d} + {4 * (i - d)}u);' for i in range(d, 32))
    if op == 47: return ' '.join(f'w32(c, {ea_d} + {4 * (i - d)}u, c->r[{i}]);' for i in range(d, 32))
    if op in range(48, 56):
        upd = f' {R(a)} = ea;' if op & 1 else ''
        body = {48: f'{F(d)} = {P(d)} = u2f(r32(c, ea));', 50: f'{F(d)} = u2d(r64(c, ea));',
                52: f'w32(c, ea, f2u({F(d)}));', 54: f'w64(c, ea, d2u({F(d)}));'}[op & ~1]
        return f'{{ uint32_t ea = {ea_d}; {body}{upd} }}'
    if op in (56, 57, 60, 61):                      # psq_l, psq_lu, psq_st, psq_stu
        off = w & 0xfff
        off -= 0x1000 if off & 0x800 else 0
        one, q = (w >> 15) & 1, (w >> 12) & 7
        return psq(op >= 60, d, f'({ra0} + {off}u)', one, q, a if op & 1 else None)

    xo = (w >> 1) & 0x3ff
    if op == 31:
        x9 = xo & 0x1ff
        arith = {266: f'{R(a)} + {R(b)}', 40: f'{R(b)} - {R(a)}', 235: f'{R(a)} * {R(b)}',
                 75: f'(uint32_t)(((int64_t)(int32_t){R(a)} * (int32_t){R(b)}) >> 32)',
                 11: f'(uint32_t)(((uint64_t){R(a)} * {R(b)}) >> 32)', 104: f'0u - {R(a)}',
                 459: f'({R(b)} ? {R(a)} / {R(b)} : 0u)', 491: f'divw({R(a)}, {R(b)})',
                 10: f'addc(c, {R(a)}, {R(b)}, 0)', 8: f'addc(c, ~{R(a)}, {R(b)}, 1)',
                 138: f'addc(c, {R(a)}, {R(b)}, c->ca)', 136: f'addc(c, ~{R(a)}, {R(b)}, c->ca)',
                 202: f'addc(c, {R(a)}, 0, c->ca)', 200: f'addc(c, ~{R(a)}, 0, c->ca)',
                 234: f'addc(c, {R(a)}, 0xffffffffu, c->ca)', 232: f'addc(c, ~{R(a)}, 0xffffffffu, c->ca)'}
        if x9 in arith and xo not in (339, 467, 371, 747):
            return f'{R(d)} = {arith[x9]};' + rcd(d)
        logic = {28: f'{R(d)} & {R(b)}', 444: f'{R(d)} | {R(b)}', 316: f'{R(d)} ^ {R(b)}', 124: f'~({R(d)} | {R(b)})',
                 476: f'~({R(d)} & {R(b)})', 60: f'{R(d)} & ~{R(b)}', 412: f'{R(d)} | ~{R(b)}', 284: f'~({R(d)} ^ {R(b)})',
                 24: f'(({R(b)} & 32) ? 0u : {R(d)} << ({R(b)} & 31))', 536: f'(({R(b)} & 32) ? 0u : {R(d)} >> ({R(b)} & 31))',
                 792: f'sraw(c, {R(d)}, {R(b)})', 824: f'sraw(c, {R(d)}, {b})', 26: f'cntlz({R(d)})',
                 954: f'(uint32_t)(int8_t){R(d)}', 922: f'(uint32_t)(int16_t){R(d)}'}
        if xo in logic:
            return f'{R(a)} = {logic[xo]};' + rcd(a)
        if xo == 0: return f'cmps(c, {d >> 2}, (int32_t){R(a)}, (int32_t){R(b)});'
        if xo == 32: return f'cmpu(c, {d >> 2}, {R(a)}, {R(b)});'
        xl = {23: f'r32(c, ea)', 87: f'r8(c, ea)', 279: f'r16(c, ea)', 343: f'(uint32_t)(int16_t)r16(c, ea)',
              534: f'__builtin_bswap32(r32(c, ea))', 790: f'__builtin_bswap16((uint16_t)r16(c, ea))', 20: f'r32(c, ea)'}
        if xo in xl or xo - 32 in (23, 87, 279, 343):
            upd = xo not in xl
            return f'{{ uint32_t ea = {ea_x}; {R(d)} = {xl[xo - 32 if upd else xo]};{f" {R(a)} = ea;" if upd else ""} }}'
        xs = {151: 'w32', 215: 'w8', 407: 'w16'}
        if xo in xs or xo - 32 in xs:
            upd = xo not in xs
            return f'{{ uint32_t ea = {ea_x}; {xs[xo - 32 if upd else xo]}(c, ea, {R(d)});{f" {R(a)} = ea;" if upd else ""} }}'
        if xo == 150: return f'w32(c, {ea_x}, {R(d)}); setcr(c, 0, 2);'
        if xo == 662: return f'w32(c, {ea_x}, __builtin_bswap32({R(d)}));'
        if xo == 918: return f'w16(c, {ea_x}, __builtin_bswap16((uint16_t){R(d)}));'
        if xo == 631: return f'{{ uint32_t ea = {ea_x}; {F(d)} = u2d(r64(c, ea)); {R(a)} = ea; }}'
        if xo == 535: return f'{F(d)} = {P(d)} = u2f(r32(c, {ea_x}));'
        if xo == 599: return f'{F(d)} = u2d(r64(c, {ea_x}));'
        if xo == 663: return f'w32(c, {ea_x}, f2u({F(d)}));'
        if xo == 727: return f'w64(c, {ea_x}, d2u({F(d)}));'
        if xo == 983: return f'w32(c, {ea_x}, (uint32_t)d2u({F(d)}));'
        if xo == 19: return f'{R(d)} = c->cr;'
        if xo == 144:
            m = sum(0xf << (28 - 4 * i) for i in range(8) if (w >> 12) & (0x80 >> i))
            return f'c->cr = (c->cr & {~m & 0xffffffff:#x}u) | ({R(d)} & {m:#x}u);'
        if xo == 371:
            tbr = ((w >> 16) & 31) | (((w >> 11) & 31) << 5)
            return f'{R(d)} = (uint32_t)(mftb(){" >> 32" if tbr == 269 else ""});'
        if xo == 339 and ((w >> 16) & 31) | (((w >> 11) & 31) << 5) in (268, 269):   # time base read through mfspr
            hi = ((w >> 11) & 31) << 5 | ((w >> 16) & 31) == 269
            return f'{R(d)} = (uint32_t)(mftb(){" >> 32" if hi else ""});'
        if xo in (339, 467):
            spr = ((w >> 16) & 31) | (((w >> 11) & 31) << 5)
            names = {8: 'c->lr', 9: 'c->ctr'}
            if xo == 467 and spr == 923: return f'c->spr[923] = {R(d)}; lc_dma(c);'      # locked cache DMA trigger
            if xo == 467: return f'{names.get(spr, f"c->spr[{spr}]")} = {R(d)};' if spr != 1 else f'c->ca = ({R(d)} >> 29) & 1;'
            return f'{R(d)} = {names.get(spr, f"c->spr[{spr}]")};' if spr != 1 else f'{R(d)} = (c->so << 31) | (c->ca << 29);'
        if xo == 83: return f'{R(d)} = c->msr;'
        if xo == 146: return f'c->msr = {R(d)};'
        if xo == 1014: return f'{{ uint32_t ea = {ea_x} & ~31u; memset(mp(c, ea, 32), 0, 32); }}'
        if xo in (54, 86, 246, 278, 470, 598, 854, 982, 306, 566): return ';'   # cache / sync: nothing to do
        if xo in (595, 210): return ';'                                        # segment registers
        raise Unsupported(f'op31 xo {xo}')

    if op == 19:
        ops = {257: '{a} & {b}', 449: '{a} | {b}', 193: '{a} ^ {b}', 33: '!({a} | {b})', 289: '!({a} ^ {b})',
               129: '{a} & !{b}', 417: '{a} | !{b}', 225: '!({a} & {b})'}
        if xo in ops:
            return f'setbit(c, {d}, ' + ops[xo].format(a=f'crbit(c, {a})', b=f'crbit(c, {b})') + ');'
        if xo == 0: return f'setcr(c, {d >> 2}, (c->cr >> {28 - 4 * (a >> 2)}) & 15);'
        if xo == 150: return ';'                                               # isync
        if xo == 50:   # rfi used as a plain jump (address-mode switches). Thread switching also uses it: not supported yet
            return (f'{{ uint32_t t = c->spr[26] | 0x80000000u; if (t == (c->lr | 0x80000000u)) return; '
                    f'if (!guest_name(t)) trap(c, {pc:#x}u, "rfi into the middle of code (thread switch?)"); dispatch(c, t); return; }}')
        raise Unsupported(f'op19 xo {xo}')
    if op == 3: return f'trap(c, {pc:#x}u, "assert (twi)"); return;'
    if op == 17: return ';'                                # sc: only used to order cache flushes

    x5 = (w >> 1) & 31
    if op in (59, 63):
        single = op == 59
        if single or x5 >= 18:
            expr = {18: f'{F(a)} / {F(b)}', 20: f'{F(a)} - {F(b)}', 21: f'{F(a)} + {F(b)}', 25: f'{F(a)} * {F(fc)}',
                    28: f'fma({F(a)}, {F(fc)}, -{F(b)})', 29: f'fma({F(a)}, {F(fc)}, {F(b)})',
                    30: f'-fma({F(a)}, {F(fc)}, -{F(b)})', 31: f'-fma({F(a)}, {F(fc)}, {F(b)})',
                    22: f'sqrt({F(b)})', 24: f'1.0 / {F(b)}', 26: f'1.0 / sqrt({F(b)})',
                    23: f'({F(a)} >= -0.0 ? {F(fc)} : {F(b)})'}.get(x5)
            if expr is None:
                raise Unsupported(f'op{op} x5 {x5}')
            if single:
                return f'{F(d)} = {P(d)} = (float)({expr});'
            return f'{F(d)} = {expr};'
        if xo in (0, 32): return f'fcmp(c, {d >> 2}, {F(a)}, {F(b)});'
        if xo == 72: return f'{F(d)} = {F(b)};'
        if xo == 40: return f'{F(d)} = -{F(b)};'
        if xo == 264: return f'{F(d)} = fabs({F(b)});'
        if xo == 136: return f'{F(d)} = -fabs({F(b)});'
        if xo == 12: return f'{F(d)} = {P(d)} = (float){F(b)};'
        if xo in (14, 15): return f'{F(d)} = u2d(0xfff8000000000000ull | fctiw({F(b)}, {int(xo == 15)}));'
        if xo == 583: return f'{F(d)} = u2d(0xfff8000000000000ull | c->spr[1023]);'     # mffs
        if xo == 711: return f'c->spr[1023] = (uint32_t)d2u({F(b)});'                   # mtfsf
        if xo in (38, 70, 134): return ';'                                               # mtfsb1/0, mtfsfi
        raise Unsupported(f'op63 xo {xo}')

    if op == 4:                                                                          # paired singles
        both = lambda e0, e1: f'{{ double x = (float)({e0}), y = (float)({e1}); {F(d)} = x; {P(d)} = y; }}'
        x6 = (w >> 1) & 63
        if x6 in (6, 7, 38, 39):
            return psq(x6 in (7, 39), d, f'({ra0} + {R(b)})', (w >> 10) & 1, (w >> 7) & 7, a if x6 >= 32 else None)
        x = {18: ('{a} / {b}', 0), 20: ('{a} - {b}', 0), 21: ('{a} + {b}', 0)}
        if x5 in x:
            e = x[x5][0]
            return both(e.format(a=F(a), b=F(b)), e.format(a=P(a), b=P(b)))
        if x5 == 25: return both(f'{F(a)} * {F(fc)}', f'{P(a)} * {P(fc)}')
        if x5 == 12: return both(f'{F(a)} * {F(fc)}', f'{P(a)} * {F(fc)}')
        if x5 == 13: return both(f'{F(a)} * {P(fc)}', f'{P(a)} * {P(fc)}')
        if x5 in (28, 29, 30, 31):
            neg, sg = ('-' if x5 >= 30 else ''), ('-' if x5 in (28, 30) else '')
            return both(f'{neg}fma({F(a)}, {F(fc)}, {sg}{F(b)})', f'{neg}fma({P(a)}, {P(fc)}, {sg}{P(b)})')
        if x5 == 14: return both(f'fma({F(a)}, {F(fc)}, {F(b)})', f'fma({P(a)}, {F(fc)}, {P(b)})')
        if x5 == 15: return both(f'fma({F(a)}, {P(fc)}, {F(b)})', f'fma({P(a)}, {P(fc)}, {P(b)})')
        if x5 == 10: return both(f'{F(a)} + {P(b)}', P(fc))
        if x5 == 11: return both(F(fc), f'{F(a)} + {P(b)}')
        if x5 == 23: return both(f'{F(a)} >= -0.0 ? {F(fc)} : {F(b)}', f'{P(a)} >= -0.0 ? {P(fc)} : {P(b)}')
        if x5 == 24: return both(f'1.0 / {F(b)}', f'1.0 / {P(b)}')
        if x5 == 26: return both(f'1.0 / sqrt({F(b)})', f'1.0 / sqrt({P(b)})')
        if xo == 40: return both(f'-{F(b)}', f'-{P(b)}')
        if xo == 72: return both(F(b), P(b))
        if xo == 136: return both(f'-fabs({F(b)})', f'-fabs({P(b)})')
        if xo == 264: return both(f'fabs({F(b)})', f'fabs({P(b)})')
        if xo in (528, 560, 592, 624):
            return both(F(a) if xo < 592 else P(a), F(b) if xo in (528, 592) else P(b))
        if xo in (0, 32): return f'fcmp(c, {d >> 2}, {F(a)}, {F(b)});'
        if xo in (64, 96): return f'fcmp(c, {d >> 2}, {P(a)}, {P(b)});'
        if xo == 1014: return f'{{ uint32_t ea = {ea_x} & ~31u; memset(mp(c, ea, 32), 0, 32); }}'
        raise Unsupported(f'ps xo {xo}')
    raise Unsupported(f'op {op}')


def psq(store, d, ea, one, q, update):
    gqr = f'c->spr[{912 + q}]'
    t, s = (f'({gqr} & 7)', f'(({gqr} >> 8) & 63)') if store else (f'(({gqr} >> 16) & 7)', f'(({gqr} >> 24) & 63)')
    upd = f' c->r[{update}] = ea;' if update is not None else ''
    if store:
        second = '' if one else f' psq_put(c, ea + n, c->ps1[{d}], {t}, {s});'
        return f'{{ uint32_t ea = {ea}; int n = psq_put(c, ea, c->f[{d}], {t}, {s});{second} (void)n;{upd} }}'
    second = f'c->ps1[{d}] = 1.0;' if one else f'c->ps1[{d}] = psq_get(c, ea + n, {t}, {s}, &n);'
    return f'{{ uint32_t ea = {ea}; int n; c->f[{d}] = psq_get(c, ea, {t}, {s}, &n); {second}{upd} }}'


def branch_target(pc, w):
    """(target, unconditional) of a b / bc that is not a call, else None"""
    if w & 1:
        return None
    if w >> 26 == 18:
        li = w & 0x03fffffc
        li -= 0x04000000 if li & 0x02000000 else 0
        return (li if w & 2 else pc + li) & 0xffffffff, True
    if w >> 26 == 16:
        bd = s16(w & 0xfffc)
        return (bd if w & 2 else pc + bd) & 0xffffffff, (w >> 21) & 20 == 20
    return None


def leaves(w):
    """does control never go on to the next instruction?"""
    if w & 1:
        return False
    if w >> 26 == 18:
        return True
    if w >> 26 == 16 or (w >> 26 == 19 and (w >> 1) & 0x3ff in (16, 528)):
        return (w >> 21) & 20 == 20
    return w >> 26 == 19 and (w >> 1) & 0x3ff == 50                      # rfi


def instructions_of(entry, end, words, free):
    """the instructions that make up the function at entry: its own range [entry, end) (end = 0 for patch code, which
    has no known size) plus whatever it reaches by branching into code outside every stock function"""
    own = set(range(entry, end, 4))
    work = [entry] if not end else []
    for pc in own:
        t = branch_target(pc, words.get(pc, 0))
        if t and free(t[0]):
            work.append(t[0])
    while work:
        pc = work.pop()
        if pc in own or not free(pc):
            continue
        own.add(pc)
        w = words.get(pc, 0)
        if not w:
            continue
        t = branch_target(pc, w)
        if t:
            work.append(t[0])
        if not leaves(w):
            work.append(pc + 4)
    return own


def lift_function(entry, end, words, data_targets, free, funcs):
    own = instructions_of(entry, end, words, free)
    order = sorted(own)
    tables = sorted(t for t in data_targets if t in own and t != entry)
    lines, labels, bad = [], set(tables), []
    if order[0] != entry:
        lines.append((None, f'goto L_{entry:08X};'))
        labels.add(entry)
    for i, pc in enumerate(order):
        w = words.get(pc)
        try:
            if pc in LOGOS_CUT and logos_full[pc] != LOGOS_CUT[pc]:
                full, cut = (translate(pc, x[pc], own, tables) for x in (logos_full, LOGOS_CUT))
                code = f'if (show_logos) {{ {full} }} else {{ {cut} }}'
            else:
                code = translate(pc, w, own, tables) if w else f'trap(c, {pc:#x}u, "zero word"); return;'
        except Unsupported as e:
            bad.append((pc, str(e)))
            code = f'trap(c, {pc:#x}u, "unsupported: {e}"); return;'
        after = pc + 4
        if w and not leaves(w) and (i + 1 == len(order) or order[i + 1] != after):
            if after in own:
                code += f' goto L_{after:08X};'
            elif after in funcs or free(after):
                code += f' f_{after:08X}(c); return;'
            elif after in words:
                code += f' f_{after:08X}(c); return;'
            else:
                code += f' trap(c, {after:#x}u, "fell off the end of a function"); return;'
        labels |= {int(x, 16) for x in re.findall(r'goto L_([0-9A-F]{8})', code)}
        lines.append((pc, code))
    body = '\n'.join((f'L_{pc:08X}: ' if pc in labels else '  ') + code for pc, code in lines)
    return body, bad


def patch_entries(words, secs, funcs):
    """addresses in code sections the stock game does not have, as held in data or built by lis/addi: they may be
    called through a pointer"""
    extra = [(a, a + s) for o, a, s in secs if a >= 0x80400000 and not any(a <= f < a + s for f in funcs)]
    inside = lambda v: not v & 3 and any(x <= v < y for x, y in extra)
    found = {w for a, w in words.items() if inside(w)}
    for a, w in words.items():
        if w >> 26 == 15 and not (w >> 16) & 31:                       # lis rD
            reg = (w >> 21) & 31
            for k in range(1, 6):
                n = words.get(a + 4 * k, 0)
                if n >> 26 in (14, 24) and ((n >> 16) & 31 if n >> 26 == 14 else (n >> 21) & 31) == reg:
                    v = ((w & 0xffff) << 16) + (s16(n & 0xffff) if n >> 26 == 14 else n & 0xffff)
                    if inside(v & 0xffffffff):
                        found.add(v & 0xffffffff)
                    break
    return found


def lift_dol(path):
    """everything one DOL needs: {address: C text}, addresses called that are not code, the small-data bases, names"""
    words, secs, funcs = load(path)
    text = [(a, a + s) for o, a, s in secs if any(a <= f < a + s for f in funcs)]
    in_text = lambda v: any(x <= v < y for x, y in text)
    data_targets = {w for a, w in words.items() if not in_text(a) and in_text(w)}
    bases = sdata_bases(words)
    starts = sorted(funcs)

    def host_of(t):
        i = bisect.bisect_right(starts, t) - 1
        return starts[i] if i >= 0 and t < starts[i] + funcs[starts[i]][1] else None

    free = lambda t: t in words and host_of(t) is None
    out, unsupported, called = {}, collections.Counter(), patch_entries(words, secs, funcs)
    badfuncs = 0

    def emit(addr, end, what):
        body, bad = lift_function(addr, end, words, data_targets, free, funcs)
        out[addr] = f'void f_{addr:08X}(CPU* c) {{   /* {what} */\n{body}\n}}\n'
        called.update(int(x, 16) for x in re.findall(r'f_([0-9A-F]{8})\(c\)', body))
        for _, why in bad:
            unsupported[why] += 1
        return bool(bad)

    for addr, (name, size) in sorted(funcs.items()):
        badfuncs += emit(addr, addr + size, name)
    names_at = {n: a for a, (n, _) in funcs.items()}
    st, save = names_at['SelectThread'], names_at['OSSaveContext']     # thread switching: see runtime.c
    reload = f"f_{names_at['OSLoadContext']:08X}(c);"             # never returns on the console: leave the caller too
    for a, (n, _) in funcs.items():
        if n != 'SelectThread':
            out[a] = out[a].replace(reload, reload + ' return;')
    call = f'f_{save:08X}(c);'
    assert out[st].count(call) == 1
    out[st] = out[st].replace(call, f'if (setjmp(*thread_savepoint(c))) thread_resumed(c); else {call}')
    for a in list(out):                             # names replaced by host code (hle.txt) are not generated
        out[a] = out[a].replace('{', f'{{ ENTER({a:#x}u);', 1)
    hle = []
    if os.path.exists(os.path.join(HERE, 'hle.txt')):
        hle = open(os.path.join(HERE, 'hle.txt')).read().split()
    wrap = {n[1:] for n in hle if n[0] == '+'}        # +name: host code around the original, which becomes orig_name
    names = {n.lstrip('+') for n in hle}
    for a, (n, _) in funcs.items():
        if n not in names:
            continue
        orig = out[a].replace(f'void f_{a:08X}(', f'void orig_{n}(', 1) if n in wrap else ''
        out[a] = f'void hle_{n}(CPU*);\n{orig}void f_{a:08X}(CPU* c) {{ ENTER({a:#x}u); hle_{n}(c); }}\n'
    # calls into the middle of a function (register save/restore helpers): lift the tail as its own function;
    # calls into patch code: lift it from there
    missing = []
    todo = sorted(called - set(funcs))
    while todo:                                       # a tail may branch back before its own start, so repeat
        t = todo.pop()
        if t in out or t in missing:
            continue
        host = host_of(t)
        if host is None and t not in words:
            missing.append(t)
            continue
        seen = set(called)
        emit(t, host + funcs[host][1] if host else 0, f'inside {funcs[host][0]}' if host else 'patch code')
        todo += sorted(called - seen - set(funcs))
    n = len(funcs)
    total = sum(s for _, s in funcs.values()) // 4
    nbad = sum(unsupported.values())
    print(f'patch-code functions {sum(1 for a in out if host_of(a) is None)}')
    print(f'functions {n}, fully translated {n - badfuncs} ({100 * (n - badfuncs) / n:.2f}%)')
    print(f'instructions {total}, untranslated {nbad}; calls to non-code addresses: {len(missing)}; jump-table targets {len(data_targets)}')
    for why, k in unsupported.most_common(15):
        print(f'  {k:6d}  {why}')
    return out, missing, bases, funcs


def versions(texts):
    """one address, its C text in each variant (None = not there): the text that serves them all"""
    kinds = [t for t in dict.fromkeys(texts) if t]
    if len(kinds) == 1:
        return kinds[0]
    out, names = [], re.findall(r'^void ((?:f|orig)_\w+)\(CPU\* c\) \{', kinds[0], re.M)
    for k, text in enumerate(kinds):
        for name in names:                                   # only where it is defined: calls go through the choice below
            text = re.sub(rf'^void {name}\(CPU\* c\) \{{', f'static void {name}_v{k}(CPU* c) {{', text, count=1, flags=re.M)
        out.append(text)
    protos = ''.join(f'void {name}(CPU*);\n' for name in names)
    for name in names:
        cases = ''.join(f'case {i}: {name}_v{kinds.index(t)}(c); return; ' for i, t in enumerate(texts) if t and t != texts[0])
        first = f'{name}_v{kinds.index(texts[0])}(c);' if texts[0] else 'trap(c, 0, "code of another version");'
        out.append(f'void {name}(CPU* c) {{ switch (variant) {{ {cases}default: {first} }} }}\n')
    return protos + ''.join(out)


def main():
    lifted, which = [], []
    for path in DOLS:
        one = lift_dol(path)
        same = [i for i, other in enumerate(lifted) if other[:3] == one[:3]]
        if not same:
            lifted.append(one)
        which.append(same[0] if same else len(lifted) - 1)
    bases, funcs = lifted[0][2], lifted[0][3]
    if any(one[2] != bases for one in lifted):
        raise SystemExit('the versions keep their small data in different places')
    out = {a: versions([one[0].get(a) for one in lifted]) for a in sorted({a for one in lifted for a in one[0]})}
    missing = sorted({m for one in lifted for m in one[1]} - set(out))
    os.makedirs(OUT, exist_ok=True)
    for f in os.listdir(OUT):
        os.remove(os.path.join(OUT, f))
    with open(os.path.join(OUT, 'variants.txt'), 'w') as f:
        f.write(''.join(f'{v}\n' for v in which))
    addrs = sorted(out)
    parts = 16
    with open(os.path.join(OUT, 'funcs.h'), 'w') as h:
        h.write('#include "../ppc.h"\n' + ''.join(f'void f_{a:08X}(CPU*);\n' for a in addrs + missing))
    for i in range(parts):
        with open(os.path.join(OUT, f'code{i:02d}.c'), 'w') as f:
            f.write('#include "funcs.h"\n' + ''.join(out[a] for a in addrs[i::parts]))
    with open(os.path.join(OUT, 'table.c'), 'w') as f:
        f.write('#include "funcs.h"\nuint8_t mmio[MMIO_SIZE], lcache[LCACHE_SIZE];\n'
                'uint32_t mmio_last, mmio_repeat, trace_ring[1 << 20], trace_n;\n')
        f.write('const char* guest_name(uint32_t a) {\n  switch (a) {\n' +
                ''.join(f'  case {a:#x}u: return "{funcs[a][0]}";\n' for a in sorted(funcs)) + '  }\n  return 0;\n}\n')
        for m in missing:
            f.write(f'void f_{m:08X}(CPU* c) {{ trap(c, {m:#x}u, "call to an address that is not code"); }}\n')
        f.write('static const struct { uint32_t a; guest_fn f; } T[] = {\n')
        f.write(''.join(f'  {{{a:#x}u, f_{a:08X}}},\n' for a in addrs))
        f.write('};\nvoid dispatch(CPU* c, uint32_t addr) {\n  int lo = 0, hi = sizeof T / sizeof *T - 1;\n'
                '  while (lo <= hi) { int m = (lo + hi) / 2; if (T[m].a == addr) { T[m].f(c); return; }\n'
                '    if (T[m].a < addr) lo = m + 1; else hi = m - 1; }\n  trap(c, addr, "indirect call to unknown address");\n}\n'
                f'void guest_init(CPU* c) {{ c->r[2] = {bases[2]:#x}u; c->r[13] = {bases[13]:#x}u; c->r[1] = 0x817f0000u; }}\n')
    print(f'{len(DOLS)} game versions, {len(lifted)} with code of their own; {sum("_v1(" in t for t in out.values())} of {len(out)} functions differ')


if __name__ == '__main__':
    main()
