/* ReNight import: turns the player's own Evil Night files into ReNight's data folder, once, at setup.

       renight_import <810uba02.chd> <evilngt.zip> <data folder>

   Writes
       files/...     every file on the game disc (its "Opera" file system, track 1)
       files.txt     a listing of them
       music.bin     the disc's audio tracks (2..27), 16-bit little-endian stereo, 2352 bytes a frame
       music.txt     "track first_frame frames" for each of them
       810a03.16h    the gun board's sample ROM, from the MAME zip

   Needs nothing else: the CHD (MAME's compressed disc format, version 5) and the zip are read with
   decoders written here: Huffman (the CHD's hunk map), Deflate, LZMA and FLAC. They follow the published
   formats (RFC 1951, the LZMA specification in the public-domain LZMA SDK, the FLAC format spec) and
   MAME's chd.cpp / chdcodec.cpp for how a CHD lays them out. */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <string>
#include <vector>
#include <direct.h>

typedef uint8_t u8; typedef uint16_t u16; typedef uint32_t u32; typedef uint64_t u64; typedef int32_t s32; typedef int64_t s64;

[[noreturn]] static void fail(const char *fmt, const char *a = "", long long b = 0) {
    fprintf(stderr, "import: "); fprintf(stderr, fmt, a, b); fprintf(stderr, "\n"); exit(1);
}

/* ---------------- bit reader, most significant bit first (CHD map, FLAC) ---------------- */
struct BitsMSB {
    const u8 *s; size_t n, p = 0; u64 buf = 0; int cnt = 0;
    BitsMSB(const u8 *s_, size_t n_) : s(s_), n(n_) {}
    void fill(int k) { while (cnt < k) { buf = (buf << 8) | (p < n ? s[p] : 0); p++; cnt += 8; } }
    u32 peek(int k) { if (!k) return 0; fill(k); return (u32)(buf >> (cnt - k)) & (u32)((1ull << k) - 1); }
    void skip(int k) { cnt -= k; }
    u32 get(int k) { u32 v = peek(k); skip(k); return v; }
    s32 gets(int k) { if (!k) return 0; u32 v = get(k); return (s32)(v << (32 - k)) >> (32 - k); }
    u32 unary() { u32 q = 0; while (get(1) == 0) q++; return q; }
    void align() { cnt -= cnt & 7; }
    size_t bytepos() const { return p - cnt / 8; }
};

/* ---------------- Deflate (RFC 1951), raw ---------------- */
struct Inflate {
    const u8 *s; size_t n, p = 0; u32 bb = 0; int bc = 0;
    std::vector<u8> &out; size_t limit;
    struct Huff { u16 count[16]; u16 sym[320]; };
    Inflate(const u8 *s_, size_t n_, std::vector<u8> &o, size_t lim) : s(s_), n(n_), out(o), limit(lim) {}
    u32 bits(int k) {
        while (bc < k) { bb |= (u32)(p < n ? s[p] : 0) << bc; p++; bc += 8; }
        u32 v = bb & ((1u << k) - 1); bb >>= k; bc -= k; return v;
    }
    static void build(Huff &h, const u8 *len, int num) {
        u16 offs[16]; memset(h.count, 0, sizeof h.count);
        for (int i = 0; i < num; i++) h.count[len[i]]++;
        h.count[0] = 0; offs[1] = 0;
        for (int i = 1; i < 15; i++) offs[i + 1] = offs[i] + h.count[i];
        for (int i = 0; i < num; i++) if (len[i]) h.sym[offs[len[i]]++] = (u16)i;
    }
    int decode(const Huff &h) {
        int code = 0, first = 0, index = 0;
        for (int len = 1; len < 16; len++) {
            code |= bits(1);
            int count = h.count[len];
            if (code - count < first) return h.sym[index + (code - first)];
            index += count; first += count; first <<= 1; code <<= 1;
        }
        fail("bad deflate data");
    }
    void codes(const Huff &lh, const Huff &dh) {
        static const u16 lbase[29] = {3,4,5,6,7,8,9,10,11,13,15,17,19,23,27,31,35,43,51,59,67,83,99,115,131,163,195,227,258};
        static const u8 lext[29] = {0,0,0,0,0,0,0,0,1,1,1,1,2,2,2,2,3,3,3,3,4,4,4,4,5,5,5,5,0};
        static const u16 dbase[30] = {1,2,3,4,5,7,9,13,17,25,33,49,65,97,129,193,257,385,513,769,1025,1537,2049,3073,4097,6145,8193,12289,16385,24577};
        static const u8 dext[30] = {0,0,0,0,1,1,2,2,3,3,4,4,5,5,6,6,7,7,8,8,9,9,10,10,11,11,12,12,13,13};
        for (;;) {
            int sym = decode(lh);
            if (sym < 256) { out.push_back((u8)sym); continue; }
            if (sym == 256) return;
            sym -= 257;
            if (sym >= 29) fail("bad deflate length");
            int len = lbase[sym] + bits(lext[sym]);
            int ds = decode(dh);
            if (ds >= 30) fail("bad deflate distance");
            size_t dist = dbase[ds] + bits(dext[ds]);
            if (dist > out.size()) fail("deflate distance too far");
            size_t from = out.size() - dist;
            for (int i = 0; i < len; i++) out.push_back(out[from + i]);
        }
    }
    void run() {
        int last;
        do {
            last = bits(1);
            int type = bits(2);
            if (type == 0) {
                bb = 0; bc = 0;
                if (p + 4 > n) fail("bad stored block");
                u32 len = s[p] | s[p + 1] << 8; p += 4;
                if (p + len > n) fail("bad stored block");
                out.insert(out.end(), s + p, s + p + len); p += len;
            } else if (type == 1) {
                static Huff lf, df; static bool made;
                if (!made) {
                    u8 l[288]; int i = 0;
                    for (; i < 144; i++) l[i] = 8; for (; i < 256; i++) l[i] = 9; for (; i < 280; i++) l[i] = 7; for (; i < 288; i++) l[i] = 8;
                    build(lf, l, 288);
                    for (i = 0; i < 30; i++) l[i] = 5;
                    build(df, l, 30); made = true;
                }
                codes(lf, df);
            } else if (type == 2) {
                static const u8 order[19] = {16,17,18,0,8,7,9,6,10,5,11,4,12,3,13,2,14,1,15};
                int nlen = bits(5) + 257, ndist = bits(5) + 1, ncode = bits(4) + 4;
                u8 l[320] = {0};
                for (int i = 0; i < ncode; i++) l[order[i]] = (u8)bits(3);
                Huff ch; build(ch, l, 19);
                int i = 0;
                while (i < nlen + ndist) {
                    int sym = decode(ch);
                    if (sym < 16) { l[i++] = (u8)sym; continue; }
                    int rep, v = 0;
                    if (sym == 16) { if (!i) fail("bad deflate lengths"); v = l[i - 1]; rep = 3 + bits(2); }
                    else if (sym == 17) rep = 3 + bits(3);
                    else rep = 11 + bits(7);
                    if (i + rep > nlen + ndist) fail("bad deflate lengths");
                    while (rep--) l[i++] = (u8)v;
                }
                Huff lh, dh; build(lh, l, nlen); build(dh, l + nlen, ndist);
                codes(lh, dh);
            } else fail("bad deflate block type");
        } while (!last && out.size() < limit);
    }
};
static void inflate_to(const u8 *src, size_t n, u8 *dst, size_t want) {
    std::vector<u8> o; o.reserve(want);
    Inflate z(src, n, o, want); z.run();
    if (o.size() < want) fail("deflate data too short");
    memcpy(dst, o.data(), want);
}

/* ---------------- LZMA (raw stream, lc=3 lp=0 pb=2 as MAME's CHD codec writes it) ---------------- */
struct Lzma {
    const u8 *s; size_t n, p = 0; u32 range = 0xffffffffu, code = 0;
    u8 next() { return p < n ? s[p++] : 0; }
    void norm() { if (range < (1u << 24)) { range <<= 8; code = (code << 8) | next(); } }
    int bit(u16 &pr) {
        u32 bound = (range >> 11) * pr;
        if (code < bound) { pr += (2048 - pr) >> 5; range = bound; norm(); return 0; }
        pr -= pr >> 5; code -= bound; range -= bound; norm(); return 1;
    }
    u32 direct(int k) {
        u32 r = 0;
        while (k--) { range >>= 1; code -= range; u32 t = 0 - (code >> 31); code += range & t; norm(); r = (r << 1) + (t + 1); }
        return r;
    }
    u32 tree(u16 *pr, int k) { u32 m = 1; for (int i = 0; i < k; i++) m = (m << 1) + bit(pr[m]); return m - (1u << k); }
    u32 rtree(u16 *pr, int k) { u32 m = 1, sym = 0; for (int i = 0; i < k; i++) { int b = bit(pr[m]); m = (m << 1) + b; sym |= (u32)b << i; } return sym; }
    struct Len { u16 choice = 1024, choice2 = 1024, low[16][8], mid[16][8], high[256];
        Len() { for (auto &a : low) for (auto &x : a) x = 1024; for (auto &a : mid) for (auto &x : a) x = 1024; for (auto &x : high) x = 1024; } };
    u32 len(Len &l, int ps) {
        if (!bit(l.choice)) return tree(l.low[ps], 3);
        if (!bit(l.choice2)) return 8 + tree(l.mid[ps], 3);
        return 16 + tree(l.high, 8);
    }
    void decode(const u8 *src, size_t sn, u8 *out, size_t outn) {
        s = src; n = sn; p = 0; range = 0xffffffffu; code = 0;
        next(); for (int i = 0; i < 4; i++) code = (code << 8) | next();
        const int lc = 3, pb = 2;
        std::vector<u16> lit(0x300 << lc, 1024);
        u16 slot[4][64], posd[115], align[16], isMatch[192], isRep[12], g0[12], g1[12], g2[12], rep0long[192];
        for (auto &a : slot) for (auto &x : a) x = 1024;
        for (auto &x : posd) x = 1024; for (auto &x : align) x = 1024; for (auto &x : isMatch) x = 1024;
        for (auto &x : isRep) x = 1024; for (auto &x : g0) x = 1024; for (auto &x : g1) x = 1024; for (auto &x : g2) x = 1024;
        for (auto &x : rep0long) x = 1024;
        Len lenD, repD;
        u32 rep0 = 0, rep1 = 0, rep2 = 0, rep3 = 0; int state = 0; size_t o = 0;
        while (o < outn) {
            int ps = (int)(o & ((1 << pb) - 1));
            if (!bit(isMatch[(state << 4) + ps])) {
                u32 prev = o ? out[o - 1] : 0;
                u16 *pr = &lit[0x300 * (prev >> (8 - lc))];
                u32 sym = 1;
                if (state >= 7) {
                    if (rep0 + 1 > o) fail("bad lzma data");
                    u32 mb = out[o - rep0 - 1];
                    do {
                        u32 mbit = (mb >> 7) & 1; mb <<= 1;
                        int b = bit(pr[((1 + mbit) << 8) + sym]);
                        sym = (sym << 1) | b;
                        if ((u32)b != mbit) break;
                    } while (sym < 0x100);
                }
                while (sym < 0x100) sym = (sym << 1) | bit(pr[sym]);
                out[o++] = (u8)sym;
                state = state < 4 ? 0 : state < 10 ? state - 3 : state - 6;
                continue;
            }
            u32 l;
            if (bit(isRep[state])) {
                if (!o) fail("bad lzma data");
                if (!bit(g0[state])) {
                    if (!bit(rep0long[(state << 4) + ps])) {
                        state = state < 7 ? 9 : 11;
                        out[o] = out[o - rep0 - 1]; o++;
                        continue;
                    }
                } else {
                    u32 d;
                    if (!bit(g1[state])) d = rep1;
                    else { if (!bit(g2[state])) d = rep2; else { d = rep3; rep3 = rep2; } rep2 = rep1; }
                    rep1 = rep0; rep0 = d;
                }
                l = len(repD, ps);
                state = state < 7 ? 8 : 11;
            } else {
                rep3 = rep2; rep2 = rep1; rep1 = rep0;
                l = len(lenD, ps);
                state = state < 7 ? 7 : 10;
                u32 ls = l < 3 ? l : 3;
                u32 ps2 = tree(slot[ls], 6);
                if (ps2 < 4) rep0 = ps2;
                else {
                    int nd = (int)(ps2 >> 1) - 1;
                    u32 d = (2 | (ps2 & 1)) << nd;
                    if (ps2 < 14) d += rtree(posd + d - ps2, nd);
                    else { d += direct(nd - 4) << 4; d += rtree(align, 4); }
                    rep0 = d;
                }
                if (rep0 == 0xffffffffu) break;   /* end marker */
            }
            l += 2;
            if (rep0 + 1 > o) fail("bad lzma distance");
            for (u32 i = 0; i < l && o < outn; i++, o++) out[o] = out[o - rep0 - 1];
        }
        if (o < outn) fail("lzma data too short");
    }
};

/* ---------------- FLAC frames (no stream header: the CHD keeps only the frames) ---------------- */
struct Flac {
    BitsMSB b;
    Flac(const u8 *s, size_t n) : b(s, n) {}
    void residual(s32 *x, int bs, int order) {
        int method = b.get(2);
        if (method > 1) fail("bad flac residual");
        int pbits = method ? 5 : 4, esc = method ? 31 : 15;
        int porder = b.get(4), parts = 1 << porder, i = order;
        for (int pt = 0; pt < parts; pt++) {
            int cnt = (bs >> porder) - (pt == 0 ? order : 0);
            int k = b.get(pbits);
            if (k == esc) { int nb = b.get(5); for (int j = 0; j < cnt; j++) x[i++] = b.gets(nb); }
            else for (int j = 0; j < cnt; j++) {
                u32 q = b.unary();
                u32 v = (q << k) | b.get(k);
                x[i++] = (s32)(v >> 1) ^ -(s32)(v & 1);
            }
        }
    }
    void subframe(s32 *x, int bs, int bps) {
        if (b.get(1)) fail("bad flac subframe");
        int type = b.get(6), wasted = 0;
        if (b.get(1)) wasted = 1 + b.unary();
        bps -= wasted;
        if (type == 0) { s32 v = b.gets(bps); for (int i = 0; i < bs; i++) x[i] = v; }
        else if (type == 1) { for (int i = 0; i < bs; i++) x[i] = b.gets(bps); }
        else if (type >= 8 && type <= 12) {
            int order = type & 7;
            for (int i = 0; i < order; i++) x[i] = b.gets(bps);
            residual(x, bs, order);
            for (int i = order; i < bs; i++) {
                switch (order) {
                case 1: x[i] += x[i - 1]; break;
                case 2: x[i] += 2 * x[i - 1] - x[i - 2]; break;
                case 3: x[i] += 3 * x[i - 1] - 3 * x[i - 2] + x[i - 3]; break;
                case 4: x[i] += 4 * x[i - 1] - 6 * x[i - 2] + 4 * x[i - 3] - x[i - 4]; break;
                }
            }
        } else if (type >= 32) {
            int order = (type & 31) + 1;
            for (int i = 0; i < order; i++) x[i] = b.gets(bps);
            int prec = b.get(4) + 1;
            if (prec == 16) fail("bad flac lpc");
            int shift = b.gets(5);
            s32 coef[32];
            for (int i = 0; i < order; i++) coef[i] = b.gets(prec);
            residual(x, bs, order);
            for (int i = order; i < bs; i++) {
                s64 sum = 0;
                for (int j = 0; j < order; j++) sum += (s64)coef[j] * x[i - j - 1];
                x[i] += (s32)(sum >> shift);
            }
        } else fail("bad flac subframe type");
        if (wasted) for (int i = 0; i < bs; i++) x[i] <<= wasted;
    }
    /* decodes one frame into out (interleaved stereo, big-endian 16-bit); returns samples per channel */
    int frame(u8 *out, int room) {
        if (b.get(14) != 0x3ffe) fail("lost flac frame sync");
        b.get(2);
        int bsc = b.get(4), src = b.get(4), chan = b.get(4), ssz = b.get(3); b.get(1);
        u32 c = b.get(8);   /* UTF-8 style frame number */
        int extra = 0; for (u32 m = 0x80; c & m; m >>= 1) extra++;
        if (extra) extra--;
        while (extra--) b.get(8);
        int bs;
        if (bsc == 1) bs = 192;
        else if (bsc >= 2 && bsc <= 5) bs = 576 << (bsc - 2);
        else if (bsc == 6) bs = b.get(8) + 1;
        else if (bsc == 7) bs = b.get(16) + 1;
        else if (bsc >= 8) bs = 256 << (bsc - 8);
        else fail("bad flac block size");
        if (src == 12) b.get(8); else if (src == 13 || src == 14) b.get(16);
        b.get(8);   /* CRC-8 */
        if (ssz != 0 && ssz != 4) fail("flac: not 16-bit");
        if (bs > room) fail("flac frame too big");
        static std::vector<s32> a, d; a.resize(bs); d.resize(bs);
        if (chan == 1) { subframe(a.data(), bs, 16); subframe(d.data(), bs, 16); }
        else if (chan == 8) { subframe(a.data(), bs, 16); subframe(d.data(), bs, 17); for (int i = 0; i < bs; i++) d[i] = a[i] - d[i]; }
        else if (chan == 9) { subframe(a.data(), bs, 17); subframe(d.data(), bs, 16); for (int i = 0; i < bs; i++) a[i] += d[i]; }
        else if (chan == 10) {
            subframe(a.data(), bs, 16); subframe(d.data(), bs, 17);
            for (int i = 0; i < bs; i++) { s32 mid = (a[i] << 1) | (d[i] & 1), side = d[i]; a[i] = (mid + side) >> 1; d[i] = (mid - side) >> 1; }
        } else fail("flac: not stereo");
        b.align(); b.get(16);   /* CRC-16 */
        for (int i = 0; i < bs; i++) {
            out[i * 4] = (u8)(a[i] >> 8); out[i * 4 + 1] = (u8)a[i];
            out[i * 4 + 2] = (u8)(d[i] >> 8); out[i * 4 + 3] = (u8)d[i];
        }
        return bs;
    }
};

/* ---------------- CHD version 5 ---------------- */
enum { FRAME = 2448, SECTOR = 2352, SUB = 96 };
static u32 be32(const u8 *p) { return (u32)p[0] << 24 | p[1] << 16 | p[2] << 8 | p[3]; }
static u64 be48(const u8 *p) { return (u64)be32(p) << 16 | (u64)(p[4] << 8 | p[5]); }
static u64 be64(const u8 *p) { return (u64)be32(p) << 32 | be32(p + 4); }

struct Chd {
    FILE *f; u32 codec[4], hunkbytes, unitbytes, hunks; u64 logical;
    struct Ent { u8 type; u32 len; u64 off; };
    std::vector<Ent> map;
    std::vector<u8> cache; u32 cached = ~0u;
    struct Track { int num; bool audio; u32 frames; };
    std::vector<Track> tracks;

    void rd(u64 off, void *dst, size_t n) {
        _fseeki64(f, (long long)off, SEEK_SET);
        if (fread(dst, 1, n, f) != n) fail("CHD file is cut short");
    }
    void open(const char *path) {
        f = fopen(path, "rb");
        if (!f) fail("can't open %s", path);
        u8 h[124]; rd(0, h, 124);
        if (memcmp(h, "MComprHD", 8) || be32(h + 12) != 5) fail("%s is not a version 5 CHD", path);
        for (int i = 0; i < 4; i++) codec[i] = be32(h + 16 + 4 * i);
        logical = be64(h + 32);
        u64 mapoff = be64(h + 40), metaoff = be64(h + 48);
        hunkbytes = be32(h + 56); unitbytes = be32(h + 60);
        if (unitbytes != FRAME || hunkbytes % FRAME) fail("%s is not a CD image", path);
        hunks = (u32)((logical + hunkbytes - 1) / hunkbytes);
        read_map(mapoff);
        for (u64 m = metaoff; m; ) {
            u8 mh[16]; rd(m, mh, 16);
            u32 len = be32(mh + 4) & 0xffffff;
            std::string txt(len, 0); rd(m + 16, &txt[0], len);
            if (!memcmp(mh, "CHT2", 4) || !memcmp(mh, "CHTR", 4)) {
                Track t{}; char type[32] = {0};
                const char *p = strstr(txt.c_str(), "TRACK:"), *q = strstr(txt.c_str(), "TYPE:"), *r = strstr(txt.c_str(), "FRAMES:");
                if (!p || !q || !r) fail("odd CHD track entry");
                t.num = atoi(p + 6); sscanf(q + 5, "%31s", type); t.frames = (u32)atoi(r + 7);
                t.audio = !strcmp(type, "AUDIO");
                tracks.push_back(t);
            }
            m = be64(mh + 8);
        }
        if (tracks.empty()) fail("no tracks in %s", path);
    }
    void read_map(u64 mapoff) {
        u8 mh[16]; rd(mapoff, mh, 16);
        u32 mapbytes = be32(mh);
        u64 cur = be48(mh + 4);
        int lenbits = mh[12], selfbits = mh[13], parentbits = mh[14];
        std::vector<u8> cm(mapbytes); rd(mapoff + 16, cm.data(), mapbytes);
        BitsMSB bits(cm.data(), cm.size());
        /* the compression type of each hunk: Huffman-coded (16 symbols, up to 8 bits), lengths sent run-length coded */
        u8 nb[16]; int got = 0;
        while (got < 16) {
            int v = bits.get(4);
            if (v != 1) { nb[got++] = (u8)v; continue; }
            v = bits.get(4);
            if (v == 1) { nb[got++] = 1; continue; }
            int rep = bits.get(4) + 3;
            while (rep-- && got < 16) nb[got++] = (u8)v;
        }
        u32 histo[33] = {0}, codes[16];
        for (int i = 0; i < 16; i++) { if (nb[i] > 8) fail("bad CHD map"); histo[nb[i]]++; }
        u32 start = 0;
        for (int len = 32; len > 0; len--) { u32 nx = (start + histo[len]) >> 1; histo[len] = start; start = nx; }
        for (int i = 0; i < 16; i++) codes[i] = nb[i] ? histo[nb[i]]++ : 0;
        u8 look[256][2]; memset(look, 0, sizeof look);
        for (int i = 0; i < 16; i++) if (nb[i]) {
            int sh = 8 - nb[i];
            for (u32 k = codes[i] << sh; k < (codes[i] + 1) << sh; k++) { look[k][0] = (u8)i; look[k][1] = nb[i]; }
        }
        auto sym = [&]() { u32 k = bits.peek(8); bits.skip(look[k][1]); return (int)look[k][0]; };
        std::vector<u8> type(hunks);
        int rep = 0, last = 0;
        for (u32 h = 0; h < hunks; h++) {
            if (rep > 0) { type[h] = (u8)last; rep--; continue; }
            int v = sym();
            if (v == 7) { type[h] = (u8)last; rep = 2 + sym(); }
            else if (v == 8) { type[h] = (u8)last; rep = 2 + 16 + (sym() << 4); rep += sym(); }
            else type[h] = (u8)(last = v);
        }
        map.resize(hunks);
        u64 lastself = 0, lastparent = 0;
        for (u32 h = 0; h < hunks; h++) {
            Ent e{type[h], 0, cur};
            switch (type[h]) {
            case 0: case 1: case 2: case 3: e.len = bits.get(lenbits); cur += e.len; bits.get(16); break;
            case 4: e.len = hunkbytes; cur += e.len; bits.get(16); break;
            case 5: e.off = lastself = bits.get(selfbits); break;
            case 6: e.off = lastparent = bits.get(parentbits); break;
            case 10: lastself++; /* fall through */
            case 9: e.type = 5; e.off = lastself; break;
            case 11: e.type = 6; e.off = lastparent = (u64)h * hunkbytes / unitbytes; break;
            case 13: lastparent += hunkbytes / unitbytes; /* fall through */
            case 12: e.type = 6; e.off = lastparent; break;
            default: fail("bad CHD map entry");
            }
            map[h] = e;
        }
    }
    const u8 *hunk(u32 h) {
        if (h == cached) return cache.data();
        if (h >= hunks) fail("CHD read past the end");
        cache.resize(hunkbytes);
        const Ent &e = map[h];
        if (e.type == 4) rd(e.off, cache.data(), hunkbytes);
        else if (e.type == 5) { std::vector<u8> t(hunk((u32)e.off), hunk((u32)e.off) + hunkbytes); cache = t; }
        else if (e.type == 6) fail("this CHD needs a parent CHD; use the full (non-diff) one");
        else {
            std::vector<u8> src(e.len); rd(e.off, src.data(), e.len);
            decompress(codec[e.type], src.data(), e.len, cache.data());
        }
        cached = h;
        return cache.data();
    }
    void decompress(u32 cc, const u8 *src, u32 n, u8 *dst) {
        u32 frames = hunkbytes / FRAME;
        std::vector<u8> buf(frames * FRAME);
        u8 *sec = buf.data(), *sub = buf.data() + frames * SECTOR;
        if (cc == 0x63646c7a || cc == 0x63647a6c) {   /* "cdlz" LZMA / "cdzl" Deflate, subcode Deflate */
            u32 eccb = (frames + 7) / 8, lb = hunkbytes < 65536 ? 2 : 3, hb = eccb + lb;
            u32 base = src[eccb] << 8 | src[eccb + 1];
            if (lb > 2) base = base << 8 | src[eccb + 2];
            if (hb + base > n) fail("bad CHD hunk");
            if (cc == 0x63646c7a) { Lzma l; l.decode(src + hb, base, sec, frames * SECTOR); }
            else inflate_to(src + hb, base, sec, frames * SECTOR);
            inflate_to(src + hb + base, n - hb - base, sub, frames * SUB);
            /* sectors flagged in the first bytes had their sync/ECC dropped; the user data is all ReNight needs */
        } else if (cc == 0x6364666c) {   /* "cdfl" FLAC, subcode Deflate */
            Flac fl(src, n);
            int want = frames * SECTOR / 4, got = 0;
            while (got < want) got += fl.frame(sec + got * 4, want - got);
            size_t at = fl.b.bytepos();
            inflate_to(src + at, n - at, sub, frames * SUB);
        } else {
            char nm[5] = {(char)(cc >> 24), (char)(cc >> 16), (char)(cc >> 8), (char)cc, 0};
            fail("unsupported CHD codec %s", nm);
        }
        for (u32 i = 0; i < frames; i++) {
            memcpy(dst + i * FRAME, sec + i * SECTOR, SECTOR);
            memcpy(dst + i * FRAME + SECTOR, sub + i * SUB, SUB);
        }
    }
    const u8 *frame(u32 fr) {   /* one 2448-byte frame by its position in the CHD */
        u32 per = hunkbytes / FRAME;
        return hunk(fr / per) + (fr % per) * FRAME;
    }
};

/* ---------------- zip ---------------- */
static std::vector<u8> zip_file(const char *zpath, const char *name, u32 want_size) {
    FILE *f = fopen(zpath, "rb");
    if (!f) fail("can't open %s", zpath);
    std::vector<u8> z; fseek(f, 0, SEEK_END); z.resize(ftell(f)); fseek(f, 0, SEEK_SET);
    if (fread(z.data(), 1, z.size(), f) != z.size()) fail("can't read %s", zpath);
    fclose(f);
    auto le16 = [&](size_t o) { return (u32)(z[o] | z[o + 1] << 8); };
    auto le32 = [&](size_t o) { return le16(o) | le16(o + 2) << 16; };
    size_t eocd = std::string::npos;
    for (size_t back = 22; back <= z.size() && back < 70000; back++)
        if (le32(z.size() - back) == 0x06054b50) { eocd = z.size() - back; break; }
    if (eocd == std::string::npos) fail("%s is not a zip", zpath);
    size_t cd = le32(eocd + 16), count = le16(eocd + 10);
    for (size_t k = 0; k < count; k++) {
        if (le32(cd) != 0x02014b50) fail("%s: bad zip directory", zpath);
        u32 method = le16(cd + 10), csize = le32(cd + 20), usize = le32(cd + 24);
        u32 nlen = le16(cd + 28), xlen = le16(cd + 30), clen = le16(cd + 32), loc = le32(cd + 42);
        std::string nm((const char *)&z[cd + 46], nlen);
        cd += 46 + nlen + xlen + clen;
        if (nm != name) continue;
        if (usize != want_size) fail("%s in the zip is the wrong size", name);
        size_t data = loc + 30 + le16(loc + 26) + le16(loc + 28);
        std::vector<u8> out(usize);
        if (method == 0) memcpy(out.data(), &z[data], usize);
        else if (method == 8) inflate_to(&z[data], csize, out.data(), usize);
        else fail("%s: unsupported zip compression", name);
        return out;
    }
    fail("%s is missing from the zip", name);
}

/* ---------------- the disc's file system (3DO "Opera", as on the M2) ---------------- */
struct Opera {
    const std::vector<u8> &img; std::string out; FILE *list; int files = 0; u64 bytes = 0;
    u32 be(size_t o) const { return be32(&img[o]); }
    static void mkdirs(const std::string &p) {
        for (size_t i = 1; i <= p.size(); i++) if (i == p.size() || p[i] == '/') _mkdir(p.substr(0, i).c_str());
    }
    void walk(u32 start, u32 nblocks, u32 dirbs, const std::string &path, u32 bs) {
        u32 blk = 0;
        while (blk != 0xffffffffu && blk < nblocks) {
            size_t base = (size_t)(start + blk) * bs;
            if (base + dirbs > img.size()) fail("bad disc directory");
            s32 nxt = (s32)be(base);
            u32 first_free = be(base + 12), o = be(base + 16);
            while (o < first_free) {
                size_t e = base + o;
                u32 eflags = be(e), ebs = be(e + 12), ebytes = be(e + 16), eblocks = be(e + 20);
                char type[5] = {0}; memcpy(type, &img[e + 8], 4);
                char nm[33] = {0}; memcpy(nm, &img[e + 32], 32);
                u32 lastc = be(e + 64), av0 = be(e + 68);
                o += 68 + 4 * (lastc + 1);
                std::string full = path.empty() ? nm : path + "/" + nm;
                if ((eflags & 0xff) == 7) { mkdirs(out + "/" + full); walk(av0, eblocks, ebs, full, bs); }
                else {
                    mkdirs(out + (path.empty() ? "" : "/" + path));
                    size_t at = (size_t)av0 * bs;
                    if (at + ebytes > img.size()) fail("bad disc file %s", full.c_str());
                    FILE *f = fopen((out + "/" + full).c_str(), "wb");
                    if (!f || fwrite(&img[at], 1, ebytes, f) != ebytes) fail("can't write %s", full.c_str());
                    fclose(f);
                    fprintf(list, "%-48s %10u  sector %6u  %s\n", full.c_str(), ebytes, av0, type);
                    files++; bytes += ebytes;
                }
                if (eflags & 0x80000000u) break;
            }
            blk = nxt >= 0 ? (u32)nxt : 0xffffffffu;
        }
    }
};

int main(int argc, char **argv) {
    if (argc != 4) { fprintf(stderr, "usage: renight_import <810uba02.chd> <evilngt.zip> <data folder>\n"); return 2; }
    std::string out = argv[3];
    Opera::mkdirs(out);

    /* the gun board's sample ROM */
    std::vector<u8> rom = zip_file(argv[2], "810a03.16h", 4u << 20);
    {
        FILE *f = fopen((out + "/810a03.16h").c_str(), "wb");
        if (!f || fwrite(rom.data(), 1, rom.size(), f) != rom.size()) fail("can't write 810a03.16h");
        fclose(f);
        printf("810a03.16h: %zu bytes\n", rom.size());
    }

    Chd chd; chd.open(argv[1]);
    if (chd.tracks[0].audio) fail("track 1 of the CHD is not data");
    /* each track starts on a multiple of 4 frames in a CHD */
    std::vector<u32> first(chd.tracks.size());
    u32 at = 0;
    for (size_t i = 0; i < chd.tracks.size(); i++) { first[i] = at; at += (chd.tracks[i].frames + 3) & ~3u; }

    /* track 1: the data track -> 2048-byte sectors -> files */
    std::vector<u8> img((size_t)chd.tracks[0].frames * 2048);
    for (u32 i = 0; i < chd.tracks[0].frames; i++) memcpy(&img[(size_t)i * 2048], chd.frame(first[0] + i) + 16, 2048);
    {
        Opera op{img, out + "/files", fopen((out + "/files.txt").c_str(), "w")};
        if (!op.list) fail("can't write files.txt");
        Opera::mkdirs(op.out);
        if (img.size() < 2048 || img[0] != 1) fail("track 1 is not an M2 disc");
        u32 bs = op.be(76);
        op.walk(op.be(100), op.be(88), op.be(92), "", bs);
        fclose(op.list);
        printf("disc: %d files, %llu bytes\n", op.files, (unsigned long long)op.bytes);
    }

    /* the audio tracks -> music.bin (little-endian, as a CD player gives it) */
    FILE *mb = fopen((out + "/music.bin").c_str(), "wb"), *mt = fopen((out + "/music.txt").c_str(), "w");
    if (!mb || !mt) fail("can't write music.bin");
    u32 pos = 0; std::vector<u8> sec(SECTOR);
    for (size_t t = 0; t < chd.tracks.size(); t++) {
        if (!chd.tracks[t].audio) continue;
        for (u32 i = 0; i < chd.tracks[t].frames; i++) {
            const u8 *fr = chd.frame(first[t] + i);
            for (int k = 0; k < SECTOR; k += 2) { sec[k] = fr[k + 1]; sec[k + 1] = fr[k]; }
            if (fwrite(sec.data(), 1, SECTOR, mb) != SECTOR) fail("can't write music.bin (disc full?)");
        }
        fprintf(mt, "%d %u %u\n", chd.tracks[t].num, pos, chd.tracks[t].frames);
        pos += chd.tracks[t].frames;
    }
    fclose(mb); fclose(mt);
    printf("music: %u frames\n", pos);
    return 0;
}
