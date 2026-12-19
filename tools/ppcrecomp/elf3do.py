"""Load and link a 3DO / Konami M2 PowerPC ELF (relocatable, e_machine 17).

The M2 toolchain (Diab Data) uses its own relocation numbers:
  186  ADDR32      word = S + A
  164  ADDR16_LO   half = (S + A) & 0xffff
  165  ADDR16_HI   half = (S + A) >> 16
  166  ADDR16_HA   half = (S + A + 0x8000) >> 16
  196  ADDR16_LO   to an import (S = the import's guest address)
  197  ADDR16_HI   to an import (the sound program's StartInstrumentVA glue: lis/ori r0)
  198  ADDR16_HA   to an import
  202  REL24       bl/b to an import (left as is; the translator calls the import directly)
For local relocations the "symbol" is the section index (2 .text, 3 .data, 4 .bss).
For imports the symbol is (index into .imp3do's module list << 16) | ordinal, and the
names in .symtab are listed in the order the imports are first used in the file.
"""
import struct

R_ADDR32, R_LO, R_HI, R_HA, R_IMP_LO, R_IMP_HI, R_IMP_HA, R_IMP_REL24 = 186, 164, 165, 166, 196, 197, 198, 202

class Import:
    def __init__(self, key, name, module, index):
        self.key, self.name, self.module, self.index = key, name, module, index
        self.addr = 0          # guest address of its slot (function thunk or data object)
        self.is_data = False   # referenced by ha/lo (address taken) rather than only called

def _cs(b, off):
    return b[off:b.index(b'\0', off)].decode('latin-1')

class Elf3DO:
    def __init__(self, path, text_base, import_base, import_slot=0x400):
        d = open(path, 'rb').read()
        self.path = path
        shoff = struct.unpack_from('>I', d, 0x20)[0]
        es, n, si = struct.unpack_from('>HHH', d, 0x2e)
        sh = [struct.unpack_from('>IIIIIIIIII', d, shoff + i * es) for i in range(n)]
        names = [_cs(d, sh[si][4] + s[0]) for s in sh]
        self.sec = {nm: s for nm, s in zip(names, sh)}
        idx = {nm: i for i, nm in enumerate(names)}
        entry_off = struct.unpack_from('>I', d, 0x18)[0]

        def body(nm):
            s = self.sec[nm]
            return bytearray(d[s[4]:s[4] + s[5]])
        self.text = body('.text')
        self.data = body('.data') if '.data' in self.sec else bytearray()
        self.bss_size = self.sec['.bss'][5] if '.bss' in self.sec else 0

        def align(x, a=0x1000): return (x + a - 1) & ~(a - 1)
        self.text_base = text_base
        self.data_base = align(text_base + len(self.text))
        self.bss_base = align(self.data_base + len(self.data))
        self.end = align(self.bss_base + self.bss_size)
        self.entry = text_base + entry_off
        base_of = {idx['.text']: self.text_base, idx.get('.data', -1): self.data_base,
                   idx.get('.bss', -1): self.bss_base}
        self.sec_index = {'text': idx['.text'], 'data': idx.get('.data', -1), 'bss': idx.get('.bss', -1)}

        # import modules (.imp3do: header, then {name offset, module id, version} per module, then names)
        imp = d[self.sec['.imp3do'][4]:self.sec['.imp3do'][4] + self.sec['.imp3do'][5]]
        nmods = struct.unpack_from('>I', imp, 16)[0]
        self.modules = []
        strbase = 20 + 12 * nmods
        for m in range(nmods):
            no, mid, ver = struct.unpack_from('>III', imp, 20 + 12 * m)
            self.modules.append((_cs(imp, strbase + no), mid))

        # symbol names, in first-use order
        st = self.sec['.symtab']; strt = sh[st[6]]
        symnames = [_cs(d, strt[4] + struct.unpack_from('>I', d, st[4] + j * 16)[0]) for j in range(st[5] // 16)][1:]

        rels = []
        for rs, target in (('.rela.text', 'text'), ('.rela.data', 'data')):
            if rs not in self.sec:
                continue
            s = self.sec[rs]
            for j in range(s[5] // 12):
                off, info, add = struct.unpack_from('>IIi', d, s[4] + j * 12)
                rels.append((target, off, info & 0xff, info >> 8, add))

        # imports, named by first use (sorted by file position: text first, then data)
        self.imports = {}
        order = []
        for target, off, t, sym, add in sorted(rels, key=lambda r: (r[0] != 'text', r[1])):
            if t in (R_IMP_LO, R_IMP_HI, R_IMP_HA, R_IMP_REL24) and sym not in self.imports:
                order.append(sym)
                self.imports[sym] = None
        if len(order) != len(symnames):
            # a file that kept its full symbol table (the sound program): the imports are its undefined symbols
            und, self.symbols = [], {}
            for j in range(1, st[5] // 16):
                no, val, size, info, oth, shn = struct.unpack_from('>IIIBBH', d, st[4] + j * 16)
                nm = _cs(d, strt[4] + no)
                if shn == 0: und.append(nm)
                elif shn == idx['.text'] and (info & 15) == 2: self.symbols[text_base + val] = nm
            symnames = und
        else:
            self.symbols = {}
        if len(order) != len(symnames):
            raise SystemExit('%s: %d imports but %d names' % (path, len(order), len(symnames)))
        for i, (key, nm) in enumerate(zip(order, symnames)):
            mod = self.modules[key >> 16][0]
            imp_ = Import(key, nm, mod, i)
            imp_.addr = import_base + i * import_slot
            self.imports[key] = imp_
        self.import_end = import_base + len(order) * import_slot

        # apply relocations; remember what the translator needs
        self.import_calls = {}       # guest address of a bl/b -> Import
        self.code_ptrs = set()       # guest addresses of code taken as values (data words, ha/lo pairs)
        self.text_words = {}         # guest address of an ADDR32 word inside .text -> its value (jump tables)
        self.text_refs = {}          # insn address -> value, for lo/ha/hi relocations into .text
        for target, off, t, sym, add in rels:
            buf = self.text if target == 'text' else self.data
            where = (self.text_base if target == 'text' else self.data_base) + off
            if t == R_IMP_REL24:
                self.import_calls[where & ~3] = self.imports[sym]
                continue
            if t in (R_IMP_LO, R_IMP_HI, R_IMP_HA):
                S = self.imports[sym].addr
                self.imports[sym].is_data = True
            else:
                if sym not in base_of:
                    raise SystemExit('reloc to unknown section %d' % sym)
                S = base_of[sym]
            v = (S + add) & 0xffffffff
            if t == R_ADDR32:
                struct.pack_into('>I', buf, off, v)
                if sym == self.sec_index['text']:
                    if target == 'text':
                        self.text_words[where] = v
                    else:
                        self.code_ptrs.add(v)
            elif t in (R_LO, R_IMP_LO):
                struct.pack_into('>H', buf, off, v & 0xffff)
            elif t in (R_HI, R_IMP_HI):
                struct.pack_into('>H', buf, off, v >> 16)
            elif t in (R_HA, R_IMP_HA):
                struct.pack_into('>H', buf, off, ((v + 0x8000) >> 16) & 0xffff)
            else:
                raise SystemExit('unknown relocation type %d at %s+%x' % (t, target, off))
            if t in (R_LO, R_HI, R_HA) and sym == self.sec_index['text'] and target == 'text':
                self.text_refs[where & ~3] = v

    def word(self, addr):
        return struct.unpack_from('>I', self.text, addr - self.text_base)[0]

    def in_text(self, addr):
        return self.text_base <= addr < self.text_base + len(self.text)
