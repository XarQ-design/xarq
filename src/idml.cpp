// InDesign Markup Language (IDML): a zip of XML parts that describes an InDesign document. designmap.xml lists the
// spreads, master spreads and stories; Resources/Graphic.xml holds the swatches (colours, tints, gradients) and
// Resources/Styles.xml the paragraph, character and object styles. Each spread places its pages and page items
// (rectangles, ovals, polygons, lines, groups, text frames, placed images) through nested affine transforms in
// points; each page becomes a XarQ page, its master's items drawn beneath its own. Text frames take their story's
// text with its styles resolved; frames a story threads through become a chain of linked frames. CMYK swatches go
// through the FOGRA39 profile when Little-CMS is there. Hidden layers stay hidden; placed images are embedded
// ones, or linked files found next to the document.
#include "prepress.h"
#include "xmltree.h"
#include "icc.h"
#include "rasterextra.h"
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QFontMetricsF>
#include <QHash>
#include <QPainterPath>
#include <QUrl>
#include <QtMath>
#include <functional>

namespace xara {
namespace {

using xmltree::X;
using xmltree::parseXml;
using xmltree::find;

constexpr double kPx = 96.0 / 72.0;                                              // points to XarQ's pixels

// ---- Swatches ------------------------------------------------------------------------------------------------
struct Swatch { bool none = false; QColor colour; QVector<GradStop> stops; bool radial = false; bool gradient = false; };

QColor cmykToRgb(double c, double m, double y, double k){
    static const IccToSrgb* fogra = []() -> IccToSrgb* {
        QFile f(QStringLiteral(":/xarq/assets/icc/FOGRA39L_coated.icc"));
        if(!f.open(QIODevice::ReadOnly)) return nullptr;
        auto* x = new IccToSrgb(f.readAll(), 4);
        if(!x->ok()){ delete x; return nullptr; }
        return x;
    }();
    auto ink = [](double v){ return uchar(qBound(0, qRound(v * 2.55), 255)); };
    if(fogra){ const uchar in[4] = {ink(c), ink(m), ink(y), ink(k)}; uchar out[3]; fogra->convert(in, out, 1); return QColor(out[0], out[1], out[2]); }
    auto ch = [&](double v){ return qBound(0, qRound(255 * (1 - v / 100) * (1 - k / 100)), 255); };
    return QColor(ch(c), ch(m), ch(y));
}

struct Swatches {
    QHash<QString, const X*> byId;
    QHash<QString, Swatch> cache;
    void add(const X& root){ if(const X* g = root.c("Graphic")) for(const X& e : g->k) if(e.has("Self")) byId.insert(e.at("Self"), &e); }
    QColor colourOf(const X& e, int depth){
        const QString space = e.at("Space"); const QStringList v = e.at("ColorValue").split(QLatin1Char(' '), Qt::SkipEmptyParts);
        auto n = [&](int i){ return v.value(i).toDouble(); };
        if(e.at("Model") == QLatin1String("Registration")) return Qt::black;
        if(space == QLatin1String("RGB") && v.size() >= 3) return QColor(qBound(0, qRound(n(0)), 255), qBound(0, qRound(n(1)), 255), qBound(0, qRound(n(2)), 255));
        if(space == QLatin1String("CMYK") && v.size() >= 4) return cmykToRgb(n(0), n(1), n(2), n(3));
        if(space == QLatin1String("LAB") && v.size() >= 3){
            // CIE L*a*b* (D50) to sRGB, through XYZ.
            const double fy = (n(0) + 16) / 116, fx = fy + n(1) / 500, fz = fy - n(2) / 200;
            auto inv = [](double f){ return f > 6.0 / 29 ? f * f * f : 3 * (6.0 / 29) * (6.0 / 29) * (f - 4.0 / 29); };
            double X = 0.9642 * inv(fx), Y = inv(fy), Z = 0.8249 * inv(fz);
            // Bradford D50 → D65, then XYZ → linear sRGB.
            const double x2 = 0.9555766 * X - 0.0230393 * Y + 0.0631636 * Z, y2 = -0.0282895 * X + 1.0099416 * Y + 0.0210077 * Z, z2 = 0.0122982 * X - 0.0204830 * Y + 1.3299098 * Z;
            const double r = 3.2404542 * x2 - 1.5371385 * y2 - 0.4985314 * z2, g = -0.9692660 * x2 + 1.8760108 * y2 + 0.0415560 * z2, b = 0.0556434 * x2 - 0.2040259 * y2 + 1.0572252 * z2;
            auto s = [](double c){ c = qBound(0.0, c, 1.0); return qRound(255 * (c <= 0.0031308 ? 12.92 * c : 1.055 * std::pow(c, 1 / 2.4) - 0.055)); };
            return QColor(s(r), s(g), s(b));
        }
        if(const X* base = byId.value(e.at("BaseColor")); base && depth < 8) return get(base->at("Self"), depth + 1).colour;
        return Qt::black;
    }
    Swatch get(const QString& id, int depth = 0){
        if(id.isEmpty() || id == QLatin1String("Swatch/None") || id == QLatin1String("n")){ Swatch s; s.none = true; return s; }
        auto it = cache.find(id); if(it != cache.end()) return it.value();
        Swatch s;
        const X* e = byId.value(id);
        if(!e){ s.colour = id == QLatin1String("Color/Paper") ? QColor(Qt::white) : QColor(Qt::black); }
        else if(e->n == QLatin1String("Color")) s.colour = colourOf(*e, depth);
        else if(e->n == QLatin1String("Tint")){                                // a tint of a base colour, mixed toward paper
            const Swatch base = depth < 8 ? get(e->at("BaseColor"), depth + 1) : Swatch();
            const double t = e->num("TintValue", 100) / 100;
            s = base; s.colour = QColor(qRound(255 - (255 - base.colour.red()) * t), qRound(255 - (255 - base.colour.green()) * t), qRound(255 - (255 - base.colour.blue()) * t));
        } else if(e->n == QLatin1String("Gradient")){
            s.gradient = true; s.radial = e->at("Type") == QLatin1String("Radial");
            for(const X& st : e->k) if(st.n == QLatin1String("GradientStop")) s.stops << GradStop{qBound(0.0, st.num("Location") / 100, 1.0), depth < 8 ? get(st.at("StopColor"), depth + 1).colour : QColor(Qt::black)};
            if(s.stops.isEmpty()) s.stops = { {0, Qt::white}, {1, Qt::black} };
            s.colour = s.stops.first().color;
        } else if(e->n == QLatin1String("MixedInk") || e->n == QLatin1String("Swatch")) s.none = e->at("Self") == QLatin1String("Swatch/None");
        else s.colour = Qt::black;
        cache.insert(id, s);
        return s;
    }
};
QColor tinted(const QColor& c, double tint){                                    // tint in percent; -1 = the swatch as is
    if(tint < 0 || tint >= 100) return c;
    const double t = qMax(0.0, tint) / 100;
    return QColor(qRound(255 - (255 - c.red()) * t), qRound(255 - (255 - c.green()) * t), qRound(255 - (255 - c.blue()) * t), c.alpha());
}

// ---- Styles ---------------------------------------------------------------------------------------------------
// A style's attributes as written, with its based-on chain merged in; properties (child elements under
// <Properties>) are kept alongside under their element names.
struct Attrs { QHash<QString, QString> v; QString get(const char* k) const { return v.value(QLatin1String(k)); } bool has(const char* k) const { return v.contains(QLatin1String(k)); } };
struct Styles {
    QHash<QString, const X*> byId;
    QHash<QString, Attrs> resolved;
    void add(const X& root){
        std::function<void(const X&)> walk = [&](const X& e){ for(const X& k : e.k){ if(k.has("Self") && (k.n.endsWith(QLatin1String("Style")))) byId.insert(k.at("Self"), &k); walk(k); } };
        if(const X* s = root.c("Styles")) walk(*s);
    }
    static void merge(const X& e, Attrs& a){
        for(const auto& p : e.a) if(p.first != QLatin1String("Self") && p.first != QLatin1String("Name")) a.v.insert(p.first, p.second);
        if(const X* pr = e.c("Properties")) for(const X& k : pr->k) if(k.n != QLatin1String("BasedOn")) a.v.insert(k.n, k.t);
    }
    Attrs get(const QString& id, int depth = 0){
        auto it = resolved.find(id); if(it != resolved.end()) return it.value();
        Attrs a; const X* e = byId.value(id);
        if(e && depth < 16){
            const X* based = e->c("Properties", "BasedOn");
            QString parent = based ? based->t : QString();
            if(!parent.isEmpty() && parent != id && !parent.endsWith(QLatin1String("[No paragraph style]")) && !parent.endsWith(QLatin1String("[No character style]"))) a = get(parent, depth + 1);
            else if(!parent.isEmpty() && parent != id) a = get(parent, depth + 1);
            merge(*e, a);
        }
        resolved.insert(id, a);
        return a;
    }
};

// ---- Geometry -------------------------------------------------------------------------------------------------
QTransform itemTransform(const X& e){
    const QStringList v = e.at("ItemTransform").split(QLatin1Char(' '), Qt::SkipEmptyParts);
    if(v.size() != 6) return QTransform();
    return QTransform(v[0].toDouble(), v[1].toDouble(), v[2].toDouble(), v[3].toDouble(), v[4].toDouble(), v[5].toDouble());
}
// A part's element of this name: inside the package element that wraps it (which has the same local name).
const X* inner(const X& root, const char* name){ const X* o = root.c(name); if(o) if(const X* i = o->c(name)) return i; return o; }
QPointF pointOf(const QString& s){ const QStringList v = s.split(QLatin1Char(' '), Qt::SkipEmptyParts); return v.size() >= 2 ? QPointF(v[0].toDouble(), v[1].toDouble()) : QPointF(); }
// The item's outline in its own coordinates: one or more paths of anchors with their direction handles.
QPainterPath pathGeometry(const X& e, bool* open = nullptr){
    QPainterPath p; if(open) *open = false;
    const X* pg = e.c("Properties", "PathGeometry"); if(!pg) return p;
    for(const X& gp : pg->k){
        if(gp.n != QLatin1String("GeometryPathType")) continue;
        const X* arr = gp.c("PathPointArray"); if(!arr) continue;
        struct Pt { QPointF a, l, r; };
        QVector<Pt> pts;
        for(const X& pt : arr->k) if(pt.n == QLatin1String("PathPointType")) pts << Pt{pointOf(pt.at("Anchor")), pointOf(pt.at("LeftDirection", pt.at("Anchor"))), pointOf(pt.at("RightDirection", pt.at("Anchor")))};
        if(pts.isEmpty()) continue;
        const bool isOpen = gp.flag("PathOpen");
        if(open && isOpen) *open = true;
        p.moveTo(pts[0].a);
        auto seg = [&](const Pt& a, const Pt& b){ if(a.r == a.a && b.l == b.a) p.lineTo(b.a); else p.cubicTo(a.r, b.l, b.a); };
        for(int i = 1; i < pts.size(); ++i) seg(pts[i - 1], pts[i]);
        if(!isOpen){ if(pts.size() > 1) seg(pts.last(), pts.first()); p.closeSubpath(); }
    }
    return p;
}

// ---- Stories --------------------------------------------------------------------------------------------------
struct Para { QString text; QVector<TextRun> runs; int align = 0; double left = 0, right = 0, first = 0, before = 0, after = 0, leading = -1, size = 12; };
int alignOf(const QString& j){
    if(j == QLatin1String("CenterAlign") || j == QLatin1String("CenterJustified")) return 1;
    if(j == QLatin1String("RightAlign") || j == QLatin1String("RightJustified") || j == QLatin1String("AwayFromBindingSide")) return 2;
    if(j == QLatin1String("LeftJustified") || j == QLatin1String("FullyJustified")) return 3;
    return 0;
}
QFont fontOf(const Attrs& a){
    QString family = a.get("AppliedFont"); if(family.isEmpty()) family = QStringLiteral("Minion Pro");
    const QString style = a.get("FontStyle");
    QFont f(family);
    const double size = a.has("PointSize") ? a.get("PointSize").toDouble() : 12;
    f.setPixelSize(qMax(1, qRound(size * kPx)));
    const QString s = style.toLower();
    if(s.contains(QLatin1String("black")) || s.contains(QLatin1String("heavy"))) f.setWeight(QFont::Black);
    else if(s.contains(QLatin1String("extrabold")) || s.contains(QLatin1String("extra bold"))) f.setWeight(QFont::ExtraBold);
    else if(s.contains(QLatin1String("semibold")) || s.contains(QLatin1String("demi"))) f.setWeight(QFont::DemiBold);
    else if(s.contains(QLatin1String("bold"))) f.setWeight(QFont::Bold);
    else if(s.contains(QLatin1String("medium"))) f.setWeight(QFont::Medium);
    else if(s.contains(QLatin1String("light"))) f.setWeight(QFont::Light);
    else if(s.contains(QLatin1String("thin"))) f.setWeight(QFont::Thin);
    if(s.contains(QLatin1String("italic")) || s.contains(QLatin1String("oblique"))) f.setItalic(true);
    if(a.get("Underline") == QLatin1String("true")) f.setUnderline(true);
    if(a.get("StrikeThru") == QLatin1String("true")) f.setStrikeOut(true);
    if(a.get("Capitalization") == QLatin1String("AllCaps")) f.setCapitalization(QFont::AllUppercase);
    else if(a.get("Capitalization") == QLatin1String("SmallCaps")) f.setCapitalization(QFont::SmallCaps);
    if(a.has("Tracking")) f.setLetterSpacing(QFont::AbsoluteSpacing, a.get("Tracking").toDouble() / 1000 * size * kPx);
    return f;
}

struct Story { QVector<Para> paras; int tables = 0; };

// ---- The document ---------------------------------------------------------------------------------------------
struct Page { QString id, master; QRectF spreadRect; QTransform toSpread; int docIndex = -1; int indexInSpread = 0, spreadPages = 1; };

struct Importer {
    const QMap<QString, QByteArray>& zip; QString baseDir; IdmlImportStats* st;
    QHash<QString, X> parts;
    Swatches sw; Styles styles;
    QHash<QString, bool> hiddenLayer;
    QHash<QString, Story> stories;
    Importer(const QMap<QString, QByteArray>& z, const QString& base, IdmlImportStats* s) : zip(z), baseDir(base), st(s) {}

    const X& part(const QString& path){
        auto it = parts.find(path); if(it != parts.end()) return it.value();
        QByteArray b = zip.value(path);
        if(b.isEmpty()) for(auto i = zip.constBegin(); i != zip.constEnd(); ++i) if(i.key().compare(path, Qt::CaseInsensitive) == 0){ b = i.value(); break; }
        return parts.insert(path, parseXml(b)).value();
    }

    // A story's paragraphs, with paragraph style, then character style, then local attributes resolved.
    Story readStory(const QString& path){
        Story s;
        const X& root = part(path);
        const X* story = inner(root, "Story"); if(!story) return s;
        Para cur; bool open = false;
        auto finishPara = [&](){ s.paras << cur; Para next; next.align = cur.align; next.left = cur.left; next.right = cur.right; next.first = cur.first; next.before = cur.before; next.after = cur.after; next.leading = cur.leading; next.size = cur.size; cur = next; open = false; };
        std::function<void(const X&, const Attrs&, const Attrs&)> walk = [&](const X& e, const Attrs& pAttrs, const Attrs& cAttrs){
            for(const X& k : e.k){
                if(k.n == QLatin1String("ParagraphStyleRange")){
                    Attrs a = styles.get(k.at("AppliedParagraphStyle")); Styles::merge(k, a);
                    walk(k, a, Attrs());
                } else if(k.n == QLatin1String("CharacterStyleRange")){
                    Attrs a = pAttrs; const Attrs cs = styles.get(k.at("AppliedCharacterStyle"));
                    for(auto it = cs.v.constBegin(); it != cs.v.constEnd(); ++it) a.v.insert(it.key(), it.value());
                    Styles::merge(k, a);
                    walk(k, pAttrs, a);
                } else if(k.n == QLatin1String("Content") || k.n == QLatin1String("Br")){
                    const Attrs& a = cAttrs.v.isEmpty() ? pAttrs : cAttrs;
                    if(!open){
                        cur.align = alignOf(pAttrs.get("Justification"));
                        cur.left = pAttrs.get("LeftIndent").toDouble() * kPx; cur.right = pAttrs.get("RightIndent").toDouble() * kPx;
                        cur.first = pAttrs.get("FirstLineIndent").toDouble() * kPx;
                        cur.before = pAttrs.get("SpaceBefore").toDouble() * kPx; cur.after = pAttrs.get("SpaceAfter").toDouble() * kPx;
                        open = true;
                    }
                    if(k.n == QLatin1String("Br")){ finishPara(); continue; }
                    QString text = k.t;
                    text.replace(QChar(0x2028), QLatin1Char('\n'));                       // forced line break
                    text.remove(QChar(0xFEFF));
                    if(text.isEmpty()) continue;
                    TextRun r; r.start = int(cur.text.size()); r.len = int(text.size()); r.font = fontOf(a);
                    const QString fill = a.has("FillColor") ? a.get("FillColor") : QStringLiteral("Color/Black");
                    const Swatch fs = sw.get(fill);
                    r.color = fs.none ? QColor(0, 0, 0, 0) : tinted(fs.colour, a.has("FillTint") ? a.get("FillTint").toDouble() : -1);
                    if(a.has("BaselineShift")) r.baseline = a.get("BaselineShift").toDouble() * kPx;
                    cur.size = a.has("PointSize") ? a.get("PointSize").toDouble() : cur.size;
                    const QString lead = a.get("Leading");
                    if(!lead.isEmpty() && lead != QLatin1String("Auto")) cur.leading = qMax(cur.leading, lead.toDouble());
                    cur.text += text; cur.runs << r;
                } else if(k.n == QLatin1String("Table")){ ++s.tables; }
                else if(k.n == QLatin1String("Properties") || k.n == QLatin1String("Footnote") || k.n == QLatin1String("Note")) {}
                else walk(k, pAttrs, cAttrs);                                       // XML elements, hyperlinks, changes
            }
        };
        walk(*story, Attrs(), Attrs());
        if(open || !cur.text.isEmpty()) s.paras << cur;
        return s;
    }
    Story& story(const QString& id){
        auto it = stories.find(id); if(it != stories.end()) return it.value();
        return stories.insert(id, readStory(QStringLiteral("Stories/Story_%1.xml").arg(id))).value();
    }

    // ---- Page items ----
    struct Item { Shape shape; QPointF centre; QString self, story, next, prev; bool textFrame = false; };

    void applyLook(const X& e, Shape& s, bool openPath){
        Attrs a = styles.get(e.at("AppliedObjectStyle")); Styles::merge(e, a);
        // Fill.
        const Swatch f = sw.get(a.has("FillColor") ? a.get("FillColor") : QStringLiteral("Swatch/None"));
        const double fillTint = a.has("FillTint") ? a.get("FillTint").toDouble() : -1;
        if(f.none || openPath) s.fill.type = FillType::None;
        else if(f.gradient){
            s.fill.type = f.radial ? FillType::Radial : FillType::Linear; s.fill.stops = f.stops;
            const QRectF b = s.path.boundingRect();
            const QPointF start = a.has("GradientFillStart") ? pointOf(a.get("GradientFillStart")) : QPointF(b.left(), b.center().y());
            double len = a.get("GradientFillLength").toDouble(); const double ang = qDegreesToRadians(a.get("GradientFillAngle").toDouble());
            if(len <= 0) len = f.radial ? qMax(b.width(), b.height()) / 2 : b.width();
            if(f.radial){ const QPointF c = a.has("GradientFillStart") ? start : b.center(); s.fill.p0 = c; s.fill.p1 = c + QPointF(len, 0); s.fill.p2 = c + QPointF(0, len); }
            else { s.fill.p0 = start; s.fill.p1 = start + QPointF(std::cos(ang), -std::sin(ang)) * len; s.fill.p2 = s.fill.p0 + QPointF(std::sin(ang), std::cos(ang)) * len; }
        } else { s.fill.type = FillType::Solid; s.fill.color = tinted(f.colour, fillTint); }
        // Stroke.
        const Swatch k = sw.get(a.has("StrokeColor") ? a.get("StrokeColor") : QStringLiteral("Swatch/None"));
        const double weight = a.has("StrokeWeight") ? a.get("StrokeWeight").toDouble() : 1;
        if(k.none || weight <= 0) s.stroke.enabled = false;
        else {
            s.stroke.enabled = true; s.stroke.color = tinted(k.gradient ? k.stops.first().color : k.colour, a.has("StrokeTint") ? a.get("StrokeTint").toDouble() : -1);
            s.stroke.width = weight * kPx;
            const QString cap = a.get("EndCap"), join = a.get("EndJoin");
            s.stroke.cap = cap == QLatin1String("RoundEndCap") ? Qt::RoundCap : cap == QLatin1String("ProjectingEndCap") ? Qt::SquareCap : Qt::FlatCap;
            s.stroke.join = join == QLatin1String("RoundEndJoin") ? Qt::RoundJoin : join == QLatin1String("BevelEndJoin") ? Qt::BevelJoin : Qt::MiterJoin;
            const QString type = a.get("StrokeType");
            if(type.contains(QLatin1String("Dashed"))) s.stroke.dashes = {4, 2};
            else if(type.contains(QLatin1String("Dotted"))) s.stroke.dashes = {0.5, 2};
            if(!s.stroke.dashes.isEmpty()) s.stroke.cap = type.contains(QLatin1String("Dotted")) ? Qt::RoundCap : s.stroke.cap;
            auto arrow = [](const QString& v){ return v.isEmpty() || v == QLatin1String("None") ? 0 : v.contains(QLatin1String("Circle")) ? -5 : v.contains(QLatin1String("Bar")) ? -8 : -2; };
            s.stroke.startArrow = arrow(a.get("LeftLineEnd")); s.stroke.endArrow = arrow(a.get("RightLineEnd"));
        }
        // Opacity.
        if(const X* ts = e.c("TransparencySetting")) if(const X* bs = ts->c("BlendingSetting")) if(bs->has("Opacity")) s.opacity = qBound(0.0, bs->num("Opacity", 100) / 100, 1.0);
        if(!e.flag("Visible", true)) s.visible = false;
    }

    // An image placed in a frame: its pixels (embedded, or the linked file if it can be found) mapped through its
    // own transform, clipped by the frame.
    bool placeImage(const X& frame, const X& img, Shape& s){
        QByteArray bytes;
        if(const X* c = img.c("Properties", "Contents")) bytes = QByteArray::fromBase64(c->t.trimmed().toLatin1());
        if(bytes.isEmpty()) if(const X* link = img.c("Link")){
            const QString uri = link->at("LinkResourceURI");
            QString path = uri.startsWith(QLatin1String("file:")) ? QUrl(uri).toLocalFile() : uri;
            if(path.isEmpty()) path = QUrl::fromPercentEncoding(uri.mid(uri.indexOf(QLatin1Char(':')) + 1).toUtf8());
            QStringList tries{path};
            const QString name = QFileInfo(path).fileName();
            if(!baseDir.isEmpty() && !name.isEmpty()) tries << QDir(baseDir).filePath(name) << QDir(baseDir).filePath(QStringLiteral("Links/") + name);
            for(const QString& t : tries){ if(t.isEmpty()) continue; QFile f(t); if(f.size() > 0 && f.size() < (qint64(1) << 30) && f.open(QIODevice::ReadOnly)){ bytes = f.readAll(); break; } }
        }
        QImage im; if(!bytes.isEmpty()){ im = QImage::fromData(bytes); if(im.isNull()) im = RasterExtra::decodeData(bytes); }
        if(im.isNull()){ if(st) ++st->missingPictures; return false; }
        // The image's own space: its graphic bounds, in points at its resolution.
        QRectF gb(0, 0, im.width(), im.height());
        if(const X* b = img.c("Properties", "GraphicBounds")) gb = QRectF(QPointF(b->num("Left"), b->num("Top")), QPointF(b->num("Right"), b->num("Bottom")));
        const QTransform it = itemTransform(img);
        s.fill.type = FillType::Bitmap; s.fill.image = im; s.fill.imageSrc = bytes;
        s.fill.p0 = it.map(gb.topLeft()); s.fill.p1 = it.map(gb.topRight()); s.fill.p2 = it.map(gb.bottomLeft());
        Q_UNUSED(frame);
        if(st) ++st->pictures;
        return true;
    }

    void readItems(const X& parent, const QTransform& toSpread, QVector<Item>& out, const QString& inheritedLayer){
        for(const X& e : parent.k){
            const QString n = e.n;
            const QString layer = e.at("ItemLayer", inheritedLayer);
            if(hiddenLayer.value(layer)) continue;
            const QTransform xf = itemTransform(e) * toSpread;
            if(n == QLatin1String("Group")){
                QVector<Item> kids; readItems(e, xf, kids, layer);
                if(kids.isEmpty()) continue;
                // A group keeps its members together when none of them is a threaded text frame.
                bool threaded = false; for(const Item& k : kids) if(k.textFrame) threaded = true;
                if(threaded){ out += kids; continue; }
                Item g; g.shape.type = ShapeType::Group; g.shape.name = e.at("Name").startsWith(QLatin1String("$ID/")) ? QStringLiteral("Group") : e.at("Name");
                QRectF b; for(const Item& k : kids){ g.shape.children << k.shape; b = b.united(QRectF(k.centre, QSizeF(0, 0))); }
                g.centre = b.center();
                if(const X* ts = e.c("TransparencySetting")) if(const X* bs = ts->c("BlendingSetting")) if(bs->has("Opacity")) g.shape.opacity = qBound(0.0, bs->num("Opacity", 100) / 100, 1.0);
                if(!e.flag("Visible", true)) g.shape.visible = false;
                if(const X* tw = e.c("TextWrapPreference")) if(tw->at("TextWrapMode", QStringLiteral("None")) != QLatin1String("None") && !tw->flag("Inverse")) g.shape.repel = true;
                out << g;
                continue;
            }
            const bool frameLike = n == QLatin1String("Rectangle") || n == QLatin1String("Oval") || n == QLatin1String("Polygon") || n == QLatin1String("GraphicLine") || n == QLatin1String("TextFrame");
            if(!frameLike) continue;
            bool open = false; const QPainterPath local = pathGeometry(e, &open);
            if(local.isEmpty()) continue;
            Item it; Shape& s = it.shape;
            s.type = ShapeType::Path; s.path = local; s.transform = xf;
            const QString name = e.at("Name"); s.name = name.isEmpty() || name.startsWith(QLatin1String("$ID/")) ? n : name;
            applyLook(e, s, open);
            // Text wrap around the object pushes text frames' lines aside.
            if(const X* tw = e.c("TextWrapPreference")) if(tw->at("TextWrapMode", QStringLiteral("None")) != QLatin1String("None") && !tw->flag("Inverse")) s.repel = true;
            it.centre = xf.map(local.boundingRect().center());
            if(n == QLatin1String("TextFrame")){
                // The frame's own fill and stroke, if any, then its text as a frame of its own.
                const bool wraps = s.repel; s.repel = false; it.shape.repel = false;   // the text repels, not its own backdrop
                if(s.fill.type != FillType::None || s.stroke.enabled){ Item back = it; out << back; if(st) ++st->shapes; }
                Item t; t.textFrame = true; t.centre = it.centre;
                t.self = e.at("Self"); t.story = e.at("ParentStory"); t.next = e.at("NextTextFrame"); t.prev = e.at("PreviousTextFrame");
                Shape& ts = t.shape; ts.type = ShapeType::Text; ts.textFrame = true; ts.text.clear(); ts.repel = wraps; ts.name = s.name; ts.transform = xf; ts.stroke.enabled = false;
                const QRectF r = local.boundingRect();
                QStringList inset; double cols = 1, gutter = 12; QString vj;
                if(const X* p = e.c("TextFramePreference")){
                    if(p->flag("IgnoreWrap")) ts.ignoreWrap = true;
                    cols = qMax(1.0, p->num("TextColumnCount", 1)); gutter = p->num("TextColumnGutter", 12); vj = p->at("VerticalJustification");
                    inset = p->at("InsetSpacing").split(QLatin1Char(' '), Qt::SkipEmptyParts);
                    if(const X* is = p->c("Properties", "InsetSpacing")){ inset.clear(); for(const X& li : is->k) inset << li.t; }
                }
                const double t0 = inset.value(0).toDouble(), l0 = inset.size() >= 4 ? inset.value(1).toDouble() : t0, b0 = inset.size() >= 4 ? inset.value(2).toDouble() : t0, r0 = inset.size() >= 4 ? inset.value(3).toDouble() : t0;
                ts.rect = QRectF(0, 0, qMax(1.0, (r.width() - l0 - r0) * kPx), qMax(1.0, (r.height() - t0 - b0) * kPx));
                ts.transform = QTransform::fromScale(1 / kPx, 1 / kPx) * QTransform::fromTranslate(r.left() + l0, r.top() + t0) * xf;
                ts.textCols = int(cols); ts.textColGap = gutter * kPx;
                Q_UNUSED(vj);
                out << t;
                continue;
            }
            // A frame holding a placed picture shows the picture, clipped to the frame.
            const X* img = nullptr; for(const X& k : e.k) if(k.n == QLatin1String("Image") || k.n == QLatin1String("PDF") || k.n == QLatin1String("EPS") || k.n == QLatin1String("PICT") || k.n == QLatin1String("WMF")) img = &k;
            if(img){
                Shape pic = s; pic.stroke.enabled = false; pic.name = s.name + QStringLiteral(" picture");
                if(placeImage(e, *img, pic)){ Item p = it; p.shape = pic; out << p; }
                if(s.fill.type != FillType::None && s.fill.type != FillType::Bitmap){ Item back = it; back.shape.stroke.enabled = false; out.insert(out.size() - (pic.fill.type == FillType::Bitmap ? 1 : 0), back); }
                if(s.stroke.enabled){ Item line = it; line.shape.fill.type = FillType::None; out << line; }
                if(st) ++st->shapes;
                continue;
            }
            out << it;
            if(st) ++st->shapes;
        }
    }

    // A text frame's story as runs and paragraph settings (those of its first paragraph apply to the frame).
    void fillText(Shape& t, const Story& s){
        QString text; QVector<TextRun> runs;
        for(int i = 0; i < s.paras.size(); ++i){
            const Para& P = s.paras[i];
            if(i) text += QLatin1Char('\n');
            for(TextRun r : P.runs){ r.start += int(text.size()); runs << r; }
            text += P.text;
        }
        t.text = text; t.textRuns = runs;
        if(s.paras.isEmpty()) return;
        const Para& F = s.paras.first();
        if(!runs.isEmpty()){ t.font = runs.first().font; t.fill.type = FillType::Solid; t.fill.color = runs.first().color; }
        t.paraAligns.clear();
        for(const Para& P : s.paras) if(P.align != F.align){ for(const Para& Q : s.paras) t.paraAligns << Q.align; break; }
        t.textAlign = F.align; t.leftIndent = F.left; t.rightIndent = F.right; t.firstLineIndent = F.first;
        t.spaceBefore = F.before; t.spaceAfter = F.after;
        const double size = F.size * kPx, auto120 = size * 1.2;
        const double lead = F.leading > 0 ? F.leading * kPx : auto120;
        const double h = QFontMetricsF(t.font).height();
        t.lineSpacing = h > 0 ? qBound(0.5, lead / h, 5.0) : 1.0;
        if(st) ++st->texts;
    }

    Document run(){
        Document doc;
        const X& dm = part(QStringLiteral("designmap.xml"));
        const X* d = dm.c("Document"); if(!d) return doc;
        sw.add(part(QStringLiteral("Resources/Graphic.xml")));
        styles.add(part(QStringLiteral("Resources/Styles.xml")));
        for(const X& e : d->k) if(e.n == QLatin1String("Layer")) hiddenLayer.insert(e.at("Self"), !e.flag("Visible", true));
        QStringList spreads, masters;
        for(const X& e : d->k){
            if(e.n == QLatin1String("Spread")) spreads << e.at("src");
            else if(e.n == QLatin1String("MasterSpread")) masters << e.at("src");
        }
        // Masters: their pages and items, by master id.
        struct Master { QVector<Page> pages; QVector<Item> items; };
        QHash<QString, Master> masterById;
        for(const QString& m : masters){
            const X* sp = inner(part(m), "MasterSpread"); if(!sp) continue;
            Master M; const QTransform sx = itemTransform(*sp);
            for(const X& e : sp->k) if(e.n == QLatin1String("Page")){
                Page p; p.toSpread = itemTransform(e) * sx;
                const QStringList gb = e.at("GeometricBounds").split(QLatin1Char(' '), Qt::SkipEmptyParts);
                if(gb.size() == 4) p.spreadRect = p.toSpread.mapRect(QRectF(QPointF(gb[1].toDouble(), gb[0].toDouble()), QPointF(gb[3].toDouble(), gb[2].toDouble())));
                M.pages << p;
            }
            readItems(*sp, sx, M.items, QString());
            masterById.insert(sp->at("Self"), M);
        }
        // Pages, spread by spread.
        struct SpreadData { QVector<Page> pages; QVector<Item> items; bool showMaster = true; };
        QVector<SpreadData> sds;
        for(const QString& s : spreads){
            const X* sp = inner(part(s), "Spread"); if(!sp) continue;
            SpreadData D; D.showMaster = sp->flag("ShowMasterItems", true);
            const QTransform sx = itemTransform(*sp);
            for(const X& e : sp->k) if(e.n == QLatin1String("Page")){
                Page p; p.id = e.at("Self"); p.master = e.at("AppliedMaster"); p.toSpread = itemTransform(e) * sx;
                const QStringList gb = e.at("GeometricBounds").split(QLatin1Char(' '), Qt::SkipEmptyParts);
                if(gb.size() == 4) p.spreadRect = p.toSpread.mapRect(QRectF(QPointF(gb[1].toDouble(), gb[0].toDouble()), QPointF(gb[3].toDouble(), gb[2].toDouble())));
                D.pages << p;
            }
            for(int i = 0; i < D.pages.size(); ++i){ D.pages[i].indexInSpread = i; D.pages[i].spreadPages = int(D.pages.size()); }
            readItems(*sp, sx, D.items, QString());
            if(!D.pages.isEmpty()) sds << D;
            if(st) ++st->spreads;
        }
        if(sds.isEmpty()) return doc;
        QSizeF size(1, 1);
        int pageCount = 0;
        for(const SpreadData& D : sds) for(const Page& p : D.pages){ size = size.expandedTo(p.spreadRect.size() * kPx); ++pageCount; }
        doc.pageSize = size; doc.pageCount = pageCount;
        // Each item lands on the page its centre is over (the nearest page when it's on the pasteboard).
        auto pageFor = [](const QVector<Page>& pages, const QPointF& c){
            int best = 0; double bd = 1e300;
            for(int i = 0; i < pages.size(); ++i){
                const QRectF& r = pages[i].spreadRect;
                const double dx = c.x() < r.left() ? r.left() - c.x() : c.x() > r.right() ? c.x() - r.right() : 0;
                const double dy = c.y() < r.top() ? r.top() - c.y() : c.y() > r.bottom() ? c.y() - r.bottom() : 0;
                const double dd = dx * dx + dy * dy * 0.001;                          // across first: spreads lay pages side by side
                if(dd < bd){ bd = dd; best = i; }
            }
            return best;
        };
        QVector<Shape> shapes; QVector<QPair<int, QString>> chains, heads;
        int docPage = 0;
        for(SpreadData& D : sds){
            QVector<QVector<Item>> perPage(D.pages.size());
            for(const Item& it : D.items) perPage[pageFor(D.pages, it.centre)] << it;
            for(int pi = 0; pi < D.pages.size(); ++pi, ++docPage){
                const Page& p = D.pages[pi];
                const QRectF pr = doc.pageRect(docPage);
                auto place = [&](const QRectF& spreadRect){ return QTransform::fromTranslate(-spreadRect.left(), -spreadRect.top()) * QTransform::fromScale(kPx, kPx) * QTransform::fromTranslate(pr.left(), pr.top()); };
                // The master's items for this side of the spread, beneath the page's own.
                if(D.showMaster && masterById.contains(p.master)){
                    const Master& M = masterById[p.master];
                    if(!M.pages.isEmpty()){
                        const int mi = M.pages.size() == 1 ? 0 : (p.spreadPages > 1 && p.indexInSpread == 0 ? 0 : int(M.pages.size()) - 1);
                        const QTransform toPage = place(M.pages[mi].spreadRect);
                        for(const Item& it : M.items){
                            if(pageFor(M.pages, it.centre) != mi) continue;
                            Shape s = it.shape; s.transform = s.transform * toPage; s.nextFrame = -1;
                            if(it.textFrame){ if(!it.story.isEmpty()) fillText(s, story(it.story)); if(s.text.trimmed().isEmpty()) continue; }
                            shapes << s;
                        }
                    }
                }
                const QTransform toPage = place(p.spreadRect);
                for(const Item& it : perPage[pi]){
                    Shape s = it.shape; s.transform = s.transform * toPage;
                    if(it.textFrame){
                        const int at = int(shapes.size());
                        idToShape.insert(it.self, at);
                        shapes << s;
                        chains << qMakePair(at, it.next);
                        if(it.prev.isEmpty() || it.prev == QLatin1String("n")) heads << qMakePair(at, it.story);
                        continue;
                    }
                    shapes << s;
                }
            }
        }
        doc.shapes = shapes;
        linkStories(doc, chains, heads);
        if(st) st->pages = pageCount;
        return doc;
    }

    // Each story fills its first frame; a threaded story flows on through the frames that follow it.
    QHash<QString, int> idToShape;
    void linkStories(Document& doc, const QVector<QPair<int, QString>>& chains, const QVector<QPair<int, QString>>& heads){
        for(const auto& h : heads){
            Shape& t = doc.shapes[h.first];
            if(!h.second.isEmpty()) fillText(t, story(h.second));
        }
        for(const auto& c : chains){
            const int to = c.second.isEmpty() || c.second == QLatin1String("n") ? -1 : idToShape.value(c.second, -1);
            doc.shapes[c.first].nextFrame = to;
        }
    }
};

} // namespace

Document importIdmlDocument(const QMap<QString, QByteArray>& zip, const QString& baseDir, IdmlImportStats* stats){
    if(!zip.contains(QStringLiteral("designmap.xml"))) return Document();
    Importer im(zip, baseDir, stats);
    return im.run();
}

} // namespace xara
