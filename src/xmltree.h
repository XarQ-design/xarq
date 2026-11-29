// A small XML element tree for the zip-of-XML formats (DrawingML, IDML): elements with their local names,
// attributes and text, read whole into memory with QXmlStreamReader.
#pragma once
#include <QPair>
#include <QString>
#include <QVector>
#include <QXmlStreamReader>

namespace xara {
namespace xmltree {

struct X {
    QString n;                                         // local name
    QVector<QPair<QString, QString>> a;                // attributes; relationship ids as "r:id", "r:embed", "r:link"
    QVector<X> k;
    QString t;                                         // text content
    const X* c(QLatin1String name) const { for(const X& e : k) if(e.n == name) return &e; return nullptr; }
    const X* c(const char* name) const { return c(QLatin1String(name)); }
    template<typename... R> const X* c(const char* first, R... rest) const { const X* e = c(first); return e ? e->c(rest...) : nullptr; }
    QString at(const char* name, const QString& def = QString()) const { for(const auto& p : a) if(p.first == QLatin1String(name)) return p.second; return def; }
    bool has(const char* name) const { for(const auto& p : a) if(p.first == QLatin1String(name)) return true; return false; }
    double num(const char* name, double def = 0) const { bool ok = false; const double v = at(name).toDouble(&ok); return ok ? v : def; }
    bool flag(const char* name, bool def = false) const { const QString v = at(name); return v.isEmpty() ? def : (v == QLatin1String("1") || v == QLatin1String("true") || v == QLatin1String("on")); }
};

inline X parseXml(const QByteArray& xml){
    X root; if(xml.isEmpty()) return root;
    QXmlStreamReader r(xml);
    QVector<X*> stack{&root}; int nodes = 0;
    static const QString relNs = QStringLiteral("http://schemas.openxmlformats.org/officeDocument/2006/relationships");
    while(!r.atEnd()){
        const auto tok = r.readNext();
        if(tok == QXmlStreamReader::StartElement){
            if(++nodes > 4000000 || stack.size() > 256){ break; }
            X e; e.n = r.name().toString();
            for(const QXmlStreamAttribute& at : r.attributes())
                e.a << qMakePair(at.namespaceUri() == relNs ? QStringLiteral("r:") + at.name().toString() : at.name().toString(), at.value().toString());
            X* parent = stack.last(); parent->k << e; stack << &parent->k.last();
        } else if(tok == QXmlStreamReader::EndElement){ if(stack.size() > 1) stack.removeLast(); }
        else if(tok == QXmlStreamReader::Characters && stack.size() > 1) stack.last()->t += r.text();
    }
    return root;
}
// The first descendant (depth first) with this name.
inline const X* find(const X* e, QLatin1String name){
    if(!e) return nullptr;
    for(const X& k : e->k){ if(k.n == name) return &k; if(const X* f = find(&k, name)) return f; }
    return nullptr;
}

} // namespace xmltree
} // namespace xara
