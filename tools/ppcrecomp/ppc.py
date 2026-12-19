"""PowerPC (32-bit, 602/603 user + a few supervisor instructions) decoder and C translator.

Each instruction becomes a few lines of C working on a ppc_ctx (see recomp/runtime/ppc_ctx.h):
  c->r[32], c->f[32] (double), c->cr (32 bits, bit 0 = PowerPC's CR bit 0 = most significant),
  c->lr, c->ctr, c->xer_ca, c->xer_so, and guest memory through the R8/R16/R32/W8/... macros.
"""

def sx16(v): return v - 0x10000 if v & 0x8000 else v
def sx26(v): return v - 0x4000000 if v & 0x2000000 else v
def sx14(v): return v - 0x10000 if v & 0x8000 else v

def mask32(mb, me):
    m = 0
    if mb <= me:
        for b in range(mb, me + 1): m |= 1 << (31 - b)
    else:
        for b in range(0, me + 1): m |= 1 << (31 - b)
        for b in range(mb, 32): m |= 1 << (31 - b)
    return m

class Insn:
    __slots__ = ('addr', 'w', 'op', 'rd', 'ra', 'rb', 'rc', 'simm', 'uimm', 'xo')
    def __init__(self, addr, w):
        self.addr, self.w = addr, w
        self.op = w >> 26
        self.rd = (w >> 21) & 31
        self.ra = (w >> 16) & 31
        self.rb = (w >> 11) & 31
        self.rc = w & 1
        self.uimm = w & 0xffff
        self.simm = sx16(self.uimm)
        self.xo = (w >> 1) & 0x3ff

# ---- control-flow helpers -------------------------------------------------

def branch_info(i):
    """Returns (kind, target) for branches: kind in b, bl, bc, bclr, bcctr; None otherwise."""
    w = i.w
    if i.op == 18:
        li = sx26(w & 0x3fffffc)
        t = (li if w & 2 else i.addr + li) & 0xffffffff
        return ('bl' if w & 1 else 'b'), t
    if i.op == 16:
        bd = sx14(w & 0xfffc)
        t = (bd if w & 2 else i.addr + bd) & 0xffffffff
        return ('bcl' if w & 1 else 'bc'), t
    if i.op == 19 and i.xo == 16:
        return ('bclrl' if w & 1 else 'bclr'), None
    if i.op == 19 and i.xo == 528:
        return ('bcctrl' if w & 1 else 'bcctr'), None
    return None, None

def bo_always(bo):
    return (bo & 0x14) == 0x14

def cond_expr(bo, bi, ctr_dec=True):
    """C condition for a conditional branch (does the CTR decrement itself when asked)."""
    parts = []
    pre = ''
    if not (bo & 4):
        pre = 'c->ctr--; '
        parts.append('c->ctr == 0' if bo & 2 else 'c->ctr != 0')
    if not (bo & 16):
        bit = 'CRBIT(%d)' % bi
        parts.append(bit if bo & 8 else '!' + bit)
    return pre, (' && '.join(parts) if parts else '1')

# ---- translator -----------------------------------------------------------

class Unknown(Exception):
    pass

R = lambda n: 'c->r[%d]' % n
F = lambda n: 'c->f[%d]' % n
def RA0(n): return '0' if n == 0 else R(n)

def cr0(val):
    return 'SET_CR0(%s);' % val

def ea_d(i):
    return '(u32)(%s + %d)' % (RA0(i.ra), i.simm) if i.ra else '(u32)%d' % i.simm
def ea_x(i):
    return '(u32)(%s + %s)' % (RA0(i.ra), R(i.rb)) if i.ra else '(u32)%s' % R(i.rb)

LOADS = {32: ('R32', 'u32'), 34: ('R8', 'u32'), 40: ('R16', 'u32'), 42: ('R16S', 's32')}
STORES = {36: 'W32', 38: 'W8', 44: 'W16'}
X_LOADS = {23: 'R32', 87: 'R8', 279: 'R16', 343: 'R16S', 55: 'R32', 119: 'R8', 311: 'R16', 375: 'R16S'}
X_LOAD_UPDATE = {55, 119, 311, 375}
X_STORES = {151: 'W32', 215: 'W8', 407: 'W16', 183: 'W32', 247: 'W8', 439: 'W16'}
X_STORE_UPDATE = {183, 247, 439}

def translate(i, ctx):
    """C lines for one non-branch instruction. ctx gives access to the function for SPR notes etc."""
    op, w = i.op, i.w
    rd, ra, rb = i.rd, i.ra, i.rb
    out = []
    o = out.append
    if op == 14:   # addi
        o('%s = %s;' % (R(rd), ('(u32)(%s + %d)' % (R(ra), i.simm)) if ra else '(u32)%d' % i.simm))
    elif op == 15: # addis
        o('%s = %s;' % (R(rd), ('(u32)(%s + 0x%x)' % (R(ra), (i.uimm << 16))) if ra else '0x%xu' % (i.uimm << 16)))
    elif op == 12 or op == 13:  # addic, addic.
        o('{ u32 a = %s; u32 r = a + (u32)%d; c->xer_ca = r < a; %s = r; }' % (R(ra), i.simm, R(rd)))
        if op == 13: o(cr0(R(rd)))
    elif op == 8:  # subfic
        o('{ u32 a = %s; u32 imm = (u32)%d; %s = imm - a; c->xer_ca = a <= imm ? 1 : 0; }' % (R(ra), i.simm, R(rd)))
        # carry for ~a + imm + 1: set when imm >= a (unsigned)
    elif op == 7:  # mulli
        o('%s = (u32)((s32)%s * %d);' % (R(rd), R(ra), i.simm))
    elif op == 10: # cmpli
        o('CMPU(%d, %s, 0x%xu);' % (rd >> 2, R(ra), i.uimm))
    elif op == 11: # cmpi
        o('CMPS(%d, (s32)%s, %d);' % (rd >> 2, R(ra), i.simm))
    elif op == 24: o('%s = %s | 0x%xu;' % (R(ra), R(rd), i.uimm))
    elif op == 25: o('%s = %s | 0x%xu;' % (R(ra), R(rd), i.uimm << 16))
    elif op == 26: o('%s = %s ^ 0x%xu;' % (R(ra), R(rd), i.uimm))
    elif op == 27: o('%s = %s ^ 0x%xu;' % (R(ra), R(rd), i.uimm << 16))
    elif op == 28: o('%s = %s & 0x%xu;' % (R(ra), R(rd), i.uimm)); o(cr0(R(ra)))
    elif op == 29: o('%s = %s & 0x%xu;' % (R(ra), R(rd), i.uimm << 16)); o(cr0(R(ra)))
    elif op in (20, 21, 23):  # rlwimi, rlwinm, rlwnm
        sh = (w >> 11) & 31; mb = (w >> 6) & 31; me = (w >> 1) & 31
        m = mask32(mb, me)
        rot = 'ROTL(%s, %d)' % (R(rd), sh) if op != 23 else 'ROTL(%s, %s & 31)' % (R(rd), R(rb))
        if op == 21 and sh == 0: rot = R(rd)
        if op == 20:
            o('%s = (%s & 0x%08xu) | (%s & 0x%08xu);' % (R(ra), rot, m, R(ra), (~m) & 0xffffffff))
        else:
            o('%s = %s & 0x%08xu;' % (R(ra), rot, m))
        if i.rc: o(cr0(R(ra)))
    elif op in LOADS:
        fn, ty = LOADS[op]
        o('%s = (u32)%s(%s);' % (R(rd), fn, ea_d(i)))
    elif op in (33, 35, 41, 43):  # load with update
        fn = {33: 'R32', 35: 'R8', 41: 'R16', 43: 'R16S'}[op]
        o('{ u32 ea = %s; %s = (u32)%s(ea); %s = ea; }' % (ea_d(i), R(rd), fn, R(ra)))
    elif op in STORES:
        o('%s(%s, %s);' % (STORES[op], ea_d(i), R(rd)))
    elif op in (37, 39, 45):  # store with update
        fn = {37: 'W32', 39: 'W8', 45: 'W16'}[op]
        o('{ u32 ea = %s; %s(ea, %s); %s = ea; }' % (ea_d(i), fn, R(rd), R(ra)))
    elif op == 46:  # lmw
        o('{ u32 ea = %s; for (int k = %d; k < 32; k++, ea += 4) c->r[k] = R32(ea); }' % (ea_d(i), rd))
    elif op == 47:  # stmw
        o('{ u32 ea = %s; for (int k = %d; k < 32; k++, ea += 4) W32(ea, c->r[k]); }' % (ea_d(i), rd))
    elif op in (48, 49):  # lfs(u)
        o('{ u32 ea = %s; %s = (double)RF32(ea);%s }' % (ea_d(i), F(rd), (' %s = ea;' % R(ra)) if op == 49 else ''))
    elif op in (50, 51):  # lfd(u)
        o('{ u32 ea = %s; SETF64(%d, R64(ea));%s }' % (ea_d(i), rd, (' %s = ea;' % R(ra)) if op == 51 else ''))
    elif op in (52, 53):  # stfs(u)
        o('{ u32 ea = %s; WF32(ea, (float)%s);%s }' % (ea_d(i), F(rd), (' %s = ea;' % R(ra)) if op == 53 else ''))
    elif op in (54, 55):  # stfd(u)
        o('{ u32 ea = %s; W64(ea, GETF64(%d));%s }' % (ea_d(i), rd, (' %s = ea;' % R(ra)) if op == 55 else ''))
    elif op == 31:
        translate31(i, o)
    elif op == 59:
        translate59(i, o)
    elif op == 63:
        translate63(i, o)
    elif op == 19:
        x = i.xo
        bt, ba, bb = rd, ra, rb
        crops = {33: '!({a} | {b})', 129: '{a} & !{b}', 193: '{a} ^ {b}', 225: '!({a} & {b})', 257: '{a} & {b}',
                 289: '!({a} ^ {b})', 417: '{a} | !{b}', 449: '{a} | {b}'}
        if x in crops:
            e = crops[x].format(a='CRBIT(%d)' % ba, b='CRBIT(%d)' % bb)
            o('SETCRBIT(%d, %s);' % (bt, e))
        elif x == 0:   # mcrf
            o('SETCRF(%d, GETCRF(%d));' % (rd >> 2, ra >> 2))
        elif x == 150: # isync
            o('/* isync */')
        elif x == 50:  # rfi
            o('ppc_rfi(c);')
        else:
            raise Unknown('op19 xo %d' % x)
    elif op == 17:
        o('ppc_sc(c, 0x%08xu);' % i.addr)
    elif op == 3:
        o('ppc_trap(c, 0x%08xu);' % i.addr)
    else:
        raise Unknown('op %d' % op)
    return out

ARITH = {266, 10, 138, 40, 8, 136, 202, 200, 234, 232, 104, 235, 75, 11, 491, 459}

def translate31(i, o):
    w = i.w; x = i.xo; rd, ra, rb = i.rd, i.ra, i.rb
    xo9 = (w >> 1) & 0x1ff
    if xo9 in ARITH:
        if w & 0x400:
            o('/* OE set: overflow not tracked */')
        a, b, d = R(ra), R(rb), R(rd)
        if xo9 == 266: o('%s = %s + %s;' % (d, a, b))
        elif xo9 == 10: o('{ u32 a = %s, b = %s; u32 r = a + b; c->xer_ca = r < a; %s = r; }' % (a, b, d))
        elif xo9 == 138: o('{ u64 r = (u64)%s + %s + c->xer_ca; c->xer_ca = (u32)(r >> 32); %s = (u32)r; }' % (a, b, d))
        elif xo9 == 40: o('%s = %s - %s;' % (d, b, a))
        elif xo9 == 8: o('{ u32 a = %s, b = %s; c->xer_ca = b >= a; %s = b - a; }' % (a, b, d))
        elif xo9 == 136: o('{ u64 r = (u64)(u32)~%s + %s + c->xer_ca; c->xer_ca = (u32)(r >> 32); %s = (u32)r; }' % (a, b, d))
        elif xo9 == 202: o('{ u64 r = (u64)%s + c->xer_ca; c->xer_ca = (u32)(r >> 32); %s = (u32)r; }' % (a, d))
        elif xo9 == 200: o('{ u64 r = (u64)(u32)~%s + c->xer_ca; c->xer_ca = (u32)(r >> 32); %s = (u32)r; }' % (a, d))
        elif xo9 == 234: o('{ u64 r = (u64)%s + c->xer_ca + 0xffffffffull; c->xer_ca = (u32)(r >> 32); %s = (u32)r; }' % (a, d))
        elif xo9 == 232: o('{ u64 r = (u64)(u32)~%s + c->xer_ca + 0xffffffffull; c->xer_ca = (u32)(r >> 32); %s = (u32)r; }' % (a, d))
        elif xo9 == 104: o('%s = (u32)-(s32)%s;' % (d, a))
        elif xo9 == 235: o('%s = (u32)((s32)%s * (s32)%s);' % (d, a, b))
        elif xo9 == 75: o('%s = (u32)(((s64)(s32)%s * (s32)%s) >> 32);' % (d, a, b))
        elif xo9 == 11: o('%s = (u32)(((u64)%s * %s) >> 32);' % (d, a, b))
        elif xo9 == 491: o('%s = DIVW(%s, %s);' % (d, a, b))
        elif xo9 == 459: o('%s = DIVWU(%s, %s);' % (d, a, b))
        if i.rc: o(cr0(d))
        return
    s, a, b = R(rd), R(ra), R(rb)
    logic = {28: '%s & %s', 60: '%s & ~%s', 444: '%s | %s', 412: '%s | ~%s', 316: '%s ^ %s',
             124: '~(%s | %s)', 476: '~(%s & %s)', 284: '~(%s ^ %s)'}
    if x in logic:
        o('%s = %s;' % (a, logic[x] % (s, b)))
        if i.rc: o(cr0(a))
    elif x == 0:   o('CMPS(%d, (s32)%s, (s32)%s);' % (rd >> 2, a, b))
    elif x == 32:  o('CMPU(%d, %s, %s);' % (rd >> 2, a, b))
    elif x == 24:  o('%s = (%s & 0x20) ? 0 : %s << (%s & 31);' % (a, b, s, b)); i.rc and o(cr0(a))
    elif x == 536: o('%s = (%s & 0x20) ? 0 : %s >> (%s & 31);' % (a, b, s, b)); i.rc and o(cr0(a))
    elif x == 792: o('%s = SRAW(c, %s, %s);' % (a, s, b)); i.rc and o(cr0(a))
    elif x == 824: o('%s = SRAWI(c, %s, %d);' % (a, s, rb)); i.rc and o(cr0(a))
    elif x == 26:  o('%s = CNTLZW(%s);' % (a, s)); i.rc and o(cr0(a))
    elif x == 922: o('%s = (u32)(s32)(s16)%s;' % (a, s)); i.rc and o(cr0(a))
    elif x == 954: o('%s = (u32)(s32)(s8)%s;' % (a, s)); i.rc and o(cr0(a))
    elif x in X_LOADS:
        if x in X_LOAD_UPDATE:
            o('{ u32 ea = %s; %s = (u32)%s(ea); %s = ea; }' % (ea_x(i), s, X_LOADS[x], a))
        else:
            o('%s = (u32)%s(%s);' % (s, X_LOADS[x], ea_x(i)))
    elif x in X_STORES:
        if x in X_STORE_UPDATE:
            o('{ u32 ea = %s; %s(ea, %s); %s = ea; }' % (ea_x(i), X_STORES[x], s, a))
        else:
            o('%s(%s, %s);' % (X_STORES[x], ea_x(i), s))
    elif x == 20:  o('%s = R32(%s);' % (s, ea_x(i)))                          # lwarx
    elif x == 150: o('W32(%s, %s); SETCRF(0, 2 | (c->xer_so & 1));' % (ea_x(i), s))  # stwcx.
    elif x == 534: o('%s = BSWAP32(R32(%s));' % (s, ea_x(i)))
    elif x == 790: o('%s = BSWAP16(R16(%s));' % (s, ea_x(i)))
    elif x == 662: o('W32(%s, BSWAP32(%s));' % (ea_x(i), s))
    elif x == 918: o('W16(%s, BSWAP16(%s));' % (ea_x(i), s))
    elif x in (535, 567):  # lfsx, lfsux
        o('{ u32 ea = %s; %s = (double)RF32(ea);%s }' % (ea_x(i), F(rd), (' %s = ea;' % a) if x == 567 else ''))
    elif x in (599, 631):
        o('{ u32 ea = %s; SETF64(%d, R64(ea));%s }' % (ea_x(i), rd, (' %s = ea;' % a) if x == 631 else ''))
    elif x in (663, 695):
        o('{ u32 ea = %s; WF32(ea, (float)%s);%s }' % (ea_x(i), F(rd), (' %s = ea;' % a) if x == 695 else ''))
    elif x in (727, 759):
        o('{ u32 ea = %s; W64(ea, GETF64(%d));%s }' % (ea_x(i), rd, (' %s = ea;' % a) if x == 759 else ''))
    elif x == 983: o('W32(%s, (u32)GETF64(%d));' % (ea_x(i), rd))       # stfiwx
    elif x == 19:  o('%s = c->cr;' % s)                                    # mfcr
    elif x == 144:                                                         # mtcrf
        crm = (i.w >> 12) & 0xff
        m = 0
        for f in range(8):
            if crm & (0x80 >> f): m |= 0xf << (28 - 4 * f)
        o('c->cr = (c->cr & 0x%08xu) | (%s & 0x%08xu);' % ((~m) & 0xffffffff, s, m))
    elif x == 512: o('SETCRF(%d, (c->xer_so << 3) | (c->xer_ca << 1)); c->xer_so = 0; c->xer_ca = 0;' % (rd >> 2))  # mcrxr
    elif x in (339, 371):  # mfspr, mftb
        spr = ((i.w >> 16) & 31) | (((i.w >> 11) & 31) << 5)
        if spr == 8: o('%s = c->lr;' % s)
        elif spr == 9: o('%s = c->ctr;' % s)
        elif spr == 1: o('%s = (c->xer_so << 31) | (c->xer_ca << 29) | (c->xer_bc & 0x7f);' % s)
        else: o('%s = ppc_mfspr(c, %d);' % (s, spr))
    elif x == 467:  # mtspr
        spr = ((i.w >> 16) & 31) | (((i.w >> 11) & 31) << 5)
        if spr == 8: o('c->lr = %s;' % s)
        elif spr == 9: o('c->ctr = %s;' % s)
        elif spr == 1: o('{ u32 v = %s; c->xer_so = v >> 31; c->xer_ca = (v >> 29) & 1; c->xer_bc = v & 0x7f; }' % s)
        else: o('ppc_mtspr(c, %d, %s);' % (spr, s))
    elif x == 83:  o('%s = ppc_mfmsr(c);' % s)
    elif x == 146: o('ppc_mtmsr(c, %s);' % s)
    elif x == 1014: o('DCBZ(%s);' % ea_x(i))
    elif x in (54, 86, 246, 278, 470, 982, 598, 854, 566, 306, 370):     # cache/sync/tlb hints
        o('/* cache or sync op %d */' % x)
    elif x == 4:   o('ppc_trap(c, 0x%08xu);' % i.addr)
    elif x == 597:  # lswi
        n = rb or 32
        o('LSWI(c, %s, %d, %d);' % ('0' if ra == 0 else a, rd, n))
    elif x == 725:  # stswi
        n = rb or 32
        o('STSWI(c, %s, %d, %d);' % ('0' if ra == 0 else a, rd, n))
    else:
        raise Unknown('op31 xo %d' % x)

def fcr1(i, o):
    if i.rc: o('SETCRF(1, c->fpscr >> 28);')

def translate59(i, o):
    x = (i.w >> 1) & 31
    d, a, b, cc = F(i.rd), F(i.ra), F(i.rb), F((i.w >> 6) & 31)
    S = lambda e: o('%s = (double)(float)(%s);' % (d, e))
    if x == 18: S('%s / %s' % (a, b))
    elif x == 20: S('%s - %s' % (a, b))
    elif x == 21: S('%s + %s' % (a, b))
    elif x == 22: S('sqrt(%s)' % b)
    elif x == 24: S('1.0 / %s' % b)
    elif x == 25: S('%s * %s' % (a, cc))
    elif x == 28: S('%s * %s - %s' % (a, cc, b))
    elif x == 29: S('%s * %s + %s' % (a, cc, b))
    elif x == 30: S('-(%s * %s - %s)' % (a, cc, b))
    elif x == 31: S('-(%s * %s + %s)' % (a, cc, b))
    else: raise Unknown('op59 %d' % x)
    fcr1(i, o)

def translate63(i, o):
    x5 = (i.w >> 1) & 31
    x = i.xo
    d, a, b, cc = F(i.rd), F(i.ra), F(i.rb), F((i.w >> 6) & 31)
    if x5 >= 18:  # A-form (all X-form opcodes here have xo & 31 < 18)
        ops = {18: '%s / %s' % (a, b), 20: '%s - %s' % (a, b), 21: '%s + %s' % (a, b), 22: 'sqrt(%s)' % b,
               25: '%s * %s' % (a, cc), 26: '1.0 / sqrt(%s)' % b, 28: '%s * %s - %s' % (a, cc, b),
               29: '%s * %s + %s' % (a, cc, b), 30: '-(%s * %s - %s)' % (a, cc, b),
               31: '-(%s * %s + %s)' % (a, cc, b), 23: '(%s >= 0.0) ? %s : %s' % (a, cc, b),
               24: '1.0 / %s' % b}
        if x5 in ops:
            o('%s = %s;' % (d, ops[x5])); fcr1(i, o); return
        raise Unknown('op63 a-form %d' % x5)
    if x in (0, 32):   o('FCMP(%d, %s, %s);' % (i.rd >> 2, a, b))
    elif x == 12:      o('%s = (double)(float)%s;' % (d, b))
    elif x == 14:      o('SETF64(%d, 0xfff8000000000000ull | (u32)FCTIW(%s));' % (i.rd, b))
    elif x == 15:      o('SETF64(%d, 0xfff8000000000000ull | (u32)FCTIWZ(%s));' % (i.rd, b))
    elif x == 40:      o('%s = -%s;' % (d, b))
    elif x == 72:      o('SETF64(%d, GETF64(%d));' % (i.rd, i.rb))
    elif x == 136:     o('%s = -fabs(%s);' % (d, b))
    elif x == 264:     o('%s = fabs(%s);' % (d, b))
    elif x == 583:     o('SETF64(%d, (u64)c->fpscr);' % i.rd)
    elif x == 711:     o('c->fpscr = (u32)GETF64(%d); /* mtfsf */' % i.rb)
    elif x == 38:      o('c->fpscr |= 0x80000000u >> %d;' % i.rd)
    elif x == 70:      o('c->fpscr &= ~(0x80000000u >> %d);' % i.rd)
    elif x == 134:     o('{ int sh = 28 - 4 * %d; c->fpscr = (c->fpscr & ~(0xfu << sh)) | (%du << sh); }' % (i.rd >> 2, (i.w >> 12) & 15))
    elif x == 64:      o('SETCRF(%d, (c->fpscr >> (28 - 4 * %d)) & 15);' % (i.rd >> 2, i.ra >> 2))
    else: raise Unknown('op63 xo %d' % x)
    fcr1(i, o)
