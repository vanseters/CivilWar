// SMACKW32.DLL: a native Smacker 2 player behind the subset of RAD's API that the game uses.
//
// The game drives playback itself: SmackOpen, SmackBufferOpen on its window, SmackToBuffer, then per
// frame SmackWait / SmackBufferFocused / (SmackBufferNewPalette + SmackColorRemap) / SmackDoFrame /
// SmackToBufferRect + SmackBufferBlit / SmackNextFrame until FrameNum reaches Frames - 1.
//
// Guest structure fields the game reads (taken from its code):
//   Smack:     +4 Width, +8 Height, +0x0c Frames, +0x68 NewPalette, +0x6c Palette[256*3] (8-bit RGB),
//              +0x370 FrameNum, +0x374..+0x380 LastRect x, y, w, h
//   SmackBuf:  +0 Reversed (byte), +4 SurfaceType, +0x10 Width, +0x14 Height, +0x28 DispColors,
//              +0x38 Palette[256] (RGBQUAD), +0x438 PalType, +0x43c Buffer
// Functions are cdecl; the game imports them by ordinal.
#include <algorithm>
#include <cstring>
#include <fstream>
#include <map>
#include <memory>

#include "emu.h"
#include "host.h"
#include "ui.h"
#include "vfs.h"

namespace emu {
uint32_t mixerStreamOpen(int rate, int channels);
void mixerStreamPush(uint32_t h, const std::vector<int16_t>& pcm);
uint32_t mixerStreamQueued(uint32_t h);
void mixerStreamClose(uint32_t h, bool drain);
bool mixerStarted();
}  // namespace emu

namespace ui {

namespace {

// ------------------------------------------------------------------------------------------ bits
struct Bits {
    const uint8_t* p;
    size_t n;     // bytes
    size_t pos = 0;  // bit position
    Bits(const uint8_t* d, size_t len) : p(d), n(len) {}
    int bit() {
        if ((pos >> 3) >= n) { pos++; return 0; }
        int b = (p[pos >> 3] >> (pos & 7)) & 1;
        pos++;
        return b;
    }
    uint32_t get(int k) {
        uint32_t v = 0;
        for (int i = 0; i < k; i++) v |= (uint32_t)bit() << i;
        return v;
    }
};

// 8-bit Huffman tree: nodes in an array; leaf when left < 0.
struct Tree8 {
    struct Node { int left = -1, right = -1, value = 0; };
    std::vector<Node> nodes;
    bool present = false;
    int build(Bits& b, int depth) {
        int idx = (int)nodes.size();
        nodes.push_back({});
        if (depth > 32) return idx;
        if (b.bit()) {
            int l = build(b, depth + 1);
            int r = build(b, depth + 1);
            nodes[idx].left = l;
            nodes[idx].right = r;
        } else {
            nodes[idx].value = (int)b.get(8);
        }
        return idx;
    }
    void read(Bits& b) {
        nodes.clear();
        present = b.bit() != 0;
        if (present) {
            build(b, 0);
            b.bit();  // terminator
        }
    }
    int decode(Bits& b) const {
        if (!present || nodes.empty()) return 0;
        int i = 0;
        while (nodes[i].left >= 0) i = b.bit() ? nodes[i].right : nodes[i].left;
        return nodes[i].value;
    }
};

// 16-bit "big" tree with the three-entry recent-value cache (FFmpeg's representation: a node holds
// NODE | size-of-left-subtree, its left child follows it, its right child follows the left subtree).
constexpr int NODE = 0x80000000;
struct BigTree {
    std::vector<int> v;
    int last[3] = {0, 0, 0};

    int build(Bits& b, const Tree8& lo, const Tree8& hi, const int esc[3], int depth) {
        if (depth > 64) return 0;
        if (!b.bit()) {
            int val = lo.decode(b) | (hi.decode(b) << 8);
            int cur = (int)v.size();
            if (val == esc[0]) { last[0] = cur; val = 0; }
            else if (val == esc[1]) { last[1] = cur; val = 0; }
            else if (val == esc[2]) { last[2] = cur; val = 0; }
            v.push_back(val);
            return 1;
        }
        int t = (int)v.size();
        v.push_back(0);
        int r = build(b, lo, hi, esc, depth + 1);
        v[t] = NODE | r;
        r++;
        return r + build(b, lo, hi, esc, depth + 1);
    }
    void read(Bits& b) {
        v.clear();
        if (!b.bit()) {  // absent: always decodes to 0
            v.push_back(0);
            v.push_back(0);
            last[0] = last[1] = last[2] = 1;
            return;
        }
        Tree8 lo, hi;
        lo.read(b);
        hi.read(b);
        int esc[3];
        for (int& e : esc) e = (int)b.get(16);
        last[0] = last[1] = last[2] = -1;
        build(b, lo, hi, esc, 0);
        b.bit();
        for (int& l : last)
            if (l == -1) { l = (int)v.size(); v.push_back(0); }
    }
    void reset() {
        for (int l : last) if (l >= 0 && l < (int)v.size()) v[l] = 0;
    }
    int get(Bits& b) {
        size_t i = 0;
        while (i < v.size() && (v[i] & NODE)) {
            if (b.bit()) i += (size_t)(v[i] & ~NODE);
            i++;
        }
        int val = i < v.size() ? v[i] : 0;
        if (val != v[last[0]]) {
            v[last[2]] = v[last[1]];
            v[last[1]] = v[last[0]];
            v[last[0]] = val;
        }
        return val;
    }
};

const int kRuns[64] = {1,  2,  3,  4,  5,  6,  7,  8,  9,  10, 11, 12, 13, 14, 15, 16, 17, 18, 19, 20, 21, 22,
                       23, 24, 25, 26, 27, 28, 29, 30, 31, 32, 33, 34, 35, 36, 37, 38, 39, 40, 41, 42, 43, 44,
                       45, 46, 47, 48, 49, 50, 51, 52, 53, 54, 55, 56, 57, 58, 59, 128, 256, 512, 1024, 2048};

// ------------------------------------------------------------------------------------------ file
struct Movie {
    uint32_t guest = 0;     // Smack struct in guest memory
    std::vector<uint8_t> file;
    int w = 0, h = 0, frames = 0;
    bool smk4 = false;
    double msPerFrame = 100;
    uint32_t audioRate[7] = {};
    std::vector<uint32_t> frameSize;
    std::vector<uint8_t> frameType;
    std::vector<size_t> frameOff;
    BigTree mmap, mclr, full, type;
    std::vector<uint8_t> pic;  // decoded frame, w*h
    int cur = 0;               // frame whose data is loaded
    // destination set by SmackToBuffer
    uint32_t dst = 0;
    int dstLeft = 0, dstTop = 0, dstPitch = 0, dstHeight = 0;
    bool rectPending = false;
    // audio
    uint32_t stream = 0;
    bool wantSound = false;
    // timing
    uint64_t startMs = 0;
    int startFrame = 0;
};

std::map<uint32_t, std::unique_ptr<Movie>> g_movies;

struct SBuf {
    uint32_t guest = 0;
    uint16_t hwnd = 0;
    int w = 0, h = 0;
    std::array<std::array<uint8_t, 3>, 256> savedSyspal{};
    bool palInstalled = false;
};
std::map<uint32_t, std::unique_ptr<SBuf>> g_bufs;

uint32_t g_soundDriver = 0;  // set by SmackSoundUseMSS

uint8_t pal6(int i) { return (uint8_t)(i * 4 + i / 16); }

uint32_t rd32(const std::vector<uint8_t>& d, size_t o) {
    return o + 4 <= d.size() ? (uint32_t)d[o] | (uint32_t)d[o + 1] << 8 | (uint32_t)d[o + 2] << 16 | (uint32_t)d[o + 3] << 24 : 0;
}

// Decodes one compressed audio chunk to signed 16-bit PCM.
std::vector<int16_t> decodeAudio(const uint8_t* p, size_t n, uint32_t rateFlags, int& channels) {
    std::vector<int16_t> out;
    channels = (rateFlags & 0x10000000) ? 2 : 1;
    bool is16 = rateFlags & 0x20000000;
    if (!(rateFlags & 0x80000000)) {  // raw PCM
        if (is16) {
            out.resize(n / 2);
            memcpy(out.data(), p, out.size() * 2);
        } else {
            out.resize(n);
            for (size_t i = 0; i < n; i++) out[i] = (int16_t)(((int)p[i] - 128) << 8);
        }
        return out;
    }
    if (n <= 4) return out;
    uint32_t unp = (uint32_t)p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24;
    Bits b(p + 4, n - 4);
    if (!b.bit()) return out;  // silence
    int stereo = b.bit();
    int bits = b.bit();
    channels = stereo ? 2 : 1;
    Tree8 t[4];
    for (int i = 0; i < (1 << (bits + stereo)); i++) t[i].read(b);
    if (unp > (1u << 24)) return out;
    if (bits) {
        int16_t pred[2] = {0, 0};
        for (int i = stereo; i >= 0; i--) {
            uint32_t v = b.get(16);
            pred[i] = (int16_t)(((v & 0xff) << 8) | (v >> 8));
        }
        uint32_t count = unp / 2;
        out.reserve(count);
        for (int i = 0; i <= stereo && (uint32_t)i < count; i++) out.push_back(pred[i]);
        for (uint32_t i = (uint32_t)stereo + 1; i < count; i++) {
            if (i & (uint32_t)stereo) {
                int lo = t[2].decode(b), hi = t[3].decode(b);
                pred[1] = (int16_t)(pred[1] + (int16_t)(lo | (hi << 8)));
                out.push_back(pred[1]);
            } else {
                int lo = t[0].decode(b), hi = t[1].decode(b);
                pred[0] = (int16_t)(pred[0] + (int16_t)(lo | (hi << 8)));
                out.push_back(pred[0]);
            }
        }
    } else {
        uint8_t pred[2] = {0, 0};
        for (int i = stereo; i >= 0; i--) pred[i] = (uint8_t)b.get(8);
        out.reserve(unp);
        for (int i = 0; i <= stereo && (uint32_t)i < unp; i++) out.push_back((int16_t)(((int)pred[i] - 128) << 8));
        for (uint32_t i = (uint32_t)stereo + 1; i < unp; i++) {
            int k = (i & (uint32_t)stereo) ? 1 : 0;
            pred[k] = (uint8_t)(pred[k] + (int8_t)t[k].decode(b));
            out.push_back((int16_t)(((int)pred[k] - 128) << 8));
        }
    }
    return out;
}

// Loads frame `m.cur`: applies its palette to the guest struct and queues its audio. Returns the
// offset and size of the video part.
void loadFrame(Movie& m, size_t& vidOff, size_t& vidLen) {
    vidOff = vidLen = 0;
    if (m.cur < 0 || m.cur >= m.frames) return;
    size_t off = m.frameOff[(size_t)m.cur];
    size_t end = std::min(m.file.size(), off + (m.frameSize[(size_t)m.cur] & ~3u));
    uint8_t ft = m.frameType[(size_t)m.cur];
    emu::mem->wd(m.guest + 0x68, 0);
    if ((ft & 1) && off < end) {
        size_t len = (size_t)m.file[off] * 4;
        uint8_t old[768], pal[768];
        memcpy(old, emu::mem->ptr(m.guest + 0x6c), 768);
        memcpy(pal, old, 768);
        size_t q = off + 1, stop = std::min(end, off + len);
        int sz = 0;
        uint8_t* pp = pal;
        while (sz < 256 && q < stop) {
            uint8_t t = m.file[q++];
            if (t & 0x80) {
                int k = (t & 0x7f) + 1;
                sz += k;
                pp += 3 * k;
            } else if (t & 0x40) {
                if (q >= stop) break;
                int o = m.file[q++];
                int k = (t & 0x3f) + 1;
                if (o + k > 256) break;
                o *= 3;
                while (k-- && sz < 256) {
                    pp[0] = old[o]; pp[1] = old[o + 1]; pp[2] = old[o + 2];
                    pp += 3; o += 3; sz++;
                }
            } else {
                if (q + 2 > stop) break;
                pp[0] = pal6(t & 0x3f);
                pp[1] = pal6(m.file[q++] & 0x3f);
                pp[2] = pal6(m.file[q++] & 0x3f);
                pp += 3;
                sz++;
            }
        }
        memcpy(emu::mem->ptr(m.guest + 0x6c), pal, 768);
        emu::mem->wd(m.guest + 0x68, 1);
        off += len ? len : 1;
    }
    for (int i = 0; i < 7; i++) {
        if (!(ft & (2 << i))) continue;
        uint32_t len = rd32(m.file, off);
        if (len < 4 || off + len > end) { off = end; break; }
        if (i == 0 && m.stream) {
            int ch = 1;
            std::vector<int16_t> pcm = decodeAudio(&m.file[off + 4], len - 4, m.audioRate[0], ch);
            emu::mixerStreamPush(m.stream, pcm);
        }
        off += len;
    }
    vidOff = off;
    vidLen = end > off ? end - off : 0;
}

void decodeVideo(Movie& m, const uint8_t* data, size_t n) {
    Bits b(data, n);
    m.mmap.reset();
    m.mclr.reset();
    m.full.reset();
    m.type.reset();
    int bw = m.w / 4, bh = m.h / 4, blocks = bw * bh, stride = m.w;
    int blk = 0;
    auto at = [&](int k) { return m.pic.data() + (size_t)(k / bw) * (size_t)stride * 4 + (size_t)(k % bw) * 4; };
    while (blk < blocks && b.pos < n * 8 + 64) {
        int type = m.type.get(b);
        int run = kRuns[(type >> 2) & 0x3f];
        switch (type & 3) {
            case 0:  // mono
                while (run-- && blk < blocks) {
                    int clr = m.mclr.get(b), map = m.mmap.get(b);
                    uint8_t hi = (uint8_t)(clr >> 8), lo = (uint8_t)clr;
                    uint8_t* o = at(blk);
                    for (int i = 0; i < 4; i++) {
                        o[0] = (map & 1) ? hi : lo;
                        o[1] = (map & 2) ? hi : lo;
                        o[2] = (map & 4) ? hi : lo;
                        o[3] = (map & 8) ? hi : lo;
                        map >>= 4;
                        o += stride;
                    }
                    blk++;
                }
                break;
            case 1: {  // full
                int mode = 0;
                if (m.smk4) {
                    if (b.bit()) mode = 1;
                    else if (b.bit()) mode = 2;
                }
                while (run-- && blk < blocks) {
                    uint8_t* o = at(blk);
                    if (mode == 0) {
                        for (int i = 0; i < 4; i++) {
                            int p = m.full.get(b);
                            o[2] = (uint8_t)p; o[3] = (uint8_t)(p >> 8);
                            p = m.full.get(b);
                            o[0] = (uint8_t)p; o[1] = (uint8_t)(p >> 8);
                            o += stride;
                        }
                    } else if (mode == 1) {
                        for (int k = 0; k < 2; k++) {
                            int p = m.full.get(b);
                            for (int r = 0; r < 2; r++) {
                                o[0] = o[1] = (uint8_t)p;
                                o[2] = o[3] = (uint8_t)(p >> 8);
                                o += stride;
                            }
                        }
                    } else {
                        for (int k = 0; k < 2; k++) {
                            int p2 = m.full.get(b), p1 = m.full.get(b);
                            for (int r = 0; r < 2; r++) {
                                o[0] = (uint8_t)p1; o[1] = (uint8_t)(p1 >> 8);
                                o[2] = (uint8_t)p2; o[3] = (uint8_t)(p2 >> 8);
                                o += stride;
                            }
                        }
                    }
                    blk++;
                }
                break;
            }
            case 2:  // skip
                blk = std::min(blocks, blk + run);
                break;
            case 3: {  // fill
                uint8_t col = (uint8_t)(type >> 8);
                while (run-- && blk < blocks) {
                    uint8_t* o = at(blk);
                    for (int i = 0; i < 4; i++) { memset(o, col, 4); o += stride; }
                    blk++;
                }
                break;
            }
        }
    }
}

Movie* movie(uint32_t h) {
    auto it = g_movies.find(h);
    return it == g_movies.end() ? nullptr : it->second.get();
}
SBuf* sbuf(uint32_t h) {
    auto it = g_bufs.find(h);
    return it == g_bufs.end() ? nullptr : it->second.get();
}

void writeFrameNum(Movie& m) { emu::mem->wd(m.guest + 0x370, (uint32_t)m.cur); }

uint32_t smackOpen(const std::string& name, uint32_t flags) {
    std::string host = dos::g_vfs.toHost(name);
    std::ifstream f(host, std::ios::binary);
    if (host.empty() || !f) { emu::log("SmackOpen(%s): not found", name.c_str()); return 0; }
    auto m = std::make_unique<Movie>();
    m->file.assign(std::istreambuf_iterator<char>(f), {});
    auto& d = m->file;
    if (d.size() < 104 || (memcmp(d.data(), "SMK2", 4) && memcmp(d.data(), "SMK4", 4))) {
        emu::log("SmackOpen(%s): not a Smacker file", name.c_str());
        return 0;
    }
    m->smk4 = d[3] == '4';
    m->w = (int)rd32(d, 4);
    m->h = (int)rd32(d, 8);
    m->frames = (int)rd32(d, 12);
    int32_t rate = (int32_t)rd32(d, 16);
    m->msPerFrame = rate > 0 ? rate : rate < 0 ? -rate / 100.0 : 100.0;
    uint32_t hflags = rd32(d, 20);
    uint32_t treeSize = rd32(d, 52);
    uint32_t mmapSize = rd32(d, 56), mclrSize = rd32(d, 60), fullSize = rd32(d, 64), typeSize = rd32(d, 68);
    (void)mmapSize; (void)mclrSize; (void)fullSize; (void)typeSize;
    for (int i = 0; i < 7; i++) m->audioRate[i] = rd32(d, 72 + 4 * (size_t)i);
    if (m->w <= 0 || m->h <= 0 || m->w > 4096 || m->h > 4096 || m->frames <= 0 || m->frames > 100000) return 0;
    int nf = m->frames + ((hflags & 1) ? 1 : 0);
    size_t p = 104;
    if (p + (size_t)nf * 5 + treeSize > d.size()) return 0;
    for (int i = 0; i < nf; i++) m->frameSize.push_back(rd32(d, p + 4 * (size_t)i));
    p += (size_t)nf * 4;
    for (int i = 0; i < nf; i++) m->frameType.push_back(d[p + (size_t)i]);
    p += (size_t)nf;
    Bits tb(&d[p], treeSize);
    m->mmap.read(tb);
    m->mclr.read(tb);
    m->full.read(tb);
    m->type.read(tb);
    p += treeSize;
    for (int i = 0; i < nf; i++) {
        m->frameOff.push_back(p);
        p += m->frameSize[(size_t)i] & ~3u;
    }
    m->pic.assign((size_t)m->w * (size_t)m->h, 0);

    uint32_t g = emu::alloc(0x400, true);
    m->guest = g;
    memcpy(emu::mem->ptr(g), d.data(), 4);
    emu::mem->wd(g + 4, (uint32_t)m->w);
    emu::mem->wd(g + 8, (uint32_t)m->h);
    emu::mem->wd(g + 0xc, (uint32_t)m->frames);
    emu::mem->wd(g + 0x10, (uint32_t)(m->msPerFrame * 1000));
    emu::mem->wd(g + 0x14, hflags);
    for (int i = 0; i < 7; i++) emu::mem->wd(g + 0x48 + 4 * (uint32_t)i, m->audioRate[i]);
    emu::mem->wd(g + 0x384, flags);

    m->wantSound = (flags & 0xfe000) && (m->audioRate[0] & 0x40000000) && emu::mixerStarted();
    if (m->wantSound) {
        int ch = (m->audioRate[0] & 0x10000000) ? 2 : 1;
        m->stream = emu::mixerStreamOpen((int)(m->audioRate[0] & 0xffffff), ch);
    }
    emu::log("SmackOpen(%s): %dx%d, %d frames at %.1f ms%s", name.c_str(), m->w, m->h, m->frames, m->msPerFrame,
             m->stream ? ", with sound" : "");
    m->cur = 0;
    writeFrameNum(*m);
    size_t vo, vl;
    loadFrame(*m, vo, vl);
    m->startMs = emu::nowMs();
    m->startFrame = 0;
    g_movies[g] = std::move(m);
    return g;
}

}  // namespace

void registerSmacker() {
    using emu::Call;
    // name and ordinal; all cdecl
    auto S = [](int ord, const char* name, int argc, emu::ApiFn fn) {
        emu::defineApi("SMACKW32.DLL", "#" + std::to_string(ord), -argc, fn);
        emu::defineApi("SMACKW32.DLL", name, -argc, std::move(fn));
    };
    S(22, "_SmackOpen", 3, [](Call& c) -> uint32_t {
        // the game passes a file name; RAD also accepts a file handle with SMACKFILEHANDLE (0x1000)
        if (c.a(1) & 0x1000) { emu::log("SmackOpen with a file handle: unsupported"); return 0; }
        return smackOpen(c.s(0), c.a(1));
    });
    S(14, "_SmackClose", 1, [](Call& c) -> uint32_t {
        Movie* m = movie(c.a(0));
        if (!m) return 0;
        if (m->stream) emu::mixerStreamClose(m->stream, true);
        emu::free(m->guest);
        g_movies.erase(c.a(0));
        return 0;
    });
    S(28, "_SmackToBuffer", 7, [](Call& c) -> uint32_t {
        Movie* m = movie(c.a(0));
        if (!m) return 0;
        m->dstLeft = c.i(1);
        m->dstTop = c.i(2);
        m->dstPitch = c.i(3);
        m->dstHeight = c.i(4);
        m->dst = c.a(5);
        return 0;
    });
    S(17, "_SmackDoFrame", 1, [](Call& c) -> uint32_t {
        Movie* m = movie(c.a(0));
        if (!m || m->cur >= m->frames) return 0;
        size_t off = m->frameOff[(size_t)m->cur];
        size_t end = std::min(m->file.size(), off + (m->frameSize[(size_t)m->cur] & ~3u));
        // skip the palette and audio chunks
        uint8_t ft = m->frameType[(size_t)m->cur];
        if ((ft & 1) && off < end) off += std::max<size_t>(1, (size_t)m->file[off] * 4);
        for (int i = 0; i < 7; i++)
            if (ft & (2 << i)) {
                uint32_t len = rd32(m->file, off);
                if (len < 4) { off = end; break; }
                off += len;
            }
        if (off < end) decodeVideo(*m, &m->file[off], end - off);
        m->rectPending = true;
        emu::mem->wd(m->guest + 0x374, 0);
        emu::mem->wd(m->guest + 0x378, 0);
        emu::mem->wd(m->guest + 0x37c, (uint32_t)m->w);
        emu::mem->wd(m->guest + 0x380, (uint32_t)m->h);
        return 0;
    });
    S(29, "_SmackToBufferRect", 2, [](Call& c) -> uint32_t {
        Movie* m = movie(c.a(0));
        if (!m || !m->rectPending) return 0;
        m->rectPending = false;
        if (m->dst && m->dstPitch > 0) {
            int rows = std::min(m->h, m->dstHeight - m->dstTop);
            int cols = std::min(m->w, m->dstPitch - m->dstLeft);
            for (int y = 0; y < rows; y++) {
                uint32_t a = m->dst + (uint32_t)((m->dstTop + y) * m->dstPitch + m->dstLeft);
                if (cols > 0 && emu::mem->valid(a, (uint32_t)cols)) memcpy(emu::mem->ptr(a), &m->pic[(size_t)y * (size_t)m->w], (size_t)cols);
            }
        }
        emu::mem->wd(m->guest + 0x374, (uint32_t)m->dstLeft);
        emu::mem->wd(m->guest + 0x378, (uint32_t)m->dstTop);
        return 1;
    });
    S(21, "_SmackNextFrame", 1, [](Call& c) -> uint32_t {
        Movie* m = movie(c.a(0));
        if (!m) return 0;
        m->cur++;
        if (m->cur >= m->frames) m->cur = 0;  // the game stops one frame short of this
        writeFrameNum(*m);
        size_t vo, vl;
        loadFrame(*m, vo, vl);
        return 0;
    });
    S(20, "_SmackGoto", 2, [](Call& c) -> uint32_t {
        Movie* m = movie(c.a(0));
        if (!m) return 0;
        m->cur = std::min<int>((int)c.a(1), m->frames - 1);
        writeFrameNum(*m);
        size_t vo, vl;
        loadFrame(*m, vo, vl);
        m->startMs = emu::nowMs();
        m->startFrame = m->cur;
        return 0;
    });
    S(32, "_SmackWait", 1, [](Call& c) -> uint32_t {
        Movie* m = movie(c.a(0));
        if (!m) return 0;
        uint64_t due = m->startMs + (uint64_t)((m->cur - m->startFrame) * m->msPerFrame);
        uint64_t now = emu::nowMs();
        if (now >= due) {
            // fell far behind (e.g. a dialog was open): restart the clock
            if (now > due + 500) { m->startMs = now; m->startFrame = m->cur; }
            return 0;
        }
        host::wait((int)std::min<uint64_t>(due - now, 5));
        return 1;
    });
    S(24, "_SmackSoundCheck", 0, [](Call&) -> uint32_t { return 0; });
    S(26, "_SmackSoundOnOff", 2, [](Call&) -> uint32_t { return 1; });
    S(31, "_SmackVolumePan", 4, [](Call&) -> uint32_t { return 0; });
    S(49, "_SmackSoundUseMSS", 1, [](Call& c) -> uint32_t { g_soundDriver = c.a(0); return 1; });
    S(48, "_SmackSoundUseDirectSound", 1, [](Call&) -> uint32_t { return 1; });
    S(15, "_SmackColorRemap", 4, [](Call&) -> uint32_t { return 0; });  // colours are mapped in SmackBufferBlit

    // ---------------------------------------------------------------------------------- SmackBuffer
    S(8, "_SmackBufferOpen", 6, [](Call& c) -> uint32_t {
        auto b = std::make_unique<SBuf>();
        b->hwnd = (uint16_t)c.a(0);
        b->w = (int)(c.a(2) & 0xffff);  // 16-bit parameters in this SMACKW32 version
        b->h = (int)(c.a(3) & 0xffff);
        if (b->w <= 0 || b->h <= 0) return 0;
        uint32_t g = emu::alloc(0x440, true);
        b->guest = g;
        emu::mem->wd(g + 8, c.a(1));
        emu::mem->wd(g + 0x10, (uint32_t)b->w);
        emu::mem->wd(g + 0x14, (uint32_t)b->h);
        emu::mem->wd(g + 0x18, (uint32_t)b->w);
        emu::mem->wd(g + 0x20, (uint32_t)b->w);
        emu::mem->wd(g + 0x24, (uint32_t)b->h);
        emu::mem->wd(g + 0x28, 256);
        emu::mem->wd(g + 0x2c, 256);
        emu::mem->wd(g + 0x43c, emu::alloc((uint32_t)(b->w * b->h), true));
        g_bufs[g] = std::move(b);
        return g;
    });
    S(3, "_SmackBufferClose", 1, [](Call& c) -> uint32_t {
        SBuf* b = sbuf(c.a(0));
        if (!b) return 0;
        if (b->palInstalled) {
            // give the screen back to the game's palette
            g_sys.syspal = b->savedSyspal;
            g_sys.palChanged = true;
            for (auto& kv : g_sys.wnds) postMessage(kv.first, 0x311, b->hwnd, 0);  // WM_PALETTECHANGED
        }
        emu::free(emu::mem->rd(c.a(0) + 0x43c));
        emu::free(c.a(0));
        g_bufs.erase(c.a(0));
        return 0;
    });
    S(9, "_SmackBufferFocused", 1, [](Call&) -> uint32_t { return 1; });
    S(10, "_SmackBufferSetPalette", 1, [](Call& c) -> uint32_t {
        SBuf* b = sbuf(c.a(0));
        if (!b || !b->palInstalled) return 0;
        for (int i = 10; i < 246; i++) {
            uint32_t q = b->guest + 0x38 + 4 * (uint32_t)i;
            g_sys.syspal[(size_t)i] = {emu::mem->rb(q + 2), emu::mem->rb(q + 1), emu::mem->rb(q)};
        }
        g_sys.palChanged = true;
        return 1;
    });
    S(7, "_SmackBufferNewPalette", 3, [](Call& c) -> uint32_t {
        SBuf* b = sbuf(c.a(0));
        if (!b) return 0;
        uint32_t pal = c.a(1);
        for (uint32_t i = 0; i < 256; i++) {
            uint32_t q = b->guest + 0x38 + 4 * i;
            emu::mem->wb(q, emu::mem->rb(pal + 3 * i + 2));
            emu::mem->wb(q + 1, emu::mem->rb(pal + 3 * i + 1));
            emu::mem->wb(q + 2, emu::mem->rb(pal + 3 * i));
            emu::mem->wb(q + 3, 0);
        }
        if (!b->palInstalled) { b->savedSyspal = g_sys.syspal; b->palInstalled = true; }
        // the movie takes the 236 free entries; the 20 static colours stay
        for (int i = 10; i < 246; i++)
            g_sys.syspal[(size_t)i] = {emu::mem->rb(pal + 3 * (uint32_t)i), emu::mem->rb(pal + 3 * (uint32_t)i + 1), emu::mem->rb(pal + 3 * (uint32_t)i + 2)};
        g_sys.palChanged = true;
        return 1;
    });
    S(1, "_SmackBufferBlit", 8, [](Call& c) -> uint32_t {
        SBuf* b = sbuf(c.a(0));
        DC* dc = dcGet((uint16_t)c.a(1));
        if (!b || !dc) return 0;
        GdiObj bm;
        bm.type = GdiType::Bitmap;
        bm.bw = b->w;
        bm.bh = b->h;
        bm.bpp = 8;
        bm.guestBits = emu::mem->rd(b->guest + 0x43c);
        bm.guestPitch = b->w;
        bm.colorTable.resize(256);
        for (uint32_t i = 0; i < 256; i++) {
            uint32_t q = b->guest + 0x38 + 4 * i;
            bm.colorTable[i] = {emu::mem->rb(q + 2), emu::mem->rb(q + 1), emu::mem->rb(q)};
        }
        int x = c.i(2), y = c.i(3), sx = c.i(4), sy = c.i(5), sw = c.i(6), sh = c.i(7);
        if (sw <= 0 || sh <= 0) { sx = sy = 0; sw = b->w; sh = b->h; }
        blitBitmapToDC(dc, x + sx, y + sy, sw, sh, &bm, sx, sy, sw, sh);
        return 0;
    });
    S(2, "_SmackBufferClear", 2, [](Call& c) -> uint32_t {
        SBuf* b = sbuf(c.a(0));
        if (!b) return 0;
        memset(emu::mem->ptr(emu::mem->rd(b->guest + 0x43c)), (int)(c.a(1) & 0xff), (size_t)(b->w * b->h));
        return 0;
    });
}

}  // namespace ui
