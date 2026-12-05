// textures.h — GPU texture containers (PKM, .astc, KTX 2.0, Basis Universal, Crunch), the block formats KTX 1 / DDS name,
// and game texture files (Godot, XNA, TPL, TIM2, Doom, RenderWare).
#pragma once
#include <QImage>
#include <QString>
#include <QVector>

namespace xara {
namespace gputex { enum class Format; }
namespace textures {

QImage decodePkm(const uchar* p, qint64 n);                       // ETC1/ETC2/EAC .pkm (etcpack)
QImage decodeAstcFile(const uchar* p, qint64 n);                  // .astc (ARM): one 2D ASTC image
// KTX 2.0: the first image of the biggest level, uncompressed, block-compressed, zstd or zlib supercompressed.
// note says why a file couldn't be read (Basis Universal data, a build without Zstandard).
QImage decodeKtx2(const uchar* p, qint64 n, QString* note = nullptr);
bool glBlockFormat(quint32 glInternalFormat, gputex::Format* f, int* blockW, int* blockH);   // KTX 1
bool dxgiBlockFormat(quint32 dxgiFormat, gputex::Format* f);                              // DDS DX10
// Basis Universal .basis: the biggest level of every image (a video's frames), ETC1S or UASTC; frameUs is a
// video's frame time. note says why a file couldn't be read (HDR or XUASTC data).
QVector<QImage> decodeBasis(const uchar* p, qint64 n, QString* note = nullptr, int* frameUs = nullptr);
// One image of a KTX 2.0 level supercompressed with BasisLZ, from the file's global data.
QImage decodeBasisLz(const uchar* globalData, qint64 globalSize, int image, const uchar* level, qint64 levelSize, int width, int height);
// Crunch .crn (DXT1/DXT5/DXN/DXT5A and the swizzled DXT5 variants): the biggest level of the first face.
QImage decodeCrn(const uchar* p, qint64 n, QString* note = nullptr);

// Game textures. Containers that hold several pictures give them all, named where the format names them.
struct NamedImage { QString name; QImage image; };
QImage decodeGodotTexture(const uchar* p, qint64 n, QString* note = nullptr);   // Godot 4 .ctex, Godot 3 .stex
QImage decodeXnb(const uchar* p, qint64 n, QString* note = nullptr);            // XNA / MonoGame Texture2D .xnb
QVector<NamedImage> decodeTpl(const uchar* p, qint64 n);                        // GameCube / Wii .tpl
QVector<NamedImage> decodeTim2(const uchar* p, qint64 n);                       // PlayStation 2 TIM2 .tm2
QVector<NamedImage> decodeWad(const uchar* p, qint64 n);                        // Doom .wad: its pictures and flats
// A Doom picture, flat or full-screen raw lump; palette is 768 bytes (PLAYPAL), or null for Doom's own.
QImage decodeDoomLump(const uchar* p, qint64 n, const uchar* palette = nullptr);
QVector<NamedImage> decodeTxd(const uchar* p, qint64 n, QString* note = nullptr);   // RenderWare .txd (PC)
// Any of the above, by signature, or by extension for a Doom lump or a RenderWare dictionary.
QVector<NamedImage> decodeGameTextures(const uchar* p, qint64 n, const QString& ext, QString* note = nullptr);

} // namespace textures
} // namespace xara
