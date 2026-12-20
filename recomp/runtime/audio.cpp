/* ReNight: the M2 audio folio, done on the PC.
 *
 * The sound program (disc file "sound", translated into work/gen/sound) builds its sound out of the M2's
 * standard DSP instruments: mixers, samplers for 16-bit / CBD2 / ADP4 samples, a 3D filter per voice side,
 * a delay line for echo, a square-wave oscillator. Here each instrument is a small C++ object; the graph of
 * connections is worked out one output frame at a time at 44,100 Hz and sent to the PC's sound device.
 *
 * Item types are MKNODEID(4 = audio, n): 0x401 template, 0x402 instrument, 0x403 knob, 0x404 sample,
 * 0x407 attachment. Tag numbers and instrument behaviour from the M2 SDK (audio.h, 1996; DSP Instruments
 * chapter of the M2 2.7 manuals): see NOTES "Sound". */
#include "rt.h"
#include <windows.h>
#include <mmsystem.h>
#include <mmddk.h>
#include <mmdeviceapi.h>
#include <propsys.h>
#include <string>
#include "audio_out.h"
#include "frontend/frontend.h"
#include <mutex>
#include <memory>
#include <cmath>
#include <cstring>
#include <algorithm>
#include "rtstate.h"

#define HLE(name) extern "C" void HLE_##name(ppc_ctx *c)

extern int g_music_gain, g_effects_gain, g_gun_speaker_gain;
namespace {

enum : u32 { IT_TEMPLATE = 0x401, IT_INSTRUMENT = 0x402, IT_KNOB = 0x403, IT_SAMPLE = 0x404, IT_ATTACH = 0x407 };
enum : u32 {
    TAG_END = 0, TAG_JUMP = 0xfffffffe, TAG_NOP = 0xffffffff,
    TAG_NAME = 0x0c,          /* item name */
    AF_MASTER = 0x0d,         /* attachment: the instrument */
    AF_TEMPLATE = 0x10,       /* instrument: its template */
    AF_INSTRUMENT = 0x11,     /* knob: its instrument */
    AF_SLAVE = 0x12,          /* attachment: the sample */
    AF_CHANNELS = 0x17,
    AF_FRAMES = 0x18,
    AF_NUMBYTES = 0x23,
    AF_ADDRESS = 0x24,
    AF_COMP_RATIO = 0x2f,
    AF_COMP_TYPE = 0x30,
    AF_DELAY_LINE = 0x39,     /* sample: a delay line of this many bytes */
    AF_START_AT = 0x2d,
    AF_AMPLITUDE_FP = 0x4e,   /* 78: start: the Amplitude knob */
    AF_SAMPLE_RATE_FP = 0x4f, /* 79 */
    AF_DETUNE_FP = 0x51,      /* 81: start: playback rate as a fraction of the sample's own */
};
constexpr double RATE = 44100.0;

struct Sample {
    u32 addr = 0, frames = 0, bytes = 0, channels = 1, comp = 0, ratio = 1;
    float rate = 44100.f;
    bool delay = false;
    std::vector<float> pcm;        /* decoded, -1..1, interleaved by channel */
    bool decoded = false;
};
enum Kind { K_OTHER, K_MIXER, K_SAMPLER, K_DELAY, K_FILTER, K_SQUARE };
struct Template { Kind kind = K_OTHER; u32 mix_in = 0, mix_out = 0; bool line_out = false, amp = false; bool fixed = false; std::string name; };
struct Ins;
struct Attach { Ins *ins = nullptr; Sample *s = nullptr; double pos = 0; bool done = false; u32 start_at = 0; bool gone = false, told = false; u32 id = 0; };
struct Conn { Ins *src = nullptr; int part = 0; };
struct Ins {
    Template t;
    u32 id = 0;
    std::map<std::string, std::vector<float>> knob;      /* lower-case knob name -> parts */
    std::map<std::string, std::vector<Conn>> in;          /* lower-case port name + part -> source */
    std::vector<float> out = std::vector<float>(2, 0.f);
    bool running = false, paused = false;
    std::vector<Attach *> att;
    float amp = 1.f, freq = 1.f;
    u64 tick = ~0ull;
    double phase = 0; float y1 = 0, xh[4] = {}; int xi = 0;   /* oscillator / filter state */
    bool busy = false;                                     /* being worked out (feedback loops read last frame) */
    bool gone = false;                                     /* (tests, RENIGHT_KEEP_AUDIO_ITEMS: deleted by the game) */
};
struct Knob { Ins *ins = nullptr; std::string name; };

RT_HOST std::recursive_mutex lock;   /* (the sound thread and the game; a load holds it) */
std::map<u32, std::unique_ptr<Template>> templates;
std::map<u32, std::unique_ptr<Ins>> instruments;
std::map<u32, std::unique_ptr<Knob>> knobs;
std::map<u32, std::unique_ptr<Sample>> samples;
std::map<u32, std::unique_ptr<Attach>> attachments;
std::map<u32, u32> gone_where;   /* deleted attachments: the WhereAttachment they last gave (see audio_delete_item) */
u32 attach_where(const Attach *a) {   /* WhereAttachment: for a sample, the byte offset reached */
    const Sample *s = a->s;
    if (!s) return 0;
    double bpf = s->delay ? 2.0 * s->channels : s->comp == 0x41445034 ? 0.5 : s->comp ? 1.0 * s->channels : 2.0 * s->channels;
    return (u32)(a->pos * bpf);
}
u64 now_tick;
float master_l, master_r;

std::string lower(std::string s) { for (auto &ch : s) ch = (char)tolower((unsigned char)ch); return s; }
std::string port_key(const std::string &port, int part) { return lower(port) + "#" + std::to_string(part); }

/* read a TagArg list, following TAG_JUMP */
template <class F> void tags_each(u32 t, F f) {
    for (int n = 0; t && guest_ok(t, 8) && n < 256; n++) {
        u32 tag = R32(t), v = R32(t + 4);
        if (tag == TAG_END) return;
        if (tag == TAG_JUMP) { t = v; continue; }
        if (tag != TAG_NOP) f(tag, v);
        t += 8;
    }
}
float as_float(u32 v) { float f; memcpy(&f, &v, 4); return f; }

/* ---- sample decoding ---- */
/* CBD2: "cuberoot delta exact", 2:1. Each byte n (signed): an even byte starts again from 0, then the
   sample moves by n^3 / 64 (as FFmpeg's cbd2_dpcm decodes it). Channels interleave by byte. */
void decode_cbd2(const u8 *p, u32 n, std::vector<float> &out, u32 ch) {
    out.resize(n);
    std::vector<int> acc(ch, 0);
    for (u32 i = 0; i < n; i++) {
        int d = (s8)p[i];
        int &a = acc[i % ch];
        if (!(d & 1)) a = 0;
        a += d * d * d / 64;
        a = std::clamp(a, -32768, 32767);
        out[i] = a / 32768.f;
    }
}
/* ADP4: IMA / Intel DVI ADPCM, 4 bits per sample, high nibble first. The chip multiplies and rounds down, so a
   step down is one more than the usual decoder's (which rounds towards 0): with that one every sound climbed away
   from the middle until it was cut off at the top. This way none of the bank's 69 is cut off at all. */
void decode_adp4(const u8 *p, u32 bytes, u32 frames, std::vector<float> &out) {
    static const int step_tab[89] = {7, 8, 9, 10, 11, 12, 13, 14, 16, 17, 19, 21, 23, 25, 28, 31, 34, 37, 41, 45, 50, 55, 60, 66,
        73, 80, 88, 97, 107, 118, 130, 143, 157, 173, 190, 209, 230, 253, 279, 307, 337, 371, 408, 449, 494, 544, 598, 658,
        724, 796, 876, 963, 1060, 1166, 1282, 1411, 1552, 1707, 1878, 2066, 2272, 2499, 2749, 3024, 3327, 3660, 4026, 4428,
        4871, 5358, 5894, 6484, 7132, 7845, 8630, 9493, 10442, 11487, 12635, 13899, 15289, 16818, 18500, 20350, 22385, 24623,
        27086, 29794, 32767};
    static const int idx_tab[16] = {-1, -1, -1, -1, 2, 4, 6, 8, -1, -1, -1, -1, 2, 4, 6, 8};
    out.resize(frames);
    int v = 0, idx = 0;
    for (u32 i = 0; i < frames && i / 2 < bytes; i++) {
        int nib = (i & 1) ? p[i / 2] & 15 : p[i / 2] >> 4;
        const int step = step_tab[idx], m = (2 * (nib & 7) + 1) * step;
        v += (nib & 8 ? -m : m) >> 3;
        v = std::clamp(v, -32768, 32767);
        idx = std::clamp(idx + idx_tab[nib], 0, 88);
        out[i] = v / 32768.f;
    }
}
void sample_decode(Sample *s) {
    if (s->decoded) return;
    s->decoded = true;
    if (s->delay) { s->pcm.assign(std::max<u32>(1, s->frames) * s->channels, 0.f); return; }
    if (!guest_ok(s->addr, s->bytes)) return;
    const u8 *p = ppc_mem + s->addr;
    if (s->comp == 0x43424432) decode_cbd2(p, s->bytes, s->pcm, s->channels);          /* 'CBD2' */
    else if (s->comp == 0x41445034) decode_adp4(p, s->bytes, s->frames ? s->frames : s->bytes * 2, s->pcm);   /* 'ADP4' */
    else {   /* 16-bit big-endian */
        u32 n = s->bytes / 2;
        s->pcm.resize(n);
        for (u32 i = 0; i < n; i++) s->pcm[i] = (s16)R16(s->addr + 2 * i) / 32768.f;
    }
    if (!s->frames) s->frames = (u32)(s->pcm.size() / std::max<u32>(1, s->channels));
}

/* ---- the graph ---- */
void run(Ins *i);
float input(Ins *i, const char *port, int part) {
    auto f = i->in.find(port_key(port, part));
    if (f == i->in.end()) return 0.f;
    float sum = 0.f;
    for (auto &cn : f->second) { run(cn.src); if (cn.part < (int)cn.src->out.size()) sum += cn.src->out[cn.part]; }
    return sum;
}
float knob(Ins *i, const char *name, int part, float def) {
    auto f = i->knob.find(name);
    return f == i->knob.end() || part >= (int)f->second.size() ? def : f->second[part];
}
void run(Ins *i) {
    if (i->tick == now_tick || i->busy) return;
    i->busy = true;
    std::fill(i->out.begin(), i->out.end(), 0.f);
    if (i->running && !i->paused) switch (i->t.kind) {
    case K_MIXER: {
        u32 ni = i->t.mix_in, no = i->t.mix_out;
        float amp = i->t.amp ? knob(i, "amplitude", 0, 1.f) : 1.f;
        std::vector<float> x(ni);
        for (u32 k = 0; k < ni; k++) x[k] = input(i, "input", (int)k);
        for (u32 o = 0; o < no; o++) {
            float s = 0;
            for (u32 k = 0; k < ni; k++) s += x[k] * knob(i, "gain", (int)(o * ni + k), 0.f);
            i->out[o] = s * amp;
        }
        if (i->t.line_out) { master_l += i->out[0]; master_r += no > 1 ? i->out[1] : i->out[0]; }
        break;
    }
    case K_SAMPLER:
        for (Attach *a : i->att) {
            Sample *s = a->s;
            if (a->done || !s) continue;
            if ((a->gone || i->gone) && !a->told) { a->told = true; rt_log("[audio ghost: attachment %x%s on instrument %x%s (%s) plays at %.0f of %u, t %.2f s]\n", a->id, a->gone ? " (deleted)" : "", i->id, i->gone ? " (deleted)" : "", i->t.name.c_str(), a->pos, s->frames, now_tick / 44100.0); }
            sample_decode(s);
            u32 ch = std::max<u32>(1, s->channels), frames = s->frames;
            if (frames == 0) { a->done = true; continue; }
            u32 f0 = (u32)a->pos;
            if (f0 >= frames) {
                if (s->delay) { a->pos = fmod(a->pos, frames); f0 = (u32)a->pos; }
                else { a->done = true; continue; }
            }
            double fr = a->pos - f0;
            u32 f1 = f0 + 1 < frames ? f0 + 1 : (s->delay ? 0 : f0);
            for (u32 k = 0; k < ch && k < 2; k++) {
                float v0 = s->pcm[f0 * ch + k], v1 = s->pcm[f1 * ch + k];
                i->out[k] += (float)(v0 + (v1 - v0) * fr) * knob(i, "amplitude", 0, i->amp);
            }
            double step = i->t.fixed ? 1.0 : knob(i, "samplerate", 0, s->rate * i->freq) / RATE;
            a->pos += step;
        }
        break;
    case K_DELAY: {   /* writes its input into the attached delay line */
        float x = input(i, "input", 0);
        for (Attach *a : i->att) {
            Sample *s = a->s;
            if (!s || !s->delay) continue;
            sample_decode(s);
            u32 frames = s->frames;
            if (!frames) continue;
            u32 f = (u32)a->pos % frames;
            s->pcm[f * std::max<u32>(1, s->channels)] = x;
            a->pos = f + 1;
        }
        break;
    }
    case K_FILTER: {
        /* filter_3d: y(n) = Feed*x(n) + Beta*x(n-3) + Alpha*y(n-1) */
        float x = input(i, "input", 0);
        float alpha = knob(i, "alpha", 0, 0.f), beta = knob(i, "beta", 0, 0.f), feed = knob(i, "feed", 0, 1.f);
        float y = feed * x + beta * i->xh[(i->xi + 1) & 3] + alpha * i->y1;
        if (!std::isfinite(y)) y = 0;
        i->xi = (i->xi + 1) & 3; i->xh[i->xi] = x;
        i->y1 = y;
        i->out[0] = y;
        break;
    }
    case K_SQUARE: {
        float f = knob(i, "frequency", 0, 440.f);
        i->phase += f / RATE;
        i->phase -= floor(i->phase);
        i->out[0] = (i->phase < 0.5 ? 1.f : -1.f) * knob(i, "amplitude", 0, 1.f);
        break;
    }
    default: break;
    }
    i->tick = now_tick;
    i->busy = false;
}

/* ---- CD audio (the music): the "atapi" device's Konami commands, played from the disc image's audio tracks.
   From data/music.bin + music.txt, which tools/import unpacked from the player's CHD. */
struct CdTrack { u64 start, end; };   /* byte offsets in the bin */
RT_HOST std::vector<CdTrack> cd_tracks;       /* index = track number (from data/music.txt: not in save states) */
RT_HOST FILE *cd_bin;
struct CdState { int track = 0; u64 pos = 0, end = 0; bool playing = false, paused = false, done = false, mono = false; float vol = 1.f; } cd;
void cd_open() {
    RT_HOST static bool tried;
    if (tried) return;
    tried = true;
    HostAlloc host;
    FILE *f = fopen("data/music.txt", "r");
    cd_bin = fopen("data/music.bin", "rb");
    if (!f || !cd_bin) { rt_log("[cd] no data/music.txt / .bin: no music\n"); if (f) fclose(f); if (cd_bin) fclose(cd_bin); cd_bin = nullptr; return; }
    int tr, n = 0; unsigned first, frames;   /* lines: track, first frame in music.bin, frames */
    while (fscanf(f, "%d %u %u", &tr, &first, &frames) == 3 && tr > 0 && tr < 100) {
        if ((int)cd_tracks.size() <= tr) cd_tracks.resize(tr + 1, CdTrack{0, 0});
        cd_tracks[tr] = CdTrack{(u64)first * 2352, ((u64)first + frames) * 2352};
        n++;
    }
    fclose(f);
    rt_log("[cd] %d tracks\n", n);
}
void cd_frame(float &l, float &r) {
    static std::vector<s16> buf; static u64 buf_at = ~0ull;
    if (!cd.playing || cd.paused || !cd_bin) return;
    if (cd.pos >= cd.end) { cd.playing = false; cd.done = true; return; }
    if (buf_at == ~0ull || cd.pos < buf_at || cd.pos + 4 > buf_at + buf.size() * 2) {
        buf.assign(2352 * 16 / 2, 0);
        _fseeki64(cd_bin, (long long)cd.pos, SEEK_SET);
        fread(buf.data(), 1, buf.size() * 2, cd_bin);
        buf_at = cd.pos;
    }
    size_t k = (cd.pos - buf_at) / 2;
    float a = buf[k] / 32768.f, b = buf[k + 1] / 32768.f;   /* little-endian 16-bit stereo */
    if (cd.mono) a = b = (a + b) * 0.5f;
    static const bool nocd = getenv("RENIGHT_NOCD") != nullptr;   /* tests: effects only */
    if (nocd) return;
    l += a * cd.vol; r += b * cd.vol;
    cd.pos += 4;
}

/* ---- the YMZ280B on the gun board ("reddonor" device): voices played through a speaker in each gun.
   Samples from the board's ROM 810a03.16h (from MAME's evilngt.zip; tools/import copies it to data/).
   ADPCM decoding as in MAME's ymz280b.cpp (BSD-3-Clause, Aaron Giles). */
void output_start();
RT_HOST std::vector<u8> ymz_rom;
struct YmzVoice { bool on = false, loop = false; int mode = 0; u32 start = 0, lstart = 0, lend = 0, end = 0, pos = 0;
                  double frac = 0, step = 0; int sig = 0, adstep = 0x7f, lsig = 0, lstep = 0x7f; float vol = 0, l = 1, r = 1; s16 cur = 0; };
YmzVoice ymz[8];
u32 ymz_ended;
void ymz_open() {
    RT_HOST static bool tried;
    if (tried) return;
    HostAlloc host;
    tried = true;
    if (FILE *f = fopen("data/810a03.16h", "rb")) {
        ymz_rom.resize(4 << 20);
        ymz_rom.resize(fread(ymz_rom.data(), 1, ymz_rom.size(), f));
        fclose(f);
    } else rt_log("[ymz] no data/810a03.16h: no gun speaker sounds\n");
}
s16 ymz_next(YmzVoice &v) {   /* the next sample at the voice's own rate; false end -> stops */
    static const int index_scale[8] = {0x0e6, 0x0e6, 0x0e6, 0x0e6, 0x133, 0x199, 0x200, 0x266};
    u32 limit = ymz_rom.size() * 2;
    if (v.mode == 1) {   /* 4-bit ADPCM, high nibble first, positions in nibbles */
        if (v.pos >= v.end * 2 || v.pos >= limit) {
            if (v.loop) { v.pos = v.lstart * 2; v.sig = v.lsig; v.adstep = v.lstep; } else { v.on = false; return 0; }
        }
        if (v.loop && v.pos == v.lstart * 2) { v.lsig = v.sig; v.lstep = v.adstep; }
        int nib = (v.pos & 1) ? ymz_rom[v.pos / 2] & 15 : ymz_rom[v.pos / 2] >> 4;
        int val = 2 * (nib & 7) + 1;
        v.sig += (v.adstep * ((nib & 8) ? -val : val)) / 8;
        v.sig = std::clamp(v.sig, -32768, 32767);
        v.adstep = std::clamp((v.adstep * index_scale[nib & 7]) >> 8, 0x7f, 0x6000);
        v.pos++;
        if (v.loop && v.pos >= v.lend * 2) { v.pos = v.lstart * 2; v.sig = v.lsig; v.adstep = v.lstep; }
        return (s16)v.sig;
    }
    u32 bps = v.mode == 3 ? 2 : 1;   /* 8-bit, or 16-bit low byte first; positions in bytes */
    if (v.pos + bps > v.end || v.pos + bps > ymz_rom.size()) {
        if (v.loop) v.pos = v.lstart; else { v.on = false; return 0; }
    }
    s16 out = bps == 2 ? (s16)(ymz_rom[v.pos] | (ymz_rom[v.pos + 1] << 8)) : (s16)(ymz_rom[v.pos] << 8);
    v.pos += bps;
    if (v.loop && v.pos >= v.lend) v.pos = v.lstart;
    return out;
}
void ymz_frame(float &l, float &r) {
    for (int k = 0; k < 8; k++) {
        YmzVoice &v = ymz[k];
        if (!v.on) continue;
        v.frac += v.step;
        while (v.frac >= 1.0 && v.on) { v.cur = ymz_next(v); v.frac -= 1.0; }
        if (!v.on) { ymz_ended |= 1u << k; continue; }
        float x = v.cur / 32768.f * v.vol;
        l += x * v.l; r += x * v.r;
    }
}
/* the "reddonor" device: 0x02007000 sends a 28-byte voice packet; 2 reads 4 bytes of "voices that ended" */
s32 ymz_io(ppc_ctx *c, u32 io) {
    (void)c;
    std::lock_guard<std::recursive_mutex> g(lock);
    ymz_open();
    output_start();
    u32 cmd = R32(io + 52), sbuf = R32(io + 52 + 16), rbuf = R32(io + 52 + 24), rlen = R32(io + 52 + 28);
    if (cmd == 2) {
        if (guest_ok(rbuf, rlen) && rlen >= 4) { W32(rbuf, ymz_ended); ymz_ended = 0; W32(io + 88, 4); }
    } else if (cmd == 0x02007000 && guest_ok(sbuf, 28)) {
        /* +0 voice, +4 start, +8 end, +12 loop start, +16 loop end (byte addresses in the sample ROM),
           +20 pitch (FN: 44.1 kHz * (FN+1) / 256), +22 level, +23 pan (0-15, 8 = middle),
           +24 the sample's format: 0 stop, 1 4-bit ADPCM, 2 8-bit, 3 16-bit. (The disc's reddonor driver puts it
           in the chip's format bits, (mode << 5) & 0x60 | 0x80 | FN bit 8, and never sets the loop bit.) */
        u32 ch = R32(sbuf) & 7, mode = R8(sbuf + 24);
        YmzVoice &v = ymz[ch];
        TRACE("[ymz] voice %u: %06x-%06x loop %06x-%06x fn %u level %u pan %u mode %u\n", ch, R32(sbuf + 4), R32(sbuf + 8), R32(sbuf + 12), R32(sbuf + 16), R16(sbuf + 20), R8(sbuf + 22), R8(sbuf + 23), mode);
        RT_HOST static const bool say = getenv("RENIGHT_GUN_SOUND_LOG") != nullptr;   /* (tests) */
        if (say) rt_log("[ymz] %.3f s: voice %u start %06x length %x fn %u level %u mode %u\n", now_tick / 44100.0, ch, R32(sbuf + 4), R32(sbuf + 8) - R32(sbuf + 4), R16(sbuf + 20), R8(sbuf + 22), mode);
        if (mode == 0) { v.on = false; return 0; }
        v = YmzVoice{};
        v.mode = mode & 3;
        v.start = R32(sbuf + 4) & 0xffffff; v.end = R32(sbuf + 8) & 0xffffff;
        v.lstart = R32(sbuf + 12) & 0xffffff; v.lend = R32(sbuf + 16) & 0xffffff;
        v.pos = v.mode == 1 ? v.start * 2 : v.start;
        v.step = ((R16(sbuf + 20) & 0x1ff) + 1) / 256.0;
        v.vol = R8(sbuf + 22) / 255.f;
        int pan = R8(sbuf + 23) & 15;
        v.l = pan <= 8 ? 1.f : (15 - pan) / 7.f; v.r = pan >= 8 ? 1.f : pan / 8.f;
        v.on = true;
    } else if (cmd == 0x02007001) {
        for (auto &v : ymz) v.on = false;
    } else rt_log("[ymz] command %08x not done\n", cmd);
    return 0;
}

/* RENIGHT_RECORD=file.wav: also write what is played to a WAV file (for checking) */
RT_HOST FILE *rec;
RT_HOST u32 rec_bytes;
void record(const s16 *p, int frames) {
    RT_HOST static bool tried;
    if (!tried) {
        tried = true;
        if (const char *f = getenv("RENIGHT_RECORD")) { rec = fopen(f, "wb"); if (rec) fseek(rec, 44, SEEK_SET); }
    }
    if (!rec) return;
    fwrite(p, 4, frames, rec);
    rec_bytes += frames * 4;
    long here = ftell(rec);
    u8 h[44]; memcpy(h, "RIFF", 4); u32 v = 36 + rec_bytes; memcpy(h + 4, &v, 4); memcpy(h + 8, "WAVEfmt ", 8);
    v = 16; memcpy(h + 16, &v, 4); u16 w = 1; memcpy(h + 20, &w, 2); w = 2; memcpy(h + 22, &w, 2);
    v = 44100; memcpy(h + 24, &v, 4); v = 44100 * 4; memcpy(h + 28, &v, 4); w = 4; memcpy(h + 32, &w, 2); w = 16; memcpy(h + 34, &w, 2);
    memcpy(h + 36, "data", 4); memcpy(h + 40, &rec_bytes, 4);
    fseek(rec, 0, SEEK_SET); fwrite(h, 1, 44, rec); fseek(rec, here, SEEK_SET); fflush(rec);
}

/* one output frame: work out every line-out mixer (they pull the rest) */
void render(s16 *out, int frames) {
    std::lock_guard<std::recursive_mutex> g(lock);
    GameAlloc game;   /* (the game's sound state lives in the save state area) */
    for (int n = 0; n < frames; n++) {
        now_tick++;
        /* the three sources, each at its own level from the menu's Sound page */
        master_l = master_r = 0;
        for (auto &kv : instruments) if (kv.second->t.kind == K_MIXER && kv.second->t.line_out) run(kv.second.get());
        float l = master_l * (g_effects_gain / 256.f), r = master_r * (g_effects_gain / 256.f);
        float ml = 0, mr = 0, gl = 0, gr = 0;
        cd_frame(ml, mr);
        ymz_frame(gl, gr);
        l += ml * (g_music_gain / 256.f) + gl * (g_gun_speaker_gain / 256.f);
        r += mr * (g_music_gain / 256.f) + gr * (g_gun_speaker_gain / 256.f);
        out[2 * n] = (s16)std::clamp((int)(l * 32767.f), -32768, 32767);
        out[2 * n + 1] = (s16)std::clamp((int)(r * 32767.f), -32768, 32767);
    }
    record(out, frames);
}

/* Repeatable play (rt_det): the game's thread works the sound out itself, up to the game's clock, so what the
   game reads back (voices ended, CD status, sample positions) comes at the same point of the game every time.
   The sound card's thread only plays what has been worked out, from a ring indexed by the output frame's number
   (a rollback works frames out again: those already played are dropped, the rest replaced). */
} // namespace
extern bool rt_det;
void audio_advance();
namespace {
u64 det_mixed;   /* output frames worked out so far (game state: save states and rollback carry it) */
static constexpr u32 DET_RING = 1u << 16;
RT_HOST static s16 det_ring[2 * DET_RING];
RT_HOST static volatile u64 det_written, det_played;
} // namespace
RT_HOST volatile u32 det_starved;   /* (times the sound card found nothing worked out: the log's frame-rate line) */
namespace {
} // namespace
void audio_advance() {
    const u64 want = (u64)(rt_time() * 44100.0);
    if (want <= det_mixed) return;
    s16 tmp[2 * 256];
    while (det_mixed < want) {
        const int n = (int)std::min<u64>(want - det_mixed, 256);
        render(tmp, n);
        for (int k = 0; k < n; k++) {
            const u64 at = (det_mixed + k) & (DET_RING - 1);
            det_ring[2 * at] = tmp[2 * k]; det_ring[2 * at + 1] = tmp[2 * k + 1];
        }
        det_mixed += n;
    }
    det_written = det_mixed;
}
namespace {
/* (the sound card's thread: the next 1024 frames, or silence while there aren't enough; it keeps about
   two buffers behind what has been worked out) */
static void det_play(s16 *p, int frames) {
    const u64 w = det_written;
    u64 r = det_played;
    if (w > r + 8192) r = w - 2048;   /* (far behind: catch up) */
    if (w < r + (u64)frames || (r == 0 && w < 3072)) { if (r) det_starved++; memset(p, 0, frames * 4); det_played = r; return; }
    for (int k = 0; k < frames; k++) { const u64 at = (r + k) & (DET_RING - 1); p[2 * k] = det_ring[2 * at]; p[2 * k + 1] = det_ring[2 * at + 1]; }
    det_played = r + frames;
}

/* ---- PC sound output: waveOut with 4 buffers of 1024 frames, refilled by a thread of its own. The device is
   the one chosen on the menu's Sound page (by its name), else Windows' default. While the pause menu is open
   nothing is worked out (the sound program's clock stands still with the game) and silence is played. ---- */
/* (the PC's sound device: this run's, not in save states) */
RT_HOST HWAVEOUT wave;
RT_HOST WAVEHDR hdr[4];
RT_HOST std::vector<s16> bufs[4];
RT_HOST HANDLE wave_event;
RT_HOST std::mutex dev_lock;                 /* the device is reopened when the player picks another */
RT_HOST std::string want_device;             /* "" = Windows' default */
RT_HOST std::vector<std::string> dev_names;  /* the PC's devices, as last listed */
RT_HOST volatile bool out_paused;
RT_HOST bool out_on;

/* A device's whole name as Windows shows it: waveOut's own names stop at 31 letters, so ask Core Audio for the
   endpoint's friendly name (as ReBusters 2nd's audio_out.cpp does). */
#ifndef DRV_QUERYFUNCTIONINSTANCEID
#define DRV_QUERYFUNCTIONINSTANCEID (DRV_RESERVED + 17)
#define DRV_QUERYFUNCTIONINSTANCEIDSIZE (DRV_RESERVED + 18)
#endif
const CLSID k_CLSID_MMDeviceEnumerator = {0xBCDE0395, 0xE52F, 0x467C, {0x8E, 0x3D, 0xC4, 0x57, 0x92, 0x91, 0x69, 0x2E}};
const IID k_IID_IMMDeviceEnumerator = {0xA95664D2, 0x9614, 0x4F35, {0xA7, 0x46, 0xDE, 0x8D, 0xB6, 0x36, 0x17, 0xE6}};
const PROPERTYKEY k_PKEY_Device_FriendlyName = {{0xa45c254e, 0xdf1c, 0x4efd, {0x80, 0x20, 0x67, 0xd1, 0x46, 0xa8, 0x50, 0xe0}}, 14};
bool friendly_name(IMMDeviceEnumerator *en, UINT i, char *out, int out_size) {
    if (!en) return false;
    ULONG size = 0;
    if (waveOutMessage((HWAVEOUT)(UINT_PTR)i, DRV_QUERYFUNCTIONINSTANCEIDSIZE, (DWORD_PTR)&size, 0) != MMSYSERR_NOERROR || !size) return false;
    std::vector<wchar_t> id(size / sizeof(wchar_t) + 1);
    if (waveOutMessage((HWAVEOUT)(UINT_PTR)i, DRV_QUERYFUNCTIONINSTANCEID, (DWORD_PTR)id.data(), size) != MMSYSERR_NOERROR) return false;
    bool ok = false;
    IMMDevice *d = nullptr; IPropertyStore *ps = nullptr;
    if (SUCCEEDED(en->GetDevice(id.data(), &d)) && SUCCEEDED(d->OpenPropertyStore(STGM_READ, &ps))) {
        PROPVARIANT v; PropVariantInit(&v);
        if (SUCCEEDED(ps->GetValue(k_PKEY_Device_FriendlyName, &v)) && v.vt == VT_LPWSTR && v.pwszVal)
            ok = WideCharToMultiByte(CP_UTF8, 0, v.pwszVal, -1, out, out_size, nullptr, nullptr) > 0;
        PropVariantClear(&v);
    }
    if (ps) ps->Release();
    if (d) d->Release();
    return ok;
}
void list_devices() {
    dev_names.clear();
    const HRESULT co = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    IMMDeviceEnumerator *en = nullptr;
    if (FAILED(CoCreateInstance(k_CLSID_MMDeviceEnumerator, nullptr, CLSCTX_ALL, k_IID_IMMDeviceEnumerator, (void **)&en))) en = nullptr;
    const UINT n = waveOutGetNumDevs();
    for (UINT i = 0; i < n && i < 32; i++) {
        char name[160] = "";
        if (!friendly_name(en, i, name, sizeof name)) {
            WAVEOUTCAPSW caps = {};
            if (waveOutGetDevCapsW(i, &caps, sizeof caps) == MMSYSERR_NOERROR)
                WideCharToMultiByte(CP_UTF8, 0, caps.szPname, -1, name, sizeof name, nullptr, nullptr);
        }
        dev_names.push_back(name);
    }
    if (en) en->Release();
    if (SUCCEEDED(co)) CoUninitialize();
}
void open_device() {   /* (dev_lock held) */
    HostAlloc host;
    WAVEFORMATEX wf{};
    wf.wFormatTag = WAVE_FORMAT_PCM; wf.nChannels = 2; wf.nSamplesPerSec = 44100; wf.wBitsPerSample = 16;
    wf.nBlockAlign = 4; wf.nAvgBytesPerSec = 44100 * 4;
    UINT id = WAVE_MAPPER;
    if (!want_device.empty()) {
        list_devices();
        for (size_t i = 0; i < dev_names.size(); i++) if (dev_names[i] == want_device) { id = (UINT)i; break; }
    }
    if (waveOutOpen(&wave, id, &wf, (DWORD_PTR)wave_event, 0, CALLBACK_EVENT) != MMSYSERR_NOERROR &&
        (id == WAVE_MAPPER || waveOutOpen(&wave, WAVE_MAPPER, &wf, (DWORD_PTR)wave_event, 0, CALLBACK_EVENT) != MMSYSERR_NOERROR)) {
        wave = nullptr;
        rt_log("[audio] no sound device\n");
        return;
    }
    for (int k = 0; k < 4; k++) {
        bufs[k].assign(2048, 0);
        hdr[k] = WAVEHDR{};
        hdr[k].lpData = (LPSTR)bufs[k].data(); hdr[k].dwBufferLength = 4096;
        waveOutPrepareHeader(wave, &hdr[k], sizeof hdr[k]);
        hdr[k].dwFlags |= WHDR_DONE;
    }
    rt_log("[audio] sound output: %s (44100 Hz stereo)\n", id == WAVE_MAPPER ? "Windows default" : want_device.c_str());
}
void close_device() {   /* (dev_lock held) */
    if (!wave) return;
    waveOutReset(wave);
    for (int k = 0; k < 4; k++) waveOutUnprepareHeader(wave, &hdr[k], sizeof hdr[k]);
    waveOutClose(wave);
    wave = nullptr;
}
void output_start() {
    RT_HOST static bool started;
    if (started) return;
    started = true;
    HostAlloc host;
    if (getenv("RENIGHT_NOSOUND")) return;
    wave_event = CreateEventA(nullptr, FALSE, FALSE, nullptr);
    {
        std::lock_guard<std::mutex> g(dev_lock);
        open_device();
    }
    out_on = true;
    CreateThread(nullptr, 0, [](LPVOID) -> DWORD {
        SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_TIME_CRITICAL);
        for (;;) {
            {
                std::lock_guard<std::mutex> g(dev_lock);
                for (int k = 0; wave && k < 4; k++)
                    if (hdr[k].dwFlags & WHDR_DONE) {
                        s16 *p = (s16 *)hdr[k].lpData;
                        if (out_paused) memset(p, 0, 4096);
                        else {
                            if (rt_det) det_play(p, 1024); else render(p, 1024);
                            const int vol = fe_volume();   /* the menu's volume (perceptual curve); recordings stay exact */
                            if (vol < 100) { const int v = vol * vol / 100; for (int i = 0; i < 2048; i++) p[i] = (s16)(p[i] * v / 100); }
                        }
                        hdr[k].dwFlags &= ~WHDR_DONE;
                        waveOutWrite(wave, &hdr[k], sizeof hdr[k]);
                    }
            }
            WaitForSingleObject(wave_event, 50);
        }
    }, nullptr, 0, nullptr);
}

Template *tmpl_of(u32 id) { auto f = templates.find(id); return f == templates.end() ? nullptr : f->second.get(); }
Ins *ins_of(u32 id) { auto f = instruments.find(id); return f == instruments.end() ? nullptr : f->second.get(); }
Sample *sample_of(u32 id) { auto f = samples.find(id); return f == samples.end() ? nullptr : f->second.get(); }

u32 new_template(const std::string &name, Template t) {
    Item *it = item_new(IT_TEMPLATE, name.c_str(), 64);
    t.name = name;
    templates[it->id] = std::make_unique<Template>(t);
    return it->id;
}
Template template_for(const std::string &file) {
    std::string n = lower(file);
    Template t;
    if (n.rfind("sampler", 0) == 0) { t.kind = K_SAMPLER; t.fixed = n.find("_f1") != std::string::npos; }
    else if (n.rfind("delay", 0) == 0) t.kind = K_DELAY;
    else if (n.rfind("filter_3d", 0) == 0) t.kind = K_FILTER;
    else if (n.rfind("square", 0) == 0) t.kind = K_SQUARE;
    else rt_log("[audio] DSP instrument \"%s\" is not done: it stays silent\n", file.c_str());
    return t;
}
u32 new_instrument(Template *t) {
    Item *it = item_new(IT_INSTRUMENT, t->name.c_str(), 64);
    auto i = std::make_unique<Ins>();
    i->t = *t; i->id = it->id;
    if (t->kind == K_MIXER) i->out.assign(std::max<u32>(2, t->mix_out), 0.f);
    instruments[it->id] = std::move(i);
    output_start();
    return it->id;
}

} // namespace

/* ---- OS calls ---- */
/* CreateMixerTemplate(MixerSpec, tags): spec = inputs << 24 | outputs << 16 | flags (1 amplitude knob, 2 line out) */
HLE(CreateMixerTemplate) {
    std::lock_guard<std::recursive_mutex> g(lock);
    u32 spec = ARG(0);
    Template t;
    t.kind = K_MIXER; t.mix_in = spec >> 24; t.mix_out = (spec >> 16) & 0xff; t.amp = spec & 1; t.line_out = (spec & 2) != 0;
    char name[32]; snprintf(name, sizeof name, "mixer%ux%u", t.mix_in, t.mix_out);
    RET(new_template(name, t));
}
/* LoadInsTemplate(name, tags): a DSP instrument file ("sampler_cbd2_v1.dsp" ...) */
HLE(LoadInsTemplate) {
    std::lock_guard<std::recursive_mutex> g(lock);
    std::string name = guest_str(ARG(0));
    RET(new_template(name, template_for(name)));
}
/* LoadInstrument(name, calcRateDivider, priority): template and instrument in one */
HLE(LoadInstrument) {
    std::lock_guard<std::recursive_mutex> g(lock);
    std::string name = guest_str(ARG(0));
    Template t = template_for(name); t.name = name;
    RET(new_instrument(&t));
}
HLE(StartInstrument) {
    std::lock_guard<std::recursive_mutex> g(lock);
    Ins *i = ins_of(ARG(0));
    if (!i) { RET(-1); return; }
    tags_each(ARG(1), [&](u32 tag, u32 v) {
        if (tag == AF_AMPLITUDE_FP) { i->amp = as_float(v); auto k = i->knob.find("amplitude"); if (k != i->knob.end() && !k->second.empty()) k->second[0] = i->amp; }
        else if (tag == AF_DETUNE_FP) i->freq = as_float(v);
        else if (tag == AF_SAMPLE_RATE_FP) i->knob["samplerate"].assign(1, as_float(v));
    });
    i->running = true; i->paused = false;
    TRACE("[audio] start %x (%s) amp %.3f rate x%.3f, %zu attachments\n", i->id, i->t.name.c_str(), i->amp, i->freq, i->att.size());
    for (Attach *a : i->att) if (!(a->s && a->s->delay)) { a->pos = a->start_at; a->done = false; }
    RET(0);
}
HLE(StopInstrument) { std::lock_guard<std::recursive_mutex> g(lock); if (Ins *i = ins_of(ARG(0))) i->running = false; RET(0); }
HLE(PauseInstrument) { std::lock_guard<std::recursive_mutex> g(lock); if (Ins *i = ins_of(ARG(0))) i->paused = true; RET(0); }
HLE(ResumeInstrument) { std::lock_guard<std::recursive_mutex> g(lock); if (Ins *i = ins_of(ARG(0))) i->paused = false; RET(0); }

/* ConnectInstrumentParts(src, srcPort, srcPart, dst, dstPort, dstPart) */
HLE(ConnectInstrumentParts) {
    std::lock_guard<std::recursive_mutex> g(lock);
    Ins *s = ins_of(ARG(0)), *d = ins_of(ARG(3));
    int sp = (int)ARG(2), dp = (int)ARG(5);
    if (!s || !d) { RET(-1); return; }
    /* a mono sampler has one output part: connecting part 1 fails (the sound program then uses part 0) */
    int nout = s->t.kind == K_MIXER ? (int)s->t.mix_out : 1;
    if (sp >= nout) { RET(-1); return; }
    d->in[port_key(guest_str(ARG(4)), dp)].push_back(Conn{s, sp});
    RET(0);
}
HLE(SetKnobPart) {
    std::lock_guard<std::recursive_mutex> g(lock);
    auto f = knobs.find(ARG(0));
    if (f == knobs.end() || !f->second->ins) { RET(-1); return; }
    auto &v = f->second->ins->knob[f->second->name];
    u32 part = ARG(1);
    if (v.size() <= part) v.resize(part + 1, 0.f);
    v[part] = (float)c->f[1];
    RET(0);
}
/* WhereAttachment: for a sample, the byte offset reached */
HLE(WhereAttachment) {
    std::lock_guard<std::recursive_mutex> g(lock);
    auto f = attachments.find(ARG(0));
    if (f != attachments.end()) { RET(attach_where(f->second.get())); return; }
    auto gw = gone_where.find(ARG(0));
    RET(gw != gone_where.end() ? gw->second : 0);
}
/* GetAudioItemInfo(item, tags): fills in the values asked for */
HLE(GetAudioItemInfo) {
    std::lock_guard<std::recursive_mutex> g(lock);
    Sample *s = sample_of(ARG(0));
    if (!s) { RET(-1); return; }
    for (u32 t = ARG(1), n = 0; guest_ok(t, 8) && n < 64; t += 8, n++) {
        u32 tag = R32(t);
        if (tag == TAG_END) break;
        u32 v = 0;
        switch (tag) {
        case AF_CHANNELS: v = s->channels; break;
        case AF_FRAMES: v = s->frames; break;
        case AF_NUMBYTES: v = s->bytes; break;
        case AF_ADDRESS: v = s->addr; break;
        case AF_COMP_RATIO: v = s->ratio; break;
        case AF_COMP_TYPE: v = s->comp; break;
        case AF_SAMPLE_RATE_FP: memcpy(&v, &s->rate, 4); break;
        case 0x31: v = 16; break;   /* AF_TAG_NUMBITS: bits of the original sound (every format here decodes to 16) */
        default: TRACE("[audio] GetAudioItemInfo: tag %x not known\n", tag); break;
        }
        W32(t + 4, v);
    }
    RET(0);
}

/* the global audio clock: 44100/184 ticks a second (about 240) */
static const double CLOCK = 44100.0 / 184.0;
HLE(GetAudioTime) { RET((u32)(rt_time() * CLOCK)); }
/* SleepUntilAudioTime(clock, cue, time) */
HLE(SleepUntilAudioTime) {
    double until = (double)ARG(2) / CLOCK, now = rt_time();
    if (until > now && until - now < 10.0) thread_sleep(until - now);
    RET(0);
}

/* DeleteItem for audio items (rt_main.cpp item_delete). The sound program makes a new instrument, sample and
   attachment for every effect and deletes them when it is over (PortOff), so they must really go: kept, every
   dead instrument stayed wired into the mixer and was worked out at every output sample, and a long game got
   slower and slower (2026-12-05: 30 frames a second down to 5 after a few minutes of three players). */
void audio_delete_item(u32 id) {
    std::lock_guard<std::recursive_mutex> g(lock);
    static const bool keep = getenv("RENIGHT_KEEP_AUDIO_ITEMS") != nullptr;   /* (tests: as before the fix) */
    if (keep) {
        if (auto f = attachments.find(id); f != attachments.end()) f->second->gone = true;
        if (auto f = instruments.find(id); f != instruments.end()) f->second->gone = true;
        return;
    }
    static const bool dlog = getenv("RENIGHT_AUDIO_DELETE_LOG") != nullptr;
    if (dlog) rt_log("[audio delete %x: %s]\n", id, attachments.count(id) ? "attachment" : knobs.count(id) ? "knob" : samples.count(id) ? "sample" : instruments.count(id) ? (instruments[id]->t.name.c_str()) : "other");
    auto drop_attach = [](Attach *a) {
        if (a->ins) { auto &v = a->ins->att; v.erase(std::remove(v.begin(), v.end(), a), v.end()); }
    };
    if (auto f = attachments.find(id); f != attachments.end()) {
        /* the sound program goes on asking where a deleted attachment is (SampleOut, until the voice is reused):
           it is told where it stopped, as when nothing was deleted, so the game hears exactly what it did */
        gone_where[id] = attach_where(f->second.get());
        while (gone_where.size() > 256) gone_where.erase(gone_where.begin());
        drop_attach(f->second.get());
        attachments.erase(f);
        return;
    }
    if (auto f = knobs.find(id); f != knobs.end()) { knobs.erase(f); return; }
    if (auto f = samples.find(id); f != samples.end()) {
        Sample *s = f->second.get();
        for (auto &kv : attachments) if (kv.second->s == s) {
            if (dlog) rt_log("[audio delete: sample %x still in attachment %x (%s, %s, at %.0f of %u)]\n", id, kv.first, kv.second->ins ? kv.second->ins->t.name.c_str() : "-", kv.second->done ? "done" : "playing", kv.second->pos, s->frames);
            kv.second->s = nullptr;
        }
        samples.erase(f);
        return;
    }
    if (auto f = instruments.find(id); f != instruments.end()) {
        Ins *i = f->second.get();
        if (dlog) for (Attach *a : i->att)
            if (!a->done && a->s && i->running && !i->paused) rt_log("[audio delete: instrument %x still playing (at %.0f of %u)]\n", id, a->pos, a->s->frames);
        for (auto &kv : instruments)                 /* unplug it from whatever it fed */
            for (auto &port : kv.second->in) {
                auto &v = port.second;
                v.erase(std::remove_if(v.begin(), v.end(), [i](const Conn &cn) { return cn.src == i; }), v.end());
            }
        for (auto it = attachments.begin(); it != attachments.end();)
            if (it->second->ins == i) it = attachments.erase(it); else ++it;
        for (auto it = knobs.begin(); it != knobs.end();)
            if (it->second->ins == i) it = knobs.erase(it); else ++it;
        instruments.erase(f);
        return;
    }
}

/* CreateItem / CreateItemVA for audio items (called from hle_gfx.cpp's CreateItem*) */
bool audio_create_item(ppc_ctx *c, u32 type, u32 tags, u32 &id) {
    if ((type >> 8) != 4) return false;
    std::lock_guard<std::recursive_mutex> g(lock);
    id = 0;
    switch (type) {
    case IT_INSTRUMENT: {
        Template *t = nullptr;
        tags_each(tags, [&](u32 tag, u32 v) { if (tag == AF_TEMPLATE) t = tmpl_of(v); });
        if (t) id = new_instrument(t);
        break;
    }
    case IT_KNOB: {
        auto k = std::make_unique<Knob>();
        tags_each(tags, [&](u32 tag, u32 v) {
            if (tag == AF_INSTRUMENT) k->ins = ins_of(v);
            else if (tag == TAG_NAME) k->name = lower(guest_str(v));
        });
        if (k->ins) {
            Item *it = item_new(IT_KNOB, k->name.c_str(), 32);
            auto &v = k->ins->knob[k->name];
            if (v.empty()) {
                u32 parts = k->name == "gain" && k->ins->t.kind == K_MIXER ? k->ins->t.mix_in * k->ins->t.mix_out : 1;
                float def = k->name == "amplitude" ? (k->ins->t.kind == K_SAMPLER ? k->ins->amp : 1.f) : 0.f;
                v.assign(parts, def);
            }
            id = it->id;
            knobs[id] = std::move(k);
        }
        break;
    }
    case IT_SAMPLE: {
        auto s = std::make_unique<Sample>();
        tags_each(tags, [&](u32 tag, u32 v) {
            switch (tag) {
            case AF_ADDRESS: s->addr = v; break;
            case AF_FRAMES: s->frames = v; break;
            case AF_NUMBYTES: s->bytes = v; break;
            case AF_CHANNELS: s->channels = v ? v : 1; break;
            case AF_COMP_RATIO: s->ratio = v; break;
            case AF_COMP_TYPE: s->comp = v; break;
            case AF_SAMPLE_RATE_FP: s->rate = as_float(v); break;
            case AF_DELAY_LINE: s->delay = true; s->bytes = v; break;
            default: break;
            }
        });
        if (s->delay) s->frames = s->bytes / 2 / std::max<u32>(1, s->channels);
        if (!s->frames && !s->delay) s->frames = s->comp == 0x41445034 ? s->bytes * 2 : s->comp ? s->bytes : s->bytes / 2;
        TRACE("[audio] sample at %08x: %u frames, %u bytes, %u ch, type %08x, %.0f Hz%s\n", s->addr, s->frames, s->bytes, s->channels, s->comp, s->rate, s->delay ? " (delay line)" : "");
        Item *it = item_new(IT_SAMPLE, "sample", 32);
        id = it->id;
        samples[id] = std::move(s);
        break;
    }
    case IT_ATTACH: {
        auto a = std::make_unique<Attach>();
        tags_each(tags, [&](u32 tag, u32 v) {
            if (tag == AF_MASTER) a->ins = ins_of(v);
            else if (tag == AF_SLAVE) a->s = sample_of(v);
            else if (tag == AF_START_AT) a->start_at = v;
        });
        if (a->ins && a->s) {
            Item *it = item_new(IT_ATTACH, "attachment", 32);
            id = it->id;
            a->pos = a->start_at;
            a->id = id;
            a->ins->att.push_back(a.get());
            attachments[id] = std::move(a);
        }
        break;
    }
    case 0x405: {   /* a cue, for SleepUntilAudioTime (which just sleeps here) */
        Item *it = item_new(0x405, "cue", 32);
        id = it->id;
        break;
    }
    default:
        rt_log("[audio] CreateItem of audio type %x not done\n", type);
        break;
    }
    if (!id) { rt_log("[audio] CreateItem(%x) failed, from %08x\n", type, c->lr); id = (u32)-1; }
    return true;
}

/* the "atapi" device (CD drive): Konami's commands for CD audio, as the sound program sends them.
   ioInfo at IOReq+52: +0 command, +8 argument, +24/+28 receive buffer/length. */
s32 cd_io(ppc_ctx *c, u32 io) {
    (void)c;
    std::lock_guard<std::recursive_mutex> g(lock);
    cd_open();
    output_start();
    u32 cmd = R32(io + 52), arg = R32(io + 52 + 8), rbuf = R32(io + 52 + 24), rlen = R32(io + 52 + 28);
    switch (cmd) {
    case 0x02002000:   /* status, 16 bytes: byte 1 = audio status (0x11 playing, 0x12 paused, 0x13 finished, 0x15 none) */
        if (guest_ok(rbuf, rlen)) {
            memset(ppc_mem + rbuf, 0, rlen);
            if (rlen > 1) W8(rbuf + 1, cd.playing ? (cd.paused ? 0x12 : 0x11) : cd.done ? 0x13 : 0x15);
            W32(io + 88, rlen);
        }
        break;
    case 0x02002001:   /* play a track */
        if (arg < cd_tracks.size() && cd_tracks[arg].end > cd_tracks[arg].start) {
            cd.track = (int)arg; cd.pos = cd_tracks[arg].start; cd.end = cd_tracks[arg].end;
            cd.playing = true; cd.paused = false; cd.done = false;
            TRACE("[cd] play track %u\n", arg);
        } else rt_log("[cd] play track %u: not on the disc\n", arg);
        break;
    case 0x02002002: cd.paused = arg == 0; TRACE("[cd] pause/resume %u\n", arg); break;   /* 0 pauses, 1 resumes (code FF stops the music, FE carries on) */
    case 0x02002003: cd.mono = arg != 0; break;
    case 0x02002004: cd.vol = (arg & 0xff) / 255.f; TRACE("[cd] volume %u\n", arg); break;
    case 0x02002006: cd = CdState{}; break;
    default: rt_log("[cd] command %08x (%u) not done\n", cmd, arg); break;
    }
    return 0;
}

s32 reddonor_io(ppc_ctx *c, u32 io) { return ymz_io(c, io); }

/* ---- for the front end (audio_out.h, frontend/fe_menu_host.cpp) ---- */
RT_HOST int g_music_gain = 256, g_effects_gain = 256, g_gun_speaker_gain = 64;   /* of 256: the Sound page's levels */
void audio_out_pause(bool on) { out_paused = on; }
/* (tests, RENIGHT_STATECHECK: everything the sound state points to must be in the area) */
void audio_check(const char *when) {
    auto ok = [](const void *p) { return !p || ((uintptr_t)p >= ARENA_BASE && (uintptr_t)p < ARENA_BASE + ARENA_RESERVE); };
    int bad = 0;
    auto chk = [&](const char *what, const void *p) { if (!ok(p) && bad++ < 10) rt_log("[statecheck %s: %s at %p]\n", when, what, p); };
    for (auto &kv : templates) { chk("template node", &kv); chk("template", kv.second.get()); }
    for (auto &kv : instruments) { chk("instrument node", &kv); chk("instrument", kv.second.get());
        for (auto &k : kv.second->knob) chk("knob entry", &k);
        for (auto &k : kv.second->in) chk("in entry", &k);
        chk("att buffer", kv.second->att.data()); chk("out buffer", kv.second->out.data()); }
    for (auto &kv : knobs) { chk("knob node", &kv); chk("knob", kv.second.get()); }
    for (auto &kv : samples) { chk("sample node", &kv); chk("sample", kv.second.get()); }
    for (auto &kv : attachments) { chk("attachment node", &kv); chk("attachment", kv.second.get()); chk("attachment ins", kv.second->ins); chk("attachment sample", kv.second->s); }
    rt_log("[statecheck %s: %d bad]\n", when, bad);
}
void audio_lock() { lock.lock(); }      /* savestate.cpp */
void audio_unlock() { lock.unlock(); }
int audio_out_device_count(void) {
    HostAlloc host;
    std::lock_guard<std::mutex> g(dev_lock);
    RT_HOST static DWORD last;
    if (dev_names.empty() || GetTickCount() - last > 2000) { list_devices(); last = GetTickCount(); }
    return (int)dev_names.size();
}
const char *audio_out_device_name(int i) {
    std::lock_guard<std::mutex> g(dev_lock);
    return i >= 0 && i < (int)dev_names.size() ? dev_names[(size_t)i].c_str() : "";
}
void audio_out_set_device(const char *name) {
    HostAlloc host;
    std::lock_guard<std::mutex> g(dev_lock);
    const std::string want = name ? name : "";
    if (want == want_device) return;
    want_device = want;
    if (!out_on) return;
    close_device();
    open_device();
}
