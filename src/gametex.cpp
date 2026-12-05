// Game texture containers: Godot's compressed textures (.ctex, .stex), XNA / MonoGame .xnb, GameCube / Wii .tpl,
// PlayStation 2 TIM2 (.tm2), Doom WADs and lumps, and RenderWare texture dictionaries (.txd). Block-compressed
// pixels go through gputex; XNA's LZX and MonoGame's LZ4 compression are unpacked here.
#include "textures.h"
#include "gputex.h"
#include <QByteArray>
#include <QImage>
#include <cmath>
#include <cstring>

namespace xara {
namespace textures {
namespace {

using F = gputex::Format;

quint32 le16(const uchar* p){ return quint32(p[0]) | quint32(p[1]) << 8; }
quint32 le32(const uchar* p){ return quint32(p[0]) | quint32(p[1]) << 8 | quint32(p[2]) << 16 | quint32(p[3]) << 24; }
quint32 be16(const uchar* p){ return quint32(p[0]) << 8 | p[1]; }
quint32 be32(const uchar* p){ return quint32(p[0]) << 24 | quint32(p[1]) << 16 | quint32(p[2]) << 8 | p[3]; }

inline int x5(int v){ return v << 3 | v >> 2; }
inline int x6(int v){ return v << 2 | v >> 4; }
inline int x3(int v){ return v << 5 | v << 2 | v >> 1; }

bool sizeOk(qint64 w, qint64 h){ return w >= 1 && h >= 1 && w <= 16384 && h <= 16384 && w * h <= (qint64(1) << 26); }

QString latin(const uchar* p, int max){ int k = 0; while(k < max && p[k]) ++k; return QString::fromLatin1(reinterpret_cast<const char*>(p), k).trimmed(); }

float halfF(quint32 h){
    const int e = (h >> 10) & 31, m = h & 1023; const float s = (h & 0x8000) ? -1.0f : 1.0f;
    if(e == 0) return s * std::ldexp(float(m), -24);
    if(e == 31) return m ? 0.0f : s * 65504.0f;
    return s * std::ldexp(float(m | 1024), e - 25);
}
inline int unit(float v){ return !(v > 0.0f) ? 0 : v >= 1.0f ? 255 : int(v * 255.0f + 0.5f); }

// ---------------------------------------------------------------------------------------------------------------
// Godot

// Godot's own pixel layouts (Image::Format 0–16, the same in Godot 3 and 4 but for 7). False if the format isn't one.
QImage godotRaw(int fmt, bool godot3, const uchar* s, qint64 n, int w, int h){
    static const int bpp4[17] = { 1, 2, 1, 2, 3, 4, 2, 2, 4, 8, 12, 16, 2, 4, 6, 8, 4 };
    if(fmt < 0 || fmt > 16 || fmt == 16) return QImage();
    const int bpp = bpp4[fmt];
    if(qint64(w) * h * bpp > n) return QImage();
    QImage img(w, h, QImage::Format_ARGB32);
    if(img.isNull()) return img;
    for(int y = 0; y < h; ++y){
        QRgb* d = reinterpret_cast<QRgb*>(img.scanLine(y));
        const uchar* q = s + qint64(y) * w * bpp;
        for(int x = 0; x < w; ++x, q += bpp){
            float f[4];
            switch(fmt){
            case 0: d[x] = qRgb(q[0], q[0], q[0]); break;
            case 1: d[x] = qRgba(q[0], q[0], q[0], q[1]); break;
            case 2: d[x] = qRgb(q[0], 0, 0); break;
            case 3: d[x] = qRgb(q[0], q[1], 0); break;
            case 4: d[x] = qRgb(q[0], q[1], q[2]); break;
            case 5: d[x] = qRgba(q[0], q[1], q[2], q[3]); break;
            case 6: { const quint32 v = le16(q); d[x] = qRgba(int(v >> 12) * 17, int(v >> 8 & 15) * 17, int(v >> 4 & 15) * 17, int(v & 15) * 17); } break;
            case 7: { const quint32 v = le16(q);
                if(godot3) d[x] = qRgba(x5(v >> 11 & 31), x5(v >> 6 & 31), x5(v >> 1 & 31), (v & 1) ? 255 : 0);
                else d[x] = qRgb(x5(v & 31), x6(v >> 5 & 63), x5(v >> 11 & 31)); } break;
            case 8: case 9: case 10: case 11: { const int k = fmt - 7; std::memcpy(f, q, size_t(k) * 4);
                d[x] = qRgba(unit(f[0]), k > 1 ? unit(f[1]) : 0, k > 2 ? unit(f[2]) : 0, k > 3 ? unit(f[3]) : 255); } break;
            case 12: case 13: case 14: case 15: { const int k = fmt - 11; for(int c = 0; c < k; ++c) f[c] = halfF(le16(q + 2 * c));
                d[x] = qRgba(unit(f[0]), k > 1 ? unit(f[1]) : 0, k > 2 ? unit(f[2]) : 0, k > 3 ? unit(f[3]) : 255); } break;
            }
        }
    }
    return img;
}

// Godot's block formats, by Image::Format.
bool godotBlock(int fmt, bool godot3, F* f, int* bw, int* bh, bool* raAsRg){
    *bw = *bh = 4; *raAsRg = false;
    if(fmt >= 17 && fmt <= 24){
        static const F k[8] = { F::BC1A, F::BC2, F::BC3, F::BC4, F::BC5, F::BC7, F::BC6HS, F::BC6H };
        *f = k[fmt - 17]; return true;
    }
    if(godot3){
        static const F k[8] = { F::ETC1, F::EAC_R11, F::EAC_R11S, F::EAC_RG11, F::EAC_RG11S, F::ETC2_RGB, F::ETC2_RGBA8, F::ETC2_RGBA1 };
        if(fmt >= 29 && fmt <= 36){ *f = k[fmt - 29]; return true; }
        return false;
    }
    static const F k[10] = { F::ETC1, F::EAC_R11, F::EAC_R11S, F::EAC_RG11, F::EAC_RG11S, F::ETC2_RGB, F::ETC2_RGBA8, F::ETC2_RGBA1, F::ETC2_RGBA8, F::BC3 };
    if(fmt >= 25 && fmt <= 34){ *f = k[fmt - 25]; *raAsRg = fmt >= 33; return true; }
    if(fmt >= 35 && fmt <= 38){ *f = F::ASTC; *bw = *bh = fmt >= 37 ? 8 : 4; return true; }
    return false;
}

QImage godotPixels(int fmt, bool godot3, const uchar* s, qint64 n, int w, int h){
    F f; int bw, bh; bool raAsRg;
    if(godotBlock(fmt, godot3, &f, &bw, &bh, &raAsRg)){
        QImage img = gputex::decode(f, s, n, w, h, bw, bh);
        if(raAsRg && !img.isNull())                                    // a normal map's X in red and Y in alpha
            for(int y = 0; y < img.height(); ++y){ QRgb* d = reinterpret_cast<QRgb*>(img.scanLine(y));
                for(int x = 0; x < img.width(); ++x) d[x] = qRgb(qRed(d[x]), qAlpha(d[x]), 0); }
        return img;
    }
    return godotRaw(fmt, godot3, s, n, w, h);
}

// A PNG or WebP Godot packed, behind its four-letter tag; or Basis Universal data (a KTX 2.0 or .basis file) behind
// Godot's format word.
QImage godotPacked(const uchar* s, qint64 n){
    if(n > 4 && (!std::memcmp(s, "PNG ", 4) || !std::memcmp(s, "WEBP", 4))){ s += 4; n -= 4; }
    QImage img = QImage::fromData(s, int(qMin<qint64>(n, 0x7fffffff)));
    if(img.isNull())
        for(int skip : {4, 0}){
            if(n < skip + 12) continue;
            if(!std::memcmp(s + skip, "\xABKTX 20\xBB", 8)){ img = decodeKtx2(s + skip, n - skip); if(!img.isNull()) break; }
            if(s[skip] == 's' && s[skip + 1] == 'B'){ const QVector<QImage> v = decodeBasis(s + skip, n - skip); if(!v.isEmpty()){ img = v.first(); break; } }
        }
    return img.isNull() ? img : img.convertToFormat(QImage::Format_ARGB32);
}

QImage decodeGodot4(const uchar* p, qint64 n, QString* note){
    if(n < 56) return QImage();
    // The picture's own size: block-compressed pixels are stored padded out to whole blocks.
    const int fullW = int(le32(p + 8)), fullH = int(le32(p + 12));
    auto crop = [&](const QImage& img){ return (fullW >= 1 && fullH >= 1 && (img.width() > fullW || img.height() > fullH)) ? img.copy(0, 0, qMin(fullW, img.width()), qMin(fullH, img.height())) : img; };
    const uchar* s = p + 36;
    const quint32 dataFormat = le32(s), w = le16(s + 4), h = le16(s + 6), fmt = le32(s + 12);
    s += 16; const qint64 rest = n - 52;
    if(dataFormat == 1 || dataFormat == 2 || dataFormat == 3){
        const quint32 size = le32(s);
        if(qint64(size) > rest - 4) return QImage();
        QImage img = godotPacked(s + 4, size);
        if(img.isNull() && note) *note = dataFormat == 2 ? QStringLiteral("a WebP image this build can't read") : QStringLiteral("an image XarQ couldn't unpack");
        return crop(img);
    }
    if(dataFormat != 0 || !sizeOk(w, h)) return QImage();
    QImage img = godotPixels(int(fmt), false, s, rest, int(w), int(h));
    if(img.isNull() && note) *note = QStringLiteral("Godot pixel format %1, which XarQ doesn't read").arg(fmt);
    return crop(img);
}

QImage decodeGodot3(const uchar* p, qint64 n, QString* note){
    if(n < 20) return QImage();
    const quint32 w = le16(p + 4), h = le16(p + 8), format = le32(p + 16);
    const uchar* s = p + 20; const qint64 rest = n - 20;
    if(format & (3u << 20)){                                           // lossless (PNG) or lossy (WebP)
        if(rest < 8) return QImage();
        const quint32 size = le32(s + 4);
        if(qint64(size) > rest - 8) return QImage();
        QImage img = godotPacked(s + 8, size);
        if(img.isNull() && note) *note = (format & (1u << 21)) ? QStringLiteral("a WebP image this build can't read") : QStringLiteral("an image XarQ couldn't unpack");
        return img;
    }
    if(!sizeOk(w, h)) return QImage();
    const int fmt = int(format & 0xfffff);
    QImage img = godotPixels(fmt, true, s, rest, int(w), int(h));
    if(img.isNull() && note) *note = QStringLiteral("Godot pixel format %1, which XarQ doesn't read").arg(fmt);
    return img;
}

// ---------------------------------------------------------------------------------------------------------------
// XNA: LZX (Microsoft's cabinet compression, a 64 KB window) and MonoGame's LZ4 blocks.

class Lzx {
public:
    Lzx(){ std::memset(m_mainLen, 0, sizeof m_mainLen); std::memset(m_lenLen, 0, sizeof m_lenLen);
           int j = 0; for(int i = 0; i < 51; i += 2){ m_extra[i] = m_extra[i + 1] = j; if(i && j < 17) ++j; }
           int b = 0; for(int i = 0; i < 51; ++i){ m_base[i] = b; b += 1 << m_extra[i]; }
           m_window.fill(0, kWindow); }
    // One chunk of compressed data, decoded until the output reaches upTo bytes (a match may run past it);
    // the state carries on to the next chunk.
    bool chunk(const uchar* in, int inLen, qint64 upTo, QByteArray& out);
private:
    static const int kWindow = 1 << 16, kSlots = 32, kMain = 256 + kSlots * 8, kLen = 249;
    struct Bits {
        const uchar* p; int n, pos = 0; quint32 buf = 0; int left = 0;
        void fill(){ while(left <= 16){ const quint32 w = pos + 1 < n ? le16(p + pos) : 0; pos += 2; buf |= w << (16 - left); left += 16; } }
        quint32 peek(int k){ fill(); return buf >> (32 - k); }
        void drop(int k){ buf <<= k; left -= k; }
        quint32 get(int k){ if(!k) return 0; const quint32 v = peek(k); drop(k); return v; }
        bool over() const { return pos > n + 4; }
    };
    struct Tree {
        QVector<quint16> table; int bits = 0; bool empty = true;
        bool build(const uchar* len, int count){
            int maxLen = 0; for(int i = 0; i < count; ++i) maxLen = qMax(maxLen, int(len[i]));
            empty = maxLen == 0; if(empty) return true;
            bits = maxLen; table.fill(0xffff, 1 << bits);
            quint32 code = 0;
            for(int L = 1; L <= bits; ++L){
                for(int s = 0; s < count; ++s) if(len[s] == L){
                    const quint32 first = code << (bits - L), span = 1u << (bits - L);
                    if(first + span > quint32(table.size())) return false;          // over-subscribed
                    for(quint32 k = 0; k < span; ++k) table[int(first + k)] = quint16(s << 5 | L);
                    ++code;
                }
                code <<= 1;
            }
            return true;
        }
        int read(Bits& b) const {
            if(empty) return -1;
            const quint16 e = table[int(b.peek(bits))];
            if(e == 0xffff) return -1;
            b.drop(e & 31); return e >> 5;
        }
    };
    bool lengths(Bits& b, uchar* len, int first, int last);
    uchar m_mainLen[kMain], m_lenLen[kLen], m_alignedLen[8] = {};
    Tree m_main, m_len, m_aligned;
    int m_extra[52], m_base[52];
    quint32 m_r[3] = {1, 1, 1};
    int m_type = 0, m_remaining = 0, m_blockLen = 0, m_pos = 0;
    bool m_headerRead = false;
    QByteArray m_window;
};

bool Lzx::lengths(Bits& b, uchar* len, int first, int last){
    uchar pre[20]; for(int i = 0; i < 20; ++i) pre[i] = uchar(b.get(4));
    Tree t; if(!t.build(pre, 20)) return false;
    for(int x = first; x < last;){
        int z = t.read(b); if(z < 0) return false;
        if(z == 17){ int y = int(b.get(4)) + 4; while(y-- && x < last) len[x++] = 0; }
        else if(z == 18){ int y = int(b.get(5)) + 20; while(y-- && x < last) len[x++] = 0; }
        else if(z == 19){ int y = int(b.get(1)) + 4; z = t.read(b); if(z < 0 || z > 16) return false;
                          z = len[x] - z; if(z < 0) z += 17; while(y-- && x < last) len[x++] = uchar(z); }
        else { z = len[x] - z; if(z < 0) z += 17; len[x++] = uchar(z); }
        if(b.over()) return false;
    }
    return true;
}

bool Lzx::chunk(const uchar* in, int inLen, qint64 upTo, QByteArray& out){
    Bits b{in, inLen};
    uchar* win = reinterpret_cast<uchar*>(m_window.data());
    auto put = [&](uchar c){ win[m_pos] = c; out.append(char(c)); m_pos = (m_pos + 1) & (kWindow - 1); };
    if(!m_headerRead){ if(b.get(1)){ b.get(16); b.get(16); } m_headerRead = true; }   // the x86 call translation size: never in XNB
    while(out.size() < upTo){
        if(m_remaining == 0){
            m_type = int(b.get(3));
            const int hi = int(b.get(16)), lo = int(b.get(8));
            m_remaining = m_blockLen = hi << 8 | lo;
            if(m_type == 2){ for(int i = 0; i < 8; ++i) m_alignedLen[i] = uchar(b.get(3)); if(!m_aligned.build(m_alignedLen, 8)) return false; }
            if(m_type == 1 || m_type == 2){
                if(!lengths(b, m_mainLen, 0, 256) || !lengths(b, m_mainLen, 256, kMain) || !m_main.build(m_mainLen, kMain)) return false;
                if(!lengths(b, m_lenLen, 0, kLen) || !m_len.build(m_lenLen, kLen)) return false;
            } else if(m_type == 3){
                // Skip to the next 16-bit word (a whole word if already there); R0–R2 and the raw bytes follow.
                const qint64 used = qint64(b.pos) * 8 - b.left;
                int at = int(2 * ((used + 15) / 16)); if(used % 16 == 0) at += 2;
                if(at + 12 > inLen) return false;
                for(int i = 0; i < 3; ++i) m_r[i] = le32(in + at + 4 * i);
                b.pos = at + 12; b.left = 0; b.buf = 0;
            } else return false;
            if(m_remaining == 0) return false;
        }
        if(m_type == 3){
            const int k = int(qMin<qint64>(qMin<qint64>(m_remaining, upTo - out.size()), inLen - b.pos));
            if(k <= 0) return false;
            for(int i = 0; i < k; ++i) put(in[b.pos + i]);
            b.pos += k; m_remaining -= k;
            if(m_remaining == 0){ if(m_blockLen & 1) ++b.pos; b.left = 0; b.buf = 0; }
            continue;
        }
        while(m_remaining > 0 && out.size() < upTo){
            const int sym = m_main.read(b); if(sym < 0 || b.over()) return false;
            if(sym < 256){ put(uchar(sym)); --m_remaining; continue; }
            const int e = sym - 256; int len = e & 7;
            if(len == 7){ const int f = m_len.read(b); if(f < 0) return false; len += f; }
            len += 2;
            const int slot = e >> 3; quint32 off;
            if(slot == 0) off = m_r[0];
            else if(slot == 1){ off = m_r[1]; m_r[1] = m_r[0]; m_r[0] = off; }
            else if(slot == 2){ off = m_r[2]; m_r[2] = m_r[0]; m_r[0] = off; }
            else {
                const int extra = m_extra[slot]; off = quint32(m_base[slot] - 2);
                if(m_type == 2 && extra >= 3){
                    if(extra > 3) off += b.get(extra - 3) << 3;
                    const int a = m_aligned.read(b); if(a < 0) return false;
                    off += quint32(a);
                } else off += b.get(extra);
                m_r[2] = m_r[1]; m_r[1] = m_r[0]; m_r[0] = off;
            }
            if(off == 0 || off >= quint32(kWindow) || len > m_remaining) return false;
            for(int i = 0; i < len; ++i) put(win[(m_pos - int(off)) & (kWindow - 1)]);
            m_remaining -= len;
        }
    }
    return true;
}

QByteArray unLzx(const uchar* s, qint64 n, qint64 outSize){
    Lzx lzx; QByteArray out; out.reserve(int(outSize));
    qint64 pos = 0, target = 0;
    while(pos + 2 <= n && out.size() < outSize){
        int hi = s[pos], lo = s[pos + 1]; int block = hi << 8 | lo, frame = 0x8000; pos += 2;
        if(hi == 0xff){ if(pos + 3 > n) break; frame = lo << 8 | s[pos]; block = int(be16(s + pos + 1)); pos += 3; }
        if(block == 0 || frame == 0 || pos + block > n) break;
        target = qMin<qint64>(target + frame, outSize);
        if(!lzx.chunk(s + pos, block, target, out)) return QByteArray();
        pos += block;
    }
    return out.size() == outSize ? out : QByteArray();
}

QByteArray unLz4(const uchar* s, qint64 n, qint64 outSize){
    QByteArray out; out.reserve(int(outSize)); qint64 i = 0;
    while(i < n){
        const int token = s[i++]; qint64 lit = token >> 4;
        if(lit == 15){ int c; do { if(i >= n) return QByteArray(); c = s[i++]; lit += c; } while(c == 255); }
        if(i + lit > n || out.size() + lit > outSize) return QByteArray();
        out.append(reinterpret_cast<const char*>(s + i), int(lit)); i += lit;
        if(i >= n) break;                                               // the last sequence has no match
        if(i + 2 > n) return QByteArray();
        const int off = int(le16(s + i)); i += 2;
        qint64 len = token & 15;
        if(len == 15){ int c; do { if(i >= n) return QByteArray(); c = s[i++]; len += c; } while(c == 255); }
        len += 4;
        if(off == 0 || off > out.size() || out.size() + len > outSize) return QByteArray();
        for(qint64 k = 0; k < len; ++k) out.append(out.at(out.size() - off));
    }
    return out.size() == outSize ? out : QByteArray();
}

struct Reader {
    const uchar* p; qint64 n, i = 0; bool bad = false;
    bool need(qint64 k){ if(k < 0 || i + k > n){ bad = true; return false; } return true; }
    quint32 u8(){ return need(1) ? p[i++] : 0; }
    quint32 u32(){ if(!need(4)) return 0; const quint32 v = le32(p + i); i += 4; return v; }
    quint32 v7(){ quint32 v = 0; for(int sh = 0; sh < 35; sh += 7){ const quint32 c = u8(); v |= (c & 127) << sh; if(!(c & 128)) return v; } bad = true; return 0; }
    QString str(){ const quint32 k = v7(); if(!need(k)) return QString(); const QString s = QString::fromUtf8(reinterpret_cast<const char*>(p + i), int(k)); i += k; return s; }
};

QImage xnaPixels(int fmt, int version, const uchar* s, qint64 n, int w, int h){
    if(version < 5){                                                    // XNA 3.x's surface formats
        switch(fmt){ case 1: fmt = 21; break; case 9: fmt = 1; break; case 28: fmt = 4; break; case 30: fmt = 5; break; case 32: fmt = 6; break; default: return QImage(); }
    }
    switch(fmt){
    case 4: case 33: case 70: return gputex::decode(F::BC1A, s, n, w, h);
    case 5: case 34: return gputex::decode(F::BC2, s, n, w, h);
    case 6: case 35: return gputex::decode(F::BC3, s, n, w, h);
    case 60: return gputex::decode(F::ETC1, s, n, w, h);
    }
    int bpp;
    switch(fmt){ case 0: case 20: case 21: case 30: case 31: case 32: bpp = 4; break; case 1: case 2: case 3: bpp = 2; break; case 12: bpp = 1; break; default: return QImage(); }
    if(qint64(w) * h * bpp > n) return QImage();
    QImage img(w, h, QImage::Format_ARGB32);
    if(img.isNull()) return img;
    for(int y = 0; y < h; ++y){
        QRgb* d = reinterpret_cast<QRgb*>(img.scanLine(y));
        const uchar* q = s + qint64(y) * w * bpp;
        for(int x = 0; x < w; ++x, q += bpp){
            switch(fmt){
            case 0: case 30: d[x] = qRgba(q[0], q[1], q[2], q[3]); break;
            case 20: case 31: d[x] = qRgb(q[2], q[1], q[0]); break;
            case 21: case 32: d[x] = qRgba(q[2], q[1], q[0], q[3]); break;
            case 1: { const quint32 v = le16(q); d[x] = qRgb(x5(v >> 11), x6(v >> 5 & 63), x5(v & 31)); } break;
            case 2: { const quint32 v = le16(q); d[x] = qRgba(x5(v >> 10 & 31), x5(v >> 5 & 31), x5(v & 31), (v >> 15) ? 255 : 0); } break;
            case 3: { const quint32 v = le16(q); d[x] = qRgba(int(v >> 8 & 15) * 17, int(v >> 4 & 15) * 17, int(v & 15) * 17, int(v >> 12) * 17); } break;
            case 12: d[x] = qRgba(0, 0, 0, q[0]); break;
            }
        }
    }
    return img;
}

// ---------------------------------------------------------------------------------------------------------------
// GameCube / Wii TPL

QRgb gcColour(int fmt, quint32 v){
    switch(fmt){
    case 0: return qRgba(int(v & 255), int(v & 255), int(v & 255), int(v >> 8));            // IA8: alpha, then intensity
    case 1: return qRgb(x5(v >> 11), x6(v >> 5 & 63), x5(v & 31));                        // RGB565
    default:                                                                                // RGB5A3
        if(v & 0x8000) return qRgb(x5(v >> 10 & 31), x5(v >> 5 & 31), x5(v & 31));
        return qRgba(int(v >> 8 & 15) * 17, int(v >> 4 & 15) * 17, int(v & 15) * 17, x3(v >> 12 & 7));
    }
}

QImage tplImage(const uchar* p, qint64 n, quint32 imgOff, quint32 palOff){
    if(qint64(imgOff) + 36 > n) return QImage();
    const uchar* ih = p + imgOff;
    const int h = int(be16(ih)), w = int(be16(ih + 2)); const quint32 fmt = be32(ih + 4), dataOff = be32(ih + 8);
    if(!sizeOk(w, h) || dataOff >= quint64(n)) return QImage();
    static const int tw[15] = {8, 8, 8, 4, 4, 4, 4, 0, 8, 8, 4, 0, 0, 0, 8}, th[15] = {8, 4, 4, 4, 4, 4, 4, 0, 8, 4, 4, 0, 0, 0, 8};
    static const int bits[15] = {4, 8, 8, 16, 16, 16, 32, 0, 4, 8, 16, 0, 0, 0, 4};
    if(fmt > 14 || !tw[fmt]) return QImage();
    const int bw = tw[fmt], bh = th[fmt], cols = (w + bw - 1) / bw, rows = (h + bh - 1) / bh;
    const qint64 tileBytes = qint64(bw) * bh * bits[fmt] / 8, need = tileBytes * cols * rows;
    if(qint64(dataOff) + need > n) return QImage();
    QVector<QRgb> pal;
    if(fmt == 8 || fmt == 9 || fmt == 10){
        if(!palOff || qint64(palOff) + 12 > n) return QImage();
        const int count = int(be16(p + palOff)); const quint32 pf = be32(p + palOff + 4), po = be32(p + palOff + 8);
        if(pf > 2 || qint64(po) + qint64(count) * 2 > n) return QImage();
        for(int i = 0; i < count; ++i) pal << gcColour(int(pf), be16(p + po + 2 * i));
    }
    auto index = [&](int i){ return i < pal.size() ? pal[i] : qRgba(0, 0, 0, 0); };
    QImage img(w, h, QImage::Format_ARGB32);
    if(img.isNull()) return img;
    const uchar* s = p + dataOff;
    QRgb px[64];
    for(int ty = 0; ty < rows; ++ty) for(int tx = 0; tx < cols; ++tx, s += tileBytes){
        const int k = bw * bh;
        switch(fmt){
        case 0: for(int i = 0; i < k; ++i){ const int v = (s[i / 2] >> ((i & 1) ? 0 : 4) & 15) * 17; px[i] = qRgb(v, v, v); } break;
        case 1: for(int i = 0; i < k; ++i) px[i] = qRgb(s[i], s[i], s[i]); break;
        case 2: for(int i = 0; i < k; ++i){ const int v = (s[i] & 15) * 17; px[i] = qRgba(v, v, v, (s[i] >> 4) * 17); } break;
        case 3: for(int i = 0; i < k; ++i) px[i] = gcColour(0, be16(s + 2 * i)); break;
        case 4: for(int i = 0; i < k; ++i) px[i] = gcColour(1, be16(s + 2 * i)); break;
        case 5: for(int i = 0; i < k; ++i) px[i] = gcColour(2, be16(s + 2 * i)); break;
        case 6: for(int i = 0; i < k; ++i) px[i] = qRgba(s[2 * i + 1], s[32 + 2 * i], s[32 + 2 * i + 1], s[2 * i]); break;
        case 8: for(int i = 0; i < k; ++i) px[i] = index(s[i / 2] >> ((i & 1) ? 0 : 4) & 15); break;
        case 9: for(int i = 0; i < k; ++i) px[i] = index(s[i]); break;
        case 10: for(int i = 0; i < k; ++i) px[i] = index(int(be16(s + 2 * i) & 0x3fff)); break;
        case 14:                                                         // CMPR: four DXT1-like 4×4 blocks, big-endian
            for(int b = 0; b < 4; ++b){
                const uchar* c = s + 8 * b;
                const quint32 c0 = be16(c), c1 = be16(c + 2);
                const int r0 = x5(c0 >> 11), g0 = x6(c0 >> 5 & 63), b0 = x5(c0 & 31), r1 = x5(c1 >> 11), g1 = x6(c1 >> 5 & 63), b1 = x5(c1 & 31);
                QRgb col[4] = { qRgb(r0, g0, b0), qRgb(r1, g1, b1), 0, 0 };
                if(c0 > c1){ col[2] = qRgb((r0 * 5 + r1 * 3) >> 3, (g0 * 5 + g1 * 3) >> 3, (b0 * 5 + b1 * 3) >> 3);
                             col[3] = qRgb((r0 * 3 + r1 * 5) >> 3, (g0 * 3 + g1 * 5) >> 3, (b0 * 3 + b1 * 5) >> 3); }
                else { col[2] = qRgb((r0 + r1) / 2, (g0 + g1) / 2, (b0 + b1) / 2); col[3] = qRgba(0, 0, 0, 0); }
                for(int y = 0; y < 4; ++y) for(int x = 0; x < 4; ++x) px[(4 * (b >> 1) + y) * 8 + 4 * (b & 1) + x] = col[c[4 + y] >> (6 - 2 * x) & 3];
            }
            break;
        }
        for(int y = 0; y < bh; ++y){
            const int yy = ty * bh + y; if(yy >= h) break;
            QRgb* d = reinterpret_cast<QRgb*>(img.scanLine(yy));
            for(int x = 0; x < bw; ++x){ const int xx = tx * bw + x; if(xx < w) d[xx] = px[y * bw + x]; }
        }
    }
    return img;
}

// ---------------------------------------------------------------------------------------------------------------
// PlayStation 2 TIM2

QRgb ps2Colour(int type, const uchar* q){
    auto a8 = [](int a){ return qMin(255, a * 255 / 128); };            // the GS's alpha: 0x80 is opaque
    switch(type){
    case 1: { const quint32 v = le16(q); return qRgba(x5(v & 31), x5(v >> 5 & 31), x5(v >> 10 & 31), (v & 0x8000) ? 255 : 0); }
    case 2: return qRgb(q[0], q[1], q[2]);
    default: return qRgba(q[0], q[1], q[2], a8(q[3]));
    }
}

QImage tim2Picture(const uchar* q, qint64 avail){
    if(avail < 48) return QImage();
    const quint32 clutSize = le32(q + 4), imageSize = le32(q + 8), headerSize = le16(q + 12), clutColours = le16(q + 14);
    const int clutType = q[18], imageType = q[19], w = int(le16(q + 20)), h = int(le16(q + 22));
    if(!sizeOk(w, h) || imageType < 1 || imageType > 5) return QImage();
    if(qint64(headerSize) + imageSize + clutSize > avail) return QImage();
    static const int bitsOf[6] = {0, 16, 24, 32, 4, 8};
    const int bpp = bitsOf[imageType];
    const qint64 rowBytes = (qint64(w) * bpp + 7) / 8;
    if(rowBytes * h > imageSize) return QImage();
    const uchar* s = q + headerSize;
    QVector<QRgb> pal;
    if(imageType >= 4){
        const int ct = clutType & 0x3f, cb = ct == 1 ? 2 : ct == 2 ? 3 : 4;
        if(ct < 1 || ct > 3) return QImage();
        const int count = int(qMin<quint32>(clutColours, clutSize / cb));
        const uchar* c = s + imageSize;
        for(int i = 0; i < count; ++i) pal << ps2Colour(ct, c + i * cb);
        if(imageType == 5 ? !(clutType & 0x80) : (clutType & 0x40))      // CSM1 (and 4-bit "compound" palettes): entries 8–15 and 16–23 of every 32 swap places
            for(int base = 0; base + 32 <= pal.size(); base += 32) for(int i = 8; i < 16; ++i) std::swap(pal[base + i], pal[base + i + 8]);
    }
    QImage img(w, h, QImage::Format_ARGB32);
    if(img.isNull()) return img;
    for(int y = 0; y < h; ++y){
        QRgb* d = reinterpret_cast<QRgb*>(img.scanLine(y));
        const uchar* r = s + rowBytes * y;
        for(int x = 0; x < w; ++x){
            switch(imageType){
            case 1: d[x] = ps2Colour(1, r + 2 * x); break;
            case 2: d[x] = ps2Colour(2, r + 3 * x); break;
            case 3: d[x] = ps2Colour(3, r + 4 * x); break;
            case 4: { const int i = r[x / 2] >> ((x & 1) ? 4 : 0) & 15; d[x] = i < pal.size() ? pal[i] : 0; } break;
            case 5: d[x] = r[x] < pal.size() ? pal[r[x]] : 0; break;
            }
        }
    }
    return img;
}

// ---------------------------------------------------------------------------------------------------------------
// Doom

// Doom's palette 0 (Freedoom's, under the BSD licence), for lumps read on their own.
#include "doompal.inc"

// A picture ("patch") in Doom's column format; null if the lump isn't one.
QImage doomPatch(const uchar* p, qint64 n, const uchar* pal){
    if(n < 12) return QImage();
    const int w = qint16(le16(p)), h = qint16(le16(p + 2));
    if(w < 1 || h < 1 || w > 4096 || h > 4096 || 8 + qint64(w) * 4 > n) return QImage();
    QImage img(w, h, QImage::Format_ARGB32);
    if(img.isNull()) return img;
    img.fill(0);
    for(int x = 0; x < w; ++x){
        qint64 o = le32(p + 8 + 4 * x);
        if(o < 8 + qint64(w) * 4 || o >= n) return QImage();
        int top = -1;
        for(int posts = 0;; ++posts){
            if(o >= n || posts > 1024) return QImage();
            const int delta = p[o]; if(delta == 0xff) break;
            if(o + 3 > n) return QImage();
            top = delta <= top ? top + delta : delta;                    // tall patches: a delta no bigger than the last one adds to it
            const int len = p[o + 1];
            if(o + 4 + len > n) return QImage();
            for(int i = 0; i < len; ++i){ const int y = top + i; if(y < h){ const uchar* c = pal + 3 * p[o + 3 + i]; img.setPixel(x, y, qRgb(c[0], c[1], c[2])); } }
            o += 4 + len;
        }
    }
    return img;
}

QImage doomFlat(const uchar* p, int w, int h, const uchar* pal){
    QImage img(w, h, QImage::Format_ARGB32);
    for(int y = 0; y < h; ++y){ QRgb* d = reinterpret_cast<QRgb*>(img.scanLine(y)); for(int x = 0; x < w; ++x){ const uchar* c = pal + 3 * p[y * w + x]; d[x] = qRgb(c[0], c[1], c[2]); } }
    return img;
}

// ---------------------------------------------------------------------------------------------------------------
// RenderWare

QImage rwNative(const uchar* s, qint64 n, QString* name, QString* note){
    if(n < 88) return QImage();
    const quint32 platform = le32(s);
    if(platform != 8 && platform != 9){
        if(note) *note = platform == 0x00325350 ? QStringLiteral("PlayStation 2 textures") : platform == 5 ? QStringLiteral("Xbox textures") : QStringLiteral("textures for a platform XarQ doesn't read");
        return QImage();
    }
    *name = latin(s + 8, 32);
    const quint32 raster = le32(s + 72), d3d = le32(s + 76);
    const int w = int(le16(s + 80)), h = int(le16(s + 82)), depth = s[84], flags = s[87];
    if(!sizeOk(w, h)) return QImage();
    qint64 at = 88;
    QVector<QRgb> pal;
    const int palCount = (raster & 0x2000) ? 256 : (raster & 0x4000) ? 32 : 0;
    if(palCount){
        if(at + palCount * 4 > n) return QImage();
        for(int i = 0; i < palCount; ++i) pal << qRgba(s[at + 4 * i], s[at + 4 * i + 1], s[at + 4 * i + 2], s[at + 4 * i + 3]);
        at += palCount * 4;
    }
    if(at + 4 > n) return QImage();
    const quint32 size = le32(s + at); at += 4;
    if(qint64(size) > n - at) return QImage();
    const uchar* d = s + at;
    // Block compression: D3D8 says which DXT in its last header byte, D3D9 names the four-character code.
    int dxt = 0;
    if(platform == 8) dxt = flags;
    else if(flags & 8){ if(d3d == 0x31545844) dxt = 1; else if(d3d == 0x33545844) dxt = 3; else if(d3d == 0x35545844) dxt = 5; else if(d3d == 0x32545844) dxt = 2; else if(d3d == 0x34545844) dxt = 4; }
    if(dxt){
        const F f = dxt == 1 ? F::BC1A : dxt <= 3 ? F::BC2 : F::BC3;
        return gputex::decode(f, d, size, w, h);
    }
    if(palCount){
        const bool packed = qint64(size) < qint64(w) * h;
        if((packed ? (qint64(w) * h + 1) / 2 : qint64(w) * h) > size) return QImage();
        QImage img(w, h, QImage::Format_ARGB32);
        for(int y = 0; y < h; ++y){ QRgb* o = reinterpret_cast<QRgb*>(img.scanLine(y));
            for(int x = 0; x < w; ++x){ const qint64 i = qint64(y) * w + x; const int k = packed ? (d[i / 2] >> ((i & 1) ? 4 : 0) & 15) : d[i]; o[x] = k < pal.size() ? pal[k] : 0; } }
        return img;
    }
    int kind = int(raster & 0xf00) >> 8;                               // RenderWare's own raster format
    if(platform == 9) switch(d3d){ case 21: kind = 5; break; case 22: kind = 6; break; case 23: kind = 2; break; case 24: kind = 10; break; case 25: kind = 1; break;
                                    case 26: kind = 3; break; case 50: kind = 4; break; case 20: kind = 20; break; default: break; }
    const int bpp = kind == 20 ? 3 : kind == 5 || kind == 6 ? 4 : kind == 4 ? (depth == 16 ? 2 : 1) : 2;
    if(qint64(w) * h * bpp > size) return QImage();
    QImage img(w, h, QImage::Format_ARGB32);
    for(int y = 0; y < h; ++y){
        QRgb* o = reinterpret_cast<QRgb*>(img.scanLine(y));
        const uchar* q = d + qint64(y) * w * bpp;
        for(int x = 0; x < w; ++x, q += bpp){
            const quint32 v = bpp == 2 ? le16(q) : 0;
            switch(kind){
            case 5: o[x] = qRgba(q[2], q[1], q[0], q[3]); break;
            case 6: case 20: o[x] = qRgb(q[2], q[1], q[0]); break;
            case 1: o[x] = qRgba(x5(v >> 10 & 31), x5(v >> 5 & 31), x5(v & 31), (v & 0x8000) ? 255 : 0); break;
            case 10: o[x] = qRgb(x5(v >> 10 & 31), x5(v >> 5 & 31), x5(v & 31)); break;
            case 2: o[x] = qRgb(x5(v >> 11), x6(v >> 5 & 63), x5(v & 31)); break;
            case 3: o[x] = qRgba(int(v >> 8 & 15) * 17, int(v >> 4 & 15) * 17, int(v & 15) * 17, int(v >> 12) * 17); break;
            case 4: o[x] = bpp == 2 ? qRgba(q[0], q[0], q[0], q[1]) : qRgb(q[0], q[0], q[0]); break;
            default: return QImage();
            }
        }
    }
    return img;
}

} // namespace

// ---------------------------------------------------------------------------------------------------------------

QImage decodeGodotTexture(const uchar* p, qint64 n, QString* note){
    if(n >= 4 && !std::memcmp(p, "GST2", 4)) return decodeGodot4(p, n, note);
    if(n >= 4 && !std::memcmp(p, "GDST", 4)) return decodeGodot3(p, n, note);
    return QImage();
}

QImage decodeXnb(const uchar* p, qint64 n, QString* note){
    if(n < 10 || std::memcmp(p, "XNB", 3)) return QImage();
    const int version = p[4], flags = p[5];
    if(version < 4 || version > 5){ if(note) *note = QStringLiteral("an XNB version XarQ doesn't know"); return QImage(); }
    const qint64 fileSize = qMin<qint64>(le32(p + 6), n);
    QByteArray body; const uchar* b = p + 10; qint64 bn = fileSize - 10;
    if(flags & 0xc0){
        if(n < 14) return QImage();
        const qint64 full = le32(p + 10);
        if(full < 1 || full > (qint64(1) << 30)) return QImage();
        body = (flags & 0x80) ? unLzx(p + 14, fileSize - 14, full) : unLz4(p + 14, fileSize - 14, full);
        if(body.isEmpty()){ if(note) *note = QStringLiteral("compressed data XarQ couldn't unpack"); return QImage(); }
        b = reinterpret_cast<const uchar*>(body.constData()); bn = body.size();
    }
    Reader r{b, bn};
    const quint32 readers = r.v7();
    if(r.bad || readers > 1024) return QImage();
    QStringList names;
    for(quint32 i = 0; i < readers && !r.bad; ++i){ names << r.str(); r.u32(); }
    r.v7();                                                             // shared resources
    const quint32 type = r.v7();
    if(r.bad || type < 1 || type > quint32(names.size())) return QImage();
    if(names[int(type - 1)].contains(QLatin1String("SpriteFontReader"))){  // a font starts with its glyph sheet
        const quint32 t = r.v7();
        if(r.bad || t < 1 || t > quint32(names.size()) || !names[int(t - 1)].contains(QLatin1String("Texture2DReader"))) return QImage();
    } else if(!names[int(type - 1)].contains(QLatin1String("Texture2DReader"))){
        if(note) *note = QStringLiteral("XNA content other than a picture");
        return QImage();
    }
    const int fmt = int(r.u32()), w = int(r.u32()), h = int(r.u32()); r.u32();
    const quint32 size = r.u32();
    if(r.bad || !sizeOk(w, h) || !r.need(size)) return QImage();
    const uchar* px = b + r.i;
    QByteArray swapped;
    if(p[3] == 'x'){                                                    // Xbox 360: Color is a big-endian word, the rest 16-bit big-endian
        swapped = QByteArray(reinterpret_cast<const char*>(px), int(size));
        char* d = swapped.data();
        if(fmt == 0) for(quint32 i = 0; i + 4 <= size; i += 4){ std::swap(d[i], d[i + 3]); std::swap(d[i + 1], d[i + 2]); }
        else for(quint32 i = 0; i + 2 <= size; i += 2) std::swap(d[i], d[i + 1]);
        px = reinterpret_cast<const uchar*>(swapped.constData());
    }
    QImage img = xnaPixels(fmt, version, px, size, w, h);
    if(img.isNull() && note) *note = QStringLiteral("XNA surface format %1, which XarQ doesn't read").arg(fmt);
    return img;
}

QVector<NamedImage> decodeTpl(const uchar* p, qint64 n){
    QVector<NamedImage> out;
    if(n < 12 || be32(p) != 0x0020AF30u) return out;
    const quint32 count = be32(p + 4), table = be32(p + 8);
    for(quint32 i = 0; i < count && i < 4096; ++i){
        if(qint64(table) + 8 * (i + 1) > n) break;
        QImage img = tplImage(p, n, be32(p + table + 8 * i), be32(p + table + 8 * i + 4));
        if(!img.isNull()) out.push_back({QStringLiteral("Image %1").arg(i + 1), img});
    }
    return out;
}

QVector<NamedImage> decodeTim2(const uchar* p, qint64 n){
    QVector<NamedImage> out;
    if(n < 16 || std::memcmp(p, "TIM2", 4)) return out;
    const int count = int(le16(p + 6));
    qint64 at = p[5] == 1 ? 128 : 16;                                   // format 1 pads the file header to 128 bytes
    for(int i = 0; i < count && at + 48 <= n; ++i){
        const quint32 total = le32(p + at);
        QImage img = tim2Picture(p + at, n - at);                       // some writers leave the header out of the total
        if(!img.isNull()) out.push_back({QStringLiteral("Picture %1").arg(i + 1), img});
        if(total < 48) break;
        at += total;
    }
    return out;
}

QVector<NamedImage> decodeWad(const uchar* p, qint64 n){
    QVector<NamedImage> out;
    if(n < 12 || (std::memcmp(p, "IWAD", 4) && std::memcmp(p, "PWAD", 4))) return out;
    const qint64 count = qint32(le32(p + 4)), dir = qint32(le32(p + 8));
    if(count < 0 || dir < 12 || dir + count * 16 > n) return out;
    struct Lump { QString name; qint64 at, size; };
    QVector<Lump> lumps;
    for(qint64 i = 0; i < count; ++i){
        const uchar* e = p + dir + 16 * i;
        const qint64 at = le32(e), size = le32(e + 4);
        lumps.push_back({latin(e + 8, 8).toUpper(), at, (at <= n && size <= n - at) ? size : -1});
    }
    const uchar* pal = kDoomPalette;
    for(const Lump& l : lumps) if(l.name == QLatin1String("PLAYPAL") && l.size >= 768){ pal = p + l.at; break; }
    // Pictures are found by shape; flats (64×64 bytes, no header) only between their markers; maps, sounds and the
    // like are skipped by name.
    static const char* const skip[] = {"PLAYPAL", "COLORMAP", "ENDOOM", "PNAMES", "TEXTURE1", "TEXTURE2", "GENMIDI", "DMXGUS", "DEMO1", "DEMO2", "DEMO3", "DEMO4",
                                       "THINGS", "LINEDEFS", "SIDEDEFS", "VERTEXES", "SEGS", "SSECTORS", "NODES", "SECTORS", "REJECT", "BLOCKMAP", "BEHAVIOR", "SCRIPTS"};
    bool flats = false;
    for(const Lump& l : lumps){
        if(out.size() >= 8192) break;
        if(l.name.endsWith(QLatin1String("F_START"))){ flats = true; continue; }
        if(l.name.endsWith(QLatin1String("F_END"))){ flats = false; continue; }
        if(l.size <= 0) continue;
        bool skipped = false; for(const char* s : skip) if(l.name == QLatin1String(s)){ skipped = true; break; }
        if(skipped || l.name.startsWith(QLatin1String("DS")) || l.name.startsWith(QLatin1String("DP")) || l.name.startsWith(QLatin1String("D_"))) continue;
        const uchar* d = p + l.at;
        QImage img;
        if(l.size >= 8 && !std::memcmp(d, "\x89PNG", 4)) img = QImage::fromData(d, int(l.size)).convertToFormat(QImage::Format_ARGB32);
        else if(flats && (l.size == 4096 || l.size == 4160)) img = doomFlat(d, 64, 64, pal);
        else if(!flats) img = doomPatch(d, l.size, pal);
        if(!img.isNull()) out.push_back({l.name, img});
    }
    return out;
}

QImage decodeDoomLump(const uchar* p, qint64 n, const uchar* palette){
    const uchar* pal = palette ? palette : kDoomPalette;
    if(n == 4096) return doomFlat(p, 64, 64, pal);
    if(n == 64000) return doomFlat(p, 320, 200, pal);                   // a full-screen raw picture
    return doomPatch(p, n, pal);
}

QVector<NamedImage> decodeTxd(const uchar* p, qint64 n, QString* note){
    QVector<NamedImage> out;
    if(n < 24 || le32(p) != 0x16) return out;
    const qint64 end = qMin<qint64>(n, 12 + qint64(le32(p + 4)));
    for(qint64 at = 12; at + 12 <= end;){
        const quint32 type = le32(p + at); const qint64 size = le32(p + at + 4);
        if(size > end - at - 12) break;
        if(type == 0x15 && size >= 12 && le32(p + at + 12) == 1){             // a native texture, its struct first
            const qint64 ss = le32(p + at + 16);
            if(ss <= size - 12){
                QString name;
                QImage img = rwNative(p + at + 24, ss, &name, note);
                if(!img.isNull()) out.push_back({name.isEmpty() ? QStringLiteral("Texture %1").arg(out.size() + 1) : name, img});
            }
        }
        at += 12 + size;
    }
    return out;
}

QVector<NamedImage> decodeGameTextures(const uchar* p, qint64 n, const QString& ext, QString* note){
    const QString e = ext.toLower();
    auto one = [](const QImage& img, const QString& name){ return img.isNull() ? QVector<NamedImage>() : QVector<NamedImage>{{name, img}}; };
    if(n >= 4 && (!std::memcmp(p, "GST2", 4) || !std::memcmp(p, "GDST", 4))) return one(decodeGodotTexture(p, n, note), QStringLiteral("Texture"));
    if(n >= 3 && !std::memcmp(p, "XNB", 3)) return one(decodeXnb(p, n, note), QStringLiteral("Texture"));
    if(n >= 4 && be32(p) == 0x0020AF30u) return decodeTpl(p, n);
    if(n >= 4 && !std::memcmp(p, "TIM2", 4)) return decodeTim2(p, n);
    if(n >= 4 && (!std::memcmp(p, "IWAD", 4) || !std::memcmp(p, "PWAD", 4))) return decodeWad(p, n);
    if(n >= 4 && le32(p) == 0x16 && (e == QLatin1String("txd") || (n >= 16 && le32(p + 12) == 1))) return decodeTxd(p, n, note);
    if(e == QLatin1String("lmp")) return one(decodeDoomLump(p, n), QStringLiteral("Picture"));
    return {};
}

} // namespace textures
} // namespace xara
