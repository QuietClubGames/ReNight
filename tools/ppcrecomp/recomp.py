"""ReNight PowerPC static recompiler: 3DO / M2 ELF -> C.

usage: python tools/ppcrecomp/recomp.py <elf> <out dir> [--name game] [--text-base 0x100000] [--import-base 0x80000]

Writes into <out dir>:
  <name>_funcs_NN.c   translated functions (one C function per guest function)
  <name>_funcs.h      prototypes
  <name>_table.c      guest address -> function table (for indirect calls) and import slots
  <name>_image.bin    linked .text + .data (relocated), loaded at text base by the runtime
  <name>_report.txt   what was found and anything that could not be translated
The game files themselves are never part of the repository: this runs on the player's PC (Setup).
"""
import argparse, collections, os, struct, sys
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from elf3do import Elf3DO
from ppc import Insn, branch_info, cond_expr, translate, Unknown, bo_always

FUNCS_PER_FILE = 250

def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('elf'); ap.add_argument('out')
    ap.add_argument('--name', default='game')
    ap.add_argument('--overrides', help='file of "address name" lines: f_<address> calls OVR_<name> instead (the original stays as f_<address>_orig); "@address name" calls HOOK_<name> before that instruction')
    ap.add_argument('--text-base', type=lambda s: int(s, 0), default=0x00100000)
    ap.add_argument('--import-base', type=lambda s: int(s, 0), default=0x00080000)
    a = ap.parse_args()
    e = Elf3DO(a.elf, a.text_base, a.import_base)
    os.makedirs(a.out, exist_ok=True)
    pre = a.name
    text_end = e.text_base + len(e.text)

    # ---- jump tables: ADDR32 words inside .text --------------------------------
    jt_words = sorted(e.text_words)
    data_in_text = set(jt_words)
    case_targets = set(e.text_words.values())

    # ---- jump tables: runs of ADDR32 words in .text, found by the lis/addi that loads their start
    def table_at(addr):
        if addr not in data_in_text or (addr - 4) in data_in_text and addr not in table_starts:
            return None
        out = []
        while addr in data_in_text:
            out.append(e.text_words[addr]); addr += 4
        return out
    table_starts = {a_ for a_ in data_in_text if (a_ - 4) not in data_in_text}
    for v in e.text_refs.values():
        if v in data_in_text:
            table_starts.add(v)

    def exits(imp):
        # _restgprs_NN_l / _restfprs_NN_l restore registers and LR and return to the caller
        return imp.name.startswith(('_restgprs_', '_restfprs_')) and imp.name.endswith('_l')

    def valid(i):
        k, t = branch_info(i)
        if k:
            return True
        try:
            translate(i, None)
            return True
        except Unknown:
            return False

    # ---- explore: a function is every instruction reachable from its start without calls
    def explore(start, starts):
        seen, work = set(), [start]
        calls, switches, bad = set(), {}, None
        pending_tables = []
        while work:
            a_ = work.pop()
            while True:
                if a_ in seen:
                    break
                if not e.in_text(a_) or a_ in data_in_text or a_ & 3:
                    bad = bad or a_; break
                if a_ != start and a_ in starts:
                    break          # runs into another function: a tail call, decided when emitting
                i = Insn(a_, e.word(a_))
                seen.add(a_)
                if a_ in e.text_refs and e.text_refs[a_] in table_starts:
                    pending_tables.append(e.text_refs[a_])
                if a_ in e.import_calls:
                    k, _ = branch_info(i)
                    if k == 'b' or exits(e.import_calls[a_]):
                        break
                    a_ += 4; continue
                if not valid(i):
                    bad = bad or a_; break
                k, t = branch_info(i)
                w = i.w; bo = (w >> 21) & 31
                if k == 'bl':
                    if t != a_ + 4: calls.add(t)
                elif k == 'b':
                    if t in starts and t != start: break
                    a_ = t; continue
                elif k == 'bc':
                    if not (t in starts and t != start): work.append(t)
                    if bo_always(bo): break
                elif k == 'bcl':
                    if t != a_ + 4: calls.add(t)
                elif k == 'bclr' and bo_always(bo):
                    break
                elif k == 'bcctr':
                    tabs = pending_tables[:]
                    cases = []
                    for tb in tabs:
                        cases += table_at(tb) or []
                    switches[a_] = sorted(set(cases))
                    work.extend(cases)
                    if bo_always(bo): break
                a_ += 4
        return seen, calls, switches, bad

    strong = {e.entry}
    weak = set(p for p in e.code_ptrs if e.in_text(p) and not p & 3 and p not in data_in_text)
    weak |= set(v for v in e.text_refs.values() if e.in_text(v) and not v & 3 and v not in data_in_text)
    rejected = set()
    starts = set(strong)
    # weak seeds (pointers) count as functions only if their code decodes cleanly
    for p in sorted(weak):
        if p in starts: continue
        _, _, _, bad = explore(p, starts | {p})
        if bad is None: starts.add(p)
        else: rejected.add(p)
    funcs = {}
    gap_funcs = set()
    while True:
        changed = False
        for st in sorted(starts):
            if st in funcs: continue
            seen, calls, switches, bad = explore(st, starts)
            funcs[st] = (seen, switches, bad)
            for t in calls:
                if e.in_text(t) and t not in starts:
                    starts.add(t); changed = True
        if changed:
            continue
        if True:
            # a new start splits functions explored earlier: redo those that contain one
            redo = [st for st, (seen, _, _) in funcs.items() if any(s in seen and s != st for s in starts)]
            for st in redo: del funcs[st]
            if redo: continue

        # gap fill: clean code straight after a function's last instruction, never reached
        # (unused library functions, or ones only reached through a computed address)
        covered_now = set()
        for seen, _, _ in funcs.values(): covered_now |= seen
        gap = []
        for a_ in range(e.text_base, text_end, 4):
            if a_ in covered_now or a_ in data_in_text or a_ in starts or a_ in rejected: continue
            prev = a_ - 4
            if a_ == e.text_base or prev in covered_now or prev in data_in_text or (e.word(a_) >> 16) == 0x9421:
                gap.append(a_)
        added = False
        for g in gap:
            if any(g in s for s, _, _ in funcs.values()): continue
            if e.word(g) == 0: continue
            _, _, _, bad = explore(g, starts | {g})
            if bad is None:
                starts.add(g); added = True; gap_funcs.add(g)
            else:
                rejected.add(g)
        if not added: break

    # ---- translate --------------------------------------------------------------
    unknown = collections.Counter()
    unknown_where = {}
    stats = collections.Counter()
    bodies = []
    start_set = set(starts)
    stats['pointer seeds rejected (data)'] = len(rejected)
    stats['unreferenced functions kept'] = len(gap_funcs)
    covered = set()
    for st, (seen, _, bad) in funcs.items():
        covered |= seen
        if bad is not None:
            stats['functions reaching bad code'] += 1
            unknown_where.setdefault('bad code in f_%08X' % st, bad)
            unknown['bad code in f_%08X' % st] += 1

    def fname(addr): return 'f_%08X' % addr

    # "@address name" lines in the overrides file: HOOK_<name>(c) is called before that instruction
    hooks = {}
    if a.overrides:
        for ln in open(a.overrides):
            ln = ln.split('#')[0].split()
            if len(ln) >= 2 and ln[0][0] == '@': hooks[int(ln[0][1:], 16)] = ln[1]
    hooked = set()

    for st in sorted(funcs):
        seen, switches, bad = funcs[st]
        order = sorted(seen)
        labels = {st}
        for a_ in order:
            i = Insn(a_, e.word(a_))
            k, t = branch_info(i)
            if a_ in e.import_calls: continue
            if k in ('b', 'bc') and t in seen: labels.add(t)
        for cs_ in switches.values():
            labels |= set(x for x in cs_ if x in seen)
        lines = (['/* %s */' % e.symbols[st]] if st in e.symbols else []) + ['void %s(ppc_ctx *c) {' % fname(st)]
        # A function that sets LR itself (mtlr) may use blr as a jump: hand-written Mercury code chains its
        # pipeline stages with "mtlr rX; blr". Such functions remember the return address they were called
        # with; blr returns only when LR still holds it, otherwise it jumps to LR (see PPC_BLR in ppc_ctx.h).
        # Every function takes over a return address passed along by such a jump (PPC_ENTRY_LR).
        sets_lr = any((e.word(a_) & 0xfc1fffff) == 0x7c0803a6 for a_ in seen)
        lines.append('    const u32 entry_lr = PPC_ENTRY_LR(); (void)entry_lr;')
        if sets_lr: stats['functions that set LR (blr may jump)'] += 1
        if order and order[0] != st:
            lines.append('    goto L_%08X;' % st)

        here = [st]

        def jump(target):
            if target in seen and not (target in start_set and target != st):
                labels.add(target)
                if target <= here[0]:
                    # a loop: let the runtime switch threads now and then (the M2 OS is preemptive)
                    return '{ PPC_LOOP(0x%08xu); goto L_%08X; }' % (here[0], target)
                return 'goto L_%08X;' % target
            if target in start_set:
                return '{ %s(c); return; }' % fname(target)
            return '{ ppc_call(c, 0x%08xu); return; }' % target

        for n, a_ in enumerate(order):
            i = Insn(a_, e.word(a_))
            lines.append(('LBL', a_))
            here[0] = a_
            nxt = a_ + 4
            k, t = branch_info(i)
            w = i.w
            bo, bi = (w >> 21) & 31, (w >> 16) & 31
            falls = True
            if a_ in hooks:
                lines.append('    HOOK_%s(c);' % hooks[a_]); hooked.add(a_)
            if a_ in e.import_calls:
                imp = e.import_calls[a_]
                if k == 'bl' and exits(imp):
                    lines.append('    c->lr = 0x%08xu; HLE_%s(c); return;' % (nxt, imp.name)); falls = False
                elif k == 'bl':
                    lines.append('    c->lr = 0x%08xu; HLE_%s(c);' % (nxt, imp.name))
                else:
                    lines.append('    HLE_%s(c); return;' % imp.name); falls = False
                stats['import calls'] += 1
            elif k == 'b':
                lines.append('    ' + jump(t)); falls = False
            elif k == 'bl':
                if t == nxt:
                    lines.append('    c->lr = 0x%08xu;' % nxt)
                elif t in start_set:
                    lines.append('    c->lr = 0x%08xu; %s(c);' % (nxt, fname(t)))
                else:
                    lines.append('    c->lr = 0x%08xu; ppc_call(c, 0x%08xu);' % (nxt, t))
                stats['calls'] += 1
            elif k == 'bc':
                p, cond = cond_expr(bo, bi)
                lines.append('    %sif (%s) %s' % (p, cond, jump(t)))
                falls = not bo_always(bo)
            elif k == 'bcl':
                p, cond = cond_expr(bo, bi)
                if t == nxt:
                    lines.append('    %sc->lr = 0x%08xu;' % (p, nxt))
                else:
                    lines.append('    %sif (%s) { c->lr = 0x%08xu; ppc_call(c, 0x%08xu); }' % (p, cond, nxt, t))
            elif k == 'bclr':
                p, cond = cond_expr(bo, bi)
                ret = 'PPC_BLR(entry_lr);' if sets_lr else 'return;'
                lines.append('    %s%s%s' % (p, '' if cond == '1' else 'if (%s) ' % cond, ret if cond == '1' else '{ %s }' % ret))
                falls = cond != '1'
            elif k == 'bclrl':
                p, cond = cond_expr(bo, bi)
                lines.append('    %sif (%s) { u32 t = c->lr; c->lr = 0x%08xu; ppc_call(c, t); }' % (p, cond, nxt))
            elif k == 'bcctr':
                p, cond = cond_expr(bo, bi)
                cases = switches.get(a_, [])
                body = []
                if cases:
                    body.append('switch (c->ctr) {')
                    for ct in cases:
                        body.append(' case 0x%08xu: %s' % (ct, jump(ct)))
                    body.append(' default: break; }')
                    stats['switches'] += 1
                else:
                    stats['indirect tail calls'] += 1
                body.append('ppc_call(c, c->ctr); return;')
                if cond == '1':
                    lines.append('    %s%s' % (p, ' '.join(body))); falls = False
                else:
                    lines.append('    %sif (%s) { %s }' % (p, cond, ' '.join(body)))
            elif k == 'bcctrl':
                p, cond = cond_expr(bo, bi)
                lines.append('    %sif (%s) { c->lr = 0x%08xu; ppc_call(c, c->ctr); }' % (p, cond, nxt))
                stats['indirect calls'] += 1
            else:
                try:
                    for l in translate(i, None):
                        lines.append('    ' + l)
                except Unknown as ex:
                    lines.append('    ppc_illegal(c, 0x%08xu, 0x%08xu);' % (a_, w)); falls = False
            stats['instructions'] += 1
            if falls:
                following = order[n + 1] if n + 1 < len(order) else None
                if following != nxt:
                    lines.append('    ' + jump(nxt))
                    if nxt in start_set and nxt not in seen: stats['fall into next function'] += 1
        # jump() can add labels after their place was passed, so labels are placed at the end
        lines = [('L_%08X:' % l[1] if l[1] in labels else None) if isinstance(l, tuple) else l for l in lines]
        txt = '\n'.join(l for l in lines if l is not None)
        bodies.append((st, txt + '\n}'))
    funcs = [(st, None) for st in sorted(funcs)]
    overrides = {}
    if a.overrides:
        for ln in open(a.overrides):
            ln = ln.split('#')[0].split()
            if len(ln) >= 2 and ln[0][0] != '@': overrides[int(ln[0], 16)] = ln[1]
        for k, (st, txt) in enumerate(bodies):
            if st in overrides:
                head = 'void %s(ppc_ctx *c) {' % fname(st)
                txt = txt.replace(head, 'void %s_orig(ppc_ctx *c) {' % fname(st), 1)
                bodies[k] = (st, txt + '\n\nvoid %s(ppc_ctx *c) { OVR_%s(c); }' % (fname(st), overrides[st]))
        missing = set(overrides) - set(st for st, _ in funcs)
        if missing: sys.exit('overrides for unknown functions: ' + ', '.join('%08X' % m for m in missing))
        missing = set(hooks) - hooked
        if missing: sys.exit('hooks at unknown instructions: ' + ', '.join('%08X' % m for m in sorted(missing)))

    # ---- write -----------------------------------------------------------------
    hdr = os.path.join(a.out, pre + '_funcs.h')
    with open(hdr, 'w') as f:
        f.write('/* generated by tools/ppcrecomp/recomp.py from %s - do not edit */\n#pragma once\n#include "ppc_ctx.h"\n' % os.path.basename(a.elf))
        f.write('#define %s_TEXT_BASE 0x%08xu\n#define %s_DATA_BASE 0x%08xu\n#define %s_BSS_BASE 0x%08xu\n#define %s_BSS_SIZE 0x%08xu\n#define %s_END 0x%08xu\n#define %s_ENTRY 0x%08xu\n'
                % (pre.upper(), e.text_base, pre.upper(), e.data_base, pre.upper(), e.bss_base, pre.upper(), e.bss_size, pre.upper(), e.end, pre.upper(), e.entry))
        f.write('#define %s_IMAGE_SIZE 0x%xu\n' % (pre.upper(), e.data_base - e.text_base + len(e.data)))
        f.write('#ifdef __cplusplus\nextern "C" {\n#endif\n')
        for st, _ in funcs:
            f.write('void %s(ppc_ctx *c);\n' % fname(st))
        for imp in sorted(e.imports.values(), key=lambda x: x.index):
            f.write('void HLE_%s(ppc_ctx *c); /* %s #%d */\n' % (imp.name, imp.module, imp.key & 0xffff))
        for nm in sorted(set(hooks.values())):
            f.write('void HOOK_%s(ppc_ctx *c);\n' % nm)
        for st in sorted(overrides):
            f.write('void %s_orig(ppc_ctx *c);\nvoid OVR_%s(ppc_ctx *c);\n' % (fname(st), overrides[st]))
        f.write('#ifdef __cplusplus\n}\n#endif\n')
    for n in range(0, len(bodies), FUNCS_PER_FILE):
        with open(os.path.join(a.out, '%s_funcs_%02d.c' % (pre, n // FUNCS_PER_FILE)), 'w') as f:
            f.write('/* generated - do not edit */\n#include "%s_funcs.h"\n\n' % pre)
            for _, b in bodies[n:n + FUNCS_PER_FILE]:
                f.write(b + '\n\n')
    with open(os.path.join(a.out, pre + '_table.c'), 'w') as f:
        f.write('/* generated - do not edit */\n#include "%s_funcs.h"\n\n' % pre)
        f.write('const ppc_func_entry %s_funcs[] = {\n' % pre)
        for st, _ in funcs:
            f.write('  {0x%08xu, %s},\n' % (st, fname(st)))
        f.write('};\nconst unsigned %s_func_count = %d;\n\n' % (pre, len(funcs)))
        f.write('const ppc_import_entry %s_imports[] = {\n' % pre)
        for imp in sorted(e.imports.values(), key=lambda x: x.index):
            f.write('  {0x%08xu, "%s", "%s", %d, HLE_%s},\n' % (imp.addr, imp.module, imp.name, imp.key & 0xffff, imp.name))
        f.write('};\nconst unsigned %s_import_count = %d;\n' % (pre, len(e.imports)))
    img = bytearray(e.text) + bytearray(e.data_base - e.text_base - len(e.text)) + e.data
    open(os.path.join(a.out, pre + '_image.bin'), 'wb').write(img)

    with open(os.path.join(a.out, pre + '_report.txt'), 'w') as f:
        f.write('%s\n' % a.elf)
        f.write('text 0x%08x-0x%08x  data 0x%08x  bss 0x%08x (+0x%x)  entry 0x%08x\n'
                % (e.text_base, text_end, e.data_base, e.bss_base, e.bss_size, e.entry))
        f.write('modules: %s\n' % ', '.join('%s (id %d)' % m for m in e.modules))
        f.write('functions: %d   jump table words: %d   code covered: %d of %d words\n' % (len(funcs), len(jt_words), len(covered), len(e.text) // 4))
        for k, v in sorted(stats.items()):
            f.write('  %-22s %d\n' % (k, v))
        f.write('untranslated instructions: %d\n' % sum(unknown.values()))
        for k, v in unknown.most_common():
            f.write('  %-20s x%-6d first at 0x%08x\n' % (k, v, unknown_where[k]))
        f.write('imports used (%d):\n' % len(e.imports))
        for imp in sorted(e.imports.values(), key=lambda x: (x.module, x.name)):
            f.write('  %-10s %-26s #%-4d %s\n' % (imp.module, imp.name, imp.key & 0xffff, 'address taken' if imp.is_data else ''))
    print(open(os.path.join(a.out, pre + '_report.txt')).read().split('imports used')[0])

if __name__ == '__main__':
    main()
