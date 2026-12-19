"""Randomised check of the floating-point translations in ppc.py against a separate Python model.

usage: python tools/ppcrecomp/test_fpu.py   (needs clang; prints PASS or the first differences)
Each case: random f1..f4 (as doubles holding single or double values), r3 = a memory address, CR; one
instruction translated to C and run; compare f1..f4 (bit patterns), CR, r3 and 16 bytes of memory.
Fused multiply-adds are checked to a relative 1e-6 (the PC computes them in double, then rounds).
"""
import math, os, random, struct, subprocess, sys, tempfile
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from ppc import Insn, translate

CLANG = os.environ.get('CLANG', os.path.expanduser('~/.local/share/retcomm/toolchains/cmake-clang-v1/latest/bin/clang.exe'))
RT = os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', '..', 'recomp', 'runtime')
MEM = 0x1000          # test memory address (r3 points here, plus a displacement)

def f32(x):
    try: return struct.unpack('>f', struct.pack('>f', x))[0]
    except OverflowError: return math.copysign(math.inf, x)
def dbits(x): return struct.unpack('>Q', struct.pack('>d', x))[0]
def bitsd(b): return struct.unpack('>d', struct.pack('>Q', b))[0]

def A(op, d, a, b, cc, xo, rc=0): return (op << 26) | (d << 21) | (a << 16) | (b << 11) | (cc << 6) | (xo << 1) | rc
def X(op, d, a, b, xo, rc=0): return (op << 26) | (d << 21) | (a << 16) | (b << 11) | (xo << 1) | rc
def Dm(op, d, a, imm): return (op << 26) | (d << 21) | (a << 16) | (imm & 0xffff)

def crf(cr, f, v): sh = 28 - 4 * f; return (cr & ~(15 << sh) & 0xffffffff) | ((v & 15) << sh)
def fcmp(a, b): return 1 if (a != a or b != b) else 8 if a < b else 4 if a > b else 2

def model(w, st):
    """returns (f dict reg->float or ('bits', n), cr, r3, mem bytes, fuzzy regs)"""
    f = dict(st['f']); cr = st['cr']; r3 = st['r3']; mem = bytearray(st['mem'])
    op = w >> 26; d = (w >> 21) & 31; a = (w >> 16) & 31; b = (w >> 11) & 31; cc = (w >> 6) & 31
    x5 = (w >> 1) & 31; xo = (w >> 1) & 0x3ff
    fuzzy = set()
    F = lambda n: bitsd(f[n])
    def setv(n, v): f[n] = dbits(v)
    def fused(n, v, single): setv(n, f32(v) if single else v); fuzzy.add(n)
    if op in (59, 63) and x5 >= 18 and not (op == 63 and xo in (0, 32, 12, 14, 15, 40, 72, 136, 264)):
        single = op == 59
        R = (lambda v: f32(v)) if single else (lambda v: v)
        fa, fb, fc = F(a), F(b), F(cc)
        if x5 == 18: setv(d, R(fa / fb) if fb != 0 else R(math.copysign(math.inf, fa) * math.copysign(1, fb)) if fa != 0 else math.nan)
        elif x5 == 20: setv(d, R(fa - fb))
        elif x5 == 21: setv(d, R(fa + fb))
        elif x5 == 25: setv(d, R(fa * fc))
        elif x5 == 28: fused(d, fa * fc - fb, single)
        elif x5 == 29: fused(d, fa * fc + fb, single)
        elif x5 == 30: fused(d, -(fa * fc - fb), single)
        elif x5 == 31: fused(d, -(fa * fc + fb), single)
        elif x5 == 23: setv(d, fc if fa >= 0.0 else fb)
        else: raise ValueError(x5)
        if w & 1: cr = crf(cr, 1, 0)   # Rc: CR1 = FPSCR[0:3]; the runtime keeps no exception flags, so 0
    elif op == 63:
        fb = F(b)
        if xo in (0, 32): cr = crf(cr, d >> 2, fcmp(F(a), fb))
        elif xo == 12: setv(d, f32(fb))
        elif xo in (14, 15):
            if fb != fb: v = -2**31
            else:
                t = math.trunc(fb) if xo == 15 else round(fb)   # Python round() is round-half-even, like the default mode
                v = max(-2**31, min(2**31 - 1, t))
            f[d] = 0xfff8000000000000 | (v & 0xffffffff)
        elif xo == 40: setv(d, -fb)
        elif xo == 72: f[d] = f[b]
        elif xo == 136: setv(d, -abs(fb))
        elif xo == 264: setv(d, abs(fb))
        else: raise ValueError(xo)
    else:
        simm = w & 0xffff; simm = simm - 0x10000 if simm & 0x8000 else simm
        ea = r3 + simm
        off = ea - MEM
        if op in (48, 49): setv(d, struct.unpack('>f', mem[off:off + 4])[0]); r3 = ea if op == 49 else r3
        elif op in (50, 51): f[d] = struct.unpack('>Q', mem[off:off + 8])[0]; r3 = ea if op == 51 else r3
        elif op in (52, 53): mem[off:off + 4] = struct.pack('>f', f32(F(d))); r3 = ea if op == 53 else r3
        elif op in (54, 55): mem[off:off + 8] = struct.pack('>Q', f[d]); r3 = ea if op == 55 else r3
        elif op == 31:
            ea = r3 + st['r4']; off = ea - MEM
            if xo == 535: setv(d, struct.unpack('>f', mem[off:off + 4])[0])
            elif xo == 663: mem[off:off + 4] = struct.pack('>f', f32(F(d)))
            elif xo == 983: mem[off:off + 4] = struct.pack('>I', f[d] & 0xffffffff)
            elif xo == 599: f[d] = struct.unpack('>Q', mem[off:off + 8])[0]
            elif xo == 727: mem[off:off + 8] = struct.pack('>Q', f[d])
            else: raise ValueError(xo)
        else: raise ValueError(op)
    return f, cr, r3, bytes(mem), fuzzy

def cases(n):
    rnd = random.Random(99)
    vals = [0.0, -0.0, 1.0, -1.0, 0.5, 2.0, 3.0, 1e-3, -7.25, 1e20, -1e-20, 65536.0, 0.1, 1.5, 2.5, -2.5, 3.5,
            2147483647.5, -2147483649.0, 1e10]
    def V():
        k = rnd.randrange(4)
        if k == 0: return rnd.choice(vals)
        if k == 1: return f32(rnd.uniform(-1000, 1000))
        if k == 2: return f32(rnd.uniform(-1, 1))
        return f32(rnd.uniform(-1e6, 1e6))
    regs = [1, 2, 3, 4]
    R = lambda: rnd.choice(regs)
    out = []
    for _ in range(n):
        k = rnd.randrange(10)
        if k < 3: w = A(59, R(), R(), R(), R(), rnd.choice([18, 20, 21, 25, 28, 29, 30, 31]), rnd.randrange(2))
        elif k < 5: w = A(63, R(), R(), R(), R(), rnd.choice([18, 20, 21, 25, 28, 29, 30, 31, 23]), rnd.randrange(2))
        elif k < 7: w = X(63, rnd.choice([0, 4, 8, 28]) if rnd.random() < 0.3 else R(), R(), R(),
                          rnd.choice([0, 32, 12, 14, 15, 40, 72, 136, 264]))
        elif k < 9:
            op = rnd.choice([48, 49, 50, 51, 52, 53, 54, 55])
            w = Dm(op, R(), 3, rnd.choice([0, 4, 8]))
        else:
            w = X(31, R(), 3, 4, rnd.choice([535, 663, 983, 599, 727]))
        if (w >> 26) == 63 and ((w >> 1) & 0x3ff) in (0, 32):   # compares: d is a CR field
            w = (w & ~(31 << 21)) | ((rnd.randrange(8) << 2) << 21)
        f = {}
        for j in range(32): f[j] = dbits(V())
        mem = struct.pack('>ffQ', V(), V(), dbits(V()))
        out.append((w, dict(f=f, cr=rnd.randrange(1 << 32), r3=MEM, r4=rnd.choice([0, 4, 8]), mem=mem)))
    return out

def main():
    cs = cases(4000)
    src = ['#include "ppc_ctx.h"', '#include <stdio.h>', '#include <stdlib.h>', 'u8 *ppc_mem;']
    for name in ['ppc_illegal(ppc_ctx*c,u32 a,u32 w)', 'ppc_unhandled(ppc_ctx*c,u32 a)', 'ppc_sc(ppc_ctx*c,u32 a)',
                 'ppc_trap(ppc_ctx*c,u32 a)', 'ppc_rfi(ppc_ctx*c)', 'ppc_call(ppc_ctx*c,u32 a)', 'ppc_mtspr(ppc_ctx*c,u32 s,u32 v)', 'ppc_mtmsr(ppc_ctx*c,u32 v)']:
        src.append('void %s{}' % name)
    src.append('u32 ppc_mfspr(ppc_ctx*c,u32 s){return 0;} u32 ppc_mfmsr(ppc_ctx*c){return 0;}')
    src.append('static void show(int n, ppc_ctx *c){ printf("%d", n); for (int k = 1; k <= 4; k++) printf(" %llu", (unsigned long long)GETF64(k));'
               ' printf(" %u %u", c->cr, c->r[3]); for (int k = 0; k < 16; k++) printf(" %u", ppc_mem[0x1000 + k]); printf("\\n"); }')
    src.append('int main(void){ static ppc_ctx C; ppc_ctx *c = &C; ppc_mem = (u8*)calloc(1, 0x10000);')
    for n, (w, st) in enumerate(cs):
        body = ' '.join(translate(Insn(0x2000, w), None))
        init = ' '.join('SETF64(%d, %uull);' % (j, st['f'][j]) for j in range(32))
        meminit = ' '.join('ppc_mem[%d]=%d;' % (MEM + k, st['mem'][k]) for k in range(16))
        src.append('{ %s %s c->cr=%uu; c->r[3]=%uu; c->r[4]=%uu; %s show(%d, c); }' % (init, meminit, st['cr'], st['r3'], st['r4'], body, n))
    src.append('return 0; }')
    d = tempfile.mkdtemp()
    cpath, exe = os.path.join(d, 't.c'), os.path.join(d, 't.exe')
    open(cpath, 'w').write('\n'.join(src))
    subprocess.run([CLANG, '-O1', '-w', '-I', RT, cpath, '-o', exe], check=True)
    out = subprocess.run([exe], capture_output=True, text=True, check=True).stdout.split('\n')
    bad = 0
    from collections import Counter
    kinds = Counter()
    for line in out:
        if not line.strip(): continue
        n, *v = map(int, line.split())
        w, st = cs[n]
        f, cr, r3, mem, fuzzy = model(w, st)
        got_f = v[0:4]; got_cr, got_r3 = v[4], v[5]; got_mem = bytes(v[6:22])
        ok = got_cr == cr and got_r3 == r3 and got_mem == mem
        for k in range(1, 5):
            want, got = f[k], got_f[k - 1]
            if want == got: continue
            wv, gv = bitsd(want), bitsd(got)
            if wv != wv and gv != gv: continue
            if k in fuzzy and abs(wv - gv) <= 1e-6 * max(1.0, abs(wv)): continue
            ok = False
        if not ok:
            bad += 1
            op = w >> 26
            kinds['op%d/%d' % (op, ((w >> 1) & 31) if op == 59 or (op == 63 and ((w >> 1) & 31) >= 18 and ((w >> 1) & 0x3ff) not in (0, 32, 12, 14, 15, 40, 72, 136, 264)) else ((w >> 1) & 0x3ff) if op in (31, 63) else 0)] += 1
            if bad <= 12:
                print('MISMATCH %08x  got f1-4=%s cr=%08x r3=%x mem=%s' % (w, [bitsd(x) for x in got_f], got_cr, got_r3, got_mem.hex()))
                print('                want f1-4=%s cr=%08x r3=%x mem=%s' % ([bitsd(f[k]) for k in range(1, 5)], cr, r3, mem.hex()))
    print('PASS' if not bad else 'FAIL: %d of %d  %s' % (bad, len(cs), dict(kinds)))

if __name__ == '__main__':
    main()
