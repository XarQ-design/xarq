// dataprev.h — pictures of data files: NumPy arrays (.npy, .npz), SRTM elevation tiles (.hgt) and STL meshes.
#pragma once
#include "textures.h"
#include <QImage>
#include <QString>
#include <QVector>

namespace xara {
namespace dataprev {

// A NumPy array as a picture: 2D is grey, a last (or first) axis of 1–4 is grey, grey + alpha, RGB or RGBA, and
// a stack of pictures gives its first. Booleans are black and white, whole numbers from 0 to 255 keep their
// values, floats from 0 to 1 are scaled to 0–255 and anything else is stretched from its lowest value to its
// highest; NaN is transparent.
// note says why an array couldn't be shown.
QImage decodeNpy(const uchar* p, qint64 n, QString* note = nullptr);
// Every array of a .npz that makes a picture, named after it.
QVector<textures::NamedImage> decodeNpz(const uchar* p, qint64 n, QString* note = nullptr);
// An SRTM .hgt tile (big-endian 16-bit heights on a square grid, its side from the file size) as shaded relief,
// coloured by height; voids are transparent and heights of 0 or below are drawn as water. Up to 8192 posts a side.
QImage decodeHgt(const uchar* p, qint64 n);
bool looksLikeHgt(qint64 n);
// An STL mesh (binary or ASCII), shaded and drawn from above, front and to the right, on a transparent ground.
QImage renderStl(const uchar* p, qint64 n, int maxSide = 1024);
bool looksLikeStl(const uchar* p, qint64 n);

} // namespace dataprev
} // namespace xara
