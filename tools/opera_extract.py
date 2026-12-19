"""Extract files from a 3DO / Konami M2 "Opera" filesystem image (2048-byte sectors).

usage: python tools/opera_extract.py work/disc/track1.iso work/disc/files
Writes every file and a listing (files.txt: path, size, start sector, type).
"""
import os, struct, sys

def be(b, o): return struct.unpack_from('>I', b, o)[0]

def main(img_path, out_dir):
    img = open(img_path, 'rb').read()
    bs = be(img, 76)
    root_id, root_blocks, root_bs = be(img, 84), be(img, 88), be(img, 92)
    last = be(img, 96)
    root_avatar = be(img, 100)
    listing = []

    def walk(start, nblocks, dirbs, path):
        blk = 0
        while blk != 0xFFFFFFFF and blk < nblocks:
            base = (start + blk) * bs
            b = img[base:base + dirbs]
            nxt, prev, flags, first_free, first_ent = struct.unpack_from('>iiIII', b, 0)
            o = first_ent
            while o < first_free:
                eflags, eid = be(b, o), be(b, o + 4)
                etype = b[o + 8:o + 12].decode('latin-1')
                ebs, ebytes, eblocks = be(b, o + 12), be(b, o + 16), be(b, o + 20)
                name = b[o + 32:o + 64].split(b'\0')[0].decode('latin-1')
                lastc = be(b, o + 64)
                av = [be(b, o + 68 + 4 * i) for i in range(lastc + 1)]
                o += 68 + 4 * (lastc + 1)
                full = os.path.join(path, name)
                if (eflags & 0xFF) == 7:
                    os.makedirs(os.path.join(out_dir, full), exist_ok=True)
                    walk(av[0], eblocks, ebs, full)
                else:
                    data = img[av[0] * bs: av[0] * bs + ebytes]
                    os.makedirs(os.path.join(out_dir, path), exist_ok=True)
                    open(os.path.join(out_dir, full), 'wb').write(data)
                    listing.append((full.replace('\\', '/'), ebytes, av[0], etype))
                if eflags & 0x80000000:
                    break
            blk = nxt if nxt >= 0 else 0xFFFFFFFF
            if blk == 0xFFFFFFFF:
                break

    os.makedirs(out_dir, exist_ok=True)
    walk(root_avatar, root_blocks, root_bs, '')
    with open(os.path.join(out_dir, '..', 'files.txt'), 'w') as f:
        for p, n, s, t in listing:
            f.write('%-48s %10d  sector %6d  %s\n' % (p, n, s, t))
    print(len(listing), 'files,', sum(x[1] for x in listing), 'bytes')

if __name__ == '__main__':
    main(sys.argv[1], sys.argv[2])
