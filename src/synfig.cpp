// Synfig Studio animations (.sif, and .sifz, gzipped): the first frame, as SVG for the SVG importer. A canvas maps
// its view box (units, y up) onto its pixel size; its layers, listed bottom first, are drawn in that order:
// regions (filled spline loops), outlines and advanced outlines (stroked splines), polygons, circles, rectangles,
// stars, solid colours, linear and radial gradients, text, imported images, and groups holding a canvas of their
// own under a transformation. Translate, rotate, zoom and stretch layers move everything beneath them. Each
// parameter's value is taken at time zero: animated values give their first waypoint, linked and exported values
// are followed, and the common converters (scale, add, subtract, reference, composite) are evaluated. Colours are
// stored linear and go to sRGB through the file's gamma (2.2 unless the canvas says otherwise).
#include "vecextra.h"
#include "xmltree.h"
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QRegularExpression>
#include <QTransform>
#include <QtMath>
#include <functional>
#include <zlib.h>

namespace xara {
namespace {

using xmltree::X;
using xmltree::parseXml;

QString num(double v){ return std::isfinite(v) ? QString::number(v, 'g', 9) : QStringLiteral("0"); }
QString esc(const QString& s){ QString o = s; o.replace(QLatin1Char('&'), QLatin1String("&amp;")).replace(QLatin1Char('<'), QLatin1String("&lt;")).replace(QLatin1Char('>'), QLatin1String("&gt;")).replace(QLatin1Char('"'), QLatin1String("&quot;")); return o; }

QByteArray gunzip(const QByteArray& in){
    if(in.size() < 18 || uchar(in[0]) != 0x1f || uchar(in[1]) != 0x8b) return in;
    QByteArray out; z_stream z{}; if(inflateInit2(&z, 16 + MAX_WBITS) != Z_OK) return QByteArray();
    z.next_in = reinterpret_cast<Bytef*>(const_cast<char*>(in.constData())); z.avail_in = uInt(in.size());
    char buf[65536]; int r;
    do { z.next_out = reinterpret_cast<Bytef*>(buf); z.avail_out = sizeof buf; r = inflate(&z, Z_NO_FLUSH); out.append(buf, int(sizeof buf - z.avail_out)); }
    while(r == Z_OK && out.size() < (1 << 28));
    inflateEnd(&z);
    return r == Z_STREAM_END ? out : QByteArray();
}

// A spline vertex: its point, width, and the tangents leaving and arriving (units per segment).
struct Vertex { QPointF p; double width = 1; QPointF tIn, tOut; };
struct Value {
    enum Kind { None, Real, Bool, Str, Vec, Col, Grad, Bline, List, Xform } kind = None;
    double r = 0; bool b = false; QString s; QPointF v; double c[4] = {0, 0, 0, 1};
    QVector<QPair<double, QVector<double>>> grad;                                 // position, rgba
    QVector<Vertex> bline; bool loop = false;
    QVector<QPointF> list;
    QPointF offset; double angle = 0, skew = 0; QPointF scale{1, 1};
};

struct Converter {
    double gamma = 2.2;
    QHash<QString, const X*> defs;
    QString svgDefs; int ids = 0, elems = 0;
    QString baseDir;
    double width = 480, height = 270;
    QTransform unitsToPx;

    QString colour(const double* c) const {
        auto ch = [&](double v){ return qBound(0, qRound(255 * std::pow(qBound(0.0, v, 1.0), 1 / gamma)), 255); };
        return QStringLiteral("#%1%2%3").arg(ch(c[0]), 2, 16, QLatin1Char('0')).arg(ch(c[1]), 2, 16, QLatin1Char('0')).arg(ch(c[2]), 2, 16, QLatin1Char('0'));
    }

    // ---- Values ----
    Value eval(const X* n, int depth = 0){
        Value v; if(!n || depth > 64 || ++elems > 2000000) return v;
        if(n->has("use")){ const QString id = n->at("use"); const X* d = defs.value(id.startsWith(QLatin1Char(':')) ? id.mid(1) : id); if(!d) d = defs.value(id); return eval(d, depth + 1); }
        const QString t = n->n;
        auto child = [&](const char* name) -> const X* { const X* c = n->c(name); if(!c) return nullptr; if(c->has("use")) return c; for(const X& k : c->k) return &k; return nullptr; };
        if(t == QLatin1String("real") || t == QLatin1String("angle") || t == QLatin1String("integer") || t == QLatin1String("time")){ v.kind = Value::Real; v.r = n->num("value"); return v; }
        if(t == QLatin1String("bool")){ v.kind = Value::Bool; v.b = n->flag("value"); return v; }
        if(t == QLatin1String("string")){ v.kind = Value::Str; v.s = n->t; return v; }
        if(t == QLatin1String("vector")){ v.kind = Value::Vec; const X* x = n->c("x"); const X* y = n->c("y"); v.v = QPointF(x ? x->t.toDouble() : 0, y ? y->t.toDouble() : 0); return v; }
        if(t == QLatin1String("color")){ v.kind = Value::Col; const char* ch[4] = {"r", "g", "b", "a"}; for(int i = 0; i < 4; ++i){ const X* e = n->c(ch[i]); v.c[i] = e ? e->t.toDouble() : (i == 3 ? 1 : 0); } return v; }
        if(t == QLatin1String("gradient")){ v.kind = Value::Grad;
            for(const X& k : n->k) if(k.n == QLatin1String("color")){ const Value c = eval(&k, depth + 1); v.grad << qMakePair(k.num("pos"), QVector<double>{c.c[0], c.c[1], c.c[2], c.c[3]}); }
            return v; }
        if(t == QLatin1String("stripes")){                                       // a gradient of hard stripes of two colours
            const Value a = eval(child("color1"), depth + 1), b = eval(child("color2"), depth + 1);
            const int count = qBound(1, int(eval(child("stripes"), depth + 1).r), 1000); const double w = qBound(0.0, eval(child("width"), depth + 1).r, 1.0);
            const QVector<double> ca{a.c[0], a.c[1], a.c[2], a.c[3]}, cb{b.c[0], b.c[1], b.c[2], b.c[3]};
            v.kind = Value::Grad;
            for(int i = 0; i < count; ++i){ const double s0 = double(i) / count, split = (i + 1 - w) / count, e = double(i + 1) / count;
                v.grad << qMakePair(s0, ca) << qMakePair(split, ca) << qMakePair(split, cb) << qMakePair(e, cb); }
            return v;
        }
        if(t == QLatin1String("animated")){                                     // the first waypoint is frame zero's value
            for(const X& w : n->k) if(w.n == QLatin1String("waypoint")){ if(w.has("use")) return eval(&w, depth + 1); for(const X& k : w.k) return eval(&k, depth + 1); }
            return v;
        }
        if(t == QLatin1String("bline")){
            v.kind = Value::Bline; v.loop = n->flag("loop");
            for(const X& e : n->k) if(e.n == QLatin1String("entry")){ const X* c = e.has("use") ? &e : (e.k.isEmpty() ? nullptr : &e.k.first()); const Value b = eval(c, depth + 1); if(!b.bline.isEmpty()) v.bline << b.bline.first(); }
            return v;
        }
        if(t == QLatin1String("dynamic_list") || t == QLatin1String("static_list")){
            v.kind = Value::List;
            for(const X& e : n->k) if(e.n == QLatin1String("entry")){ const X* c = e.has("use") ? &e : (e.k.isEmpty() ? nullptr : &e.k.first()); const Value b = eval(c, depth + 1);
                if(b.kind == Value::Vec) v.list << b.v; else if(!b.bline.isEmpty()){ v.bline << b.bline.first(); } }
            if(!v.bline.isEmpty() && v.list.isEmpty()){ v.kind = Value::Bline; v.loop = n->flag("loop"); }
            return v;
        }
        if(t == QLatin1String("composite")){
            const QString type = n->at("type");
            if(type == QLatin1String("bline_point")){
                Vertex x; x.p = eval(child("point"), depth + 1).v; const X* w = child("width"); x.width = w ? eval(w, depth + 1).r : 1;
                auto tangent = [&](const char* name){ const Value tv = eval(child(name), depth + 1); return tv.v; };
                x.tIn = tangent("t1"); x.tOut = n->c("t2") ? tangent("t2") : x.tIn;
                const X* split = child("split"); const X* splitR = child("split_radius"); const X* splitA = child("split_angle");
                const bool merged = split ? !eval(split, depth + 1).b : (splitR && splitA ? !eval(splitR, depth + 1).b && !eval(splitA, depth + 1).b : false);
                if(merged && (split || (splitR && splitA))) x.tOut = x.tIn;
                v.kind = Value::Bline; v.bline << x; return v;
            }
            if(type == QLatin1String("transformation")){
                v.kind = Value::Xform; v.offset = eval(child("offset"), depth + 1).v; v.angle = eval(child("angle"), depth + 1).r; v.skew = eval(child("skew_angle"), depth + 1).r;
                const X* sc = child("scale"); v.scale = sc ? eval(sc, depth + 1).v : QPointF(1, 1); return v;
            }
            if(type == QLatin1String("color")){ v.kind = Value::Col; const char* ch[4] = {"red", "green", "blue", "alpha"}; for(int i = 0; i < 4; ++i){ const X* c = child(ch[i]); v.c[i] = c ? eval(c, depth + 1).r : (i == 3 ? 1 : 0); } return v; }
            v.kind = Value::Vec; const X* x = child("x"); const X* y = child("y"); v.v = QPointF(x ? eval(x, depth + 1).r : 0, y ? eval(y, depth + 1).r : 0); return v;
        }
        if(t == QLatin1String("radial_composite")){
            const double r = eval(child("radius"), depth + 1).r, a = qDegreesToRadians(eval(child("theta"), depth + 1).r);
            v.kind = Value::Vec; v.v = QPointF(r * std::cos(a), r * std::sin(a)); return v;
        }
        if(t == QLatin1String("scale")){ Value a = eval(child("link"), depth + 1); const double s = eval(child("scalar"), depth + 1).r; a.r *= s; a.v *= s; for(int i = 0; i < 3; ++i) a.c[i] *= s; return a; }
        if(t == QLatin1String("add") || t == QLatin1String("subtract")){
            Value a = eval(child("lhs"), depth + 1); const Value b = eval(child("rhs"), depth + 1); const X* sc = child("scalar"); const double s = sc ? eval(sc, depth + 1).r : 1;
            const double sign = t == QLatin1String("add") ? 1 : -1;
            a.r = (a.r + sign * b.r) * s; a.v = (a.v + sign * b.v) * s; for(int i = 0; i < 4; ++i) a.c[i] = (a.c[i] + sign * b.c[i]) * (i < 3 ? s : 1);
            if(a.kind == Value::None) a.kind = b.kind;
            return a;
        }
        if(t == QLatin1String("reference") || t == QLatin1String("switch") || t == QLatin1String("greyed")) return eval(child(t == QLatin1String("switch") ? "link_off" : "link"), depth + 1);
        if(t == QLatin1String("linear")){ Value a = eval(child("offset"), depth + 1); return a; }
        // Any other converter: its first operand, as the closest guess at frame zero.
        for(const X& k : n->k) for(const X& kk : k.k) return eval(&kk, depth + 1);
        return v;
    }
    Value param(const X& layer, const char* name){
        for(const X& p : layer.k) if(p.n == QLatin1String("param") && p.at("name") == QLatin1String(name)){
            if(p.has("use")) return eval(&p, 0);
            for(const X& k : p.k) return eval(&k, 0);
        }
        return Value();
    }
    double real(const X& l, const char* n, double def){ const Value v = param(l, n); return v.kind == Value::None ? def : v.r; }
    bool flag(const X& l, const char* n, bool def){ const Value v = param(l, n); return v.kind == Value::None ? def : v.b; }

    // ---- Geometry ----
    static QString blinePath(const Value& b, const QPointF& origin){
        QString d; const int n = int(b.bline.size()); if(n < 1) return d;
        auto P = [&](int i){ return b.bline[i].p + origin; };
        d = QStringLiteral("M%1,%2").arg(num(P(0).x()), num(P(0).y()));
        const int segs = b.loop ? n : n - 1;
        for(int i = 0; i < segs; ++i){
            const Vertex& a = b.bline[i]; const Vertex& c = b.bline[(i + 1) % n];
            const QPointF c1 = a.p + origin + a.tOut / 3, c2 = c.p + origin - c.tIn / 3, e = c.p + origin;
            d += QStringLiteral("C%1,%2 %3,%4 %5,%6").arg(num(c1.x()), num(c1.y()), num(c2.x()), num(c2.y()), num(e.x()), num(e.y()));
        }
        if(b.loop) d += QLatin1Char('Z');
        return d;
    }
    QString paintAttrs(const Value& col, double amount){
        QString a = QStringLiteral(" fill=\"%1\"").arg(colour(col.c));
        const double op = qBound(0.0, col.c[3] * amount, 1.0);
        if(op < 1) a += QStringLiteral(" fill-opacity=\"%1\"").arg(num(op));
        return a;
    }
    QString gradientDef(const Value& g, bool radial, const QString& geometry){
        const QString id = QStringLiteral("sg%1").arg(++ids);
        QString s = radial ? QStringLiteral("<radialGradient id=\"%1\" gradientUnits=\"userSpaceOnUse\" %2>").arg(id, geometry) : QStringLiteral("<linearGradient id=\"%1\" gradientUnits=\"userSpaceOnUse\" %2>").arg(id, geometry);
        // Synfig blends in linear light; SVG blends what it's given, so each span gets stops close enough to follow the curve.
        auto stop = [&](double pos, const double* c){ s += QStringLiteral("<stop offset=\"%1\" stop-color=\"%2\" stop-opacity=\"%3\"/>").arg(num(qBound(0.0, pos, 1.0)), colour(c), num(qBound(0.0, c[3], 1.0))); };
        for(int i = 0; i < g.grad.size(); ++i){
            const auto& a = g.grad[i];
            if(i == 0){ double c[4] = {a.second[0], a.second[1], a.second[2], a.second[3]}; stop(a.first, c); continue; }
            const auto& z = g.grad[i - 1];
            const int steps = 16;
            // Premultiplied, as Synfig blends: a transparent stop lends no colour of its own.
            for(int k = 1; k <= steps; ++k){ const double t = double(k) / steps; double c[4];
                c[3] = z.second[3] + (a.second[3] - z.second[3]) * t;
                for(int ch = 0; ch < 3; ++ch){ const double pm = z.second[ch] * z.second[3] * (1 - t) + a.second[ch] * a.second[3] * t;
                    c[ch] = c[3] > 1e-9 ? pm / c[3] : (a.second[3] > 0 ? a.second[ch] : z.second[3] > 0 ? z.second[ch] : a.second[ch]); }
                stop(z.first + (a.first - z.first) * t, c); }
        }
        s += radial ? QStringLiteral("</radialGradient>") : QStringLiteral("</linearGradient>");
        svgDefs += s; return id;
    }
    // A filled shape; inverted, everything on the canvas but the shape is filled.
    QString shape(const QString& d, bool invert, bool evenOdd, const Value& col, double amount, const QTransform& xf){
        QString path = d;
        if(invert){
            const QTransform back = xf.inverted();
            const QPolygonF canvasInUnits = back.map(QPolygonF(QRectF(-1, -1, width + 2, height + 2)));
            QString frame; for(const QPointF& q : canvasInUnits) frame += (frame.isEmpty() ? QStringLiteral("M") : QStringLiteral("L")) + num(q.x()) + QLatin1Char(',') + num(q.y());
            path = frame + QLatin1Char('Z') + d; evenOdd = true;
        }
        if(path.isEmpty()) return QString();
        return QStringLiteral("<path d=\"%1\"%2 fill-rule=\"%3\" transform=\"%4\"/>").arg(path, paintAttrs(col, amount), evenOdd ? QStringLiteral("evenodd") : QStringLiteral("nonzero"), matrix(xf));
    }
    static QString matrix(const QTransform& t){ return QStringLiteral("matrix(%1 %2 %3 %4 %5 %6)").arg(num(t.m11()), num(t.m12()), num(t.m21()), num(t.m22()), num(t.dx()), num(t.dy())); }

    // A canvas's layers, bottom first, under a transform from its units to the root's pixels.
    QString canvas(const X& cv, const QTransform& toPx, int depth){
        if(depth > 32) return QString();
        QVector<const X*> layers; for(const X& k : cv.k) if(k.n == QLatin1String("layer")) layers << &k;
        // Walk from the top down so transform layers can act on what lies beneath them.
        QString out, behind; QTransform below;
        for(int i = int(layers.size()) - 1; i >= 0; --i){
            const X& l = *layers[i];
            if(l.at("active", QStringLiteral("true")) == QLatin1String("false") || l.at("exclude_from_rendering") == QLatin1String("true")) continue;
            const QString type = l.at("type");
            if(type == QLatin1String("translate")){ const QPointF o = param(l, "origin").v; below = QTransform::fromTranslate(o.x(), o.y()) * below; continue; }
            if(type == QLatin1String("rotate")){ const QPointF o = param(l, "origin").v; const double a = real(l, "amount", 0);
                below = QTransform::fromTranslate(-o.x(), -o.y()) * QTransform().rotate(a) * QTransform::fromTranslate(o.x(), o.y()) * below; continue; }
            if(type == QLatin1String("zoom")){ const QPointF c = param(l, "center").v; const double s = std::exp(real(l, "amount", 0));
                below = QTransform::fromTranslate(-c.x(), -c.y()) * QTransform::fromScale(s, s) * QTransform::fromTranslate(c.x(), c.y()) * below; continue; }
            if(type == QLatin1String("stretch")){ const QPointF c = param(l, "center").v; const QPointF a = param(l, "amount").v;
                below = QTransform::fromTranslate(-c.x(), -c.y()) * QTransform::fromScale(a.x(), a.y()) * QTransform::fromTranslate(c.x(), c.y()) * below; continue; }
            QString el = layer(l, below * toPx, depth);
            if(el.isEmpty()) continue;
            // Blend methods: the ones SVG has keep their name; Behind goes under everything already beneath it.
            const int blend = int(real(l, "blend_method", 0));
            static const QHash<int, QString> modes = { {6, QStringLiteral("multiply")}, {16, QStringLiteral("screen")}, {20, QStringLiteral("overlay")}, {17, QStringLiteral("hard-light")},
                {4, QStringLiteral("plus-lighter")}, {18, QStringLiteral("difference")}, {2, QStringLiteral("lighten")}, {3, QStringLiteral("darken")}, {8, QStringLiteral("color")},
                {9, QStringLiteral("hue")}, {10, QStringLiteral("saturation")}, {11, QStringLiteral("luminosity")} };
            if(modes.contains(blend)){
                static const QRegularExpression shapeTag(QStringLiteral("<(path|rect|circle|polygon|text|image)\\b"));
                el.replace(shapeTag, QStringLiteral("<\\1 style=\"mix-blend-mode:%1\"").arg(modes.value(blend)));
            }
            if(blend == 12){ behind = el + behind; continue; }
            out = el + out;
        }
        out = behind + out;
        return out;
    }
    QString layer(const X& l, const QTransform& xf, int depth){
        const QString type = l.at("type");
        const double amount = real(l, "amount", 1);
        if(amount <= 0) return QString();
        const int blend = int(real(l, "blend_method", 0));
        if(blend == 21 || blend == 13 || blend == 19 || blend == 5 || blend == 7) return QString();   // onto, alpha over, subtract, divide: no shape equivalent
        const QString tf = QStringLiteral(" transform=\"%1\"").arg(matrix(xf));
        const Value col = param(l, "color");
        if(type == QLatin1String("circle")){
            const QPointF o = param(l, "origin").v; const double r = real(l, "radius", 1);
            const QString d = r > 0 ? QStringLiteral("M%1,%2A%3,%3 0 1 0 %4,%2A%3,%3 0 1 0 %1,%2Z").arg(num(o.x() - r), num(o.y()), num(r), num(o.x() + r)) : QString();
            return shape(d, flag(l, "invert", false), false, col, amount, xf);
        }
        if(type == QLatin1String("rectangle")){
            const QPointF a = param(l, "point1").v, b = param(l, "point2").v; const double e = real(l, "expand", 0);
            const QRectF r = QRectF(a, b).normalized().adjusted(-e, -e, e, e);
            const QString d = r.width() > 0 && r.height() > 0 ? QStringLiteral("M%1,%2H%3V%4H%1Z").arg(num(r.left()), num(r.top()), num(r.right()), num(r.bottom())) : QString();
            return shape(d, flag(l, "invert", false), false, col, amount, xf);
        }
        if(type == QLatin1String("region") || type == QLatin1String("outline") || type == QLatin1String("advanced_outline")){
            Value b = param(l, "bline"); const QPointF origin = param(l, "origin").v;
            if(b.bline.size() < 2) return QString();
            if(type == QLatin1String("region")){
                b.loop = true;
                const bool evenOdd = int(real(l, "winding_style", 0)) == 1;
                return shape(blinePath(b, origin), flag(l, "invert", false), evenOdd, col, amount, xf);
            }
            // An outline's width is the layer's width times each vertex's own; drawn here at their average.
            double wsum = 0; for(const Vertex& v : b.bline) wsum += v.width;
            const double w = real(l, "width", 1) * wsum / b.bline.size() + 2 * real(l, "expand", 0);
            if(w <= 0) return QString();
            const bool round = type == QLatin1String("advanced_outline") ? int(real(l, "start_tip", 1)) == 1 : flag(l, "round_tip[0]", true);
            const QString stroke = colour(col.c); const double op = qBound(0.0, col.c[3] * amount, 1.0);
            // The width goes out in page pixels, so it doesn't depend on how a reader scales strokes by transforms.
            return QStringLiteral("<path d=\"%1\" fill=\"none\" stroke=\"%2\" stroke-width=\"%3\" vector-effect=\"non-scaling-stroke\"%4 stroke-linecap=\"%5\" stroke-linejoin=\"%6\"%7/>")
                .arg(blinePath(b, origin), stroke, num(w * std::sqrt(qAbs(xf.determinant()))), op < 1 ? QStringLiteral(" stroke-opacity=\"%1\"").arg(num(op)) : QString(),
                     round ? QStringLiteral("round") : QStringLiteral("butt"), flag(l, "sharp", true) ? QStringLiteral("miter") : QStringLiteral("round"), tf);
        }
        if(type == QLatin1String("polygon")){
            const Value pts = param(l, "vector_list"); const QPointF o = param(l, "origin").v;
            QString d; for(const QPointF& q : pts.list) d += (d.isEmpty() ? QStringLiteral("M") : QStringLiteral("L")) + num(q.x() + o.x()) + QLatin1Char(',') + num(q.y() + o.y());
            return shape(pts.list.size() >= 3 ? d + QLatin1Char('Z') : QString(), flag(l, "invert", false), int(real(l, "winding_style", 0)) == 1, col, amount, xf);
        }
        if(type == QLatin1String("star")){
            const QPointF o = param(l, "origin").v; const double r1 = real(l, "radius1", 1), r2 = real(l, "radius2", 0.38), a0 = real(l, "angle", 90);
            const int pts = qBound(2, int(real(l, "points", 5)), 1000); const bool regular = flag(l, "regular_polygon", false);
            QString d;
            for(int i = 0; i < pts * (regular ? 1 : 2); ++i){
                const double a = qDegreesToRadians(a0 + 180.0 * i / pts * (regular ? 2 : 1)); const double r = (regular || i % 2 == 0) ? r1 : r2;
                d += (d.isEmpty() ? QStringLiteral("M") : QStringLiteral("L")) + num(o.x() + r * std::cos(a)) + QLatin1Char(',') + num(o.y() + r * std::sin(a));
            }
            return shape(d + QLatin1Char('Z'), flag(l, "invert", false), false, col, amount, xf);
        }
        if(type == QLatin1String("SolidColor") || type == QLatin1String("solid_color")){
            return QStringLiteral("<rect x=\"0\" y=\"0\" width=\"%1\" height=\"%2\"%3/>").arg(num(width), num(height), paintAttrs(col, amount));
        }
        if(type == QLatin1String("conical_gradient")){
            const Value g = param(l, "gradient"); if(g.grad.isEmpty()) return QString();
            Value gg = g;
            if(flag(l, "symmetric", false)){ gg.grad.clear(); for(const auto& st : g.grad) gg.grad << qMakePair(st.first / 2, st.second);
                for(int i = int(g.grad.size()) - 1; i >= 0; --i) gg.grad << qMakePair(1 - g.grad[i].first / 2, g.grad[i].second); }
            // XarQ's conical fill sweeps from its start direction; the centre and angle come through a transform.
            const QPointF c = param(l, "center").v; const double a = real(l, "angle", 0);
            const QTransform t = QTransform().rotate(a) * QTransform::fromTranslate(c.x(), c.y()) * xf;
            // Synfig sweeps the other way round from XarQ: run the stops backwards.
            { Value r = gg; r.grad.clear(); for(int i = int(gg.grad.size()) - 1; i >= 0; --i) r.grad << qMakePair(1 - gg.grad[i].first, gg.grad[i].second); gg = r; }
            const QString id = gradientDef(gg, false, QStringLiteral("xarq:conical=\"1\" x1=\"0\" y1=\"0\" x2=\"1\" y2=\"0\" gradientTransform=\"%1\"").arg(matrix(t)));
            return QStringLiteral("<rect x=\"0\" y=\"0\" width=\"%1\" height=\"%2\" fill=\"url(#%3)\"%4/>").arg(num(width), num(height), id, amount < 1 ? QStringLiteral(" opacity=\"%1\"").arg(num(amount)) : QString());
        }
        if(type == QLatin1String("linear_gradient") || type == QLatin1String("radial_gradient")){
            const Value g = param(l, "gradient"); if(g.grad.isEmpty()) return QString();
            QString geom; const bool radial = type == QLatin1String("radial_gradient");
            if(radial){ const QPointF c = xf.map(param(l, "center").v); const double r = real(l, "radius", 1) * std::sqrt(qAbs(xf.determinant()));
                geom = QStringLiteral("cx=\"%1\" cy=\"%2\" r=\"%3\"").arg(num(c.x()), num(c.y()), num(r)); }
            else { const QPointF a = xf.map(param(l, "p1").v), b = xf.map(param(l, "p2").v); geom = QStringLiteral("x1=\"%1\" y1=\"%2\" x2=\"%3\" y2=\"%4\"").arg(num(a.x()), num(a.y()), num(b.x()), num(b.y())); }
            // Zigzag runs the gradient out and back within its span; loop repeats the span.
            Value gg = g;
            if(flag(l, "zigzag", false)){ gg.grad.clear(); for(const auto& st : g.grad) gg.grad << qMakePair(st.first / 2, st.second);
                for(int i = int(g.grad.size()) - 1; i >= 0; --i) gg.grad << qMakePair(1 - g.grad[i].first / 2, g.grad[i].second); }
            if(flag(l, "loop", false)) geom += QStringLiteral(" spreadMethod=\"repeat\"");
            const QString id = gradientDef(gg, radial, geom);
            return QStringLiteral("<rect x=\"0\" y=\"0\" width=\"%1\" height=\"%2\" fill=\"url(#%3)\"%4/>").arg(num(width), num(height), id, amount < 1 ? QStringLiteral(" opacity=\"%1\"").arg(num(amount)) : QString());
        }
        if(type == QLatin1String("text")){
            const QString text = param(l, "text").s; if(text.trimmed().isEmpty()) return QString();
            const QPointF o = param(l, "origin").v, size = param(l, "size").v, orient = param(l, "orient").v;
            const QString family = param(l, "family").s.isEmpty() ? QStringLiteral("Sans Serif") : param(l, "family").s;
            const int weight = int(real(l, "weight", 400)); const int style = int(real(l, "style", 0));
            const double sz = qMax(1e-6, qAbs(size.y() != 0 ? size.y() : size.x()));
            // Text runs down from its origin in y-up units: draw it in a flipped frame at the origin.
            const QStringList lines = text.split(QLatin1Char('\n')); const double lh = sz * (1 + real(l, "vcompress", 1) * 0);
            const double total = lh * lines.size();
            const QString anchor = orient.x() < 0.25 ? QStringLiteral("start") : orient.x() > 0.75 ? QStringLiteral("end") : QStringLiteral("middle");
            QString s = QStringLiteral("<text font-family=\"%1\" font-size=\"%2\" text-anchor=\"%3\"%4%5%6 transform=\"%7\">")
                .arg(esc(family), num(sz), anchor, weight >= 600 ? QStringLiteral(" font-weight=\"bold\"") : QString(), style ? QStringLiteral(" font-style=\"italic\"") : QString(),
                     paintAttrs(col, amount), matrix(QTransform::fromScale(1, -1) * QTransform::fromTranslate(o.x(), o.y()) * xf));
            double y = -total * orient.y() + sz * 0.8;
            for(const QString& ln : lines){ s += QStringLiteral("<tspan x=\"0\" y=\"%1\">%2</tspan>").arg(num(y), esc(ln)); y += lh; }
            return s + QStringLiteral("</text>");
        }
        if(type == QLatin1String("import")){
            const QString file = param(l, "filename").s; if(file.isEmpty()) return QString();
            QString path = QFileInfo(file).isAbsolute() ? file : QDir(baseDir).filePath(file);
            QFile f(path); if(baseDir.isEmpty() || f.size() <= 0 || f.size() > (qint64(1) << 28) || !f.open(QIODevice::ReadOnly)) return QString();
            const QByteArray bytes = f.readAll();
            const QPointF tl = param(l, "tl").v, br = param(l, "br").v;
            const QString mime = path.endsWith(QLatin1String(".png"), Qt::CaseInsensitive) ? QStringLiteral("image/png") : path.endsWith(QLatin1String(".svg"), Qt::CaseInsensitive) ? QStringLiteral("image/svg+xml") : QStringLiteral("image/jpeg");
            // The image spans tl (its top left corner) to br, in units.
            const QTransform frame = QTransform(br.x() - tl.x(), 0, 0, br.y() - tl.y(), tl.x(), tl.y()) * xf;
            return QStringLiteral("<image x=\"0\" y=\"0\" width=\"1\" height=\"1\" preserveAspectRatio=\"none\" href=\"data:%1;base64,%2\" transform=\"%3\"%4/>")
                .arg(mime, QString::fromLatin1(bytes.toBase64()), matrix(frame), amount < 1 ? QStringLiteral(" opacity=\"%1\"").arg(num(amount)) : QString());
        }
        if(type == QLatin1String("group") || type == QLatin1String("PasteCanvas") || type == QLatin1String("paste_canvas") || type == QLatin1String("switch") || type == QLatin1String("filter_group")){
            // The group's canvas: inline, or exported and used by id.
            const X* cv = nullptr;
            for(const X& p : l.k) if(p.n == QLatin1String("param") && p.at("name") == QLatin1String("canvas")){
                if(p.has("use")){ const QString id = p.at("use"); cv = defs.value(id.startsWith(QLatin1Char(':')) ? id.mid(1) : id); }
                for(const X& k : p.k) if(k.n == QLatin1String("canvas")) cv = &k;
            }
            if(!cv) return QString();
            const QPointF origin = param(l, "origin").v;
            const Value tr = param(l, "transformation");
            QTransform g;
            if(tr.kind == Value::Xform){
                // Points move by -origin, scale, skew and turn, then land at the offset.
                QTransform skew; skew.shear(std::tan(qDegreesToRadians(tr.skew)), 0);
                g = QTransform::fromTranslate(-origin.x(), -origin.y()) * QTransform::fromScale(tr.scale.x(), tr.scale.y()) * skew * QTransform().rotate(tr.angle) * QTransform::fromTranslate(tr.offset.x(), tr.offset.y());
            } else {
                const double zoom = std::exp(real(l, "zoom", 0)); g = QTransform::fromScale(zoom, zoom) * QTransform::fromTranslate(origin.x(), origin.y());
            }
            const QString inner = canvas(*cv, g * xf, depth + 1);
            if(inner.isEmpty()) return QString();
            return amount < 1 ? QStringLiteral("<g opacity=\"%1\">%2</g>").arg(num(amount), inner) : inner;
        }
        return QString();                                                         // effects, distortions and filters
    }
};

} // namespace

QString synfigToSvg(const uint8_t* p, int64_t n, const QString& baseDir){
    if(!p || n <= 0 || n > (int64_t(1) << 28)) return QString();
    const QByteArray xml = gunzip(QByteArray(reinterpret_cast<const char*>(p), int(n)));
    if(!xml.contains("<canvas")) return QString();
    const X doc = parseXml(xml);
    const X* root = doc.c("canvas"); if(!root) return QString();
    Converter c; c.baseDir = baseDir;
    c.width = qBound(1.0, root->num("width", 480), 100000.0); c.height = qBound(1.0, root->num("height", 270), 100000.0);
    QStringList vb = root->at("view-box").split(QLatin1Char(' '), Qt::SkipEmptyParts);
    double tlx = -4, tly = 2.25, brx = 4, bry = -2.25;
    if(vb.size() == 4){ tlx = vb[0].toDouble(); tly = vb[1].toDouble(); brx = vb[2].toDouble(); bry = vb[3].toDouble(); }
    if(qAbs(brx - tlx) < 1e-12 || qAbs(bry - tly) < 1e-12) return QString();
    const double sx = c.width / (brx - tlx), sy = c.height / (bry - tly);
    c.unitsToPx = QTransform(sx, 0, 0, sy, -tlx * sx, -tly * sy);
    for(const X& k : root->k) if(k.n == QLatin1String("meta") && k.at("name") == QLatin1String("gamma")) { const double g = k.at("content").section(QLatin1Char(' '), 0, 0).toDouble(); if(g > 0.1 && g < 10) c.gamma = g; }
    if(root->has("gamma-r")){ const double g = root->num("gamma-r", 2.2); if(g > 0.1 && g < 10) c.gamma = g; }
    // Exported values and canvases, by id, from every defs block.
    std::function<void(const X&)> collect = [&](const X& e){ for(const X& k : e.k){ if(k.n == QLatin1String("defs")) for(const X& d : k.k){ if(d.has("id")) c.defs.insert(d.at("id"), &d); } collect(k); } };
    collect(*root);
    const QString body = c.canvas(*root, c.unitsToPx, 0);
    if(body.isEmpty()) return QString();
    QString svg = QStringLiteral("<svg xmlns=\"http://www.w3.org/2000/svg\" xmlns:xarq=\"urn:xarq\" width=\"%1\" height=\"%2\" viewBox=\"0 0 %1 %2\">").arg(num(c.width), num(c.height));
    if(!c.svgDefs.isEmpty()) svg += QStringLiteral("<defs>") + c.svgDefs + QStringLiteral("</defs>");
    return svg + body + QStringLiteral("</svg>");
}

} // namespace xara
