// Data files as pictures: NumPy arrays (.npy, and the .npz ZIPs of them), SRTM elevation tiles (.hgt) as shaded
// relief, and STL meshes drawn in three-quarter view.
#include "dataprev.h"
#include <QRegularExpression>
#include <QStringList>
#include <zlib.h>
#include <algorithm>
#include <cmath>
#include <cstring>
#include <vector>

namespace xara {
namespace dataprev {
namespace {

quint32 le16(const uchar* p){ return quint32(p[0]) | quint32(p[1]) << 8; }
quint32 le32(const uchar* p){ return quint32(p[0]) | quint32(p[1]) << 8 | quint32(p[2]) << 16 | quint32(p[3]) << 24; }
quint64 le64(const uchar* p){ return quint64(le32(p)) | quint64(le32(p + 4)) << 32; }

bool sizeOk(qint64 w, qint64 h){ return w >= 1 && h >= 1 && w <= 16384 && h <= 16384 && w * h <= (qint64(1) << 26); }

// ---------------------------------------------------------------------------------------------------------------
// NumPy

float halfF(quint32 h){
    const int e = (h >> 10) & 31, m = h & 1023; const float s = (h & 0x8000) ? -1.0f : 1.0f;
    if(e == 0) return s * std::ldexp(float(m), -24);
    if(e == 31) return m ? NAN : s * INFINITY;
    return s * std::ldexp(float(m | 1024), e - 25);
}

struct Dtype { char kind = 0; int size = 0; bool big = false; };

// One element as a double.
double element(const uchar* q, const Dtype& t){
    uchar b[8];
    if(t.big && t.size > 1){ for(int i = 0; i < t.size; ++i) b[i] = q[t.size - 1 - i]; q = b; }
    switch(t.kind){
    case 'b': return q[0] ? 1 : 0;
    case 'u': switch(t.size){ case 1: return q[0]; case 2: return le16(q); case 4: return le32(q); default: return double(le64(q)); }
    case 'i': switch(t.size){ case 1: return qint8(q[0]); case 2: return qint16(le16(q)); case 4: return qint32(le32(q)); default: return double(qint64(le64(q))); }
    default:
        switch(t.size){
        case 2: return halfF(le16(q));
        case 4: { const quint32 v = le32(q); float f; std::memcpy(&f, &v, 4); return f; }
        default: { const quint64 v = le64(q); double d; std::memcpy(&d, &v, 8); return d; }
        }
    }
}

QImage arrayImage(const uchar* p, qint64 n, QString* note){
    auto fail = [&](const QString& why){ if(note) *note = why; return QImage(); };
    if(n < 10 || std::memcmp(p, "\x93NUMPY", 6)) return QImage();
    const int major = p[6];
    const qint64 hlen = major == 1 ? le16(p + 8) : n >= 12 ? qint64(le32(p + 8)) : -1;
    const qint64 start = (major == 1 ? 10 : 12) + hlen;
    if(major < 1 || major > 3 || hlen < 0 || start > n) return QImage();
    const QString h = QString::fromLatin1(reinterpret_cast<const char*>(p + (major == 1 ? 10 : 12)), int(hlen));

    const QRegularExpressionMatch d = QRegularExpression(QStringLiteral("'descr'\\s*:\\s*'([<>|=])([biuf])(\\d+)'")).match(h);
    if(!d.hasMatch()) return fail(QStringLiteral("an array of a kind XarQ doesn't draw"));
    Dtype t; t.kind = d.captured(2).at(0).toLatin1(); t.size = d.captured(3).toInt(); t.big = d.captured(1) == QLatin1String(">");
    const bool sizeFits = t.kind == 'f' ? (t.size == 2 || t.size == 4 || t.size == 8) : t.kind == 'b' ? t.size == 1 : (t.size == 1 || t.size == 2 || t.size == 4 || t.size == 8);
    if(!sizeFits) return fail(QStringLiteral("an array of a kind XarQ doesn't draw"));
    const bool fortran = h.contains(QRegularExpression(QStringLiteral("'fortran_order'\\s*:\\s*True")));
    const QRegularExpressionMatch s = QRegularExpression(QStringLiteral("'shape'\\s*:\\s*\\(([^)]*)\\)")).match(h);
    if(!s.hasMatch()) return QImage();
    QVector<qint64> shape;
    for(const QString& part : s.captured(1).split(QLatin1Char(','), Qt::SkipEmptyParts)){
        bool ok = false; const qint64 v = part.trimmed().toLongLong(&ok);
        if(!ok || v < 0 || v > (qint64(1) << 40)) return QImage();
        shape << v;
    }
    qint64 count = 1;
    for(qint64 v : shape){ if(v == 0) return fail(QStringLiteral("an empty array")); count *= v; if(count > (qint64(1) << 40)) return QImage(); }
    if(shape.size() < 2) return fail(QStringLiteral("an array with fewer than two dimensions"));
    if(shape.size() > 4) return fail(QStringLiteral("an array with more than four dimensions"));
    if(start + count * t.size > n) return QImage();

    // Strides in elements, whichever order the array is stored in.
    QVector<qint64> stride(shape.size());
    qint64 k = 1;
    if(fortran) for(int i = 0; i < shape.size(); ++i){ stride[i] = k; k *= shape[i]; }
    else for(int i = int(shape.size()) - 1; i >= 0; --i){ stride[i] = k; k *= shape[i]; }

    // Which axes are rows, columns and channels; any axis in front picks its first entry.
    int ay, ax, ac = -1;
    const int nd = int(shape.size());
    const qint64 last = shape[nd - 1];
    if(nd == 2){ ay = 0; ax = 1; }
    else if(last >= 1 && last <= 4){ ac = nd - 1; ay = nd - 3; ax = nd - 2; }
    else if(shape[nd - 3] >= 1 && shape[nd - 3] <= 4){ ac = nd - 3; ay = nd - 2; ax = nd - 1; }
    else { ay = nd - 2; ax = nd - 1; }                                      // a stack of grey pictures
    const qint64 H = shape[ay], W = shape[ax];
    const int C = ac < 0 ? 1 : int(shape[ac]);
    if(!sizeOk(W, H)) return fail(QStringLiteral("an array too big to draw"));

    const uchar* base = p + start;
    auto at = [&](qint64 y, qint64 x, int c){ return element(base + (y * stride[ay] + x * stride[ax] + (ac < 0 ? 0 : c * stride[ac])) * t.size, t); };

    // How values map to 0–255: one scale for every channel.
    double lo = INFINITY, hi = -INFINITY;
    for(qint64 y = 0; y < H; ++y) for(qint64 x = 0; x < W; ++x) for(int c = 0; c < C; ++c){
        const double v = at(y, x, c); if(std::isfinite(v)){ lo = std::min(lo, v); hi = std::max(hi, v); }
    }
    double off = 0, mul = 1;
    if(t.kind == 'b') mul = 255;
    else if(t.kind == 'u' && t.size == 1) mul = 1;
    else if(!(lo <= hi)) mul = 0;                                           // nothing finite
    else if(t.kind == 'f' && lo >= 0 && hi <= 1) mul = 255;
    else if(t.kind != 'f' && lo >= 0 && hi <= 255) mul = 1;
    else { off = lo; mul = hi > lo ? 255 / (hi - lo) : 0; }
    auto v8 = [&](double v){ const double r = (v - off) * mul; return r <= 0 ? 0 : r >= 255 ? 255 : int(r + 0.5); };

    QImage img(int(W), int(H), QImage::Format_ARGB32);
    if(img.isNull()) return img;
    for(qint64 y = 0; y < H; ++y){
        QRgb* row = reinterpret_cast<QRgb*>(img.scanLine(int(y)));
        for(qint64 x = 0; x < W; ++x){
            double c[4] = {0, 0, 0, 0}; bool nan = false;
            for(int i = 0; i < C; ++i){ c[i] = at(y, x, i); if(std::isnan(c[i])) nan = true; }
            if(nan){ row[x] = 0; continue; }
            switch(C){
            case 1: { const int g = v8(c[0]); row[x] = qRgb(g, g, g); } break;
            case 2: { const int g = v8(c[0]); row[x] = qRgba(g, g, g, v8(c[1])); } break;
            case 3: row[x] = qRgb(v8(c[0]), v8(c[1]), v8(c[2])); break;
            default: row[x] = qRgba(v8(c[0]), v8(c[1]), v8(c[2]), v8(c[3])); break;
            }
        }
    }
    return img;
}

// The entries of a ZIP (stored or deflated, ZIP64 sizes included), in the order the archive lists them.
QVector<QPair<QString, QByteArray>> unzip(const uchar* p, qint64 n){
    QVector<QPair<QString, QByteArray>> out;
    qint64 e = -1;
    for(qint64 i = n - 22; i >= 0 && i >= n - 22 - 65535; --i) if(le32(p + i) == 0x06054b50u){ e = i; break; }
    if(e < 0) return out;
    qint64 pos = le32(p + e + 16); const int count = int(le16(p + e + 10));
    qint64 total = 0;
    for(int k = 0; k < count && pos >= 0 && pos + 46 <= n && le32(p + pos) == 0x02014b50u; ++k){
        const int method = int(le16(p + pos + 10)), nameLen = int(le16(p + pos + 28)), extraLen = int(le16(p + pos + 30)), cmtLen = int(le16(p + pos + 32));
        qint64 comp = le32(p + pos + 20), full = le32(p + pos + 24), local = le32(p + pos + 42);
        if(pos + 46 + nameLen + extraLen > n) break;
        const QString name = QString::fromUtf8(reinterpret_cast<const char*>(p + pos + 46), nameLen);
        for(qint64 x = pos + 46 + nameLen, end = x + extraLen; x + 4 <= end;){   // ZIP64: the 64-bit sizes that are 0xffffffff here
            const int id = int(le16(p + x)), len = int(le16(p + x + 2)); qint64 f = x + 4;
            if(id == 1){
                if(full == 0xffffffffLL && f + 8 <= x + 4 + len){ full = qint64(le64(p + f)); f += 8; }
                if(comp == 0xffffffffLL && f + 8 <= x + 4 + len){ comp = qint64(le64(p + f)); f += 8; }
                if(local == 0xffffffffLL && f + 8 <= x + 4 + len){ local = qint64(le64(p + f)); }
            }
            x += 4 + len;
        }
        pos += 46 + nameLen + extraLen + cmtLen;
        if(local < 0 || local + 30 > n || le32(p + local) != 0x04034b50u) continue;
        const qint64 data = local + 30 + le16(p + local + 26) + le16(p + local + 28);
        if(comp < 0 || full < 0 || data + comp > n || full > (qint64(1) << 30) || total + full > (qint64(1) << 31)) continue;
        QByteArray bytes;
        if(method == 0) bytes = QByteArray(reinterpret_cast<const char*>(p + data), int(comp));
        else if(method == 8){
            bytes.resize(int(full));
            z_stream z; std::memset(&z, 0, sizeof z);
            if(inflateInit2(&z, -15) != Z_OK) continue;
            z.next_in = const_cast<Bytef*>(p + data); z.avail_in = uInt(qMin<qint64>(comp, 0x7fffffff));
            z.next_out = reinterpret_cast<Bytef*>(bytes.data()); z.avail_out = uInt(full);
            const int r = inflate(&z, Z_FINISH); inflateEnd(&z);
            if(r != Z_STREAM_END) continue;
        } else continue;
        total += bytes.size();
        out.push_back({name, bytes});
    }
    return out;
}

// ---------------------------------------------------------------------------------------------------------------
// SRTM

int hgtSide(qint64 n){
    if(n < 8 || n % 2) return 0;
    const qint64 s = qint64(std::llround(std::sqrt(double(n / 2))));
    return s >= 2 && s <= 8192 && s * s * 2 == n ? int(s) : 0;           // up to SRTM1's 3601, and finer tiles that fit
}

// ---------------------------------------------------------------------------------------------------------------
// STL

struct Tri { float v[3][3]; };
const qint64 kMaxTriangles = 10000000;                                    // about a gigabyte drawn; bigger meshes are cut short

std::vector<Tri> stlTriangles(const uchar* p, qint64 n){
    std::vector<Tri> out;
    if(n >= 84){
        const qint64 count = le32(p + 80);
        if(84 + count * 50 == n){
            const qint64 take = qMin<qint64>(count, kMaxTriangles);
            out.reserve(size_t(take));
            for(qint64 i = 0; i < take; ++i){
                const uchar* q = p + 84 + i * 50 + 12;
                Tri t;
                for(int k = 0; k < 9; ++k){ const quint32 v = le32(q + 4 * k); std::memcpy(&t.v[k / 3][k % 3], &v, 4); }
                out.push_back(t);
            }
            return out;
        }
    }
    // ASCII: every "vertex x y z", three to a facet.
    Tri t; int k = 0;
    const char* s = reinterpret_cast<const char*>(p); const char* e = s + n;
    while(s < e){
        const char* line = s; while(s < e && *s != '\n') ++s;
        const char* q = line; while(q < s && (*q == ' ' || *q == '\t')) ++q;
        if(s - q > 7 && !std::strncmp(q, "vertex", 6) && (q[6] == ' ' || q[6] == '\t')){
            const QList<QByteArray> parts = QByteArray(q + 7, int(s - q - 7)).simplified().split(' ');
            if(parts.size() >= 3){
                for(int i = 0; i < 3; ++i) t.v[k][i] = parts[i].toFloat();
                if(++k == 3){ out.push_back(t); k = 0; if(qint64(out.size()) >= kMaxTriangles) break; }
            }
        }
        ++s;
    }
    return out;
}

} // namespace

QImage decodeNpy(const uchar* p, qint64 n, QString* note){ return arrayImage(p, n, note); }

QVector<textures::NamedImage> decodeNpz(const uchar* p, qint64 n, QString* note){
    QVector<textures::NamedImage> out;
    QString why;
    for(const auto& entry : unzip(p, n)){
        QString w;
        const QImage img = arrayImage(reinterpret_cast<const uchar*>(entry.second.constData()), entry.second.size(), &w);
        if(img.isNull()){ if(why.isEmpty()) why = w; continue; }
        QString name = entry.first; if(name.endsWith(QLatin1String(".npy"))) name.chop(4);
        out.push_back({name, img});
    }
    if(out.isEmpty() && note) *note = why;
    return out;
}

bool looksLikeHgt(qint64 n){ return hgtSide(n) > 0; }

QImage decodeHgt(const uchar* p, qint64 n){
    const int s = hgtSide(n);
    if(!s) return QImage();
    std::vector<float> z(size_t(s) * s);
    float lo = 1e9f, hi = -1e9f;
    for(size_t i = 0; i < z.size(); ++i){
        const qint16 v = qint16(quint16(p[2 * i] << 8 | p[2 * i + 1]));
        z[i] = v == -32768 ? NAN : float(v);
        if(v != -32768 && v > 0){ lo = std::min(lo, float(v)); hi = std::max(hi, float(v)); }
    }
    if(lo > hi){ lo = 0; hi = 1; }
    // A tile is one degree square: 1201 posts are 3 arc-seconds (about 90 m) apart, 3601 are 1 (about 30 m).
    const float spacing = 108000.0f / float(s - 1);                       // metres along a side of ~108 km
    // Height bands: lowland green, through ochre and brown, to rock grey and snow.
    static const float stops[][4] = {{0.00f, 74, 128, 78}, {0.25f, 152, 172, 96}, {0.50f, 210, 186, 120}, {0.75f, 150, 112, 80}, {0.92f, 170, 166, 160}, {1.00f, 250, 250, 250}};
    auto band = [&](float h, float* rgb){
        const float u = qBound(0.0f, (h - lo) / std::max(1.0f, hi - lo), 1.0f);
        int i = 0; while(i < 4 && u > stops[i + 1][0]) ++i;
        const float f = (u - stops[i][0]) / (stops[i + 1][0] - stops[i][0]);
        for(int c = 0; c < 3; ++c) rgb[c] = stops[i][c + 1] + (stops[i + 1][c + 1] - stops[i][c + 1]) * f;
    };
    // Light from the north-west, 45° up.
    const float az = 315.0f * float(M_PI) / 180.0f, alt = 45.0f * float(M_PI) / 180.0f;
    const float lx = std::sin(az) * std::cos(alt), ly = std::cos(az) * std::cos(alt), lz = std::sin(alt);
    auto at = [&](int x, int y){ x = qBound(0, x, s - 1); y = qBound(0, y, s - 1); return z[size_t(y) * s + x]; };
    QImage img(s, s, QImage::Format_ARGB32);
    if(img.isNull()) return img;
    for(int y = 0; y < s; ++y){
        QRgb* row = reinterpret_cast<QRgb*>(img.scanLine(y));
        for(int x = 0; x < s; ++x){
            const float h = at(x, y);
            if(std::isnan(h)){ row[x] = 0; continue; }
            if(h <= 0){ row[x] = qRgb(86, 140, 190); continue; }
            auto nb = [&](int dx, int dy){ const float v = at(x + dx, y + dy); return std::isnan(v) ? h : v; };
            const float dzdx = (nb(1, 0) - nb(-1, 0)) / (2 * spacing), dzdy = (nb(0, -1) - nb(0, 1)) / (2 * spacing);   // east, north
            const float len = std::sqrt(dzdx * dzdx + dzdy * dzdy + 1);
            const float shade = qBound(0.0f, (-dzdx * lx - dzdy * ly + lz) / len, 1.0f);
            float rgb[3]; band(h, rgb);
            const float k = 0.35f + 0.65f * shade / lz * 0.8f;
            row[x] = qRgb(qBound(0, int(rgb[0] * k), 255), qBound(0, int(rgb[1] * k), 255), qBound(0, int(rgb[2] * k), 255));
        }
    }
    return img;
}

bool looksLikeStl(const uchar* p, qint64 n){
    if(n >= 84 && 84 + qint64(le32(p + 80)) * 50 == n) return true;
    if(n < 6 || std::memcmp(p, "solid", 5)) return false;
    const QByteArray head(reinterpret_cast<const char*>(p), int(qMin<qint64>(n, 4096)));
    return head.contains("facet") || head.contains("endsolid");
}

QImage renderStl(const uchar* p, qint64 n, int maxSide){
    const std::vector<Tri> tris = stlTriangles(p, n);
    if(tris.empty()) return QImage();
    // View: turned 30° about the vertical (Z) axis, and seen from 30° above, as in a three-quarter view.
    const double ra = -30 * M_PI / 180, re = 30 * M_PI / 180;
    const double ca = std::cos(ra), sa = std::sin(ra), ce = std::cos(re), se = std::sin(re);
    auto view = [&](const float* v, double* o){
        const double x = v[0] * ca - v[1] * sa, y = v[0] * sa + v[1] * ca, z = v[2];
        o[0] = x;                                                           // screen x
        o[1] = -(y * se + z * ce);                                          // screen y, downwards
        o[2] = z * se - y * ce;                                             // depth, towards the viewer
    };
    std::vector<double> pts(tris.size() * 9);
    double x0 = INFINITY, x1 = -INFINITY, y0 = INFINITY, y1 = -INFINITY;
    for(size_t i = 0; i < tris.size(); ++i) for(int k = 0; k < 3; ++k){
        double* o = &pts[i * 9 + k * 3];
        view(tris[i].v[k], o);
        if(!std::isfinite(o[0]) || !std::isfinite(o[1]) || !std::isfinite(o[2])){ o[0] = o[1] = o[2] = NAN; continue; }
        x0 = std::min(x0, o[0]); x1 = std::max(x1, o[0]); y0 = std::min(y0, o[1]); y1 = std::max(y1, o[1]);
    }
    if(!(x1 >= x0) || !(y1 >= y0)) return QImage();
    const int ss = 2;                                                      // drawn twice the size, then halved
    const double span = std::max({x1 - x0, y1 - y0, 1e-9});
    const double sc = (maxSide - 16) * ss / span;
    const int W = std::max(1, int((x1 - x0) * sc) + 16 * ss), H = std::max(1, int((y1 - y0) * sc) + 16 * ss);
    std::vector<float> depth(size_t(W) * H, -INFINITY);
    QImage big(W, H, QImage::Format_ARGB32_Premultiplied);
    if(big.isNull()) return QImage();
    big.fill(0);
    // Light over the viewer's left shoulder.
    double L[3] = {-0.4, -0.6, 0.7}; { const double l = std::sqrt(L[0] * L[0] + L[1] * L[1] + L[2] * L[2]); for(double& c : L) c /= l; }
    for(size_t i = 0; i < tris.size(); ++i){
        double a[3], b[3], c[3];
        for(int k = 0; k < 3; ++k){ a[k] = pts[i * 9 + k]; b[k] = pts[i * 9 + 3 + k]; c[k] = pts[i * 9 + 6 + k]; }
        if(std::isnan(a[0]) || std::isnan(b[0]) || std::isnan(c[0])) continue;
        auto toScreen = [&](double* v){ v[0] = (v[0] - x0) * sc + 8 * ss; v[1] = (v[1] - y0) * sc + 8 * ss; };
        // The face's normal in view space (screen y points down, depth towards the viewer), for its shade.
        const double u[3] = {b[0] - a[0], b[1] - a[1], b[2] - a[2]}, w[3] = {c[0] - a[0], c[1] - a[1], c[2] - a[2]};
        double nrm[3] = {u[1] * w[2] - u[2] * w[1], u[2] * w[0] - u[0] * w[2], u[0] * w[1] - u[1] * w[0]};
        const double nl = std::sqrt(nrm[0] * nrm[0] + nrm[1] * nrm[1] + nrm[2] * nrm[2]);
        if(!(nl > 0)) continue;
        for(double& v : nrm) v /= nl;
        if(nrm[2] < 0) for(double& v : nrm) v = -v;                     // either side of a face may be showing
        const double lit = std::max(0.0, nrm[0] * L[0] + nrm[1] * L[1] + nrm[2] * L[2]);
        const double k = 0.25 + 0.75 * lit;
        const QRgb col = qRgb(int(150 * k + 20), int(170 * k + 20), int(196 * k + 24));
        toScreen(a); toScreen(b); toScreen(c);
        const int bx0 = std::max(0, int(std::floor(std::min({a[0], b[0], c[0]})))), bx1 = std::min(W - 1, int(std::ceil(std::max({a[0], b[0], c[0]}))));
        const int by0 = std::max(0, int(std::floor(std::min({a[1], b[1], c[1]})))), by1 = std::min(H - 1, int(std::ceil(std::max({a[1], b[1], c[1]}))));
        const double area = (b[0] - a[0]) * (c[1] - a[1]) - (b[1] - a[1]) * (c[0] - a[0]);
        if(std::abs(area) < 1e-12) continue;
        for(int y = by0; y <= by1; ++y){
            QRgb* row = reinterpret_cast<QRgb*>(big.scanLine(y));
            float* dz = &depth[size_t(y) * W];
            const double py = y + 0.5;
            for(int x = bx0; x <= bx1; ++x){
                const double px = x + 0.5;
                const double w0 = ((b[0] - px) * (c[1] - py) - (b[1] - py) * (c[0] - px)) / area;
                const double w1 = ((c[0] - px) * (a[1] - py) - (c[1] - py) * (a[0] - px)) / area;
                const double w2 = 1 - w0 - w1;
                if(w0 < 0 || w1 < 0 || w2 < 0) continue;
                const float d = float(w0 * a[2] + w1 * b[2] + w2 * c[2]);
                if(d <= dz[x]) continue;
                dz[x] = d; row[x] = col;
            }
        }
    }
    return big.scaled(W / ss, H / ss, Qt::IgnoreAspectRatio, Qt::SmoothTransformation).convertToFormat(QImage::Format_ARGB32);
}

} // namespace dataprev
} // namespace xara
