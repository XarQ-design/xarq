// XAML vector art (WPF, Silverlight, UWP, Avalonia): the two ways vector graphics are written in XAML become one
// SVG for the SVG importer. Shape trees: Canvas, Grid, Viewbox and Border holding Path, Rectangle, Ellipse, Line,
// Polyline, Polygon and TextBlock, placed by Canvas.Left/Top, Margin and render transforms, a Path's Stretch
// fitting its geometry into its Width and Height. Drawings: DrawingImage, DrawingGroup (transform, opacity, clip),
// GeometryDrawing (brush, pen, geometry) and GlyphRunDrawing (characters at their advances). Geometry in the path
// mini-language or as PathGeometry / PathFigure segments, EllipseGeometry, RectangleGeometry, LineGeometry and
// GeometryGroup; brushes as colour strings, SolidColorBrush and linear or radial gradients, resolved through
// x:Key resources. A resource dictionary of several images lays them out on a sheet.
#include "vecextra.h"
#include "svgimport.h"
#include "xmltree.h"
#include <QHash>
#include <QPainterPath>
#include <QRegularExpression>
#include <QTransform>
#include <QtMath>
#include <functional>

namespace xara {
namespace {

using xmltree::X;
using xmltree::parseXml;

QString num(double v){ return std::isfinite(v) ? QString::number(v, 'g', 9) : QStringLiteral("0"); }
QString esc(const QString& s){ QString o = s; o.replace(QLatin1Char('&'), QLatin1String("&amp;")).replace(QLatin1Char('<'), QLatin1String("&lt;")).replace(QLatin1Char('>'), QLatin1String("&gt;")).replace(QLatin1Char('"'), QLatin1String("&quot;")); return o; }
QVector<double> numbers(const QString& s){ QVector<double> v; for(const QString& t : QString(s).replace(QLatin1Char(','), QLatin1Char(' ')).split(QLatin1Char(' '), Qt::SkipEmptyParts)){ bool ok = false; const double d = t.toDouble(&ok); if(ok && std::isfinite(d)) v << d; } return v; }
QPointF pointOf(const QString& s){ const QVector<double> v = numbers(s); return v.size() >= 2 ? QPointF(v[0], v[1]) : QPointF(); }

// A colour as SVG wants it, with its alpha apart.
bool colourOf(const QString& raw, QString& rgb, double& alpha){
    QString s = raw.trimmed(); alpha = 1;
    if(s.isEmpty() || s.compare(QLatin1String("Transparent"), Qt::CaseInsensitive) == 0){ rgb = QStringLiteral("none"); alpha = 0; return s.size() > 0; }
    if(s.startsWith(QLatin1Char('#'))){
        QString h = s.mid(1); static const QRegularExpression hex(QStringLiteral("^[0-9a-fA-F]+$"));
        if(!hex.match(h).hasMatch()) return false;
        if(h.size() == 3) h = QStringLiteral("F") + h;
        if(h.size() == 4){ QString x; for(QChar c : h) x += QString(c) + c; h = x; }
        if(h.size() == 6) h = QStringLiteral("FF") + h;
        if(h.size() != 8) return false;
        alpha = h.left(2).toInt(nullptr, 16) / 255.0; rgb = QLatin1Char('#') + h.mid(2).toLower(); return true;
    }
    if(s.startsWith(QLatin1String("sc#"), Qt::CaseInsensitive)){                  // scRGB floats, linear light
        QVector<double> v = numbers(s.mid(3)); if(v.size() == 3) v.prepend(1); if(v.size() != 4) return false;
        auto ch = [](double c){ c = qBound(0.0, c, 1.0); return qRound(255 * (c <= 0.0031308 ? 12.92 * c : 1.055 * std::pow(c, 1 / 2.4) - 0.055)); };
        alpha = qBound(0.0, v[0], 1.0); rgb = QStringLiteral("#%1%2%3").arg(ch(v[1]), 2, 16, QLatin1Char('0')).arg(ch(v[2]), 2, 16, QLatin1Char('0')).arg(ch(v[3]), 2, 16, QLatin1Char('0')); return true;
    }
    const QColor named(s.toLower());                                          // WPF's colour names are the CSS ones
    if(named.isValid() && s.size() < 32){ rgb = named.name(); return true; }
    return false;
}

struct Converter {
    QHash<QString, const X*> resources;
    QString defs; int ids = 0;
    int elems = 0;

    // Child elements in property-element form: <Path.Fill>, <GeometryDrawing.Pen> …
    static const X* prop(const X& e, const char* name){
        const QString suffix = QLatin1Char('.') + QLatin1String(name);
        for(const X& k : e.k) if(k.n.endsWith(suffix)) return k.k.isEmpty() ? nullptr : &k.k.first();
        return nullptr;
    }
    static const X* propEl(const X& e, const char* name){
        const QString suffix = QLatin1Char('.') + QLatin1String(name);
        for(const X& k : e.k) if(k.n.endsWith(suffix)) return &k;
        return nullptr;
    }
    // {StaticResource key}, where the key may itself be a markup extension such as {x:Static ns:Type.Key}.
    const X* resource(const QString& v){
        QString t = v.trimmed();
        if(!t.startsWith(QLatin1Char('{')) || !t.endsWith(QLatin1Char('}'))) return nullptr;
        t = t.mid(1, t.size() - 2).trimmed();
        for(const char* kind : {"StaticResource", "DynamicResource", "ThemeResource"}) if(t.startsWith(QLatin1String(kind))){ t = t.mid(int(qstrlen(kind))).trimmed();
            if(t.startsWith(QLatin1String("ResourceKey="))) t = t.mid(12).trimmed();
            return resources.value(t.simplified()); }
        return nullptr;
    }
    void collect(const X& e){ for(const X& k : e.k){ if(k.has("Key")) resources.insert(k.at("Key").simplified(), &k); collect(k); } }

    // ---- Brushes ----
    // A paint for an SVG attribute (fill or stroke) and its opacity, from an attribute value or a brush element.
    QString paint(const QString& attr, const X* el, double* opacity){
        *opacity = 1;
        if(!el && !attr.isEmpty()){ if(const X* r = resource(attr)) el = r; else { QString rgb; double a; if(colourOf(attr, rgb, a)){ *opacity = a; return rgb; } return QStringLiteral("none"); } }
        if(!el) return QStringLiteral("none");
        const double op = el->has("Opacity") ? qBound(0.0, el->num("Opacity", 1), 1.0) : 1.0;
        if(el->n == QLatin1String("SolidColorBrush")){
            QString c = el->at("Color"); if(c.isEmpty()) if(const X* p = propEl(*el, "Color")) c = p->t;
            QString rgb; double a; if(!colourOf(c, rgb, a)) return QStringLiteral("none");
            *opacity = a * op; return rgb;
        }
        if(el->n == QLatin1String("LinearGradientBrush") || el->n == QLatin1String("RadialGradientBrush")){
            const bool radial = el->n.startsWith(QLatin1String("Radial"));
            const QString id = QStringLiteral("xg%1").arg(++ids);
            const bool absolute = el->at("MappingMode") == QLatin1String("Absolute");
            QString g = radial ? QStringLiteral("<radialGradient id=\"%1\"").arg(id) : QStringLiteral("<linearGradient id=\"%1\"").arg(id);
            g += absolute ? QStringLiteral(" gradientUnits=\"userSpaceOnUse\"") : QStringLiteral(" gradientUnits=\"objectBoundingBox\"");
            if(radial){
                const QPointF c = el->has("Center") ? pointOf(el->at("Center")) : QPointF(0.5, 0.5), f = el->has("GradientOrigin") ? pointOf(el->at("GradientOrigin")) : c;
                const double rx = el->num("RadiusX", 0.5), ry = el->num("RadiusY", 0.5);
                g += QStringLiteral(" cx=\"%1\" cy=\"%2\" r=\"%3\" fx=\"%4\" fy=\"%5\"").arg(num(c.x()), num(c.y()), num(rx), num(f.x()), num(f.y()));
                if(qAbs(rx - ry) > 1e-9 && rx > 0) g += QStringLiteral(" gradientTransform=\"translate(%1 %2) scale(1 %3) translate(%4 %5)\"").arg(num(c.x()), num(c.y()), num(ry / rx), num(-c.x()), num(-c.y()));
            } else {
                const QPointF a = el->has("StartPoint") ? pointOf(el->at("StartPoint")) : QPointF(0, 0), b = el->has("EndPoint") ? pointOf(el->at("EndPoint")) : QPointF(1, 1);
                g += QStringLiteral(" x1=\"%1\" y1=\"%2\" x2=\"%3\" y2=\"%4\"").arg(num(a.x()), num(a.y()), num(b.x()), num(b.y()));
            }
            const QString spread = el->at("SpreadMethod");
            if(spread == QLatin1String("Reflect")) g += QStringLiteral(" spreadMethod=\"reflect\""); else if(spread == QLatin1String("Repeat")) g += QStringLiteral(" spreadMethod=\"repeat\"");
            g += QLatin1Char('>');
            std::function<void(const X&)> stops = [&](const X& p){ for(const X& k : p.k){
                if(k.n == QLatin1String("GradientStop")){ QString rgb; double a; if(!colourOf(k.at("Color"), rgb, a)){ rgb = QStringLiteral("#000000"); a = 1; }
                    g += QStringLiteral("<stop offset=\"%1\" stop-color=\"%2\" stop-opacity=\"%3\"/>").arg(num(qBound(0.0, k.num("Offset"), 1.0)), rgb, num(a)); }
                else stops(k); } };
            stops(*el);
            g += radial ? QStringLiteral("</radialGradient>") : QStringLiteral("</linearGradient>");
            defs += g; *opacity = op;
            return QStringLiteral("url(#%1)").arg(id);
        }
        return QStringLiteral("none");                                          // image, visual and tile brushes
    }

    // ---- Geometry ----
    // A geometry as SVG path data in its own coordinates; *evenOdd says how it fills.
    QString figures(const X& pg){
        QString d;
        for(const X& f : pg.k){
            if(f.n != QLatin1String("PathFigure")) continue;
            QPointF cur = pointOf(f.at("StartPoint"));
            d += QStringLiteral("M%1,%2").arg(num(cur.x()), num(cur.y()));
            const X* segs = &f; if(const X* s = propEl(f, "Segments")) segs = s;
            for(const X& s : segs->k){
                const QString n = s.n;
                if(n == QLatin1String("LineSegment")){ cur = pointOf(s.at("Point")); d += QStringLiteral("L%1,%2").arg(num(cur.x()), num(cur.y())); }
                else if(n == QLatin1String("PolyLineSegment")){ const QVector<double> v = numbers(s.at("Points")); for(int i = 0; i + 1 < v.size(); i += 2) d += QStringLiteral("L%1,%2").arg(num(v[i]), num(v[i + 1])); }
                else if(n == QLatin1String("BezierSegment")){ const QPointF a = pointOf(s.at("Point1")), b = pointOf(s.at("Point2")), c = pointOf(s.at("Point3")); d += QStringLiteral("C%1,%2 %3,%4 %5,%6").arg(num(a.x()), num(a.y()), num(b.x()), num(b.y()), num(c.x()), num(c.y())); }
                else if(n == QLatin1String("PolyBezierSegment")){ const QVector<double> v = numbers(s.at("Points")); for(int i = 0; i + 5 < v.size(); i += 6) d += QStringLiteral("C%1,%2 %3,%4 %5,%6").arg(num(v[i]), num(v[i + 1]), num(v[i + 2]), num(v[i + 3]), num(v[i + 4]), num(v[i + 5])); }
                else if(n == QLatin1String("QuadraticBezierSegment")){ const QPointF a = pointOf(s.at("Point1")), b = pointOf(s.at("Point2")); d += QStringLiteral("Q%1,%2 %3,%4").arg(num(a.x()), num(a.y()), num(b.x()), num(b.y())); }
                else if(n == QLatin1String("PolyQuadraticBezierSegment")){ const QVector<double> v = numbers(s.at("Points")); for(int i = 0; i + 3 < v.size(); i += 4) d += QStringLiteral("Q%1,%2 %3,%4").arg(num(v[i]), num(v[i + 1]), num(v[i + 2]), num(v[i + 3])); }
                else if(n == QLatin1String("ArcSegment")){
                    const QPointF sz = pointOf(s.at("Size")), p = pointOf(s.at("Point"));
                    d += QStringLiteral("A%1,%2 %3 %4 %5 %6,%7").arg(num(sz.x()), num(sz.y()), num(s.num("RotationAngle")), s.flag("IsLargeArc") ? QStringLiteral("1") : QStringLiteral("0"),
                                                                       s.at("SweepDirection") == QLatin1String("Clockwise") ? QStringLiteral("1") : QStringLiteral("0"), num(p.x()), num(p.y()));
                }
            }
            if(f.flag("IsClosed")) d += QLatin1Char('Z');
        }
        return d;
    }
    // Mini-language: SVG's path grammar, with F0 (even-odd) or F1 (nonzero) in front.
    static QString miniLanguage(QString s, bool* evenOdd){
        s = s.trimmed(); *evenOdd = true;
        if(s.startsWith(QLatin1Char('F')) || s.startsWith(QLatin1Char('f'))){ *evenOdd = !(s.size() > 1 && s[1] == QLatin1Char('1')); s = s.mid(2).trimmed(); }
        static const QRegularExpression bad(QStringLiteral("[^0-9eE.,+\\-\\sMLHVCQSTAZmlhvcqstaz]")); s.remove(bad);
        s = s.trimmed();
        return s.startsWith(QLatin1Char('M')) || s.startsWith(QLatin1Char('m')) ? s : QString();   // path data starts with a move
    }
    QString geometry(const QString& attr, const X* el, bool* evenOdd, QString* xform){
        *evenOdd = true; xform->clear();
        if(!el && !attr.isEmpty()){ if(const X* r = resource(attr)) el = r; else return miniLanguage(attr, evenOdd); }
        if(!el || ++elems > 200000) return QString();
        auto withTransform = [&](const X& g){ if(g.has("Transform")) *xform = matrix(g.at("Transform")); else if(const X* t = prop(g, "Transform")) *xform = transformEl(*t); };
        const QString n = el->n;
        if(n == QLatin1String("Geometry")) return miniLanguage(el->t, evenOdd);      // a resource holding mini-language
        if(n == QLatin1String("PathGeometry") || n == QLatin1String("StreamGeometry")){
            withTransform(*el); *evenOdd = el->at("FillRule") != QLatin1String("Nonzero");
            QString d = el->has("Figures") ? miniLanguage(el->at("Figures"), evenOdd) : QString();
            if(el->has("FillRule")) *evenOdd = el->at("FillRule") != QLatin1String("Nonzero");
            d += figures(propEl(*el, "Figures") ? *propEl(*el, "Figures") : *el);
            return d;
        }
        if(n == QLatin1String("EllipseGeometry")){
            withTransform(*el); const QPointF c = pointOf(el->at("Center")); const double rx = el->num("RadiusX"), ry = el->num("RadiusY");
            return QStringLiteral("M%1,%2A%3,%4 0 1 0 %5,%2A%3,%4 0 1 0 %1,%2Z").arg(num(c.x() - rx), num(c.y()), num(rx), num(ry), num(c.x() + rx));
        }
        if(n == QLatin1String("RectangleGeometry")){
            withTransform(*el); const QVector<double> r = numbers(el->at("Rect")); if(r.size() < 4) return QString();
            const double rx = el->num("RadiusX"), ry = el->num("RadiusY", rx);
            if(rx > 0 || ry > 0){ const double x = r[0], y = r[1], w = r[2], h = r[3], a = qMin(rx, w / 2), b = qMin(ry, h / 2);
                return QStringLiteral("M%1,%2H%3A%4,%5 0 0 1 %6,%7V%8A%4,%5 0 0 1 %3,%9H%1A%4,%5 0 0 1 %10,%8V%7A%4,%5 0 0 1 %1,%2Z")
                    .arg(num(x + a), num(y), num(x + w - a), num(a), num(b), num(x + w), num(y + b), num(y + h - b), num(y + h)).arg(num(x)); }
            return QStringLiteral("M%1,%2H%3V%4H%1Z").arg(num(r[0]), num(r[1]), num(r[0] + r[2]), num(r[1] + r[3]));
        }
        if(n == QLatin1String("LineGeometry")){ withTransform(*el); const QPointF a = pointOf(el->at("StartPoint")), b = pointOf(el->at("EndPoint")); return QStringLiteral("M%1,%2L%3,%4").arg(num(a.x()), num(a.y()), num(b.x()), num(b.y())); }
        if(n == QLatin1String("GeometryGroup") || n == QLatin1String("CombinedGeometry")){
            withTransform(*el); const QString outer = *xform; QString d;
            std::function<void(const X&)> kids = [&](const X& p){ for(const X& k : p.k){
                if(k.n.contains(QLatin1Char('.'))){ if(!k.n.endsWith(QLatin1String(".Transform"))) kids(k); continue; }
                bool eo; QString x; QString sub = geometry(QString(), &k, &eo, &x);
                if(!x.isEmpty() && !sub.isEmpty()){ const QPainterPath pp = parseSvgPathData(sub); sub = pathToD(transformOf(x).map(pp)); }
                d += sub; } };
            kids(*el);
            *xform = outer;
            if(el->has("Geometry1")){ bool eo; QString x; d += geometry(el->at("Geometry1"), nullptr, &eo, &x); }
            if(el->has("Geometry2")){ bool eo; QString x; d += geometry(el->at("Geometry2"), nullptr, &eo, &x); }
            *evenOdd = el->at("FillRule") != QLatin1String("Nonzero");
            return d;
        }
        return QString();
    }
    static QString pathToD(const QPainterPath& p){
        QString d;
        for(int i = 0; i < p.elementCount(); ++i){
            const QPainterPath::Element e = p.elementAt(i);
            if(e.isMoveTo()) d += QStringLiteral("M%1,%2").arg(num(e.x), num(e.y));
            else if(e.isLineTo()) d += QStringLiteral("L%1,%2").arg(num(e.x), num(e.y));
            else if(e.type == QPainterPath::CurveToElement && i + 2 < p.elementCount()){
                const auto b = p.elementAt(i + 1), c = p.elementAt(i + 2);
                d += QStringLiteral("C%1,%2 %3,%4 %5,%6").arg(num(e.x), num(e.y), num(b.x), num(b.y), num(c.x), num(c.y)); i += 2;
            }
        }
        return d;
    }

    // ---- Transforms ----
    static QString matrix(const QString& s){
        const QString t = s.trimmed();
        if(t == QLatin1String("Identity")) return QString();
        const QVector<double> v = numbers(t); if(v.size() != 6) return QString();
        return QStringLiteral("matrix(%1 %2 %3 %4 %5 %6)").arg(num(v[0]), num(v[1]), num(v[2]), num(v[3]), num(v[4]), num(v[5]));
    }
    // An SVG transform list (as built here) as a matrix.
    static QTransform svgTransform(const QString& list){
        QTransform m;
        static const QRegularExpression fn(QStringLiteral("(matrix|translate|scale|rotate|skewX|skewY)\\(([^)]*)\\)"));
        auto it = fn.globalMatch(list); QVector<QTransform> parts;
        while(it.hasNext()){
            const auto mm = it.next(); const QString f = mm.captured(1); const QVector<double> v = numbers(mm.captured(2)); QTransform t;
            if(f == QLatin1String("matrix") && v.size() == 6) t = QTransform(v[0], v[1], v[2], v[3], v[4], v[5]);
            else if(f == QLatin1String("translate") && !v.isEmpty()) t = QTransform::fromTranslate(v[0], v.value(1));
            else if(f == QLatin1String("scale") && !v.isEmpty()) t = QTransform::fromScale(v[0], v.size() > 1 ? v[1] : v[0]);
            else if(f == QLatin1String("rotate") && !v.isEmpty()){ const double cx = v.value(1), cy = v.value(2); t = QTransform::fromTranslate(-cx, -cy) * QTransform().rotate(v[0]) * QTransform::fromTranslate(cx, cy); }
            else if(f == QLatin1String("skewX") && !v.isEmpty()) t = QTransform(1, 0, std::tan(qDegreesToRadians(v[0])), 1, 0, 0);
            else if(f == QLatin1String("skewY") && !v.isEmpty()) t = QTransform(1, std::tan(qDegreesToRadians(v[0])), 0, 1, 0, 0);
            parts << t;
        }
        for(int i = int(parts.size()) - 1; i >= 0; --i) m = m * parts[i];   // the rightmost applies first
        return m;
    }
    static QTransform transformOf(const QString& svg){
        const QVector<double> v = numbers(QString(svg).remove(QStringLiteral("matrix")).remove(QLatin1Char('(')).remove(QLatin1Char(')')));
        return v.size() == 6 ? QTransform(v[0], v[1], v[2], v[3], v[4], v[5]) : QTransform();
    }
    QString transformEl(const X& t){
        const QString n = t.n;
        if(n == QLatin1String("MatrixTransform")){ QString m = t.at("Matrix"); if(m.isEmpty()) if(const X* p = propEl(t, "Matrix")) if(!p->k.isEmpty()) m = QStringLiteral("%1,%2,%3,%4,%5,%6").arg(p->k[0].at("M11", "1"), p->k[0].at("M12", "0"), p->k[0].at("M21", "0"), p->k[0].at("M22", "1"), p->k[0].at("OffsetX", "0"), p->k[0].at("OffsetY", "0")); return matrix(m); }
        if(n == QLatin1String("TranslateTransform")) return QStringLiteral("translate(%1 %2)").arg(num(t.num("X")), num(t.num("Y")));
        if(n == QLatin1String("ScaleTransform")){ const double cx = t.num("CenterX"), cy = t.num("CenterY"); return QStringLiteral("translate(%1 %2) scale(%3 %4) translate(%5 %6)").arg(num(cx), num(cy), num(t.num("ScaleX", 1)), num(t.num("ScaleY", 1)), num(-cx), num(-cy)); }
        if(n == QLatin1String("RotateTransform")) return QStringLiteral("rotate(%1 %2 %3)").arg(num(t.num("Angle")), num(t.num("CenterX")), num(t.num("CenterY")));
        if(n == QLatin1String("SkewTransform")){ const double cx = t.num("CenterX"), cy = t.num("CenterY"); return QStringLiteral("translate(%1 %2) skewX(%3) skewY(%4) translate(%5 %6)").arg(num(cx), num(cy), num(t.num("AngleX")), num(t.num("AngleY")), num(-cx), num(-cy)); }
        if(n == QLatin1String("TransformGroup")){ QString out; const X* list = &t; if(const X* c = propEl(t, "Children")) list = c;
            for(const X& k : list->k){ const QString s = transformEl(k); if(!s.isEmpty()) out = s + QLatin1Char(' ') + out; } return out.trimmed(); }   // SVG applies right to left
        if(n == QLatin1String("CompositeTransform")){ const double cx = t.num("CenterX"), cy = t.num("CenterY");
            return QStringLiteral("translate(%1 %2) translate(%3 %4) rotate(%5) skewX(%6) skewY(%7) scale(%8 %9) translate(%10 %11)")
                .arg(num(t.num("TranslateX")), num(t.num("TranslateY")), num(cx), num(cy), num(t.num("Rotation")), num(t.num("SkewX")), num(t.num("SkewY")), num(t.num("ScaleX", 1)), num(t.num("ScaleY", 1))).arg(num(-cx), num(-cy)); }
        return QString();
    }
    // An element's render transform about its origin point, given its size.
    QString renderTransform(const X& e, double w, double h){
        QString t = e.has("RenderTransform") ? (resource(e.at("RenderTransform")) ? transformEl(*resource(e.at("RenderTransform"))) : matrix(e.at("RenderTransform"))) : QString();
        if(t.isEmpty()) if(const X* rt = prop(e, "RenderTransform")) t = transformEl(*rt);
        if(t.isEmpty()) return QString();
        const QPointF o = pointOf(e.at("RenderTransformOrigin"));
        if(!o.isNull() && w > 0 && h > 0) return QStringLiteral("translate(%1 %2) %3 translate(%4 %5)").arg(num(o.x() * w), num(o.y() * h), t, num(-o.x() * w), num(-o.y() * h));
        return t;
    }

    // ---- Shapes ----
    QString strokeAttrs(const X& e, const QString& stroke, double strokeOp, double width){
        if(stroke == QLatin1String("none") || width <= 0) return QStringLiteral(" stroke=\"none\"");
        QString a = QStringLiteral(" stroke=\"%1\" stroke-width=\"%2\"").arg(stroke, num(width));
        if(strokeOp < 1) a += QStringLiteral(" stroke-opacity=\"%1\"").arg(num(strokeOp));
        auto cap = [](const QString& c){ return c == QLatin1String("Round") ? QStringLiteral("round") : (c == QLatin1String("Square") || c == QLatin1String("Triangle")) ? QStringLiteral("square") : QStringLiteral("butt"); };
        const QString c = e.at("StrokeStartLineCap", e.at("StartLineCap")); if(!c.isEmpty()) a += QStringLiteral(" stroke-linecap=\"%1\"").arg(cap(c));
        const QString j = e.at("StrokeLineJoin", e.at("LineJoin"));
        if(!j.isEmpty()) a += QStringLiteral(" stroke-linejoin=\"%1\"").arg(j == QLatin1String("Round") ? QStringLiteral("round") : j == QLatin1String("Bevel") ? QStringLiteral("bevel") : QStringLiteral("miter"));
        if(e.has("StrokeMiterLimit") || e.has("MiterLimit")) a += QStringLiteral(" stroke-miterlimit=\"%1\"").arg(num(e.num("StrokeMiterLimit", e.num("MiterLimit", 10))));
        QVector<double> dash = numbers(e.at("StrokeDashArray"));
        if(dash.isEmpty()) if(const X* ds = prop(e, "DashStyle")) dash = numbers(ds->at("Dashes"));
        if(dash.isEmpty() && e.has("DashStyle")){ const QString d = e.at("DashStyle"); if(d.contains(QLatin1String("Dot"))) dash = {0, 2}; else if(d.contains(QLatin1String("Dash"))) dash = {2, 2}; }
        if(!dash.isEmpty()){ QStringList p; for(double v : dash) p << num(qMax(0.0, v) * width); a += QStringLiteral(" stroke-dasharray=\"%1\"").arg(p.join(QLatin1Char(' '))); }
        return a;
    }
    QString fillAttrs(const QString& fill, double fillOp, bool evenOdd){
        QString a = QStringLiteral(" fill=\"%1\"").arg(fill);
        if(fillOp < 1) a += QStringLiteral(" fill-opacity=\"%1\"").arg(num(fillOp));
        a += evenOdd ? QStringLiteral(" fill-rule=\"evenodd\"") : QStringLiteral(" fill-rule=\"nonzero\"");
        return a;
    }
    // The brushes an element names, in attribute or property-element form.
    QString brush(const X& e, const char* name, double* op){ return paint(e.at(name), prop(e, name), op); }

    QString element(const X& e, int depth){
        if(depth > 200 || ++elems > 200000) return QString();
        const QString n = e.n;
        if(n.contains(QLatin1Char('.'))) return QString();                    // property elements are read by their owners
        if(e.at("Visibility") == QLatin1String("Collapsed") || e.at("Visibility") == QLatin1String("Hidden")) return QString();
        const double w = e.num("Width", -1), h = e.num("Height", -1);
        // Placement: attached Canvas.Left/Top, then Margin, then the render transform.
        QString place;
        const double left = e.num("Canvas.Left", 0), top = e.num("Canvas.Top", 0);
        const QVector<double> margin = numbers(e.at("Margin"));
        const double mx = margin.size() >= 2 ? margin[0] : margin.size() == 1 ? margin[0] : 0, my = margin.size() >= 2 ? margin[1] : margin.size() == 1 ? margin[0] : 0;
        if(left != 0 || top != 0 || mx != 0 || my != 0) place = QStringLiteral("translate(%1 %2)").arg(num(left + mx), num(top + my));
        const QString rt = renderTransform(e, w, h);
        if(!rt.isEmpty()) place += QLatin1Char(' ') + rt;
        QString common;
        if(e.has("Opacity") && e.num("Opacity", 1) < 1) common += QStringLiteral(" opacity=\"%1\"").arg(num(qBound(0.0, e.num("Opacity", 1), 1.0)));
        if(!place.trimmed().isEmpty()) common += QStringLiteral(" transform=\"%1\"").arg(place.trimmed());
        double fop = 1, sop = 1;
        if(n == QLatin1String("Path")){
            bool eo; QString gx;
            QString d = geometry(e.at("Data"), prop(e, "Data"), &eo, &gx);
            if(d.isEmpty()) return QString();
            const QString fill = brush(e, "Fill", &fop), stroke = brush(e, "Stroke", &sop);
            const double sw = e.num("StrokeThickness", 1);
            // Stretch fits the geometry into the element's box.
            const QString stretch = e.at("Stretch", QStringLiteral("None"));
            if(stretch != QLatin1String("None") && w > 0 && h > 0){
                QPainterPath pp = parseSvgPathData(d); if(!gx.isEmpty()) pp = transformOf(gx).map(pp);
                const QRectF b = pp.boundingRect();
                if(b.width() > 0 || b.height() > 0){
                    const double inset = stroke == QLatin1String("none") ? 0 : sw / 2;
                    double sx = b.width() > 0 ? (w - 2 * inset) / b.width() : 1, sy = b.height() > 0 ? (h - 2 * inset) / b.height() : 1;
                    if(stretch == QLatin1String("Uniform")) sx = sy = qMin(sx, sy); else if(stretch == QLatin1String("UniformToFill")) sx = sy = qMax(sx, sy);
                    const double ox = (w - b.width() * sx) / 2, oy = (h - b.height() * sy) / 2;
                    pp = (QTransform::fromTranslate(-b.left(), -b.top()) * QTransform::fromScale(sx, sy) * QTransform::fromTranslate(stretch == QLatin1String("Fill") ? inset : ox, stretch == QLatin1String("Fill") ? inset : oy)).map(pp);
                    d = pathToD(pp); gx.clear();
                }
            }
            QString s = QStringLiteral("<path d=\"%1\"%2%3%4").arg(d, fillAttrs(fill, fop, eo), strokeAttrs(e, stroke, sop, sw), common);
            if(!gx.isEmpty()){ s = QStringLiteral("<g transform=\"%1\">").arg(gx) + s + QStringLiteral("/></g>"); return s; }
            return s + QStringLiteral("/>");
        }
        if(n == QLatin1String("Rectangle") || n == QLatin1String("Ellipse")){
            if(w <= 0 || h <= 0) return QString();
            const QString fill = brush(e, "Fill", &fop), stroke = brush(e, "Stroke", &sop); const double sw = e.num("StrokeThickness", 1);
            // WPF draws a shape's stroke inside its box.
            const double in = stroke == QLatin1String("none") ? 0 : sw / 2;
            if(n == QLatin1String("Ellipse")) return QStringLiteral("<ellipse cx=\"%1\" cy=\"%2\" rx=\"%3\" ry=\"%4\"%5%6%7/>").arg(num(w / 2), num(h / 2), num(qMax(0.0, w / 2 - in)), num(qMax(0.0, h / 2 - in)), fillAttrs(fill, fop, false), strokeAttrs(e, stroke, sop, sw), common);
            QString r = QStringLiteral("<rect x=\"%1\" y=\"%1\" width=\"%2\" height=\"%3\"").arg(num(in), num(qMax(0.0, w - 2 * in)), num(qMax(0.0, h - 2 * in)));
            if(e.num("RadiusX") > 0 || e.num("RadiusY") > 0) r += QStringLiteral(" rx=\"%1\" ry=\"%2\"").arg(num(e.num("RadiusX")), num(e.num("RadiusY", e.num("RadiusX"))));
            return r + fillAttrs(fill, fop, false) + strokeAttrs(e, stroke, sop, sw) + common + QStringLiteral("/>");
        }
        if(n == QLatin1String("Line")){
            const QString stroke = brush(e, "Stroke", &sop);
            return QStringLiteral("<line x1=\"%1\" y1=\"%2\" x2=\"%3\" y2=\"%4\" fill=\"none\"%5%6/>").arg(num(e.num("X1")), num(e.num("Y1")), num(e.num("X2")), num(e.num("Y2")), strokeAttrs(e, stroke, sop, e.num("StrokeThickness", 1)), common);
        }
        if(n == QLatin1String("Polyline") || n == QLatin1String("Polygon")){
            const QVector<double> v = numbers(e.at("Points")); if(v.size() < 4) return QString();
            QStringList pts; for(int i = 0; i + 1 < v.size(); i += 2) pts << num(v[i]) + QLatin1Char(',') + num(v[i + 1]);
            const QString fill = brush(e, "Fill", &fop), stroke = brush(e, "Stroke", &sop);
            return QStringLiteral("<%1 points=\"%2\"%3%4%5/>").arg(n.toLower(), pts.join(QLatin1Char(' ')), fillAttrs(fill, fop, e.at("FillRule") != QLatin1String("Nonzero")), strokeAttrs(e, stroke, sop, e.num("StrokeThickness", 1)), common);
        }
        if(n == QLatin1String("TextBlock") || n == QLatin1String("Label")){
            QString text = e.at("Text", e.at("Content")); for(const X& k : e.k) if(k.n == QLatin1String("Run")) text += k.at("Text", k.t); else if(k.n == QLatin1String("LineBreak")) text += QLatin1Char('\n');
            if(text.isEmpty()) text = e.t.trimmed();
            if(text.trimmed().isEmpty()) return QString();
            const double size = e.num("FontSize", 12);
            const QString fill = paint(e.at("Foreground", QStringLiteral("#FF000000")), prop(e, "Foreground"), &fop);
            QString style = QStringLiteral(" font-size=\"%1\" font-family=\"%2\"").arg(num(size), esc(e.at("FontFamily", QStringLiteral("Segoe UI")).section(QLatin1Char(','), 0, 0).trimmed()));
            const QString weight = e.at("FontWeight"); if(!weight.isEmpty() && weight != QLatin1String("Normal") && weight != QLatin1String("Regular")) style += QStringLiteral(" font-weight=\"%1\"").arg(weight.contains(QLatin1String("Bold")) || weight == QLatin1String("Black") || weight == QLatin1String("Heavy") ? QStringLiteral("bold") : QStringLiteral("normal"));
            if(e.at("FontStyle") == QLatin1String("Italic") || e.at("FontStyle") == QLatin1String("Oblique")) style += QStringLiteral(" font-style=\"italic\"");
            QString out = QStringLiteral("<text%1%2%3>").arg(style, fillAttrs(fill, fop, false), common);
            const QStringList lines = text.split(QLatin1Char('\n')); double y = size * 0.95;
            for(const QString& l : lines){ out += QStringLiteral("<tspan x=\"0\" y=\"%1\">%2</tspan>").arg(num(y), esc(l)); y += size * 1.33; }
            return out + QStringLiteral("</text>");
        }
        if(n == QLatin1String("Image")){
            const X* src = e.has("Source") ? resource(e.at("Source")) : prop(e, "Source");
            if(!src) return QString();
            QString inner = drawingContent(*src, depth + 1);
            if(inner.isEmpty()) return QString();
            // An image of a drawing scales it into the element's box, as Stretch Uniform does by default.
            if(w > 0 || h > 0){ const QRectF b = drawingBounds(*src);
                if(b.width() > 0 && b.height() > 0){ const double sx = w > 0 ? w / b.width() : h / b.height(), sy = h > 0 ? h / b.height() : sx; const double s = qMin(sx, sy);
                    inner = QStringLiteral("<g transform=\"scale(%1) translate(%2 %3)\">%4</g>").arg(num(s), num(-b.left()), num(-b.top()), inner); } }
            return QStringLiteral("<g%1>%2</g>").arg(common, inner);
        }
        if(n == QLatin1String("Viewbox")){
            QString inner; QRectF b;
            for(const X& k : e.k){ if(k.n.contains(QLatin1Char('.'))) continue; inner += element(k, depth + 1); const double kw = k.num("Width", 0), kh = k.num("Height", 0); if(kw > 0 && kh > 0) b = QRectF(0, 0, kw, kh); }
            if(inner.isEmpty()) return QString();
            if(w > 0 && h > 0 && b.width() > 0){ const double s = qMin(w / b.width(), h / b.height()); inner = QStringLiteral("<g transform=\"translate(%1 %2) scale(%3)\">%4</g>").arg(num((w - b.width() * s) / 2), num((h - b.height() * s) / 2), num(s), inner); }
            return QStringLiteral("<g%1>%2</g>").arg(common, inner);
        }
        if(n == QLatin1String("DrawingImage") || n == QLatin1String("DrawingGroup") || n == QLatin1String("GeometryDrawing") || n == QLatin1String("GlyphRunDrawing"))
            return drawingContent(e, depth + 1);
        // Containers: their background, then their children.
        QString inner;
        const X* bg = prop(e, "Background"); const QString bga = e.at("Background");
        if((bg || !bga.isEmpty()) && w > 0 && h > 0){
            const QString fill = paint(bga, bg, &fop);
            if(fill != QLatin1String("none")){ QString r = QStringLiteral("<rect width=\"%1\" height=\"%2\"").arg(num(w), num(h));
                if(e.has("CornerRadius")) r += QStringLiteral(" rx=\"%1\"").arg(num(numbers(e.at("CornerRadius")).value(0)));
                const QString bb = brush(e, "BorderBrush", &sop); const double bt = numbers(e.at("BorderThickness")).value(0);
                inner += r + fillAttrs(fill, fop, false) + strokeAttrs(e, bb, sop, bt) + QStringLiteral("/>"); }
        }
        for(const X& k : e.k) inner += element(k, depth + 1);
        if(inner.isEmpty()) return QString();
        QString clip;
        if(const X* c = prop(e, "Clip")){ bool eo; QString gx; const QString d = geometry(QString(), c, &eo, &gx); if(!d.isEmpty()){ const QString id = QStringLiteral("xc%1").arg(++ids); defs += QStringLiteral("<clipPath id=\"%1\"><path d=\"%2\"%3/></clipPath>").arg(id, d, gx.isEmpty() ? QString() : QStringLiteral(" transform=\"%1\"").arg(gx)); clip = QStringLiteral(" clip-path=\"url(#%1)\"").arg(id); } }
        return QStringLiteral("<g%1%2>%3</g>").arg(common, clip, inner);
    }

    // ---- Drawings ----
    QString drawingContent(const X& e, int depth){
        if(depth > 200 || ++elems > 200000) return QString();
        const QString n = e.n;
        if(n == QLatin1String("DrawingImage")){ const X* d = prop(e, "Drawing"); if(!d && e.has("Drawing")) d = resource(e.at("Drawing")); if(!d) for(const X& k : e.k) if(!k.n.contains(QLatin1Char('.'))) d = &k; return d ? drawingContent(*d, depth + 1) : QString(); }
        if(n == QLatin1String("DrawingGroup")){
            QString inner; const X* list = &e; if(const X* c = propEl(e, "Children")) list = c;
            for(const X& k : list->k) if(!k.n.contains(QLatin1Char('.'))) inner += drawingContent(k, depth + 1);
            if(inner.isEmpty()) return QString();
            QString attrs;
            QString t = e.has("Transform") ? matrix(e.at("Transform")) : QString(); if(t.isEmpty()) if(const X* tr = prop(e, "Transform")) t = transformEl(*tr);
            if(!t.isEmpty()) attrs += QStringLiteral(" transform=\"%1\"").arg(t);
            if(e.has("Opacity") && e.num("Opacity", 1) < 1) attrs += QStringLiteral(" opacity=\"%1\"").arg(num(qBound(0.0, e.num("Opacity", 1), 1.0)));
            bool eo; QString gx; const QString cd = geometry(e.at("ClipGeometry"), prop(e, "ClipGeometry"), &eo, &gx);
            if(!cd.isEmpty()){ const QString id = QStringLiteral("xc%1").arg(++ids); defs += QStringLiteral("<clipPath id=\"%1\"><path d=\"%2\"%3/></clipPath>").arg(id, cd, gx.isEmpty() ? QString() : QStringLiteral(" transform=\"%1\"").arg(gx));
                // WPF clips first and transforms last, so the clip moves with the group.
                return QStringLiteral("<g%2><g clip-path=\"url(#%1)\">%3</g></g>").arg(id, attrs, inner); }
            return QStringLiteral("<g%1>%2</g>").arg(attrs, inner);
        }
        if(n == QLatin1String("GeometryDrawing")){
            bool eo; QString gx; const QString d = geometry(e.at("Geometry"), prop(e, "Geometry"), &eo, &gx);
            if(d.isEmpty()) return QString();
            double fop = 1, sop = 1; const QString fill = paint(e.at("Brush"), prop(e, "Brush"), &fop);
            const X* pen = prop(e, "Pen"); if(!pen && e.has("Pen")) pen = resource(e.at("Pen"));
            QString stroke = QStringLiteral(" stroke=\"none\"");
            if(pen){ const QString sb = paint(pen->at("Brush"), prop(*pen, "Brush"), &sop); stroke = strokeAttrs(*pen, sb, sop, pen->num("Thickness", 1)); }
            const QString s = QStringLiteral("<path d=\"%1\"%2%3/>").arg(d, fillAttrs(fill, fop, eo), stroke);
            return gx.isEmpty() ? s : QStringLiteral("<g transform=\"%1\">%2</g>").arg(gx, s);
        }
        if(n == QLatin1String("GlyphRunDrawing")){
            const X* run = prop(e, "GlyphRun"); if(!run && e.has("GlyphRun")) run = resource(e.at("GlyphRun")); if(!run) return QString();
            const QString chars = run->at("Characters"); if(chars.isEmpty()) return QString();
            double fop = 1; const QString fill = paint(e.at("ForegroundBrush"), prop(e, "ForegroundBrush"), &fop);
            const QPointF o = pointOf(run->at("BaselineOrigin")); const double size = run->num("FontRenderingEmSize", 12);
            const QVector<double> adv = numbers(run->at("AdvanceWidths"));
            // The face from its file's name: ARIALBD.TTF is Arial, bold.
            QString face = QStringLiteral("Segoe UI"), extra;
            if(const X* tf = prop(*run, "GlyphTypeface")){
                QString f = tf->at("FontUri").section(QLatin1Char('\\'), -1).section(QLatin1Char('/'), -1).section(QLatin1Char('.'), 0, 0).toUpper();
                static const QHash<QString, QString> known = { {QStringLiteral("ARIAL"), QStringLiteral("Arial")}, {QStringLiteral("ARIALBD"), QStringLiteral("Arial|b")}, {QStringLiteral("ARIALI"), QStringLiteral("Arial|i")},
                    {QStringLiteral("SEGOEUI"), QStringLiteral("Segoe UI")}, {QStringLiteral("SEGOEUIB"), QStringLiteral("Segoe UI|b")}, {QStringLiteral("TIMES"), QStringLiteral("Times New Roman")}, {QStringLiteral("TIMESBD"), QStringLiteral("Times New Roman|b")},
                    {QStringLiteral("VERDANA"), QStringLiteral("Verdana")}, {QStringLiteral("VERDANAB"), QStringLiteral("Verdana|b")}, {QStringLiteral("TAHOMA"), QStringLiteral("Tahoma")}, {QStringLiteral("CALIBRI"), QStringLiteral("Calibri")}, {QStringLiteral("CALIBRIB"), QStringLiteral("Calibri|b")},
                    {QStringLiteral("COUR"), QStringLiteral("Courier New")}, {QStringLiteral("CONSOLA"), QStringLiteral("Consolas")} };
                const QString k = known.value(f);
                if(!k.isEmpty()){ face = k.section(QLatin1Char('|'), 0, 0); if(k.endsWith(QLatin1String("|b"))) extra = QStringLiteral(" font-weight=\"bold\""); else if(k.endsWith(QLatin1String("|i"))) extra = QStringLiteral(" font-style=\"italic\""); }
                else if(!f.isEmpty()) face = f.left(1) + f.mid(1).toLower();
            }
            QStringList xs; double x = o.x(); for(int i = 0; i < chars.size(); ++i){ xs << num(x); x += adv.value(i, size * 0.55); }
            return QStringLiteral("<text x=\"%1\" y=\"%2\" font-size=\"%3\" font-family=\"%4\"%5%6>%7</text>").arg(xs.join(QLatin1Char(' ')), num(o.y()), num(size), esc(face), extra, fillAttrs(fill, fop, false), esc(chars));
        }
        return element(e, depth + 1);
    }
    // A drawing's extent: its clip, else its geometry's bounds (for laying out and scaling images).
    QRectF drawingBounds(const X& e){
        QRectF b;
        std::function<void(const X&, const QTransform&, int)> walk = [&](const X& d, const QTransform& t, int depth){
            if(depth > 100) return;
            if(d.n == QLatin1String("DrawingGroup")){
                QTransform m = t; QString tr = d.has("Transform") ? matrix(d.at("Transform")) : QString(); if(tr.isEmpty()) if(const X* x = prop(d, "Transform")) tr = transformEl(*x);
                if(!tr.isEmpty()) m = svgTransform(tr) * t;
                bool eo; QString gx; const QString cd = geometry(d.at("ClipGeometry"), prop(d, "ClipGeometry"), &eo, &gx);
                if(!cd.isEmpty()){ b = b.united(m.map(parseSvgPathData(cd)).boundingRect()); return; }
                const X* list = &d; if(const X* c = propEl(d, "Children")) list = c;
                for(const X& k : list->k) if(!k.n.contains(QLatin1Char('.'))) walk(k, m, depth + 1);
            } else if(d.n == QLatin1String("DrawingImage")){ const X* x = prop(d, "Drawing"); if(!x) for(const X& k : d.k) if(!k.n.contains(QLatin1Char('.'))) x = &k; if(x) walk(*x, t, depth + 1); }
            else if(d.n == QLatin1String("GeometryDrawing")){ bool eo; QString gx; const QString g = geometry(d.at("Geometry"), prop(d, "Geometry"), &eo, &gx); if(!g.isEmpty()){ QPainterPath p = parseSvgPathData(g); if(!gx.isEmpty()) p = transformOf(gx).map(p); b = b.united(t.map(p).boundingRect()); } }
        };
        walk(e, QTransform(), 0);
        return b;
    }
};

} // namespace

QString xamlToSvg(const uint8_t* p, int64_t n){
    if(!p || n <= 0 || n > (int64_t(1) << 28)) return QString();
    const QByteArray bytes(reinterpret_cast<const char*>(p), int(n));
    if(!bytes.contains("xaml") && !bytes.contains("Canvas") && !bytes.contains("DrawingImage") && !bytes.contains("DrawingGroup")) return QString();
    // Fragments (a resource copied out of its dictionary) declare no namespaces; give them a dictionary to sit in.
    QByteArray xml = bytes;
    if(!xml.contains("xmlns")){
        int at = 0; if(xml.startsWith("<?xml")){ const int e = int(xml.indexOf("?>")); at = e < 0 ? 0 : e + 2; }
        xml = xml.left(at) + "<ResourceDictionary xmlns=\"http://schemas.microsoft.com/winfx/2006/xaml/presentation\" xmlns:x=\"http://schemas.microsoft.com/winfx/2006/xaml\">" + xml.mid(at) + "</ResourceDictionary>";
    }
    const X doc = parseXml(xml);
    if(doc.k.isEmpty()) return QString();
    const X& root = doc.k.first();
    Converter c; c.collect(root);
    QString body; double width = 0, height = 0;
    if(root.n == QLatin1String("ResourceDictionary")){
        // A dictionary of images: each drawing (or canvas) in a cell of a sheet, in the order they're written.
        QVector<QPair<QString, QRectF>> items;
        // When the dictionary has images, the groups and geometries they're built from aren't shown again.
        bool hasImages = false; for(const X& k : root.k) if(k.n == QLatin1String("DrawingImage")) hasImages = true;
        for(const X& k : root.k){
            if(k.n.contains(QLatin1Char('.'))) continue;
            if(hasImages && (k.n == QLatin1String("DrawingGroup") || k.n == QLatin1String("GeometryDrawing"))) continue;
            QString svg; QRectF b;
            if(k.n == QLatin1String("DrawingImage") || k.n == QLatin1String("DrawingGroup") || k.n == QLatin1String("GeometryDrawing")){ svg = c.drawingContent(k, 0); b = c.drawingBounds(k); }
            else if(k.n == QLatin1String("Canvas") || k.n == QLatin1String("Viewbox") || k.n == QLatin1String("Path") || k.n == QLatin1String("Grid")){ svg = c.element(k, 0); b = QRectF(0, 0, qMax(1.0, k.num("Width", 48)), qMax(1.0, k.num("Height", 48))); }
            if(!svg.isEmpty()) items << qMakePair(svg, b.isValid() ? b : QRectF(0, 0, 48, 48));
            if(items.size() >= 2000) break;
        }
        if(items.isEmpty()) return QString();
        double cell = 0; for(const auto& it : items) cell = qMax(cell, qMax(it.second.width(), it.second.height()));
        cell = qMax(1.0, cell); const double pad = cell * 0.25;
        const int cols = qMax(1, int(std::ceil(std::sqrt(double(items.size())))));
        for(int i = 0; i < items.size(); ++i){
            const QRectF& b = items[i].second;
            const double x = (i % cols) * (cell + pad) + (cell - b.width()) / 2 - b.left(), y = (i / cols) * (cell + pad) + (cell - b.height()) / 2 - b.top();
            body += QStringLiteral("<g transform=\"translate(%1 %2)\">%3</g>").arg(num(x), num(y), items[i].first);
        }
        width = cols * (cell + pad) - pad; height = ((items.size() + cols - 1) / cols) * (cell + pad) - pad;
    } else if(root.n == QLatin1String("DrawingImage") || root.n == QLatin1String("DrawingGroup")){
        body = c.drawingContent(root, 0); const QRectF b = c.drawingBounds(root);
        if(b.isValid()){ body = QStringLiteral("<g transform=\"translate(%1 %2)\">%3</g>").arg(num(-b.left()), num(-b.top()), body); width = b.width(); height = b.height(); }
    } else {
        body = c.element(root, 0);
        width = root.num("Width", 0); height = root.num("Height", 0);             // without a size, the SVG importer fits the content
    }
    if(body.isEmpty()) return QString();
    QString svg = QStringLiteral("<svg xmlns=\"http://www.w3.org/2000/svg\"");
    if(width > 0 && height > 0) svg += QStringLiteral(" width=\"%1\" height=\"%2\" viewBox=\"0 0 %1 %2\"").arg(num(width), num(height));
    svg += QLatin1Char('>');
    if(!c.defs.isEmpty()) svg += QStringLiteral("<defs>") + c.defs + QStringLiteral("</defs>");
    return svg + body + QStringLiteral("</svg>");
}

} // namespace xara
