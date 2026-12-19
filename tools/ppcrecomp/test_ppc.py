"""Randomised check of the PowerPC translations in ppc.py against a separate Python model.

usage: python tools/ppcrecomp/test_ppc.py   (needs clang; prints PASS or the first differences)
Each case: random r3..r6 / CA / CR, one instruction translated to C, run, compare r3..r6, CA, CR.
"""
import os, random, subprocess, sys, tempfile
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from ppc import Insn, translate

CLANG = os.environ.get('CLANG', os.path.expanduser('~/.local/share/retcomm/toolchains/cmake-clang-v1/latest/bin/clang.exe'))
RT = os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', '..', 'recomp', 'runtime')
M = 0xffffffff
def s32(v): v &= M; return v - (1 << 32) if v & 0x80000000 else v
def rotl(v, n): n &= 31; return ((v << n) | (v >> (32 - n))) & M if n else v
def mask(mb, me):
    m = 0
    for b in range(32):
        inside = (mb <= b <= me) if mb <= me else (b >= mb or b <= me)
        if inside: m |= 1 << (31 - b)
    return m
def crf(cr, f, v): sh = 28 - 4 * f; return (cr & ~(15 << sh) & M) | ((v & 15) << sh)
def cmp_s(a, b, so): a, b = s32(a), s32(b); return (8 if a < b else 4 if a > b else 2) | so
def cmp_u(a, b, so): return (8 if a < b else 4 if a > b else 2) | so

def D(op, rd, ra, imm): return (op << 26) | (rd << 21) | (ra << 16) | (imm & 0xffff)
def X(xo, rd, ra, rb, rc=0, op=31): return (op << 26) | (rd << 21) | (ra << 16) | (rb << 11) | (xo << 1) | rc
def RLW(op, rs, ra, sh, mb, me, rc=0): return (op << 26) | (rs << 21) | (ra << 16) | (sh << 11) | (mb << 6) | (me << 1) | rc

def model(w, st):
    """st: dict r (list 32), ca, cr, so. Returns new state."""
    r = st['r'][:]; ca = st['ca']; cr = st['cr']; so = st['so']
    op = w >> 26; rd = (w >> 21) & 31; ra = (w >> 16) & 31; rb = (w >> 11) & 31
    uimm = w & 0xffff; simm = uimm - 0x10000 if uimm & 0x8000 else uimm
    rc = w & 1
    def cr0(v): return crf(cr, 0, cmp_s(v, 0, so))
    if op == 14: r[rd] = ((r[ra] if ra else 0) + simm) & M
    elif op == 15: r[rd] = ((r[ra] if ra else 0) + (uimm << 16)) & M
    elif op in (12, 13):
        t = r[ra] + (simm & M); ca = 1 if t > M else 0; r[rd] = t & M
        if op == 13: cr = cr0(r[rd])
    elif op == 8:
        t = ((~r[ra]) & M) + (simm & M) + 1; ca = 1 if t > M else 0; r[rd] = t & M
    elif op == 7: r[rd] = (s32(r[ra]) * simm) & M
    elif op == 11: cr = crf(cr, rd >> 2, cmp_s(r[ra], simm & M, so))
    elif op == 10: cr = crf(cr, rd >> 2, cmp_u(r[ra], uimm, so))
    elif op == 24: r[ra] = r[rd] | uimm
    elif op == 25: r[ra] = r[rd] | (uimm << 16)
    elif op == 26: r[ra] = r[rd] ^ uimm
    elif op == 28: r[ra] = r[rd] & uimm; cr = cr0(r[ra])
    elif op == 29: r[ra] = r[rd] & (uimm << 16); cr = cr0(r[ra])
    elif op in (20, 21, 23):
        sh = rb if op != 23 else r[rb] & 31; mb = (w >> 6) & 31; me = (w >> 1) & 31
        m = mask(mb, me); v = rotl(r[rd], sh)
        r[ra] = (v & m) | (r[ra] & ~m & M) if op == 20 else v & m
        if rc: cr = cr0(r[ra])
    elif op == 31:
        xo = (w >> 1) & 0x3ff; xo9 = xo & 0x1ff
        a, b = r[ra], r[rb]
        res = None
        if xo9 == 266: res = (a + b) & M
        elif xo9 == 10: t = a + b; ca = t >> 32; res = t & M
        elif xo9 == 138: t = a + b + ca; ca = t >> 32; res = t & M
        elif xo9 == 40: res = (b - a) & M
        elif xo9 == 8: t = ((~a) & M) + b + 1; ca = t >> 32; res = t & M
        elif xo9 == 136: t = ((~a) & M) + b + ca; ca = t >> 32; res = t & M
        elif xo9 == 202: t = a + ca; ca = t >> 32; res = t & M
        elif xo9 == 200: t = ((~a) & M) + ca; ca = t >> 32; res = t & M
        elif xo9 == 234: t = a + ca + M; ca = t >> 32; res = t & M
        elif xo9 == 104: res = (-a) & M
        elif xo9 == 235: res = (s32(a) * s32(b)) & M
        elif xo9 == 75: res = ((s32(a) * s32(b)) >> 32) & M
        elif xo9 == 11: res = ((a * b) >> 32) & M
        elif xo9 == 491:
            res = 0 if b == 0 or (s32(a) == -2**31 and s32(b) == -1) else int(s32(a) / s32(b)) & M
        elif xo9 == 459: res = a // b if b else 0
        if res is not None:
            r[rd] = res
            if rc: cr = cr0(res)
        else:
            s = r[rd]
            logic = {28: s & b, 60: s & ~b & M, 444: s | b, 412: (s | ~b) & M, 316: s ^ b,
                     124: ~(s | b) & M, 476: ~(s & b) & M, 284: ~(s ^ b) & M}
            if xo in logic: r[ra] = logic[xo]; cr = cr0(r[ra]) if rc else cr
            elif xo == 0: cr = crf(cr, rd >> 2, cmp_s(a, b, so))
            elif xo == 32: cr = crf(cr, rd >> 2, cmp_u(a, b, so))
            elif xo == 24: r[ra] = 0 if b & 0x20 else (s << (b & 31)) & M; cr = cr0(r[ra]) if rc else cr
            elif xo == 536: r[ra] = 0 if b & 0x20 else s >> (b & 31); cr = cr0(r[ra]) if rc else cr
            elif xo in (792, 824):
                n = rb if xo == 824 else b & 63
                if n >= 32: r[ra] = M if s & 0x80000000 else 0; ca = 1 if s & 0x80000000 else 0
                else:
                    r[ra] = (s32(s) >> n) & M
                    ca = 1 if (s & 0x80000000) and (s & ((1 << n) - 1)) else 0
                if rc: cr = cr0(r[ra])
            elif xo == 26: r[ra] = 32 - s.bit_length(); cr = cr0(r[ra]) if rc else cr
            elif xo == 922: r[ra] = (s & 0xffff) - (0x10000 if s & 0x8000 else 0) & M; cr = cr0(r[ra]) if rc else cr
            elif xo == 954: r[ra] = (s & 0xff) - (0x100 if s & 0x80 else 0) & M; cr = cr0(r[ra]) if rc else cr
            else: raise ValueError(xo)
    elif op == 19:
        xo = (w >> 1) & 0x3ff
        A = (cr >> (31 - ra)) & 1; B = (cr >> (31 - rb)) & 1
        v = {257: A & B, 449: A | B, 193: A ^ B, 225: 1 - (A & B), 33: 1 - (A | B), 289: 1 - (A ^ B),
             129: A & (1 - B), 417: A | (1 - B)}[xo]
        cr = (cr & ~(1 << (31 - rd)) & M) | (v << (31 - rd))
    return dict(r=r, ca=ca, cr=cr, so=so)

def cases(n):
    rnd = random.Random(1234)
    regs = [3, 4, 5, 6]
    def R(): return rnd.choice(regs)
    out = []
    for _ in range(n):
        k = rnd.randrange(14)
        imm = rnd.choice([0, 1, 0x7fff, 0x8000, 0xffff, rnd.randrange(0x10000)])
        if k == 0: w = D(rnd.choice([14, 15, 12, 13, 8, 7, 24, 25, 26, 28, 29]), R(), R(), imm)
        elif k == 1: w = D(11, rnd.randrange(8) << 2, R(), imm)
        elif k == 2: w = D(10, rnd.randrange(8) << 2, R(), imm)
        elif k in (3, 4):
            w = RLW(rnd.choice([20, 21]), R(), R(), rnd.randrange(32), rnd.randrange(32), rnd.randrange(32), rnd.randrange(2))
        elif k == 5: w = RLW(23, R(), R(), R(), rnd.randrange(32), rnd.randrange(32), rnd.randrange(2))
        elif k in (6, 7, 8):
            xo = rnd.choice([266, 10, 138, 40, 8, 136, 202, 200, 234, 104, 235, 75, 11, 491, 459])
            w = X(xo, R(), R(), R(), rnd.randrange(2))
        elif k in (9, 10):
            xo = rnd.choice([28, 60, 444, 412, 316, 124, 476, 284, 24, 536, 792, 26, 922, 954])
            w = X(xo, R(), R(), R(), rnd.randrange(2))
        elif k == 11: w = X(824, R(), R(), rnd.randrange(32), rnd.randrange(2))
        elif k == 12: w = X(rnd.choice([0, 32]), rnd.randrange(8) << 2, R(), R())
        else: w = X(rnd.choice([257, 449, 193, 225, 33, 289, 129, 417]), rnd.randrange(32), rnd.randrange(32), rnd.randrange(32), 0, op=19)
        vals = [rnd.choice([0, 1, 0x7fffffff, 0x80000000, M, 0xffff, 0x8000, rnd.randrange(1 << 32)]) for _ in range(32)]
        vals[0] = rnd.randrange(1 << 32)
        st = dict(r=vals, ca=rnd.randrange(2), cr=rnd.randrange(1 << 32), so=0)
        out.append((w, st))
    return out

def main():
    cs = cases(4000)
    src = ['#include "ppc_ctx.h"', '#include <stdio.h>', 'u8 *ppc_mem;']
    for name in ['ppc_illegal(ppc_ctx*c,u32 a,u32 w)', 'ppc_unhandled(ppc_ctx*c,u32 a)', 'ppc_sc(ppc_ctx*c,u32 a)',
                 'ppc_trap(ppc_ctx*c,u32 a)', 'ppc_rfi(ppc_ctx*c)', 'ppc_call(ppc_ctx*c,u32 a)', 'ppc_mtspr(ppc_ctx*c,u32 s,u32 v)', 'ppc_mtmsr(ppc_ctx*c,u32 v)']:
        src.append('void %s{}' % name)
    src.append('u32 ppc_mfspr(ppc_ctx*c,u32 s){return 0;} u32 ppc_mfmsr(ppc_ctx*c){return 0;}')
    src.append('static void show(int n, ppc_ctx *c){printf("%d %u %u %u %u %u %u\\n", n, c->r[3], c->r[4], c->r[5], c->r[6], c->xer_ca, c->cr);}')
    src.append('int main(void){ static ppc_ctx C; ppc_ctx *c = &C;')
    for n, (w, st) in enumerate(cs):
        body = ' '.join(translate(Insn(0x1000, w), None))
        init = ' '.join('c->r[%d]=%uu;' % (j, st['r'][j]) for j in range(32))
        src.append('{ %s c->xer_ca=%d; c->xer_so=0; c->cr=%uu; %s show(%d, c); }' % (init, st['ca'], st['cr'], body, n))
    src.append('return 0; }')
    d = tempfile.mkdtemp()
    cpath, exe = os.path.join(d, 't.c'), os.path.join(d, 't.exe')
    open(cpath, 'w').write('\n'.join(src))
    subprocess.run([CLANG, '-O0', '-w', '-I', RT, cpath, '-o', exe], check=True)
    out = subprocess.run([exe], capture_output=True, text=True, check=True).stdout.split('\n')
    bad = 0
    for line in out:
        if not line.strip(): continue
        n, *v = map(int, line.split())
        w, st = cs[n]
        m = model(w, st)
        want = [m['r'][3], m['r'][4], m['r'][5], m['r'][6], m['ca'], m['cr']]
        op, xo = w >> 26, (w >> 1) & 0x3ff
        sets_ca = op in (8, 12, 13) or (op == 31 and ((xo & 0x1ff) in (10, 138, 8, 136, 202, 200, 234) or xo in (792, 824)))
        if want[:4] != v[:4] or want[5] != v[5] or (sets_ca and want[4] != v[4]):
            bad += 1
            if bad <= 15:
                print('MISMATCH %08x  C=%s  model=%s  in r3-6=%s ca=%d' % (w, [hex(x) for x in v], [hex(x) for x in want],
                      [hex(x) for x in st['r'][3:7]], st['ca']))
    print('PASS' if not bad else 'FAIL: %d of %d' % (bad, len(cs)))

if __name__ == '__main__':
    main()
