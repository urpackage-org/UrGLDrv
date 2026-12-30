#include "sidecar_pbr.h"
#include "urgl_config.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <charconv>
#include <cmath>
#include <compare>
#include <condition_variable>
#include <deque>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <exception>
#include <fstream>
#include <mutex>
#include <set>
#include <system_error>
#include <thread>
#include <utility>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace urgl {

namespace fs = std::filesystem;

static std::vector<Image> BuildMipChainWithLimit(Image base, bool preserveAlphaCoverage,
                                                float cutoff, int maxDimension);

namespace {

constexpr std::uintmax_t kMaxIniBytes = 1024u * 1024u;
#if defined(_WIN32) && !defined(_WIN64)
constexpr std::uintmax_t kMaxMapBytes = 96u * 1024u * 1024u;
#else
constexpr std::uintmax_t kMaxMapBytes = 384u * 1024u * 1024u;
#endif
constexpr std::size_t kMaxScanEntries = 8192;

std::uint16_t Le16(const std::uint8_t* p) {
    return static_cast<std::uint16_t>(p[0] | (p[1] << 8));
}

std::uint32_t Le32(const std::uint8_t* p) {
    return static_cast<std::uint32_t>(p[0]) | (static_cast<std::uint32_t>(p[1]) << 8) |
           (static_cast<std::uint32_t>(p[2]) << 16) | (static_cast<std::uint32_t>(p[3]) << 24);
}

bool ValidDimensions(std::uint32_t w, std::uint32_t h) {
    return w != 0 && h != 0 && w <= static_cast<std::uint32_t>(kMaxSidecarDimension) &&
           h <= static_cast<std::uint32_t>(kMaxSidecarDimension);
}

bool Allocate(Image& out, std::uint32_t w, std::uint32_t h) {
    if (!ValidDimensions(w, h)) return false;
    out.width = static_cast<int>(w);
    out.height = static_cast<int>(h);
    out.bgra.assign(static_cast<std::size_t>(w) * h * 4u, 0);
    return true;
}

std::string Lower(std::string_view s) {
    std::string out(s);
    for (char& c : out) {
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    }
    return out;
}

std::string_view Trim(std::string_view s) {
    const auto space = [](char c) { return c == ' ' || c == '\t' || c == '\r'; };
    while (!s.empty() && space(s.front())) s.remove_prefix(1);
    while (!s.empty() && space(s.back())) s.remove_suffix(1);
    return s;
}

// --- DDS block decoding -----------------------------------------------------

void Expand565(std::uint16_t c, std::uint8_t* bgr) {
    const unsigned r = (c >> 11) & 31u;
    const unsigned g = (c >> 5) & 63u;
    const unsigned b = c & 31u;
    bgr[0] = static_cast<std::uint8_t>((b << 3) | (b >> 2));
    bgr[1] = static_cast<std::uint8_t>((g << 2) | (g >> 4));
    bgr[2] = static_cast<std::uint8_t>((r << 3) | (r >> 2));
}

// Fills 16 BGRA texels from an 8-byte color block.
void DecodeColorBlock(const std::uint8_t* src, bool allowTransparent, std::uint8_t (&texels)[16][4]) {
    const std::uint16_t c0 = Le16(src);
    const std::uint16_t c1 = Le16(src + 2);
    std::uint8_t pal[4][4]{};
    Expand565(c0, pal[0]);
    Expand565(c1, pal[1]);
    const bool fourColor = !allowTransparent || c0 > c1;
    for (int ch = 0; ch < 3; ++ch) {
        const int a = pal[0][ch];
        const int b = pal[1][ch];
        pal[2][ch] = static_cast<std::uint8_t>(fourColor ? (2 * a + b) / 3 : (a + b) / 2);
        pal[3][ch] = static_cast<std::uint8_t>(fourColor ? (a + 2 * b) / 3 : 0);
    }
    pal[0][3] = pal[1][3] = pal[2][3] = 255;
    pal[3][3] = fourColor ? 255 : 0;

    const std::uint32_t bits = Le32(src + 4);
    for (int i = 0; i < 16; ++i) std::memcpy(texels[i], pal[(bits >> (2 * i)) & 3u], 4);
}

void DecodeDxt3Alpha(const std::uint8_t* src, std::uint8_t (&texels)[16][4]) {
    for (int i = 0; i < 16; ++i) {
        const unsigned a = (src[i / 2] >> ((i & 1) * 4)) & 15u;
        texels[i][3] = static_cast<std::uint8_t>(a * 17u);
    }
}

void DecodeBc4Channel(const std::uint8_t* src, std::uint8_t (&out)[16]) {
    int pal[8]{src[0], src[1]};
    if (pal[0] > pal[1]) {
        for (int i = 1; i < 7; ++i) pal[i + 1] = ((7 - i) * pal[0] + i * pal[1]) / 7;
    } else {
        for (int i = 1; i < 5; ++i) pal[i + 1] = ((5 - i) * pal[0] + i * pal[1]) / 5;
        pal[6] = 0;
        pal[7] = 255;
    }
    std::uint64_t bits = 0;
    for (int i = 0; i < 6; ++i) bits |= static_cast<std::uint64_t>(src[2 + i]) << (8 * i);
    for (int i = 0; i < 16; ++i) {
        out[i] = static_cast<std::uint8_t>(pal[(bits >> (3 * i)) & 7u]);
    }
}

void DecodeDxt5Alpha(const std::uint8_t* src, std::uint8_t (&texels)[16][4]) {
    std::uint8_t alphas[16]{};
    DecodeBc4Channel(src, alphas);
    for (int i = 0; i < 16; ++i) texels[i][3] = alphas[i];
}

void DecodeBc4Block(const std::uint8_t* src, std::uint8_t (&texels)[16][4]) {
    std::uint8_t vals[16]{};
    DecodeBc4Channel(src, vals);
    for (int i = 0; i < 16; ++i) {
        texels[i][0] = vals[i];
        texels[i][1] = vals[i];
        texels[i][2] = vals[i];
        texels[i][3] = 255;
    }
}

void DecodeBc5Block(const std::uint8_t* src, std::uint8_t (&texels)[16][4]) {
    std::uint8_t rx[16]{};
    std::uint8_t gy[16]{};
    DecodeBc4Channel(src, rx);
    DecodeBc4Channel(src + 8, gy);
    for (int i = 0; i < 16; ++i) {
        const float nx = (static_cast<float>(rx[i]) / 255.0f) * 2.0f - 1.0f;
        const float ny = (static_cast<float>(gy[i]) / 255.0f) * 2.0f - 1.0f;
        const float nz = std::sqrt(std::max(0.0f, 1.0f - nx * nx - ny * ny));
        const int bz = static_cast<int>(std::lround((nz * 0.5f + 0.5f) * 255.0f));
        texels[i][0] = static_cast<std::uint8_t>(std::clamp(bz, 0, 255)); // B = Z
        texels[i][1] = gy[i];                                             // G = Y
        texels[i][2] = rx[i];                                             // R = X
        texels[i][3] = 255;
    }
}

constexpr std::uint8_t FormatBit(SidecarPixelFormat fmt) {
    return static_cast<std::uint8_t>(1u << static_cast<unsigned>(fmt));
}

constexpr std::size_t BlockBytesForFormat(SidecarPixelFormat fmt) {
    switch (fmt) {
    case SidecarPixelFormat::DXT1:
    case SidecarPixelFormat::BC4:
        return 8;
    case SidecarPixelFormat::DXT3:
    case SidecarPixelFormat::DXT5:
    case SidecarPixelFormat::BC5:
    case SidecarPixelFormat::BC7:
        return 16;
    default:
        return 0;
    }
}

constexpr bool IsS3tcFormat(SidecarPixelFormat fmt) {
    return fmt == SidecarPixelFormat::DXT1 || fmt == SidecarPixelFormat::DXT3 ||
           fmt == SidecarPixelFormat::DXT5;
}

std::uint32_t ReadBits128(const std::uint8_t* block, int bitPos, int count) {
    std::uint32_t val = 0;
    for (int i = 0; i < count; ++i) {
        const int p = bitPos + i;
        const std::uint32_t b = (block[p >> 3] >> (p & 7)) & 1u;
        val |= b << i;
    }
    return val;
}

struct CompressedDdsHeader {
    SidecarPixelFormat format = SidecarPixelFormat::BGRA8;
    std::size_t blockBytes = 0;
    std::uint32_t width = 0;
    std::uint32_t height = 0;
    std::size_t mipCount = 1;
    std::size_t dataOffset = 128;
};

bool ValidDx10Texture2D(const std::uint8_t* data, std::size_t size) {
    return size >= 148 && Le32(data + 132) == 3u && (Le32(data + 136) & 4u) == 0 &&
           Le32(data + 140) == 1u; // 2D, non-cube, single texture
}

bool ParseCompressedDdsHeader(const std::uint8_t* data, std::size_t size,
                              CompressedDdsHeader& out) {
    if (!data || size < 128 || std::memcmp(data, "DDS ", 4) != 0) return false;
    if (Le32(data + 4) != 124 || Le32(data + 76) != 32) return false;
    if (Le32(data + 112) & (0x200u | 0x200000u)) return false; // cubemap or volume
    const std::uint32_t pfFlags = Le32(data + 80);
    if (!(pfFlags & 0x4u)) return false; // DDPF_FOURCC required

    const std::uint32_t h = Le32(data + 12);
    const std::uint32_t w = Le32(data + 16);
    if (!ValidDimensions(w, h)) return false;

    const std::uint8_t* cc = data + 84;
    SidecarPixelFormat fmt = SidecarPixelFormat::BGRA8;
    std::size_t dataOffset = 128;

    if (std::memcmp(cc, "DX10", 4) == 0) {
        if (!ValidDx10Texture2D(data, size)) return false;
        const std::uint32_t dxgi = Le32(data + 128);
        switch (dxgi) {
        case 71u:
        case 72u:
            fmt = SidecarPixelFormat::DXT1;
            break;
        case 74u:
        case 75u:
            fmt = SidecarPixelFormat::DXT3;
            break;
        case 77u:
        case 78u:
            fmt = SidecarPixelFormat::DXT5;
            break;
        case 80u:
            fmt = SidecarPixelFormat::BC4;
            break;
        case 83u:
            fmt = SidecarPixelFormat::BC5;
            break;
        case 98u:
        case 99u:
            fmt = SidecarPixelFormat::BC7;
            break;
        default:
            return false;
        }
        dataOffset = 148;
    } else if (std::memcmp(cc, "DXT1", 4) == 0) {
        fmt = SidecarPixelFormat::DXT1;
    } else if (std::memcmp(cc, "DXT3", 4) == 0) {
        fmt = SidecarPixelFormat::DXT3;
    } else if (std::memcmp(cc, "DXT5", 4) == 0) {
        fmt = SidecarPixelFormat::DXT5;
    } else if (std::memcmp(cc, "ATI1", 4) == 0 || std::memcmp(cc, "BC4U", 4) == 0) {
        fmt = SidecarPixelFormat::BC4;
    } else if (std::memcmp(cc, "ATI2", 4) == 0 || std::memcmp(cc, "BC5U", 4) == 0) {
        fmt = SidecarPixelFormat::BC5;
    } else {
        return false;
    }

    const std::size_t blockBytes = BlockBytesForFormat(fmt);
    if (blockBytes == 0) return false;

    const std::uint32_t flags = Le32(data + 8);
    const std::uint32_t mipDecl = (flags & 0x20000u) ? Le32(data + 28) : 1u;
    const std::size_t mipCount = std::min<std::size_t>(mipDecl ? mipDecl : 1u, 16u);

    out = CompressedDdsHeader{fmt, blockBytes, w, h, mipCount, dataOffset};
    return true;
}

bool ComputeCompressedMipBytes(std::uint32_t w, std::uint32_t h, std::size_t blockBytes,
                               std::size_t& outBytes) {
    if (w == 0 || h == 0 || blockBytes == 0) return false;
    const std::size_t bw = (static_cast<std::size_t>(w) + 3u) / 4u;
    const std::size_t bh = (static_cast<std::size_t>(h) + 3u) / 4u;
    const std::size_t maxSz = static_cast<std::size_t>(-1);
    if (bw > maxSz / bh) return false;
    const std::size_t blocks = bw * bh;
    if (blocks > maxSz / blockBytes) return false;
    outBytes = blocks * blockBytes;
    return true;
}

// Hardware-verified Khronos BPTC (BC7) 2-subset partition masks and subset-1 anchor indices.
constexpr std::uint16_t kBc7Part2[64] = {
    0xCCCCu, 0x8888u, 0xEEEEu, 0xECC8u, 0xC880u, 0xFEECu, 0xFEC8u, 0xEC80u, 0xC800u, 0xFFECu,
    0xFE80u, 0xE800u, 0xFFE8u, 0xFF00u, 0xFFF0u, 0xF000u, 0xF710u, 0x008Eu, 0x7100u, 0x08CEu,
    0x008Cu, 0x7310u, 0x3100u, 0x8CCEu, 0x088Cu, 0x3110u, 0x6666u, 0x366Cu, 0x17E8u, 0x0FF0u,
    0x718Eu, 0x399Cu, 0xAAAAu, 0xF0F0u, 0x5A5Au, 0x33CCu, 0x3C3Cu, 0x55AAu, 0x9696u, 0xA55Au,
    0x73CEu, 0x13C8u, 0x324Cu, 0x3BDCu, 0x6996u, 0xC33Cu, 0x9966u, 0x0660u, 0x0272u, 0x04E4u,
    0x4E40u, 0x2720u, 0xC936u, 0x936Cu, 0x39C6u, 0x639Cu, 0x9336u, 0x9CC6u, 0x817Eu, 0xE718u,
    0xCCF0u, 0x0FCCu, 0x7744u, 0xEE22u};
constexpr std::uint8_t kBc7Anchor2[64] = {
    15, 15, 15, 15, 15, 15, 15, 15, 15, 15, 15, 15, 15, 15, 15, 15, 15, 2,  8,  2,  2,  8,
    8,  15, 2,  8,  2,  2,  8,  8,  2,  2,  15, 15, 6,  8,  2,  8,  15, 15, 2,  8,  2,  2,
    2,  15, 15, 6,  6,  2,  6,  8,  15, 15, 2,  2,  15, 15, 15, 15, 15, 2,  2,  15};
constexpr std::uint32_t kBc7Weights2[4] = {0, 21, 43, 64};
constexpr std::uint32_t kBc7Weights3[8] = {0, 9, 18, 27, 37, 46, 55, 64};
constexpr std::uint32_t kBc7Weights4[16] = {0,  4,  9,  13, 17, 21, 26, 30,
                                            34, 38, 43, 47, 51, 55, 60, 64};

std::uint32_t Bc7Interp(std::uint32_t e0, std::uint32_t e1, std::uint32_t w) {
    return ((64u - w) * e0 + w * e1 + 32u) >> 6;
}

// Decodes exact 8-bit alpha for all 16 texels of one BC7 block (modes 0..7).
// Returns false only if the block uses reserved invalid mode 0x00.
bool DecodeBc7BlockAlpha(const std::uint8_t* blk, std::uint8_t (&alphas)[16]) {
    const std::uint8_t mByte = blk[0];
    if (mByte == 0u) return false;
    if (mByte & 0x0Fu) {
        std::memset(alphas, 255, 16);
        return true;
    }
    if (mByte & 0x10u) {
        // Mode 4: 1 subset, rot[5..6], idxMode[7], 5b RGB, 6b A; 2b idx @ 50, 3b idx @ 81.
        const std::uint32_t rot = ReadBits128(blk, 5, 2);
        const std::uint32_t idxMode = ReadBits128(blk, 7, 1);
        std::uint32_t e0 = 0, e1 = 0;
        if (rot == 0u) {
            const std::uint32_t a0 = ReadBits128(blk, 38, 6);
            const std::uint32_t a1 = ReadBits128(blk, 44, 6);
            e0 = (a0 << 2) | (a0 >> 4);
            e1 = (a1 << 2) | (a1 >> 4);
        } else {
            const int base = 8 + static_cast<int>(rot - 1u) * 10;
            const std::uint32_t c0 = ReadBits128(blk, base, 5);
            const std::uint32_t c1 = ReadBits128(blk, base + 5, 5);
            e0 = (c0 << 3) | (c0 >> 2);
            e1 = (c1 << 3) | (c1 >> 2);
        }
        // Alpha channel uses secondary (3-bit) indices when rot==0 && idxMode==0, or when
        // rot!=0 && idxMode==1 (color channel swapped into alpha uses color's 3-bit indices).
        const bool use3Bit = (rot == 0u) ? (idxMode == 0u) : (idxMode == 1u);
        int bitPos = use3Bit ? 81 : 50;
        const int idxBits = use3Bit ? 3 : 2;
        for (int i = 0; i < 16; ++i) {
            const int nb = (i == 0) ? (idxBits - 1) : idxBits;
            const std::uint32_t idx = ReadBits128(blk, bitPos, nb);
            bitPos += nb;
            const std::uint32_t w = use3Bit ? kBc7Weights3[idx] : kBc7Weights2[idx];
            alphas[i] = static_cast<std::uint8_t>(Bc7Interp(e0, e1, w));
        }
        return true;
    }
    if (mByte & 0x20u) {
        // Mode 5: 1 subset, rot[6..7], 7b RGB, 8b A; color 2b idx @ 66, alpha 2b idx @ 97.
        const std::uint32_t rot = ReadBits128(blk, 6, 2);
        std::uint32_t e0 = 0, e1 = 0;
        if (rot == 0u) {
            e0 = ReadBits128(blk, 50, 8);
            e1 = ReadBits128(blk, 58, 8);
        } else {
            const int base = 8 + static_cast<int>(rot - 1u) * 14;
            const std::uint32_t c0 = ReadBits128(blk, base, 7);
            const std::uint32_t c1 = ReadBits128(blk, base + 7, 7);
            e0 = (c0 << 1) | (c0 >> 6);
            e1 = (c1 << 1) | (c1 >> 6);
        }
        int bitPos = (rot == 0u) ? 97 : 66;
        for (int i = 0; i < 16; ++i) {
            const int nb = (i == 0) ? 1 : 2;
            const std::uint32_t idx = ReadBits128(blk, bitPos, nb);
            bitPos += nb;
            alphas[i] = static_cast<std::uint8_t>(Bc7Interp(e0, e1, kBc7Weights2[idx]));
        }
        return true;
    }
    if (mByte & 0x40u) {
        // Mode 6: 1 subset, 7b RGBA + 2 p-bits; 4b idx @ 65.
        const std::uint32_t e0 = (ReadBits128(blk, 49, 7) << 1) | ReadBits128(blk, 63, 1);
        const std::uint32_t e1 = (ReadBits128(blk, 56, 7) << 1) | ReadBits128(blk, 64, 1);
        int bitPos = 65;
        for (int i = 0; i < 16; ++i) {
            const int nb = (i == 0) ? 3 : 4;
            const std::uint32_t idx = ReadBits128(blk, bitPos, nb);
            bitPos += nb;
            alphas[i] = static_cast<std::uint8_t>(Bc7Interp(e0, e1, kBc7Weights4[idx]));
        }
        return true;
    }
    // Mode 7 (bit 7): 2 subsets, part[8..13], 5b RGBA + 4 p-bits; 2b idx @ 98.
    const std::uint32_t part = ReadBits128(blk, 8, 6);
    const std::uint16_t mask = kBc7Part2[part];
    const int anchor1 = kBc7Anchor2[part];
    std::uint32_t ep[4]{};
    for (int s = 0; s < 4; ++s) {
        const std::uint32_t a6 =
            (ReadBits128(blk, 74 + s * 5, 5) << 1) | ReadBits128(blk, 94 + s, 1);
        ep[s] = (a6 << 2) | (a6 >> 4);
    }
    int bitPos = 98;
    for (int i = 0; i < 16; ++i) {
        const int nb = (i == 0 || i == anchor1) ? 1 : 2;
        const std::uint32_t idx = ReadBits128(blk, bitPos, nb);
        bitPos += nb;
        const int subset = (mask >> i) & 1;
        alphas[i] =
            static_cast<std::uint8_t>(Bc7Interp(ep[subset * 2], ep[subset * 2 + 1], kBc7Weights2[idx]));
    }
    return true;
}

// Inspects compressed mip-0 blocks for alpha without allocating a decoded RGBA image.
// Returns false only if a BC7 block has invalid reserved mode 0x00.
bool InspectCompressedAlpha(SidecarPixelFormat fmt, const std::uint8_t* data, std::uint32_t w,
                            std::uint32_t h, bool& outHasAlpha, bool& outAllZeroAlpha,
                            bool* outHasAlphaChannel = nullptr) {
    outHasAlpha = false;
    outAllZeroAlpha = false;
    if (outHasAlphaChannel) {
        *outHasAlphaChannel = (fmt == SidecarPixelFormat::DXT3 || fmt == SidecarPixelFormat::DXT5);
    }
    if (fmt == SidecarPixelFormat::BC4 || fmt == SidecarPixelFormat::BC5) return true;

    const std::size_t bw = (static_cast<std::size_t>(w) + 3u) / 4u;
    const std::size_t bh = (static_cast<std::size_t>(h) + 3u) / 4u;
    bool anyLtMax = false;
    bool anyGt0 = false;
    bool bc7AnyAlphaMode = false;

    if (fmt == SidecarPixelFormat::DXT1) {
        for (std::size_t by = 0; by < bh; ++by) {
            for (std::size_t bx = 0; bx < bw; ++bx) {
                const std::uint8_t* blk = data + (by * bw + bx) * 8u;
                const bool punch = Le16(blk) <= Le16(blk + 2);
                const std::uint32_t bits = Le32(blk + 4);
                for (std::size_t y = 0; y < 4 && by * 4 + y < h; ++y) {
                    for (std::size_t x = 0; x < 4 && bx * 4 + x < w; ++x) {
                        const std::size_t idx = y * 4 + x;
                        const bool transparent = punch && (((bits >> (2 * idx)) & 3u) == 3u);
                        if (transparent) anyLtMax = true;
                        else anyGt0 = true;
                    }
                }
                if (anyLtMax && anyGt0) {
                    outHasAlpha = true;
                    outAllZeroAlpha = false;
                    return true;
                }
            }
        }
    } else if (fmt == SidecarPixelFormat::DXT3) {
        for (std::size_t by = 0; by < bh; ++by) {
            for (std::size_t bx = 0; bx < bw; ++bx) {
                const std::uint8_t* blk = data + (by * bw + bx) * 16u;
                for (std::size_t y = 0; y < 4 && by * 4 + y < h; ++y) {
                    for (std::size_t x = 0; x < 4 && bx * 4 + x < w; ++x) {
                        const std::size_t idx = y * 4 + x;
                        const unsigned nib = (blk[idx / 2] >> ((idx & 1u) * 4u)) & 15u;
                        if (nib < 15u) anyLtMax = true;
                        if (nib > 0u) anyGt0 = true;
                    }
                }
                if (anyLtMax && anyGt0) {
                    outHasAlpha = true;
                    outAllZeroAlpha = false;
                    return true;
                }
            }
        }
    } else if (fmt == SidecarPixelFormat::DXT5) {
        for (std::size_t by = 0; by < bh; ++by) {
            for (std::size_t bx = 0; bx < bw; ++bx) {
                const std::uint8_t* blk = data + (by * bw + bx) * 16u;
                std::uint8_t alphas[16]{};
                DecodeBc4Channel(blk, alphas);
                for (std::size_t y = 0; y < 4 && by * 4 + y < h; ++y) {
                    for (std::size_t x = 0; x < 4 && bx * 4 + x < w; ++x) {
                        const std::uint8_t a = alphas[y * 4 + x];
                        if (a < 255u) anyLtMax = true;
                        if (a > 0u) anyGt0 = true;
                    }
                }
                if (anyLtMax && anyGt0) {
                    outHasAlpha = true;
                    outAllZeroAlpha = false;
                    return true;
                }
            }
        }
    } else if (fmt == SidecarPixelFormat::BC7) {
        for (std::size_t by = 0; by < bh; ++by) {
            for (std::size_t bx = 0; bx < bw; ++bx) {
                const std::uint8_t* blk = data + (by * bw + bx) * 16u;
                std::uint8_t alphas[16]{};
                if (!DecodeBc7BlockAlpha(blk, alphas)) return false;
                if ((blk[0] & 0x0Fu) == 0u) bc7AnyAlphaMode = true;
                for (std::size_t y = 0; y < 4 && by * 4 + y < h; ++y) {
                    for (std::size_t x = 0; x < 4 && bx * 4 + x < w; ++x) {
                        const std::uint8_t a = alphas[y * 4 + x];
                        if (a < 255u) anyLtMax = true;
                        if (a > 0u) anyGt0 = true;
                    }
                }
            }
        }
        if (outHasAlphaChannel) *outHasAlphaChannel = bc7AnyAlphaMode;
    }

    outHasAlpha = anyLtMax;
    outAllZeroAlpha = anyLtMax && !anyGt0;
    return true;
}

SidecarTextureData ImageToTextureData(Image image, bool forceOpaqueZeroAlpha, bool emissiveAlpha,
                                      bool diffuse = false, float cutoff = 0.5f,
                                      int maxDimension = 0) {
    SidecarTextureData out;
    out.format = SidecarPixelFormat::BGRA8;
    if (emissiveAlpha) {
        // The self-illumination mask reads alpha: black texels leave lighting alone.
        for (std::size_t i = 0; i + 3 < image.bgra.size(); i += 4) {
            image.bgra[i + 3] =
                std::max({image.bgra[i], image.bgra[i + 1], image.bgra[i + 2]});
        }
    }
    bool anyAlphaLt255 = false;
    bool anyAlphaGt0 = false;
    for (std::size_t i = 3; i < image.bgra.size(); i += 4) {
        const std::uint8_t a = image.bgra[i];
        if (a < 255u) anyAlphaLt255 = true;
        if (a > 0u) anyAlphaGt0 = true;
        if (anyAlphaLt255 && anyAlphaGt0) break;
    }
    if (forceOpaqueZeroAlpha && anyAlphaLt255 && !anyAlphaGt0) {
        // 32-bit opaque TGA/DDS exported with all-zero alpha: treat as opaque.
        for (std::size_t i = 3; i < image.bgra.size(); i += 4) {
            image.bgra[i] = 255u;
        }
        anyAlphaLt255 = false;
    }
    out.hasAlpha = anyAlphaLt255;
    out.allZeroAlpha = anyAlphaLt255 && !anyAlphaGt0;

    const bool preserveAlphaCoverage = diffuse && out.hasAlpha && !out.allZeroAlpha;
    std::vector<Image> chain =
        BuildMipChainWithLimit(std::move(image), preserveAlphaCoverage, cutoff, maxDimension);
    out.mips.reserve(chain.size());
    for (Image& mip : chain) {
        out.mips.push_back(SidecarMip{mip.width, mip.height, std::move(mip.bgra)});
    }
    return out;
}

// Extracts one masked channel scaled to 0..255.
std::uint8_t Masked(std::uint32_t pixel, std::uint32_t mask, std::uint8_t fallback) {
    if (mask == 0) return fallback;
    int shift = 0;
    while (!((mask >> shift) & 1u)) ++shift;
    const std::uint32_t maxValue = mask >> shift;
    const std::uint64_t value = (pixel & mask) >> shift;
    return static_cast<std::uint8_t>(value * 255u / maxValue);
}

bool ReadFile(const fs::path& path, std::uintmax_t maxBytes, std::vector<std::uint8_t>& out) {
    std::error_code ec;
    const fs::file_status st = fs::symlink_status(path, ec);
    if (ec || fs::is_symlink(st) || !fs::is_regular_file(st)) return false;
    const std::uintmax_t size = fs::file_size(path, ec);
    if (ec || size == 0 || size > maxBytes) return false;
    std::ifstream in(path, std::ios::binary);
    if (!in) return false;
    out.resize(static_cast<std::size_t>(size));
    in.read(reinterpret_cast<char*>(out.data()), static_cast<std::streamsize>(out.size()));
    return in.gcount() == static_cast<std::streamsize>(out.size());
}

bool ParseFloat(std::string_view s, float& out) {
    if (!s.empty() && s.front() == '+') s.remove_prefix(1);
    float v = 0.0f;
    // from_chars ignores the process locale, which the game may have changed.
    const auto res = std::from_chars(s.data(), s.data() + s.size(), v);
    if (res.ec != std::errc{} || res.ptr != s.data() + s.size() || !std::isfinite(v)) return false;
    out = v;
    return true;
}

bool ParseRgbColor(std::string_view s, std::array<float, 3>& out) {
    for (int i = 0; i < 3; ++i) {
        const std::size_t comma = s.find(',');
        if (i < 2 && comma == std::string_view::npos) return false;
        if (i == 2 && comma != std::string_view::npos) return false;
        const std::string_view part =
            Trim(comma == std::string_view::npos ? s : s.substr(0, comma));
        float v = 0.0f;
        if (part.empty() || !ParseFloat(part, v)) return false;
        out[static_cast<std::size_t>(i)] = std::clamp(v, 0.0f, 4.0f);
        if (i < 2) s.remove_prefix(comma + 1);
    }
    return true;
}

bool IsValidSidecarRef(std::string_view raw) {
    if (raw.empty() || raw.size() > 256) return false;
    for (char c : raw) {
        const unsigned char uc = static_cast<unsigned char>(c);
        if (uc <= 0x20u || uc == 0x7Fu || c == '/' || c == '\\' || c == ':') return false;
    }
    return raw.front() != '.' && raw.back() != '.' && raw.find("..") == std::string_view::npos &&
           std::count(raw.begin(), raw.end(), '.') <= 2;
}

bool ParseSidecarRef(std::string_view raw, const std::string& defaultPkg,
                     std::string& outPkg, std::string& outTex) {
    outPkg.clear();
    outTex.clear();
    raw = Trim(raw);
    if (!IsValidSidecarRef(raw)) return false;
    const std::size_t dot = raw.find('.');
    if (dot == std::string_view::npos) {
        outPkg = defaultPkg;
        outTex = raw;
        return true;
    }
    outPkg = raw.substr(0, dot);
    outTex = raw.substr(raw.rfind('.') + 1); // Ignore the optional group as in ParseUTextureFullName.
    return true;
}

} // namespace

static bool DecodeTGAWithMeta(const std::uint8_t* data, std::size_t size, Image& out,
                              bool* outHasAlphaChannel) {
    if (outHasAlphaChannel) *outHasAlphaChannel = false;
    if (!data || size < 18) return false;
    const std::size_t idLength = data[0];
    const unsigned colorMapType = data[1];
    const unsigned type = data[2];
    const std::size_t mapLength = Le16(data + 5);
    const unsigned mapBits = data[7];
    const std::uint32_t w = Le16(data + 12);
    const std::uint32_t h = Le16(data + 14);
    const unsigned bpp = data[16];
    const unsigned descriptor = data[17];

    const bool rle = (type == 10 || type == 11);
    const bool gray = (type == 3 || type == 11);
    const bool color = (type == 2 || type == 10);
    if (colorMapType > 1 || (!gray && !color)) return false;
    if (gray ? (bpp != 8 && bpp != 16) : (bpp != 24 && bpp != 32)) return false;
    const bool hasAlpha = bpp == 16 || bpp == 32;

    std::size_t pos = 18 + idLength;
    if (colorMapType == 1) pos += mapLength * ((mapBits + 7) / 8);
    if (pos > size || !ValidDimensions(w, h)) return false;

    // Reject short files before allocating: an RLE packet covers at most 128 pixels.
    const std::size_t srcBytes = bpp / 8;
    const std::size_t count = static_cast<std::size_t>(w) * h;
    const std::size_t minBytes = rle ? (count + 127) / 128 * (1 + srcBytes) : count * srcBytes;
    Image decoded;
    if (minBytes > size - pos || !Allocate(decoded, w, h)) return false;

    const bool topDown = (descriptor & 0x20u) != 0;
    const bool rightToLeft = (descriptor & 0x10u) != 0;

    const auto store = [&](std::size_t index, const std::uint8_t* src) {
        std::size_t x = index % w;
        std::size_t y = index / w;
        if (rightToLeft) x = w - 1 - x;
        if (!topDown) y = h - 1 - y;
        std::uint8_t* dst = decoded.bgra.data() + (y * w + x) * 4;
        dst[0] = src[0];
        dst[1] = gray ? src[0] : src[1];
        dst[2] = gray ? src[0] : src[2];
        dst[3] = hasAlpha ? src[srcBytes - 1] : 255;
    };

    std::size_t index = 0;
    while (index < count) {
        std::size_t run = count - index;
        bool repeat = false;
        if (rle) {
            if (pos >= size) return false;
            const unsigned header = data[pos++];
            repeat = (header & 0x80u) != 0;
            run = (header & 0x7fu) + 1;
            if (run > count - index) return false;
        }
        const std::size_t need = (repeat ? 1 : run) * srcBytes;
        if (need > size - pos) return false;
        for (std::size_t i = 0; i < run; ++i) {
            store(index++, data + pos + (repeat ? 0 : i * srcBytes));
        }
        pos += need;
    }
    if (outHasAlphaChannel) *outHasAlphaChannel = hasAlpha && (descriptor & 0x0Fu) != 0;
    out = std::move(decoded);
    return true;
}

bool DecodeTGA(const std::uint8_t* data, std::size_t size, Image& out) {
    return DecodeTGAWithMeta(data, size, out, nullptr);
}

bool ParseCompressedDDS(const std::uint8_t* data, std::size_t size, SidecarTextureData& out,
                        int maxDimension) {
    CompressedDdsHeader hdr;
    if (maxDimension <= 0 || !ParseCompressedDdsHeader(data, size, hdr)) return false;
    const auto limit = static_cast<std::uint32_t>(maxDimension);

    SidecarTextureData parsed;
    parsed.format = hdr.format;
    parsed.mips.reserve(hdr.mipCount);

    const auto addMip = [&](std::uint32_t w, std::uint32_t h, std::size_t at, std::size_t bytes) {
        SidecarMip mip;
        mip.width = static_cast<int>(w);
        mip.height = static_cast<int>(h);
        mip.bytes.assign(data + at, data + at + bytes);
        parsed.mips.push_back(std::move(mip));
    };
    std::uint32_t skippedW = 0, skippedH = 0;
    std::size_t skippedOffset = 0, skippedBytes = 0;
    std::size_t offset = hdr.dataOffset;
    for (std::size_t m = 0; m < hdr.mipCount; ++m) {
        const std::uint32_t mw = std::max<std::uint32_t>(1u, hdr.width >> m);
        const std::uint32_t mh = std::max<std::uint32_t>(1u, hdr.height >> m);
        std::size_t mipBytes = 0;
        if (!ComputeCompressedMipBytes(mw, mh, hdr.blockBytes, mipBytes)) {
            if (m == 0) return false;
            break;
        }
        if (offset > size || mipBytes > size - offset) {
            if (m == 0) return false;
            break;
        }
        if (mw > limit || mh > limit) {
            skippedW = mw;
            skippedH = mh;
            skippedOffset = offset;
            skippedBytes = mipBytes;
            offset += mipBytes;
            continue;
        }
        addMip(mw, mh, offset, mipBytes);
        offset += mipBytes;
        if (mw == 1u && mh == 1u) break;
    }
    // Other formats are shrunk on the CPU by the caller. BC7 has no CPU decoder, so rather than
    // losing the map, use the smallest mip the file has.
    if (parsed.mips.empty() && skippedBytes != 0 && parsed.format == SidecarPixelFormat::BC7) {
        addMip(skippedW, skippedH, skippedOffset, skippedBytes);
    }
    if (parsed.mips.empty()) return false;

    const SidecarMip& top = parsed.mips[0];
    if (!InspectCompressedAlpha(parsed.format, top.bytes.data(),
                                static_cast<std::uint32_t>(top.width),
                                static_cast<std::uint32_t>(top.height), parsed.hasAlpha,
                                parsed.allZeroAlpha, &parsed.hasAlphaChannel)) {
        return false;
    }

    out = std::move(parsed);
    return true;
}

static bool DecodeDDSWithMeta(const std::uint8_t* data, std::size_t size, Image& out,
                              bool* outHasAlphaChannel) {
    if (outHasAlphaChannel) *outHasAlphaChannel = false;
    if (!data || size < 128 || std::memcmp(data, "DDS ", 4) != 0) return false;
    if (Le32(data + 4) != 124 || Le32(data + 76) != 32) return false;
    const std::uint32_t h = Le32(data + 12);
    const std::uint32_t w = Le32(data + 16);
    if (Le32(data + 112) & (0x200u | 0x200000u)) return false; // cubemap or volume
    const std::uint32_t pfFlags = Le32(data + 80);

    const bool fourCC = (pfFlags & 0x4u) != 0;
    std::uint32_t dxgi = 0;
    if (fourCC && std::memcmp(data + 84, "DX10", 4) == 0) {
        if (!ValidDx10Texture2D(data, size)) return false;
        dxgi = Le32(data + 128);
    }
    const bool rgba = dxgi == 28 || dxgi == 29;
    const bool bgra = dxgi == 87 || dxgi == 91;
    const bool r8 = dxgi == 61;
    if (fourCC && !rgba && !bgra && !r8) {
        CompressedDdsHeader hdr;
        if (!ParseCompressedDdsHeader(data, size, hdr)) return false;
        if (hdr.format == SidecarPixelFormat::BC7) return false; // BC7 uploads directly to GPU
        std::size_t mipBytes = 0;
        if (!ComputeCompressedMipBytes(hdr.width, hdr.height, hdr.blockBytes, mipBytes) ||
            hdr.dataOffset > size || mipBytes > size - hdr.dataOffset) {
            return false;
        }
        Image decoded;
        if (!Allocate(decoded, hdr.width, hdr.height)) return false;
        const std::uint8_t* pixels = data + hdr.dataOffset;
        const std::size_t bw = (static_cast<std::size_t>(hdr.width) + 3u) / 4u;
        const std::size_t bh = (static_cast<std::size_t>(hdr.height) + 3u) / 4u;
        for (std::size_t by = 0; by < bh; ++by) {
            for (std::size_t bx = 0; bx < bw; ++bx) {
                const std::uint8_t* block = pixels + (by * bw + bx) * hdr.blockBytes;
                std::uint8_t texels[16][4];
                if (hdr.format == SidecarPixelFormat::BC4) {
                    DecodeBc4Block(block, texels);
                } else if (hdr.format == SidecarPixelFormat::BC5) {
                    DecodeBc5Block(block, texels);
                } else {
                    const bool dxt1 = hdr.format == SidecarPixelFormat::DXT1;
                    const bool dxt3 = hdr.format == SidecarPixelFormat::DXT3;
                    const bool dxt5 = hdr.format == SidecarPixelFormat::DXT5;
                    DecodeColorBlock(dxt1 ? block : block + 8, dxt1, texels);
                    if (dxt3) DecodeDxt3Alpha(block, texels);
                    if (dxt5) DecodeDxt5Alpha(block, texels);
                }
                for (std::size_t y = 0; y < 4 && by * 4 + y < hdr.height; ++y) {
                    for (std::size_t x = 0; x < 4 && bx * 4 + x < hdr.width; ++x) {
                        std::memcpy(
                            decoded.bgra.data() + ((by * 4 + y) * hdr.width + bx * 4 + x) * 4,
                            texels[y * 4 + x], 4);
                    }
                }
            }
        }
        if (outHasAlphaChannel) {
            *outHasAlphaChannel =
                (hdr.format == SidecarPixelFormat::DXT3 || hdr.format == SidecarPixelFormat::DXT5);
        }
        out = std::move(decoded);
        return true;
    }

    const std::size_t offset = fourCC ? 148 : 128;
    const std::uint8_t* pixels = data + offset;
    const std::size_t available = size - offset;

    constexpr std::uint32_t kDdpfRgb = 0x40u;
    constexpr std::uint32_t kDdpfLuminance = 0x20000u;
    if (!fourCC && !(pfFlags & (kDdpfRgb | kDdpfLuminance))) return false;
    const bool isLuminance = fourCC ? r8 : (pfFlags & (kDdpfRgb | kDdpfLuminance)) == kDdpfLuminance;
    const std::uint32_t bits = fourCC ? (r8 ? 8u : 32u) : Le32(data + 88);
    std::uint32_t rMask = Le32(data + 92);
    std::uint32_t gMask = isLuminance ? 0u : Le32(data + 96);
    std::uint32_t bMask = isLuminance ? 0u : Le32(data + 100);
    std::uint32_t aMask = (pfFlags & 0x1u) ? Le32(data + 104) : 0u; // DDPF_ALPHAPIXELS
    if (fourCC) {
        rMask = bgra ? 0xff0000u : 0xffu;
        gMask = r8 ? 0u : 0xff00u;
        bMask = r8 ? 0u : (rgba ? 0xff0000u : 0xffu);
        aMask = r8 ? 0u : 0xff000000u;
    }
    // Pillow uses the high byte of a 32-bit mask for the last byte of L and LA pixels.
    if (isLuminance && bits == 8 && rMask == 0xff000000u) rMask = 0xffu;
    if (isLuminance && bits == 16 && rMask == 0xffu && aMask == 0xff000000u) aMask = 0xff00u;
    const bool la = isLuminance && bits == 16 && rMask == 0xffu && aMask == 0xff00u;
    if (!la && bits != 8 && bits != 24 && bits != 32) return false;
    if ((rMask | gMask | bMask) == 0 || !ValidDimensions(w, h)) return false;
    if (bits < 32) {
        if (((rMask | gMask | bMask) >> bits) != 0) return false;
        if ((aMask >> bits) != 0) aMask = 0; // an alpha channel the pixels have no room for
    }
    const std::size_t srcBytes = bits / 8;
    const std::size_t rowBytes = w * srcBytes;
    const auto flags = Le32(data + 8);
    const auto pitch = Le32(data + 20);
    const std::size_t stride = (flags & 0x8u) && pitch ? pitch : rowBytes;
    // Check the last row without overflowing size_t or requiring final padding.
    if (stride < rowBytes || available < rowBytes || h - 1 > (available - rowBytes) / stride)
        return false;
    if (!Allocate(out, w, h)) return false;
    for (std::size_t y = 0; y < h; ++y) {
        const auto* row = pixels + y * stride;
        for (std::size_t x = 0; x < w; ++x) {
            std::uint32_t pixel = 0;
            for (std::size_t c = 0; c < srcBytes; ++c) {
                pixel |= static_cast<std::uint32_t>(row[x * srcBytes + c]) << (8 * c);
            }
            std::uint8_t* dst = out.bgra.data() + (y * w + x) * 4;
            dst[2] = Masked(pixel, rMask, 0);
            dst[1] = isLuminance ? dst[2] : Masked(pixel, gMask, 0);
            dst[0] = isLuminance ? dst[2] : Masked(pixel, bMask, 0);
            dst[3] = Masked(pixel, aMask, 255);
        }
    }
    if (outHasAlphaChannel) *outHasAlphaChannel = (aMask != 0u);
    return true;
}

bool DecodeDDS(const std::uint8_t* data, std::size_t size, Image& out) {
    return DecodeDDSWithMeta(data, size, out, nullptr);
}

std::uint8_t PackORM(const Image* ao, const Image* roughness, const Image* metallic, Image& out,
                     const Image* height) {
    const Image* sources[4] = {ao, roughness, metallic, height};
    int w = 0;
    int h = 0;
    for (const Image* s : sources) {
        if (!s) continue;
        w = std::max(w, s->width);
        h = std::max(h, s->height);
    }
    if (!Allocate(out, static_cast<std::uint32_t>(w), static_cast<std::uint32_t>(h))) return 0;

    constexpr std::uint8_t kDefaults[4] = {255, 140, 0, 255};
    constexpr int kDstOffset[4] = {2, 1, 0, 3}; // R, G, B, A within BGRA
    std::uint8_t channels = 0;
    for (int c = 0; c < 4; ++c) {
        const Image* s = sources[c];
        if (s) channels = static_cast<std::uint8_t>(channels | (1u << c));
        for (int y = 0; y < h; ++y) {
            for (int x = 0; x < w; ++x) {
                std::uint8_t v = kDefaults[c];
                if (s) {
                    const auto sx = static_cast<std::size_t>(x) * s->width / w;
                    const auto sy = static_cast<std::size_t>(y) * s->height / h;
                    v = s->bgra[(sy * s->width + sx) * 4 + 2];
                }
                out.bgra[(static_cast<std::size_t>(y) * w + x) * 4 + kDstOffset[c]] = v;
            }
        }
    }
    return channels;
}

static Image DownsampleHalf(const Image& src) {
    Image dst;
    dst.width = std::max(1, src.width / 2);
    dst.height = std::max(1, src.height / 2);
    dst.bgra.resize(static_cast<std::size_t>(dst.width) * dst.height * 4u);
    if ((src.width > 1 && src.width % 2) || (src.height > 1 && src.height % 2)) {
        // Use the full source footprint when an axis has an odd length. For 2n+1
        // source texels, destination texel i spans the last n-i parts of texel
        // 2i, all n parts of the next texel, and the first i+1 parts of texel 2i+2.
        const auto weights = [](int extent, int i) -> std::array<int, 3> {
            if (extent == 1) return {1, 0, 0};
            const int half = extent / 2;
            if (extent % 2 == 0) return {half, half, 0};
            return {half - i, half, i + 1};
        };
        const auto area = static_cast<std::uint64_t>(src.width) * src.height;
        for (int y = 0; y < dst.height; ++y) {
            const auto wy = weights(src.height, y);
            for (int x = 0; x < dst.width; ++x) {
                const auto wx = weights(src.width, x);
                std::uint64_t sum[4]{};
                for (int dy = 0; dy < 3 && wy[dy]; ++dy) {
                    for (int dx = 0; dx < 3 && wx[dx]; ++dx) {
                        const auto w = static_cast<std::uint64_t>(wx[dx]) * wy[dy];
                        const auto* pixel = src.bgra.data() +
                            (static_cast<std::size_t>(2 * y + dy) * src.width + 2 * x + dx) * 4;
                        for (int c = 0; c < 4; ++c) sum[c] += w * pixel[c];
                    }
                }
                auto* pixel = dst.bgra.data() +
                    (static_cast<std::size_t>(y) * dst.width + x) * 4;
                for (int c = 0; c < 4; ++c)
                    pixel[c] = static_cast<std::uint8_t>((sum[c] + area / 2) / area);
            }
        }
        return dst;
    }
    for (int y = 0; y < dst.height; ++y) {
        const int y0 = std::min(y * 2, src.height - 1);
        const int y1 = std::min(y * 2 + 1, src.height - 1);
        for (int x = 0; x < dst.width; ++x) {
            const int x0 = std::min(x * 2, src.width - 1);
            const int x1 = std::min(x * 2 + 1, src.width - 1);
            const auto at = [&src](int px, int py, int c) -> unsigned {
                return src.bgra[(static_cast<std::size_t>(py) * src.width + px) * 4 + c];
            };
            for (int c = 0; c < 4; ++c) {
                const unsigned sum = at(x0, y0, c) + at(x1, y0, c) + at(x0, y1, c) +
                                     at(x1, y1, c);
                dst.bgra[(static_cast<std::size_t>(y) * dst.width + x) * 4 + c] =
                    static_cast<std::uint8_t>((sum + 2) / 4);
            }
        }
    }
    return dst;
}

void DownsampleToMaxDimension(Image& img, int maxDim) {
    if (maxDim <= 0 || img.width <= 0 || img.height <= 0) return;
    while (img.width > maxDim || img.height > maxDim) {
        img = DownsampleHalf(img);
    }
}

std::vector<Image> BuildMipChain(Image base) {
    return BuildMipChain(std::move(base), false);
}

static void PreserveAlphaCoverage(Image& mip, float targetCoverage, int threshold) {
    std::array<std::size_t, 256> histogram{};
    for (std::size_t i = 3; i < mip.bgra.size(); i += 4) ++histogram[mip.bgra[i]];
    const float total = static_cast<float>(mip.bgra.size() / 4);

    // Find the closest achievable coverage, preferring the original threshold on ties.
    // Never turn fully transparent texels on or fully opaque texels off.
    std::size_t covered = 0;
    int best = threshold;
    float bestError = 2.0f;
    for (int a = 255; a >= 1; --a) {
        covered += histogram[static_cast<std::size_t>(a)];
        const float error = std::abs(static_cast<float>(covered) / total - targetCoverage);
        const auto order = error <=> bestError;
        if (std::is_lt(order) ||
            (std::is_eq(order) && std::abs(a - threshold) < std::abs(best - threshold))) {
            bestError = error;
            best = a;
        }
    }
    if (best == threshold) return;
    // Only move texels that must change sides. Global scaling fades solid regions.
    for (std::size_t i = 3; i < mip.bgra.size(); i += 4) {
        auto& a = mip.bgra[i];
        if (a >= threshold && a < best) a = static_cast<std::uint8_t>(threshold - 1);
        else if (a >= best && a < threshold) a = static_cast<std::uint8_t>(threshold);
    }
}

std::vector<Image> BuildMipChain(Image base, bool preserveAlphaCoverage, float cutoff) {
    return BuildMipChainWithLimit(std::move(base), preserveAlphaCoverage, cutoff, 0);
}

static std::vector<Image> BuildMipChainWithLimit(Image base, bool preserveAlphaCoverage,
                                                float cutoff, int maxDimension) {
    float targetCoverage = 0.0f;
    int threshold = 128;
    if (preserveAlphaCoverage && cutoff > 0.0f && cutoff < 1.0f) {
        // The fragment shader discards alpha <= cutoff.
        threshold = static_cast<int>(cutoff * 255.0f) + 1;
        const std::size_t total = base.bgra.size() / 4;
        std::size_t covered = 0;
        std::size_t midAlpha = 0;
        for (std::size_t i = 3; i < base.bgra.size(); i += 4) {
            const std::uint8_t a = base.bgra[i];
            if (a >= threshold) ++covered;
            if (a >= 16 && a <= 239) ++midAlpha;
        }
        // Only adjust cutout-like alpha masks; leave continuous translucent gradients untouched.
        if (covered > 0 && covered < total && midAlpha * 4 <= total) {
            targetCoverage = static_cast<float>(covered) / static_cast<float>(total);
        }
    }
    // On 32-bit builds, discard oversized levels after measuring the original
    // coverage. The first level we keep still needs the original cutoff correction.
    const bool trimmed = maxDimension > 0 &&
        (base.width > maxDimension || base.height > maxDimension);
    if (trimmed) DownsampleToMaxDimension(base, maxDimension);

    std::vector<Image> mips;
    mips.push_back(std::move(base));
    while (mips.back().width > 1 || mips.back().height > 1) {
        // Downsample before correcting the previous level so adjustments never compound.
        Image next = DownsampleHalf(mips.back());
        if (targetCoverage > 0.0f && (trimmed || mips.size() > 1) &&
            mips.back().bgra.size() / 4 >= 4) {
            PreserveAlphaCoverage(mips.back(), targetCoverage, threshold);
        }
        mips.push_back(std::move(next));
    }
    return mips;
}

// --- CRC-32, RFC 1951 Inflate, and ZIP Central Directory reader -------------

std::uint32_t Crc32(const std::uint8_t* data, std::size_t size) {
    static const std::array<std::uint32_t, 256> table = [] {
        std::array<std::uint32_t, 256> t{};
        for (std::uint32_t i = 0; i < 256; ++i) {
            std::uint32_t c = i;
            for (int k = 0; k < 8; ++k) {
                c = (c & 1u) ? (0xEDB88320u ^ (c >> 1)) : (c >> 1);
            }
            t[i] = c;
        }
        return t;
    }();
    std::uint32_t crc = 0xFFFFFFFFu;
    if (!data) return 0;
    for (std::size_t i = 0; i < size; ++i) {
        crc = table[(crc ^ data[i]) & 0xFFu] ^ (crc >> 8);
    }
    return crc ^ 0xFFFFFFFFu;
}

namespace {

struct BitReader {
    const std::uint8_t* data = nullptr;
    std::size_t size = 0;
    std::size_t pos = 0;
    std::uint64_t bits = 0;
    int count = 0;

    bool ReadBits(int n, std::uint32_t& out) {
        while (count < n) {
            if (pos >= size) return false;
            bits |= static_cast<std::uint64_t>(data[pos++]) << count;
            count += 8;
        }
        out = static_cast<std::uint32_t>(bits & ((1ull << n) - 1ull));
        bits >>= n;
        count -= n;
        return true;
    }

    void AlignByte() {
        const int drop = count & 7;
        bits >>= drop;
        count -= drop;
    }

    bool ReadByte(std::uint8_t& out) {
        if (count >= 8) {
            out = static_cast<std::uint8_t>(bits & 0xFFu);
            bits >>= 8;
            count -= 8;
            return true;
        }
        if (pos >= size) return false;
        out = data[pos++];
        return true;
    }

    bool ReadLe16(std::uint16_t& out) {
        std::uint8_t lo = 0, hi = 0;
        if (!ReadByte(lo) || !ReadByte(hi)) return false;
        out = static_cast<std::uint16_t>(lo | (static_cast<std::uint16_t>(hi) << 8));
        return true;
    }
};

struct HuffTable {
    static constexpr int kMaxBits = 15;
    static constexpr int kMaxSyms = 288;
    int maxBits = 0;
    std::array<int, kMaxBits + 1> count{};
    std::array<std::uint16_t, kMaxSyms> symbols{};

    bool Build(const std::uint8_t* lengths, int numSyms, bool allowEmpty,
               bool allowSingleCode = false) {
        if (numSyms <= 0 || numSyms > kMaxSyms) return false;
        count.fill(0);
        maxBits = 0;
        for (int i = 0; i < numSyms; ++i) {
            const int len = lengths[i];
            if (len > kMaxBits) return false;
            if (len > 0) {
                ++count[len];
                if (len > maxBits) maxBits = len;
            }
        }
        if (maxBits == 0) return allowEmpty;

        int left = 1;
        for (int len = 1; len <= maxBits; ++len) {
            left = (left << 1) - count[len];
            if (left < 0) return false; // oversubscribed code lengths
        }
        if (left > 0 && !(allowSingleCode && maxBits == 1 && count[1] == 1)) {
            return false; // incomplete code table
        }

        std::array<int, kMaxBits + 1> offs{};
        int total = 0;
        for (int len = 1; len <= kMaxBits; ++len) {
            offs[len] = total;
            total += count[len];
        }
        for (int sym = 0; sym < numSyms; ++sym) {
            const int len = lengths[sym];
            if (len > 0) symbols[offs[len]++] = static_cast<std::uint16_t>(sym);
        }
        return true;
    }

    bool Decode(BitReader& br, int& sym) const {
        if (maxBits == 0) return false;
        int code = 0;
        int first = 0;
        int index = 0;
        for (int len = 1; len <= maxBits; ++len) {
            std::uint32_t bit = 0;
            if (!br.ReadBits(1, bit)) return false;
            code |= static_cast<int>(bit);
            const int cnt = count[len];
            if (code - cnt < first) {
                sym = symbols[index + (code - first)];
                return true;
            }
            index += cnt;
            first = (first + cnt) << 1;
            code <<= 1;
        }
        return false;
    }
};

constexpr std::size_t kMaxZipEntries = 16384;
constexpr std::size_t kMaxZipCentralDirBytes = 16u * 1024u * 1024u;
constexpr std::size_t kMaxZipNameBytes = 512;

bool ValidateZipEntryPath(std::string_view raw, std::string& outNorm, bool& outIsDir) {
    outNorm.clear();
    outIsDir = false;
    if (raw.empty() || raw.size() > kMaxZipNameBytes) return false;
    std::string norm;
    norm.reserve(raw.size());
    for (char c : raw) {
        const unsigned char uc = static_cast<unsigned char>(c);
        if (uc < 0x20u || uc == 0x7Fu || c == ':') return false;
        norm.push_back(c == '\\' ? '/' : c);
    }
    if (norm.front() == '/') return false;
    if (norm.back() == '/') {
        outIsDir = true;
        norm.pop_back();
        if (norm.empty()) return false;
    }
    std::size_t start = 0;
    while (start <= norm.size()) {
        const std::size_t slash = norm.find('/', start);
        const std::string_view seg =
            (slash == std::string::npos) ? std::string_view(norm).substr(start)
                                         : std::string_view(norm).substr(start, slash - start);
        if (seg.empty() || seg == "." || seg == "..") return false;
        if (slash == std::string::npos) break;
        start = slash + 1;
    }
    outNorm = std::move(norm);
    return true;
}

bool ParseCentralDirBuffer(const std::uint8_t* cd, std::size_t cdSize, std::uint16_t totalEntries,
                           std::uint64_t fileLimit, std::vector<ZipEntryInfo>& out) {
    out.clear();
    if (totalEntries > kMaxZipEntries) return false;
    out.reserve(std::min<std::size_t>(totalEntries, 256));
    std::size_t pos = 0;
    for (std::uint16_t i = 0; i < totalEntries; ++i) {
        if (pos + 46 > cdSize) return false;
        const std::uint8_t* h = cd + pos;
        if (Le32(h) != 0x02014B50u) return false;
        const std::uint16_t flags = Le16(h + 8);
        const std::uint16_t method = Le16(h + 10);
        const std::uint32_t crc = Le32(h + 16);
        const std::uint32_t compSize = Le32(h + 20);
        const std::uint32_t uncompSize = Le32(h + 24);
        const std::uint16_t nameLen = Le16(h + 28);
        const std::uint16_t extraLen = Le16(h + 30);
        const std::uint16_t commentLen = Le16(h + 32);
        const std::uint32_t localOff = Le32(h + 42);
        const std::size_t entrySize =
            46u + static_cast<std::size_t>(nameLen) + extraLen + commentLen;
        if (entrySize > cdSize - pos) return false;

        const std::string_view rawName(reinterpret_cast<const char*>(h + 46), nameLen);
        pos += entrySize;

        // Skip encrypted entries or unsupported ZIP64 sentinels safely.
        if ((flags & 1u) != 0) continue;
        if (compSize == 0xFFFFFFFFu || uncompSize == 0xFFFFFFFFu || localOff == 0xFFFFFFFFu) {
            continue;
        }
        if (static_cast<std::uint64_t>(localOff) + 30u > fileLimit) continue;

        std::string norm;
        bool isDir = false;
        if (!ValidateZipEntryPath(rawName, norm, isDir)) continue;
        if (isDir) continue;
        if (method != 0 && method != 8) continue;

        ZipEntryInfo info;
        info.name = std::move(norm);
        info.method = method;
        info.crc32 = crc;
        info.compSize = compSize;
        info.uncompSize = uncompSize;
        info.localHeaderOffset = localOff;
        out.push_back(std::move(info));
    }
    return true;
}

bool LocateEocd(const std::uint8_t* tail, std::size_t tailSize, std::uint64_t totalFileSize,
                std::uint16_t& outEntries, std::uint32_t& outCdSize, std::uint32_t& outCdOffset) {
    if (!tail || tailSize < 22 || totalFileSize < 22) return false;
    const std::uint64_t tailBase = totalFileSize - tailSize;
    for (std::size_t i = tailSize - 22 + 1; i-- > 0;) {
        if (Le32(tail + i) != 0x06054B50u) continue;
        const std::uint16_t commentLen = Le16(tail + i + 20);
        if (tailBase + i + 22u + commentLen != totalFileSize) continue;
        const std::uint16_t diskNum = Le16(tail + i + 4);
        const std::uint16_t cdDisk = Le16(tail + i + 6);
        const std::uint16_t diskEntries = Le16(tail + i + 8);
        const std::uint16_t totalEntries = Le16(tail + i + 10);
        const std::uint32_t cdSize = Le32(tail + i + 12);
        const std::uint32_t cdOffset = Le32(tail + i + 16);
        if (diskNum != 0 || cdDisk != 0 || diskEntries != totalEntries) return false;
        if (totalEntries == 0xFFFFu || cdSize == 0xFFFFFFFFu || cdOffset == 0xFFFFFFFFu) {
            return false; // ZIP64 not supported
        }
        const std::uint64_t eocdOffset = tailBase + i;
        if (cdSize > kMaxZipCentralDirBytes || cdOffset > eocdOffset ||
            cdSize > eocdOffset - cdOffset) {
            return false;
        }
        outEntries = totalEntries;
        outCdSize = cdSize;
        outCdOffset = cdOffset;
        return true;
    }
    return false;
}

bool ReadZipEntryFromFile(const fs::path& archivePath, const ZipEntryInfo& entry,
                          std::size_t maxOutBytes, std::vector<std::uint8_t>& out) {
    out.clear();
    if (entry.method != 0 && entry.method != 8) return false;
    if (entry.uncompSize > maxOutBytes) return false;
    if (entry.method == 0 && entry.compSize != entry.uncompSize) return false;
    if (entry.compSize > maxOutBytes + 65536u) return false;

    std::error_code ec;
    const fs::file_status st = fs::symlink_status(archivePath, ec);
    if (ec || fs::is_symlink(st) || !fs::is_regular_file(st)) return false;
    const std::uintmax_t fileSize = fs::file_size(archivePath, ec);
    if (ec || entry.localHeaderOffset > fileSize || 30u > fileSize - entry.localHeaderOffset) {
        return false;
    }

    std::ifstream in(archivePath, std::ios::binary);
    if (!in) return false;
    in.seekg(static_cast<std::streamoff>(entry.localHeaderOffset), std::ios::beg);
    std::uint8_t lfh[30]{};
    in.read(reinterpret_cast<char*>(lfh), sizeof(lfh));
    if (in.gcount() != sizeof(lfh) || Le32(lfh) != 0x04034B50u) return false;
    const std::uint64_t headerExtra =
        30u + static_cast<std::uint64_t>(Le16(lfh + 26)) + static_cast<std::uint64_t>(Le16(lfh + 28));
    if (headerExtra > fileSize - entry.localHeaderOffset) return false;
    const std::uint64_t dataOffset = entry.localHeaderOffset + headerExtra;
    if (entry.compSize > fileSize - dataOffset) return false;

    in.seekg(static_cast<std::streamoff>(dataOffset), std::ios::beg);
    std::vector<std::uint8_t> comp(entry.compSize);
    if (entry.compSize > 0) {
        in.read(reinterpret_cast<char*>(comp.data()), static_cast<std::streamsize>(comp.size()));
        if (in.gcount() != static_cast<std::streamsize>(comp.size())) return false;
    }
    if (entry.method == 0) {
        out = std::move(comp);
    } else {
        if (!InflateRaw(comp.data(), comp.size(), entry.uncompSize, out)) return false;
        if (out.size() != entry.uncompSize) return false;
    }
    return Crc32(out.data(), out.size()) == entry.crc32;
}

} // namespace

bool InflateRaw(const std::uint8_t* src, std::size_t srcSize, std::size_t maxOutBytes,
                std::vector<std::uint8_t>& out) {
    out.clear();
    if (!src && srcSize > 0) return false;
    if (maxOutBytes > 0) {
        const std::size_t capLimit = static_cast<std::size_t>(kMaxMapBytes);
        const std::size_t scaledSrc =
            (srcSize <= capLimit / 8u) ? (srcSize * 8u) : capLimit;
        const std::size_t reserveBytes =
            std::min<std::size_t>(maxOutBytes, std::min<std::size_t>(capLimit,
                                                                     std::max<std::size_t>(scaledSrc, 64u * 1024u)));
        out.reserve(reserveBytes);
    }

    static constexpr int kLenBase[29] = {3,  4,  5,  6,  7,  8,  9,  10, 11,  13,
                                         15, 17, 19, 23, 27, 31, 35, 43, 51,  59,
                                         67, 83, 99, 115, 131, 163, 195, 227, 258};
    static constexpr int kLenExtra[29] = {0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2,
                                          2, 3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0};
    static constexpr int kDistBase[30] = {1,    2,    3,    4,    5,    7,    9,    13,
                                          17,   25,   33,   49,   65,   97,   129,  193,
                                          257,  385,  513,  769,  1025, 1537, 2049, 3073,
                                          4097, 6145, 8193, 12289, 16385, 24577};
    static constexpr int kDistExtra[30] = {0, 0, 0, 0, 1, 1, 2, 2,  3,  3,  4,  4,  5,  5,  6,
                                           6, 7, 7, 8, 8, 9, 9, 10, 10, 11, 11, 12, 12, 13, 13};
    static constexpr int kCodeOrder[19] = {16, 17, 18, 0, 8,  7, 9,  6, 10, 5,
                                           11, 4,  12, 3, 13, 2, 14, 1, 15};

    BitReader br{src, srcSize};
    bool finalBlock = false;
    // ZIP members use raw DEFLATE. Each block selects its own literal and distance
    // tables, but references can reach back into output from earlier blocks.
    while (!finalBlock) {
        std::uint32_t bfinal = 0, btype = 0;
        if (!br.ReadBits(1, bfinal) || !br.ReadBits(2, btype)) return false;
        finalBlock = (bfinal != 0);

        if (btype == 0) {
            br.AlignByte();
            std::uint16_t len = 0, nlen = 0;
            if (!br.ReadLe16(len) || !br.ReadLe16(nlen)) return false;
            if (static_cast<std::uint16_t>(len ^ 0xFFFFu) != nlen) return false;
            if (len > maxOutBytes - out.size()) return false;
            const std::size_t base = out.size();
            out.resize(base + len);
            for (std::uint16_t i = 0; i < len; ++i) {
                if (!br.ReadByte(out[base + i])) return false;
            }
            continue;
        }
        if (btype == 3) return false;

        HuffTable litTable;
        HuffTable distTable;
        if (btype == 1) {
            std::uint8_t litLen[288];
            for (int i = 0; i <= 143; ++i) litLen[i] = 8;
            for (int i = 144; i <= 255; ++i) litLen[i] = 9;
            for (int i = 256; i <= 279; ++i) litLen[i] = 7;
            for (int i = 280; i <= 287; ++i) litLen[i] = 8;
            std::uint8_t distLen[32];
            for (int i = 0; i < 32; ++i) distLen[i] = 5;
            if (!litTable.Build(litLen, 288, false) || !distTable.Build(distLen, 32, false)) {
                return false;
            }
        } else {
            std::uint32_t hlitBits = 0, hdistBits = 0, hclenBits = 0;
            if (!br.ReadBits(5, hlitBits) || !br.ReadBits(5, hdistBits) ||
                !br.ReadBits(4, hclenBits)) {
                return false;
            }
            const int hlit = static_cast<int>(hlitBits) + 257;
            const int hdist = static_cast<int>(hdistBits) + 1;
            const int hclen = static_cast<int>(hclenBits) + 4;
            if (hlit > 286 || hdist > 30) return false;

            std::uint8_t codeLengths[19]{};
            for (int i = 0; i < hclen; ++i) {
                std::uint32_t v = 0;
                if (!br.ReadBits(3, v)) return false;
                codeLengths[kCodeOrder[i]] = static_cast<std::uint8_t>(v);
            }
            HuffTable codeTable;
            if (!codeTable.Build(codeLengths, 19, false)) return false;

            std::uint8_t lens[286 + 30]{};
            const int total = hlit + hdist;
            int idx = 0;
            while (idx < total) {
                int sym = 0;
                if (!codeTable.Decode(br, sym)) return false;
                if (sym < 16) {
                    lens[idx++] = static_cast<std::uint8_t>(sym);
                } else {
                    std::uint32_t extra = 0;
                    int rep = 0;
                    std::uint8_t val = 0;
                    if (sym == 16) {
                        if (idx == 0 || !br.ReadBits(2, extra)) return false;
                        rep = static_cast<int>(extra) + 3;
                        val = lens[idx - 1];
                    } else if (sym == 17) {
                        if (!br.ReadBits(3, extra)) return false;
                        rep = static_cast<int>(extra) + 3;
                    } else if (sym == 18) {
                        if (!br.ReadBits(7, extra)) return false;
                        rep = static_cast<int>(extra) + 11;
                    } else {
                        return false;
                    }
                    if (rep > total - idx) return false;
                    for (int r = 0; r < rep; ++r) lens[idx++] = val;
                }
            }
            if (lens[256] == 0) return false; // EOB symbol must be present
            if (!litTable.Build(lens, hlit, false, true) ||
                !distTable.Build(lens + hlit, hdist, true, true)) {
                return false;
            }
        }

        for (;;) {
            int sym = 0;
            if (!litTable.Decode(br, sym)) return false;
            if (sym < 256) {
                if (out.size() >= maxOutBytes) return false;
                out.push_back(static_cast<std::uint8_t>(sym));
            } else if (sym == 256) {
                break;
            } else if (sym <= 285) {
                const int lenIdx = sym - 257;
                std::uint32_t extra = 0;
                if (kLenExtra[lenIdx] > 0 && !br.ReadBits(kLenExtra[lenIdx], extra)) return false;
                const std::size_t length = static_cast<std::size_t>(kLenBase[lenIdx]) + extra;

                int distSym = 0;
                if (!distTable.Decode(br, distSym) || distSym >= 30) return false;
                std::uint32_t distExtra = 0;
                if (kDistExtra[distSym] > 0 && !br.ReadBits(kDistExtra[distSym], distExtra)) {
                    return false;
                }
                const std::size_t dist = static_cast<std::size_t>(kDistBase[distSym]) + distExtra;
                if (dist == 0 || dist > out.size() || length > maxOutBytes - out.size()) {
                    return false;
                }
                // A run can be longer than its backward distance. Copy forward by index so
                // new bytes feed the same run and a resize cannot invalidate a source pointer.
                const std::size_t start = out.size();
                out.resize(start + length);
                for (std::size_t i = 0; i < length; ++i) {
                    out[start + i] = out[start + i - dist];
                }
            } else {
                return false;
            }
        }
    }
    return true;
}

bool ParseZipCentralDirectory(const std::uint8_t* data, std::size_t size,
                              std::vector<ZipEntryInfo>& out) {
    out.clear();
    if (!data || size < 22) return false;
    const std::size_t tailSize = std::min<std::size_t>(size, 65557u);
    std::uint16_t entries = 0;
    std::uint32_t cdSize = 0;
    std::uint32_t cdOffset = 0;
    if (!LocateEocd(data + (size - tailSize), tailSize, size, entries, cdSize, cdOffset)) {
        return false;
    }
    return ParseCentralDirBuffer(data + cdOffset, cdSize, entries, size, out);
}

bool ExtractZipEntryFromMemory(const std::uint8_t* zipData, std::size_t zipSize,
                               const ZipEntryInfo& entry, std::size_t maxOutBytes,
                               std::vector<std::uint8_t>& out) {
    out.clear();
    if (!zipData || (entry.method != 0 && entry.method != 8)) return false;
    if (entry.uncompSize > maxOutBytes) return false;
    if (entry.method == 0 && entry.compSize != entry.uncompSize) return false;
    if (entry.localHeaderOffset > zipSize || 30u > zipSize - entry.localHeaderOffset) return false;
    const std::uint8_t* lfh = zipData + entry.localHeaderOffset;
    if (Le32(lfh) != 0x04034B50u) return false;
    const std::uint64_t headerExtra =
        30u + static_cast<std::uint64_t>(Le16(lfh + 26)) + static_cast<std::uint64_t>(Le16(lfh + 28));
    if (headerExtra > zipSize - entry.localHeaderOffset) return false;
    const std::uint64_t dataOff = entry.localHeaderOffset + headerExtra;
    if (entry.compSize > zipSize - dataOff) return false;
    const std::uint8_t* payload = zipData + dataOff;
    if (entry.method == 0) {
        out.assign(payload, payload + entry.compSize);
    } else {
        if (!InflateRaw(payload, entry.compSize, entry.uncompSize, out)) return false;
        if (out.size() != entry.uncompSize) return false;
    }
    return Crc32(out.data(), out.size()) == entry.crc32;
}

bool ParseUTextureFullName(const char* fullName, std::string& outPkg, std::string& outTex) {
    outPkg.clear();
    outTex.clear();
    if (!fullName) return false;
    const std::string_view s(fullName);
    const std::size_t space = s.find(' ');
    if (space == std::string_view::npos || space == 0) return false;
    const std::string_view path = s.substr(space + 1);
    // Names become file paths, so reject separators and further spaces.
    if (path.find_first_of(" /\\") != std::string_view::npos) return false;
    const std::size_t first = path.find('.');
    if (first == std::string_view::npos || first == 0) return false;
    const std::size_t last = path.rfind('.');
    if (last + 1 >= path.size()) return false;
    outPkg = path.substr(0, first);
    outTex = path.substr(last + 1);
    return true;
}

void MaterialOverrides::Merge(const MaterialOverrides& o) {
    if (o.roughness) roughness = o.roughness;
    if (o.metallic) metallic = o.metallic;
    if (o.normalStrength) normalStrength = o.normalStrength;
    if (o.specularScale) specularScale = o.specularScale;
    if (o.alphaCutout) alphaCutout = o.alphaCutout;
    if (o.pomScale) pomScale = o.pomScale;
    if (o.bareSkinMatte) bareSkinMatte = o.bareSkinMatte;
    if (o.skinMaskInOrmAlpha) skinMaskInOrmAlpha = o.skinMaskInOrmAlpha;
    if (o.flipNormalY) flipNormalY = o.flipNormalY;
    if (o.pbrReplaceCombiner) pbrReplaceCombiner = o.pbrReplaceCombiner;
    if (o.emissiveOverride) emissiveOverride = o.emissiveOverride;
    if (o.emissiveScale) emissiveScale = o.emissiveScale;
    if (o.rimColor) rimColor = o.rimColor;
    if (o.rimStrength) rimStrength = o.rimStrength;
    if (o.rimPower) rimPower = o.rimPower;
    if (o.eyeProfile) eyeProfile = o.eyeProfile;
    if (o.eyeAmbientLift) eyeAmbientLift = o.eyeAmbientLift;
    if (o.hairProfile) hairProfile = o.hairProfile;
    if (o.hairShift) hairShift = o.hairShift;
    if (o.sheen) sheen = o.sheen;
    if (o.sheenColor) sheenColor = o.sheenColor;
    if (o.sheenRoughness) sheenRoughness = o.sheenRoughness;
    if (o.clearcoat) clearcoat = o.clearcoat;
    if (o.clearcoatRoughness) clearcoatRoughness = o.clearcoatRoughness;
    if (o.normalFrom) normalFrom = o.normalFrom;
    if (o.ormFrom) ormFrom = o.ormFrom;
}

void MaterialsIni::Parse(std::string_view text, const InvalidBoolFn& invalidBool) {
    std::string narrowed;
    if (text.substr(0, 2) == "\xFF\xFE") {
        narrowed.reserve(text.size() / 2);
        for (std::size_t i = 2; i + 1 < text.size(); i += 2)
            narrowed.push_back(text[i + 1] == '\0' ? text[i] : '?');
        text = narrowed;
    } else if (text.substr(0, 3) == "\xEF\xBB\xBF") text.remove_prefix(3);
    std::string section;
    while (!text.empty()) {
        const std::size_t eol = text.find('\n');
        std::string_view line = text.substr(0, eol);
        text.remove_prefix(eol == std::string_view::npos ? text.size() : eol + 1);
        line = Trim(line.substr(0, line.find_first_of(";#")));
        if (line.empty()) continue;
        if (line.front() == '[') {
            section = (line.back() == ']')
                          ? Lower(Trim(line.substr(1, line.size() - 2)))
                          : std::string();
            continue;
        }
        const std::size_t eq = line.find('=');
        if (section.empty() || eq == std::string_view::npos) continue;
        const std::string key = Lower(Trim(line.substr(0, eq)));
        const std::string_view value = Trim(line.substr(eq + 1));

        MaterialOverrides one;
        float f = 0.0f;
        bool b = false;
        const auto boolean = [&]() {
            if (ParseIniBool(value, b)) return true;
            if (invalidBool) invalidBool(key, value);
            return false;
        };
        std::array<float, 3> rgb{};
        const auto number = [&](std::optional<float>& dst, float lo, float hi) {
            if (ParseFloat(value, f)) dst = std::clamp(f, lo, hi);
        };
        if (key == "roughness") number(one.roughness, 0.0f, 1.0f);
        else if (key == "metallic") number(one.metallic, 0.0f, 1.0f);
        else if (key == "normalstrength") number(one.normalStrength, 0.0f, 8.0f);
        else if (key == "specularscale") number(one.specularScale, 0.0f, 16.0f);
        else if (key == "alphacutout") number(one.alphaCutout, 0.0f, 1.0f);
        else if (key == "pomscale") number(one.pomScale, 0.0f, 0.1f);
        else if (key == "bareskinmatte" && boolean()) one.bareSkinMatte = b;
        else if (key == "skinmaskinormalpha" && boolean()) one.skinMaskInOrmAlpha = b;
        else if (key == "flipnormaly" && boolean()) one.flipNormalY = b;
        else if (key == "pbrreplacecombiner" && boolean()) one.pbrReplaceCombiner = b;
        else if (key == "emissiveoverride" && boolean()) one.emissiveOverride = b;
        else if (key == "emissivescale") number(one.emissiveScale, 0.0f, 16.0f);
        else if (key == "rimcolor" && ParseRgbColor(value, rgb)) one.rimColor = rgb;
        else if (key == "rimstrength") number(one.rimStrength, 0.0f, 4.0f);
        else if (key == "rimpower") number(one.rimPower, 0.5f, 16.0f);
        else if (key == "eyeprofile" && boolean()) one.eyeProfile = b;
        else if (key == "eyeambientlift") number(one.eyeAmbientLift, 0.0f, 1.0f);
        else if (key == "hairprofile" && boolean()) one.hairProfile = b;
        else if (key == "hairshift") number(one.hairShift, -1.0f, 1.0f);
        else if (key == "sheen") number(one.sheen, 0.0f, 2.0f);
        else if (key == "sheencolor" && ParseRgbColor(value, rgb)) {
            for (float& channel : rgb) channel = std::clamp(channel, 0.0f, 2.0f);
            one.sheenColor = rgb;
        } else if (key == "sheenroughness") number(one.sheenRoughness, 0.05f, 1.0f);
        else if (key == "clearcoat") number(one.clearcoat, 0.0f, 1.0f);
        else if (key == "clearcoatroughness") number(one.clearcoatRoughness, 0.045f, 1.0f);
        else if (key == "normalfrom" && IsValidSidecarRef(value)) one.normalFrom = std::string(value);
        else if (key == "ormfrom" && IsValidSidecarRef(value)) one.ormFrom = std::string(value);
        else continue;
        sections_[section].Merge(one);
    }
}

MaterialOverrides MaterialsIni::Find(const std::string& pkg, const std::string& tex) const {
    MaterialOverrides out;
    if (tex.empty()) return out;
    for (const std::string& key : {Lower(tex), Lower(pkg + "." + tex)}) {
        if (const auto it = sections_.find(key); it != sections_.end()) out.Merge(it->second);
    }
    return out;
}

// A single decoder owns the existing name/alias caches. Its upload callback
// parks one mip chain until the render thread commits it or cancels it. Only
// copied names, numeric IDs and clamp flags cross the thread boundary.
struct SidecarStore::Stream {
    struct Job {
        std::uint64_t id, ticket; // ticket 0 is an ordered Forget
        std::string pkg, tex;
        bool clampU, clampV, lost;
    };
    struct Entry {
        std::uint64_t ticket;
        SidecarLookupResult value{};
    };
    struct Result {
        std::uint64_t id, ticket;
        SidecarLookupResult value;
        bool refresh = false;
    };
    struct Transfer {
        const Job* job = nullptr;
        std::uint64_t texture = 0;
        const SidecarTextureData* data = nullptr;
        bool accepted = false;
        bool cancelled = false;
    };

    SidecarStore& store;
    std::unordered_map<std::uint64_t, Entry> visible; // render thread only
    std::uint64_t serial = 0;
    std::size_t pending = 0;
    static constexpr std::size_t kMaxPending = 1024;
    std::mutex mutex;
    std::condition_variable wake;
    std::deque<Job> jobs;
    std::deque<Result> completed;
    std::vector<std::string> messages;
    Transfer transfer;
    std::atomic<bool> stopping{false};
    bool cancelled = false; // worker only
    bool failed = false;
    std::thread worker;

    explicit Stream(SidecarStore& owner) : store(owner), worker([this] { Run(); }) {}

    void Stop() {
        {
            std::lock_guard lock(mutex);
            stopping = true;
        }
        wake.notify_one();
        worker.join();
    }

    // No GL or engine calls on this thread. The Job and map remain alive
    // throughout the handoff. Stop wakes a decoder waiting on a lost context.
    void Run() noexcept {
        try {
            for (;;) {
                std::unique_lock lock(mutex);
                wake.wait(lock, [this] { return stopping || !jobs.empty(); });
                if (stopping) return;
                Job job = std::move(jobs.front());
                jobs.pop_front();
                lock.unlock();
                if (!job.ticket) {
                    store.ForgetNow(job.id, job.lost);
                    continue;
                }
                cancelled = false;
                auto result = store.ResolveNow(job.id, job.pkg, job.tex,
                    [&](std::uint64_t id, const SidecarTextureData& map) {
                        std::unique_lock guard(mutex);
                        if (stopping || cancelled) return false;
                        transfer = {&job, id, &map, false};
                        wake.wait(guard, [this] { return stopping || !transfer.data; });
                        cancelled = stopping || transfer.cancelled;
                        return !cancelled && transfer.accepted;
                    });
                if (stopping) return;
                if (cancelled) {
                    // Fix the named cache before an already queued alias can see this miss.
                    store.ForgetNow(job.id, false);
                } else if (auto it = store.byCacheId_.find(job.id); it != store.byCacheId_.end()) {
                    it->second.ticket = job.ticket;
                }
                lock.lock();
                completed.push_back({job.id, job.ticket, std::move(result)});
            }
        } catch (...) {
            std::lock_guard lock(mutex);
            failed = true;
        }
    }

    // The resolver repaired a failed named entry. Publish the same update to
    // aliases, but never overwrite a reused engine ID or charge it as a new job.
    void Refresh(std::uint64_t id, std::uint64_t ticket, const SidecarLookupResult& value) {
        if (!ticket || cancelled || stopping) return;
        std::lock_guard lock(mutex);
        completed.push_back({id, ticket, value, true});
    }

    const SidecarLookupResult* Find(std::uint64_t id) const {
        auto it = visible.find(id);
        return it == visible.end() ? nullptr : &it->second.value;
    }

    const SidecarLookupResult& Queue(std::uint64_t id, const std::string& pkg,
                                     const std::string& tex, bool clampU, bool clampV) {
        if (const auto* cached = Find(id)) return *cached;
        // Do not cache overflow as a permanent miss. Try again on a later draw.
        static const SidecarLookupResult empty{};
        if (pending >= kMaxPending) return empty;
        const auto ticket = ++serial;
        try {
            auto& entry = visible.emplace(id, Entry{ticket}).first->second;
            {
                std::lock_guard lock(mutex);
                jobs.push_back({id, ticket, pkg, tex, clampU, clampV, false});
            }
            ++pending;
            wake.notify_one();
            return entry.value;
        } catch (...) {
            visible.erase(id);
            return empty;
        }
    }

    void Forget(std::uint64_t id, bool lost) {
        if (!visible.erase(id)) return;
        {
            std::lock_guard lock(mutex);
            try {
                jobs.push_back({id, 0, {}, {}, false, false, lost});
            } catch (...) {
                failed = true;
            }
        }
        wake.notify_one();
    }

    // Called only on the render thread, with a valid context and before drawing.
    bool Pump(const StreamUploadFn& upload) {
        std::unique_lock lock(mutex);
        if (failed) return false;
        while (!completed.empty()) {
            auto& done = completed.front();
            const auto it = visible.find(done.id);
            if (it != visible.end() && it->second.ticket == done.ticket)
                it->second.value = std::move(done.value);
            if (!done.refresh) --pending;
            completed.pop_front();
        }
        std::vector<std::string> logs;
        logs.swap(messages);
        const Transfer current = transfer;
        lock.unlock();
        for (const auto& msg : logs) store.log_(msg.c_str());
        if (!current.data) return true;

        const Job& job = *current.job;
        const auto it = visible.find(job.id);
        const bool valid = it != visible.end() && it->second.ticket == job.ticket;
        // The render thread alone can stop the worker. Never hold the mutex
        // over a driver call, and never use a stale job's sampler or pixels.
        const auto status = upload(current.texture, valid ? current.data : nullptr,
                                   job.clampU, job.clampV);
        if (valid && status == TransferStatus::Pending) return true;
        lock.lock();
        transfer.data = nullptr;
        transfer.accepted = valid && status == TransferStatus::Ready;
        transfer.cancelled = !valid;
        lock.unlock();
        wake.notify_one();
        return true;
    }
};

SidecarStore::SidecarStore(LogFn log) : log_(log) {}

SidecarStore::~SidecarStore() {
    if (stream_) stream_->Stop();
}

void SidecarStore::Emit(const char* message) const {
    if (!log_) return;
    if (!stream_) {
        log_(message);
        return;
    }
    std::lock_guard lock(stream_->mutex);
    if (stream_->messages.size() < 32) stream_->messages.emplace_back(message);
}

void SidecarStore::EnableStreaming(bool s3tcSupported) {
    if (stream_ || streamFailed_ || !byCacheId_.empty() || !Active()) return;
    // The index and all feature settings are fixed for the worker's lifetime.
    s3tcUploadEnabled_ = s3tcSupported;
    try {
        stream_ = std::make_unique<Stream>(*this);
    } catch (...) {
        streamFailed_ = true;
        Emit("UrGLDrv: sidecar worker unavailable, loading synchronously");
    }
}

bool SidecarStore::PumpUploads(const StreamUploadFn& upload) {
    if (!stream_) return true;
    try {
        if (stream_->Pump(upload)) return true;
    } catch (...) {
        // An exceptional upload must also release the parked decoder.
    }
    stream_->Stop();
    stream_.reset();
    // Engine IDs may have pending forgets. Preserve committed GL textures by name.
    byCacheId_.clear();
    for (auto& item : byName_) {
        if (item.second.state == UploadState::Failed) item.second.state = UploadState::Retry;
    }
    streamFailed_ = true;
    Emit("UrGLDrv: sidecar worker stopped, loading synchronously");
    return false;
}

void SidecarStore::Configure(fs::path root, std::vector<fs::path> iniFiles) {
    Clear();
    root_ = std::move(root);
    iniFiles_ = std::move(iniFiles);
    configured_ = true;
}

void SidecarStore::ConfigureFromEnvironment() {
    std::error_code ec;
#ifdef _WIN32
    fs::path exeDir;
    wchar_t exePath[MAX_PATH];
    const DWORD length = GetModuleFileNameW(nullptr, exePath, MAX_PATH);
    if (length > 0 && length < MAX_PATH) exeDir = fs::path(exePath).parent_path();
#else
    fs::path exeDir = fs::read_symlink("/proc/self/exe", ec).parent_path();
    if (ec) exeDir.clear();
#endif

    fs::path root;
    if (const char* env = std::getenv("URGL_SIDECAR_DIR"); env && *env) {
        root = env;
    } else if (!exeDir.empty() && fs::is_directory(exeDir / "../TexturesPBR", ec)) {
        root = exeDir / "../TexturesPBR";
    } else if (fs::is_directory("../TexturesPBR", ec)) {
        root = "../TexturesPBR";
    } else {
        root = "./TexturesPBR";
    }
    constexpr const char* kIni = "UrGLDrv_Materials.ini";
    std::vector<fs::path> inis{root / kIni};
    if (!exeDir.empty()) inis.push_back(exeDir / kIni);
    inis.emplace_back(kIni); // the game runs from System/
    Configure(std::move(root), std::move(inis));
}

static bool safeStr(const fs::path& p, std::string& out) {
    try {
        out = p.string();
        return true;
    } catch (...) {
        return false;
    }
}

void SidecarStore::ScanArchive(const fs::path& archivePath, std::size_t& remainingBudget,
                               const MaterialsIni::InvalidBoolFn& invalidBool) {
    std::error_code ec;
    const fs::file_status st = fs::symlink_status(archivePath, ec);
    if (ec || fs::is_symlink(st) || !fs::is_regular_file(st)) return;
    const std::uintmax_t fileSize = fs::file_size(archivePath, ec);
    if (ec || fileSize < 22) return;

    std::ifstream in(archivePath, std::ios::binary);
    if (!in) return;

    const std::size_t tailSize = static_cast<std::size_t>(std::min<std::uintmax_t>(fileSize, 65557u));
    std::vector<std::uint8_t> tail(tailSize);
    in.seekg(static_cast<std::streamoff>(fileSize - tailSize), std::ios::beg);
    in.read(reinterpret_cast<char*>(tail.data()), static_cast<std::streamsize>(tailSize));
    if (in.gcount() != static_cast<std::streamsize>(tailSize)) return;

    std::uint16_t totalEntries = 0;
    std::uint32_t cdSize = 0;
    std::uint32_t cdOffset = 0;
    if (!LocateEocd(tail.data(), tail.size(), fileSize, totalEntries, cdSize, cdOffset)) {
        if (log_) {
            std::string name;
            if (!safeStr(archivePath.filename(), name)) name = "(unknown)";
            LogFailure(name.c_str(), "invalid ZIP/UPBR archive");
        }
        return;
    }

    std::vector<std::uint8_t> cd(cdSize);
    if (cdSize > 0) {
        in.seekg(static_cast<std::streamoff>(cdOffset), std::ios::beg);
        in.read(reinterpret_cast<char*>(cd.data()), static_cast<std::streamsize>(cdSize));
        if (in.gcount() != static_cast<std::streamsize>(cdSize)) return;
    }

    std::vector<ZipEntryInfo> entries;
    if (!ParseCentralDirBuffer(cd.data(), cd.size(), totalEntries, fileSize, entries)) {
        if (log_) {
            std::string name;
            if (!safeStr(archivePath.filename(), name)) name = "(unknown)";
            LogFailure(name.c_str(), "ZIP/UPBR central directory invalid or exceeds entry limit");
        }
        return;
    }

    const std::size_t archiveIdx = archives_.size();
    archives_.push_back(archivePath);

    std::optional<ZipEntryInfo> iniEntry;
    const std::size_t initialKeys = zipFiles_.size();
    bool budgetExceeded = false;
    for (ZipEntryInfo& e : entries) {
        std::string key = Lower(e.name);
        if (key.rfind("texturespbr/", 0) == 0) key.erase(0, 12);
        if (key.empty()) continue;

        if (key == "urgldrv_materials.ini") {
            iniEntry = std::move(e);
            continue;
        }
        const std::size_t dot = key.rfind('.');
        if (dot == std::string::npos) continue;
        const std::string_view ext = std::string_view(key).substr(dot);
        if (ext != ".dds" && ext != ".tga") continue;

        // Allow flat "tex_n.dds" or one package folder "pkg/tex_n.dds".
        const std::size_t firstSlash = key.find('/');
        if (firstSlash != std::string::npos && key.find('/', firstSlash + 1) != std::string::npos) {
            continue;
        }
        const auto existing = zipFiles_.find(key);
        if (existing != zipFiles_.end()) {
            auto& list = existing->second;
            if (!list.empty() && list.back().archiveIndex == archiveIdx) {
                // Keep only the last duplicate entry within a single archive.
                list.back().entry = std::move(e);
            } else {
                if (list.size() >= kMaxPackCandidatesPerPath || remainingBudget == 0) {
                    // Preserve later-pack priority even when the index is full.
                    list.erase(list.begin());
                } else {
                    --remainingBudget;
                }
                list.push_back(ZipMapEntry{archiveIdx, std::move(e)});
            }
        } else if (remainingBudget > 0 && zipFiles_.size() - initialKeys < kMaxScanEntries) {
            zipFiles_.emplace(std::move(key),
                              std::vector<ZipMapEntry>{ZipMapEntry{archiveIdx, std::move(e)}});
            --remainingBudget;
        } else {
            budgetExceeded = true;
        }
    }
    if (budgetExceeded && log_) {
        std::string name;
        if (!safeStr(archivePath.filename(), name)) name = "(unknown)";
        LogFailure(name.c_str(), "pack or total sidecar index limit reached; extra paths ignored");
    }

    if (iniEntry) {
        std::vector<std::uint8_t> bytes;
        if (ReadZipEntryFromFile(archivePath, *iniEntry, kMaxIniBytes, bytes)) {
            MaterialsIni parsed;
            parsed.Parse({reinterpret_cast<const char*>(bytes.data()), bytes.size()}, invalidBool);
            if (!parsed.Empty()) inis_.push_back(std::move(parsed));
        } else if (log_) {
            std::string name;
            if (!safeStr(archivePath.filename(), name)) name = "(unknown)";
            LogFailure(name.c_str(), "cannot read UrGLDrv_Materials.ini (corrupt or > 1 MB)");
        }
    }
}

void SidecarStore::Load() {
    if (!configured_) ConfigureFromEnvironment();
    loaded_ = true;

    const auto isMap = [&](const fs::path& p) {
        std::string raw;
        if (!safeStr(p.extension(), raw)) return false;
        const std::string ext = Lower(raw);
        return ext == ".dds" || ext == ".tga";
    };
    const auto isArchive = [&](const fs::path& p) {
        std::string raw;
        if (!safeStr(p.extension(), raw)) return false;
        const std::string ext = Lower(raw);
        return ext == ".zip" || ext == ".upbr";
    };
    struct DiscoveredFile {
        std::string key;
        std::string sortPath;
        fs::path path;
    };
    struct DiscoveredArchive {
        std::string lowerName;
        std::string sortPath;
        fs::path path;
    };
    std::vector<DiscoveredFile> discovered;
    std::vector<DiscoveredArchive> archivePaths;
    std::error_code ec;
    for (fs::directory_iterator it(root_, ec), end; !ec && it != end; it.increment(ec)) {
        std::error_code entryEc;
        const fs::file_status st = fs::symlink_status(it->path(), entryEc);
        if (entryEc || fs::is_symlink(st)) continue;
        std::string rawName;
        if (!safeStr(it->path().filename(), rawName)) continue;
        const std::string name = Lower(rawName);
        if (fs::is_directory(st)) {
            std::error_code subEc;
            for (fs::directory_iterator sub(it->path(), subEc); !subEc && sub != end;
                 sub.increment(subEc)) {
                std::error_code subStatEc;
                const fs::file_status subSt = fs::symlink_status(sub->path(), subStatEc);
                if (subStatEc || fs::is_symlink(subSt) || !fs::is_regular_file(subSt)) continue;
                if (!isMap(sub->path())) continue;
                std::string rawSub;
                std::string sortPath;
                if (!safeStr(sub->path().filename(), rawSub) || !safeStr(sub->path(), sortPath)) {
                    continue;
                }
                discovered.push_back({name + "/" + Lower(rawSub), std::move(sortPath),
                                      sub->path()});
            }
        } else if (fs::is_regular_file(st)) {
            if (isArchive(it->path())) {
                std::string sortPath;
                if (!safeStr(it->path(), sortPath)) continue;
                archivePaths.push_back({name, std::move(sortPath), it->path()});
            } else if (isMap(it->path())) {
                std::string sortPath;
                if (!safeStr(it->path(), sortPath)) continue;
                discovered.push_back({name, std::move(sortPath), it->path()});
            }
        }
    }

    // Scan .zip / .upbr packs alphabetically first so later packs override earlier ones
    // and loose files + loose UrGLDrv_Materials.ini override all packs.
    std::sort(archivePaths.begin(), archivePaths.end(),
              [](const DiscoveredArchive& a, const DiscoveredArchive& b) {
                  if (a.lowerName != b.lowerName) return a.lowerName < b.lowerName;
                  return a.sortPath < b.sortPath;
              });
    // Each pack can add up to 8192 paths. Keep the original aggregate candidate bound.
    std::size_t archiveBudget = kMaxScanEntries * kMaxPackCandidatesPerPath;
    std::set<std::pair<std::string, std::string>> warned;
    const MaterialsIni::InvalidBoolFn invalidBool = [&](const std::string& key, std::string_view value) {
        if (log_ && warned.emplace(key, Lower(value)).second) {
            const std::string msg = "UrGLDrv: invalid UrGLDrv_Materials.ini boolean for " + key +
                                    "; keeping previous value";
            Emit(msg.c_str());
        }
    };
    for (const DiscoveredArchive& entry : archivePaths) {
        try {
            ScanArchive(entry.path, archiveBudget, invalidBool);
        } catch (const fs::filesystem_error& e) {
            LogFailure(entry.lowerName.c_str(), e.code().message().c_str());
        } catch (const std::exception& e) {
            LogFailure(entry.lowerName.c_str(), e.what());
        }
    }

    // Sort loose files before capping so discovery never depends on filesystem directory order.
    std::sort(discovered.begin(), discovered.end(),
              [](const DiscoveredFile& a, const DiscoveredFile& b) {
                  if (a.key != b.key) return a.key < b.key;
                  return a.sortPath < b.sortPath;
              });
    const bool truncated = discovered.size() > kMaxScanEntries;
    const std::size_t limit = std::min(discovered.size(), kMaxScanEntries);
    for (std::size_t i = 0; i < limit; ++i) {
        files_.emplace(std::move(discovered[i].key), std::move(discovered[i].path));
    }

    // Loose INI files always override INIs embedded inside .zip / .upbr packs.
    for (const fs::path& ini : iniFiles_) {
        std::vector<std::uint8_t> bytes;
        if (ReadFile(ini, kMaxIniBytes, bytes)) {
            MaterialsIni parsed;
            parsed.Parse({reinterpret_cast<const char*>(bytes.data()), bytes.size()}, invalidBool);
            if (!parsed.Empty()) inis_.push_back(std::move(parsed));
        }
    }
    if (log_ && truncated) {
        Emit("UrGLDrv: TexturesPBR/ has more than 8192 entries; the rest are ignored");
    }
    if (log_ && (!files_.empty() || !zipFiles_.empty())) {
        char msg[256];
        std::snprintf(msg, sizeof(msg),
                      "UrGLDrv: %zu loose + %zu pack sidecar PBR textures found (%zu pack(s))",
                      files_.size(), zipFiles_.size(), archives_.size());
        Emit(msg);
    }
}

bool SidecarStore::Active() {
    if (!loaded_) {
        try {
            Load();
        } catch (const fs::filesystem_error& e) {
            LogFailure("scan", e.code().message().c_str()); // what() would name the full path
        } catch (const std::exception& e) {
            LogFailure("scan", e.what()); // keep whatever was listed before the failure
        }
    }
    return !files_.empty() || !zipFiles_.empty() || !inis_.empty();
}

void SidecarStore::Forget(std::uint64_t engineCacheId, bool lostUpload) {
    if (stream_) stream_->Forget(engineCacheId, lostUpload);
    else ForgetNow(engineCacheId, lostUpload);
}

void SidecarStore::ForgetNow(std::uint64_t engineCacheId, bool lostUpload) {
    const auto it = byCacheId_.find(engineCacheId);
    if (it == byCacheId_.end()) return;
    // Normal engine evictions can reuse named uploads. A lost GL upload cannot.
    const auto& lost = it->second.result;
    if (const auto named = byName_.find(it->second.nameKey); named != byName_.end()) {
        const auto& entry = named->second.result;
        if (entry.diffuseId == lost.diffuseId && entry.normalId == lost.normalId &&
            entry.ormId == lost.ormId && entry.emissiveId == lost.emissiveId) {
            if (lostUpload) named->second = NamedEntry{{}, UploadState::Retry};
            else if (named->second.state == UploadState::Failed) {
                named->second.state = UploadState::Retry;
            }
        }
    }
    if (lostUpload) {
        if (lost.normalId != 0) {
            for (auto sit = sharedNormalIds_.begin(); sit != sharedNormalIds_.end();) {
                if (sit->second == lost.normalId) sit = sharedNormalIds_.erase(sit);
                else ++sit;
            }
        }
        if (lost.ormId != 0) {
            for (auto sit = sharedOrm_.begin(); sit != sharedOrm_.end();) {
                if (sit->second.ormId == lost.ormId) sit = sharedOrm_.erase(sit);
                else ++sit;
            }
        }
    }
    byCacheId_.erase(it);
}

void SidecarStore::Clear() {
    if (stream_) {
        stream_->Stop();
        stream_.reset();
    }
    streamFailed_ = false;
    files_.clear();
    archives_.clear();
    zipFiles_.clear();
    inis_.clear();
    byName_.clear();
    sharedNormalIds_.clear();
    sharedOrm_.clear();
    byCacheId_.clear();
    loaded_ = false;
}

const SidecarLookupResult* SidecarStore::Find(std::uint64_t engineCacheId) const {
    if (stream_) return stream_->Find(engineCacheId);
    const auto it = byCacheId_.find(engineCacheId);
    return it == byCacheId_.end() ? nullptr : &it->second.result;
}

bool SidecarStore::HasMap(const std::string& pkg, const std::string& tex,
                          std::string_view suffix) const {
    return MapRank(pkg, tex, suffix) > 0;
}

std::size_t SidecarStore::MapRank(const std::string& pkg, const std::string& tex,
                                  std::string_view suffix) const {
    const std::string base = Lower(tex) + "_" + Lower(suffix);
    const std::size_t looseRank = archives_.size() + 1;
    std::size_t best = 0;
    for (const std::string& prefix : {Lower(pkg) + "/", std::string()}) {
        for (const char* ext : {".dds", ".tga"}) {
            const std::string key = prefix + base + ext;
            if (files_.count(key)) return looseRank;
            if (const auto it = zipFiles_.find(key); it != zipFiles_.end()) {
                for (const ZipMapEntry& entry : it->second) {
                    best = std::max(best, entry.archiveIndex + 1);
                }
            }
        }
    }
    return best;
}

bool SidecarStore::LoadMap(const std::string& pkg, const std::string& tex, std::string_view suffix,
                           Image& out, std::size_t* outLoadedRank) const {
    if (outLoadedRank) *outLoadedRank = 0;
    if (stream_ && (stream_->stopping || stream_->cancelled)) return false;
    const std::string base = Lower(tex) + "_" + Lower(suffix);
    const std::size_t looseRank = archives_.size() + 1;
    // Loose files always take priority over .zip / .upbr packs.
    for (const std::string& prefix : {Lower(pkg) + "/", std::string()}) {
        for (const char* ext : {".dds", ".tga"}) {
            const auto it = files_.find(prefix + base + ext);
            if (it == files_.end()) continue;
            std::vector<std::uint8_t> bytes;
            if (ReadFile(it->second, kMaxMapBytes, bytes) &&
                (ext[1] == 'd' ? DecodeDDS(bytes.data(), bytes.size(), out)
                               : DecodeTGA(bytes.data(), bytes.size(), out))) {
                if constexpr (sizeof(void*) == 4) DownsampleToMaxDimension(out, 2048);
                if (outLoadedRank) *outLoadedRank = looseRank;
                return true;
            }
            if (log_) {
                char msg[512];
                std::string name;
                if (!safeStr(it->second.filename(), name)) name = "(unknown)";
                std::snprintf(msg, sizeof(msg), "UrGLDrv: cannot load sidecar %.400s",
                              name.c_str());
                Emit(msg);
            }
        }
    }
    // Rank pack matches by pack order first (higher archiveIndex wins), then pkg/ before flat
    // and .dds before .tga within the same pack, falling back to earlier packs on decode failure.
    struct PackCandidate {
        const ZipMapEntry* match = nullptr;
        bool isDds = false;
        int specificity = 0;
    };
    std::vector<PackCandidate> candidates;
    int specificity = 0;
    for (const std::string& prefix : {Lower(pkg) + "/", std::string()}) {
        for (const char* ext : {".dds", ".tga"}) {
            const auto it = zipFiles_.find(prefix + base + ext);
            if (it != zipFiles_.end()) {
                for (const ZipMapEntry& entry : it->second) {
                    candidates.push_back({&entry, ext[1] == 'd', specificity});
                }
            }
            ++specificity;
        }
    }
    std::sort(candidates.begin(), candidates.end(),
              [](const PackCandidate& a, const PackCandidate& b) {
                  if (a.match->archiveIndex != b.match->archiveIndex) {
                      return a.match->archiveIndex > b.match->archiveIndex;
                  }
                  return a.specificity < b.specificity;
              });
    for (const PackCandidate& cand : candidates) {
        const ZipMapEntry& match = *cand.match;
        std::vector<std::uint8_t> bytes;
        const fs::path& archivePath = archives_[match.archiveIndex];
        if (ReadZipEntryFromFile(archivePath, match.entry, kMaxMapBytes, bytes) &&
            (cand.isDds ? DecodeDDS(bytes.data(), bytes.size(), out)
                        : DecodeTGA(bytes.data(), bytes.size(), out))) {
            if constexpr (sizeof(void*) == 4) DownsampleToMaxDimension(out, 2048);
            if (outLoadedRank) *outLoadedRank = match.archiveIndex + 1;
            return true;
        }
        if (log_) {
            char msg[512];
            std::snprintf(msg, sizeof(msg), "UrGLDrv: cannot load pack sidecar %.400s",
                          match.entry.name.c_str());
            Emit(msg);
        }
    }
    return false;
}

bool SidecarStore::LoadGpuTexture(const std::string& pkg, const std::string& tex,
                                  std::string_view suffix, std::uint8_t allowedCompressedMask,
                                  bool forceOpaqueZeroAlpha, bool emissiveMode,
                                  SidecarTextureData& out, std::size_t* outLoadedRank,
                                  float cutoff) const {
    if (outLoadedRank) *outLoadedRank = 0;
    if (stream_ && (stream_->stopping || stream_->cancelled)) return false;
    const std::string base = Lower(tex) + "_" + Lower(suffix);
    const std::size_t looseRank = archives_.size() + 1;
    const auto finishDecoded = [&](Image decoded, bool hasAlphaChannel) {
        const bool diffuse = suffix == "d";
        constexpr int maxDimension = sizeof(void*) == 4 ? 2048 : 0;
        if (!diffuse && maxDimension > 0) DownsampleToMaxDimension(decoded, maxDimension);
        out = ImageToTextureData(std::move(decoded), forceOpaqueZeroAlpha, emissiveMode,
                                 diffuse, cutoff, diffuse ? maxDimension : 0);
        out.hasAlphaChannel = hasAlphaChannel;
        return true;
    };
    const auto tryDecode = [&](const std::vector<std::uint8_t>& bytes, bool isDds,
                               const char* label) -> bool {
        if (isDds) {
            SidecarTextureData comp;
            if (ParseCompressedDDS(bytes.data(), bytes.size(), comp)) {
                const bool allowed = (allowedCompressedMask & FormatBit(comp.format)) != 0;
                const bool isS3tc = IsS3tcFormat(comp.format);
                if (!allowed) {
                    if (log_) {
                        char msg[512];
                        std::snprintf(msg, sizeof(msg),
                                      "UrGLDrv: compressed format not supported for %.400s", label);
                        Emit(msg);
                    }
                    return false;
                }
                if (emissiveMode && (isS3tc || !comp.hasAlpha || comp.allZeroAlpha)) {
                    if (!isS3tc) {
                        if (log_) {
                            char msg[512];
                            std::snprintf(
                                msg, sizeof(msg),
                                "UrGLDrv: BC7 _E sidecar requires non-empty alpha mask; skipping "
                                "%.340s",
                                label);
                            Emit(msg);
                        }
                        return false;
                    }
                    // DXT _E always uses CPU DecodeDDS so alpha = max(R, G, B) stays backwards
                    // compatible with existing packs.
                } else if (isS3tc && comp.mips.size() == 1 &&
                           (comp.mips[0].width > 1 || comp.mips[0].height > 1)) {
                    // Single-mip DXT falls through to CPU DecodeDDS + BuildMipChain to avoid
                    // shimmering at distance; multi-mip DXT uploads directly compressed.
                } else if (forceOpaqueZeroAlpha && comp.allZeroAlpha &&
                           (comp.format == SidecarPixelFormat::DXT3 ||
                            comp.format == SidecarPixelFormat::DXT5)) {
                    // All-zero alpha DXT3/DXT5 diffuse falls through to CPU DecodeDDS -> alpha=255.
                } else if (!isS3tc || s3tcUploadEnabled_) {
                    if (forceOpaqueZeroAlpha && comp.allZeroAlpha &&
                        comp.format == SidecarPixelFormat::BC7) {
                        comp.hasAlpha = false;
                    }
                    out = std::move(comp);
                    return true;
                }
                // Fall through to CPU DecodeDDS for S3TC fallback / single-mip DXT / DXT _E /
                // zero-alpha DXT3/5.
                Image decoded;
                bool hasAlphaChannel = false;
                if (!DecodeDDSWithMeta(bytes.data(), bytes.size(), decoded, &hasAlphaChannel)) {
                    return false;
                }
                return finishDecoded(std::move(decoded), hasAlphaChannel);
            }
            // If no compressed mip fit, only CPU-downsample formats allowed for this map.
            CompressedDdsHeader hdr;
            if (ParseCompressedDdsHeader(bytes.data(), bytes.size(), hdr) &&
                !(allowedCompressedMask & FormatBit(hdr.format))) {
                return false;
            }
            Image decoded;
            bool hasAlphaChannel = false;
            if (!DecodeDDSWithMeta(bytes.data(), bytes.size(), decoded, &hasAlphaChannel)) {
                return false;
            }
            return finishDecoded(std::move(decoded), hasAlphaChannel);
        }
        Image decoded;
        bool hasAlphaChannel = false;
        if (!DecodeTGAWithMeta(bytes.data(), bytes.size(), decoded, &hasAlphaChannel)) return false;
        return finishDecoded(std::move(decoded), hasAlphaChannel);
    };

    // Loose files always take priority over .zip / .upbr packs.
    for (const std::string& prefix : {Lower(pkg) + "/", std::string()}) {
        for (const char* ext : {".dds", ".tga"}) {
            const auto it = files_.find(prefix + base + ext);
            if (it == files_.end()) continue;
            std::string name;
            if (!safeStr(it->second.filename(), name)) name = "(unknown)";
            std::vector<std::uint8_t> bytes;
            if (ReadFile(it->second, kMaxMapBytes, bytes) &&
                tryDecode(bytes, ext[1] == 'd', name.c_str())) {
                if (outLoadedRank) *outLoadedRank = looseRank;
                return true;
            }
            if (log_) {
                char msg[512];
                std::snprintf(msg, sizeof(msg), "UrGLDrv: cannot load sidecar %.400s",
                              name.c_str());
                Emit(msg);
            }
        }
    }

    struct PackCandidate {
        const ZipMapEntry* match = nullptr;
        bool isDds = false;
        int specificity = 0;
    };
    std::vector<PackCandidate> candidates;
    int specificity = 0;
    for (const std::string& prefix : {Lower(pkg) + "/", std::string()}) {
        for (const char* ext : {".dds", ".tga"}) {
            const auto it = zipFiles_.find(prefix + base + ext);
            if (it != zipFiles_.end()) {
                for (const ZipMapEntry& entry : it->second) {
                    candidates.push_back({&entry, ext[1] == 'd', specificity});
                }
            }
            ++specificity;
        }
    }
    std::sort(candidates.begin(), candidates.end(),
              [](const PackCandidate& a, const PackCandidate& b) {
                  if (a.match->archiveIndex != b.match->archiveIndex) {
                      return a.match->archiveIndex > b.match->archiveIndex;
                  }
                  return a.specificity < b.specificity;
              });
    for (const PackCandidate& cand : candidates) {
        const ZipMapEntry& match = *cand.match;
        std::vector<std::uint8_t> bytes;
        const fs::path& archivePath = archives_[match.archiveIndex];
        if (ReadZipEntryFromFile(archivePath, match.entry, kMaxMapBytes, bytes) &&
            tryDecode(bytes, cand.isDds, match.entry.name.c_str())) {
            if (outLoadedRank) *outLoadedRank = match.archiveIndex + 1;
            return true;
        }
        if (log_) {
            char msg[512];
            std::snprintf(msg, sizeof(msg), "UrGLDrv: cannot load pack sidecar %.400s",
                          match.entry.name.c_str());
            Emit(msg);
        }
    }
    return false;
}

const SidecarLookupResult& SidecarStore::Resolve(std::uint64_t engineCacheId,
                                                 const std::string& pkg, const std::string& tex,
                                                 const UploadFn& upload, bool clampU, bool clampV) {
    if (stream_) return stream_->Queue(engineCacheId, pkg, tex, clampU, clampV);
    return ResolveNow(engineCacheId, pkg, tex, upload);
}

const SidecarLookupResult& SidecarStore::ResolveNow(std::uint64_t engineCacheId,
                                                    const std::string& pkg, const std::string& tex,
                                                    const UploadFn& upload) {
    if (const auto it = byCacheId_.find(engineCacheId); it != byCacheId_.end())
        return it->second.result;

    // No exception may escape into the engine; a failed load is remembered as a miss.
    try {
        if (!loaded_) Load();

        constexpr std::uint8_t kDiffuseFormats =
            FormatBit(SidecarPixelFormat::DXT1) | FormatBit(SidecarPixelFormat::DXT3) |
            FormatBit(SidecarPixelFormat::DXT5) | FormatBit(SidecarPixelFormat::BC4) |
            FormatBit(SidecarPixelFormat::BC7);
        constexpr std::uint8_t kNormalFormats =
            FormatBit(SidecarPixelFormat::DXT1) | FormatBit(SidecarPixelFormat::DXT3) |
            FormatBit(SidecarPixelFormat::DXT5) | FormatBit(SidecarPixelFormat::BC5) |
            FormatBit(SidecarPixelFormat::BC7);
        constexpr std::uint8_t kOrmFormats =
            FormatBit(SidecarPixelFormat::DXT1) | FormatBit(SidecarPixelFormat::DXT3) |
            FormatBit(SidecarPixelFormat::DXT5) | FormatBit(SidecarPixelFormat::BC7);
        constexpr std::uint8_t kEmissiveFormats =
            FormatBit(SidecarPixelFormat::DXT1) | FormatBit(SidecarPixelFormat::DXT3) |
            FormatBit(SidecarPixelFormat::DXT5) | FormatBit(SidecarPixelFormat::BC7);

        const std::string key = Lower(pkg + "." + tex);
        auto named = byName_.find(key);
        if (named == byName_.end() || named->second.state == UploadState::Retry) {
            SidecarLookupResult result;
            if (named != byName_.end()) {
                // Normal and ORM ids are reused through their own shared caches.
                const auto& previous = named->second.result;
                result.diffuseId = previous.diffuseId;
                result.diffuseWidth = previous.diffuseWidth;
                result.diffuseHeight = previous.diffuseHeight;
                result.diffuseHasAlpha = previous.diffuseHasAlpha;
                result.emissiveId = previous.emissiveId;
            }
            UploadState state = UploadState::Complete;
            const auto uploadMap = [&](const SidecarTextureData& map) -> std::uint64_t {
                if (map.mips.empty()) return 0;
                const std::uint64_t id = nextId_++;
                if (upload(id, map)) return id;
                state = UploadState::Failed;
                return 0;
            };
            if (!tex.empty()) {
                const auto mergedIniFor = [&](const std::string& p,
                                              const std::string& t) -> MaterialOverrides {
                    MaterialOverrides out;
                    for (const MaterialsIni& src : inis_) {
                        out.Merge(src.Find(p, t));
                    }
                    return out;
                };
                if (pbrEnabled_) result.ini = mergedIniFor(pkg, tex);
                if (diffuseEnabled_ && !result.diffuseId) {
                    SidecarTextureData diffuse;
                    if (LoadGpuTexture(pkg, tex, "d", kDiffuseFormats,
                                       /*forceOpaqueZeroAlpha=*/true, /*emissiveMode=*/false,
                                       diffuse, nullptr, result.ini.alphaCutout.value_or(0.5f)) &&
                        !diffuse.mips.empty()) {
                        result.diffuseWidth = diffuse.mips[0].width;
                        result.diffuseHeight = diffuse.mips[0].height;
                        result.diffuseHasAlpha = diffuse.hasAlpha;
                        result.diffuseId = uploadMap(diffuse);
                    }
                }

                if (pbrEnabled_) {
                    const auto& merged = result.ini;

                    const auto loadOwnNormal = [&](const std::string& p, const std::string& t,
                                                   const std::string& k) -> std::uint64_t {
                        // A cancelled read is not a cacheable miss for the next material.
                        if (stream_ && (stream_->stopping || stream_->cancelled)) return 0;
                        if (const auto it = sharedNormalIds_.find(k);
                            it != sharedNormalIds_.end()) {
                            return it->second;
                        }
                        if (!HasMap(p, t, "n")) {
                            sharedNormalIds_.emplace(k, 0);
                            return 0;
                        }
                        SidecarTextureData normal;
                        if (LoadGpuTexture(p, t, "n", kNormalFormats,
                                           /*forceOpaqueZeroAlpha=*/false, /*emissiveMode=*/false,
                                           normal)) {
                            const std::uint64_t id = uploadMap(normal);
                            if (id != 0) sharedNormalIds_.emplace(k, id);
                            return id;
                        }
                        sharedNormalIds_.emplace(k, 0);
                        return 0;
                    };

                    result.normalId = loadOwnNormal(pkg, tex, key);
                    if (result.normalId == 0 && !HasMap(pkg, tex, "n") && merged.normalFrom) {
                        std::string refPkg;
                        std::string refTex;
                        if (ParseSidecarRef(*merged.normalFrom, pkg, refPkg, refTex)) {
                            const std::string refKey = Lower(refPkg + "." + refTex);
                            if (refKey != key) {
                                result.normalId = loadOwnNormal(refPkg, refTex, refKey);
                            }
                        }
                    }

                    // Only real ORM/split maps suppress OrmFrom; a lone _H must not block OrmFrom.
                    const auto hasOwnOrmMaps = [&](const std::string& p,
                                                   const std::string& t) -> bool {
                        return MapRank(p, t, "ormh") > 0 || MapRank(p, t, "orm") > 0 ||
                               MapRank(p, t, "a") > 0 || MapRank(p, t, "r") > 0 ||
                               MapRank(p, t, "s") > 0 || MapRank(p, t, "m") > 0;
                    };

                    const auto loadOwnOrm = [&](const std::string& p, const std::string& t,
                                                const std::string& k,
                                                bool allowHeight) -> SharedOrmEntry {
                        if (stream_ && (stream_->stopping || stream_->cancelled)) return {};
                        if (const auto it = sharedOrm_.find(k); it != sharedOrm_.end()) {
                            return it->second;
                        }
                        const std::size_t ormhRank = MapRank(p, t, "ormh");
                        const std::size_t ormRank = MapRank(p, t, "orm");
                        const std::size_t packedRank = std::max(ormhRank, ormRank);
                        const std::size_t hRank = allowHeight ? MapRank(p, t, "h") : 0;
                        // Do not let a loose _H alone suppress a packed _ORM; _H merges below when
                        // possible, while _A/_R/_S/_M overrides at a higher rank win cleanly.
                        const std::size_t splitRank = std::max({MapRank(p, t, "a"),
                                                                MapRank(p, t, "r"),
                                                                MapRank(p, t, "s"),
                                                                MapRank(p, t, "m")});
                        if (packedRank == 0 && splitRank == 0 && hRank == 0) {
                            sharedOrm_.emplace(k, SharedOrmEntry{0, 0, false});
                            return {};
                        }

                        SharedOrmEntry loaded{};
                        bool uploadFailed = false;
                        const auto tryLoadPackedOrm = [&](std::size_t minRank) -> bool {
                            SidecarTextureData ormTex;
                            bool loadedOrmH = false;
                            std::size_t loadedRank = 0;
                            // Load the highest actually-decodable rank across _ORMH and _ORM,
                            // preferring _ORMH on ties so corrupt top-rank _ORMH cannot jump ahead
                            // of a higher-ranked valid _ORM.
                            SidecarTextureData ormhCand;
                            std::size_t ormhLoadedRank = 0;
                            const bool hasOrmH =
                                ormhRank >= minRank && ormhRank > 0 &&
                                LoadGpuTexture(p, t, "ormh", kOrmFormats, false, false, ormhCand,
                                               &ormhLoadedRank) &&
                                ormhLoadedRank >= minRank;

                            SidecarTextureData ormCand;
                            std::size_t ormLoadedRank = 0;
                            const bool needOrm =
                                ormRank >= minRank && ormRank > 0 &&
                                (!hasOrmH || ormRank > ormhLoadedRank);
                            const bool hasOrm =
                                needOrm &&
                                LoadGpuTexture(p, t, "orm", kOrmFormats, false, false, ormCand,
                                               &ormLoadedRank) &&
                                ormLoadedRank >= minRank;

                            if (hasOrmH && (!hasOrm || ormhLoadedRank >= ormLoadedRank)) {
                                ormTex = std::move(ormhCand);
                                loadedOrmH = true;
                                loadedRank = ormhLoadedRank;
                            } else if (hasOrm) {
                                ormTex = std::move(ormCand);
                                loadedOrmH = false;
                                loadedRank = ormLoadedRank;
                            } else {
                                return false;
                            }

                            const bool alphaIsHeight = ormTex.hasAlpha && !ormTex.allZeroAlpha;
                            bool ormHasHeight = allowHeight && (loadedOrmH || alphaIsHeight);
                            bool mergedHeight = false;
                            // If opaque/empty-alpha _ORM coexists with _H at the same or higher
                            // actual loaded rank, merge height only when _ORM is CPU-decodable at
                            // loadedRank (never downgrade a BC7 _ORM or pull in an older fallback
                            // _H).
                            if (allowHeight && !loadedOrmH && !alphaIsHeight &&
                                hRank >= loadedRank && ormTex.format != SidecarPixelFormat::BC7) {
                                Image ormImg;
                                Image hImg;
                                std::size_t cpuOrmRank = 0;
                                std::size_t cpuHRank = 0;
                                if (LoadMap(p, t, "orm", ormImg, &cpuOrmRank) &&
                                    cpuOrmRank == loadedRank &&
                                    LoadMap(p, t, "h", hImg, &cpuHRank) &&
                                    cpuHRank >= loadedRank) {
                                    const int tw = std::max(ormImg.width, hImg.width);
                                    const int th = std::max(ormImg.height, hImg.height);
                                    Image combined;
                                    if (Allocate(combined, static_cast<std::uint32_t>(tw),
                                                 static_cast<std::uint32_t>(th))) {
                                        for (int y = 0; y < th; ++y) {
                                            const int oy = static_cast<int>(
                                                static_cast<std::int64_t>(y) * ormImg.height / th);
                                            const int hy = static_cast<int>(
                                                static_cast<std::int64_t>(y) * hImg.height / th);
                                            for (int x = 0; x < tw; ++x) {
                                                const int ox = static_cast<int>(
                                                    static_cast<std::int64_t>(x) * ormImg.width /
                                                    tw);
                                                const int hx = static_cast<int>(
                                                    static_cast<std::int64_t>(x) * hImg.width / tw);
                                                const std::uint8_t* os =
                                                    ormImg.bgra.data() +
                                                    (static_cast<std::size_t>(oy) * ormImg.width +
                                                     ox) *
                                                        4u;
                                                const std::uint8_t* hs =
                                                    hImg.bgra.data() +
                                                    (static_cast<std::size_t>(hy) * hImg.width +
                                                     hx) *
                                                        4u;
                                                std::uint8_t* dst =
                                                    combined.bgra.data() +
                                                    (static_cast<std::size_t>(y) * tw + x) * 4u;
                                                dst[0] = os[0];
                                                dst[1] = os[1];
                                                dst[2] = os[2];
                                                dst[3] = hs[2]; // red channel of _H
                                            }
                                        }
                                        ormTex =
                                            ImageToTextureData(std::move(combined), false, false);
                                        ormHasHeight = true;
                                        mergedHeight = true;
                                    }
                                }
                            }
                            // Real skin-mask provenance: single packed _ORM with a real alpha
                            // channel, never _ORMH, split maps, or _H merged into alpha.
                            const bool ormHasSkinMask =
                                !loadedOrmH && !mergedHeight && ormTex.hasAlphaChannel;
                            const std::uint8_t channels =
                                kOrmHasAo | kOrmHasRoughness | kOrmHasMetallic |
                                (ormHasHeight ? kOrmHasHeight : static_cast<std::uint8_t>(0));
                            const std::uint64_t id = uploadMap(ormTex);
                            if (id != 0) {
                                loaded = {id, channels, ormHasSkinMask};
                                return true;
                            }
                            uploadFailed = true;
                            return false;
                        };

                        bool packedLoaded = false;
                        if (packedRank > 0 && packedRank >= splitRank) {
                            packedLoaded = tryLoadPackedOrm(splitRank);
                        }

                        if (!packedLoaded && !uploadFailed) {
                            Image ao, rough, metal, height, orm;
                            std::size_t aoLoadedRank = 0, roughLoadedRank = 0, metalLoadedRank = 0;
                            const bool hasAo = LoadMap(p, t, "a", ao, &aoLoadedRank);
                            bool hasRough = LoadMap(p, t, "r", rough, &roughLoadedRank);
                            // Specular / gloss maps stand in only when there is no _R file at all.
                            if (!HasMap(p, t, "r") &&
                                LoadMap(p, t, "s", rough, &roughLoadedRank)) {
                                for (std::size_t i = 0; i + 3 < rough.bgra.size(); i += 4) {
                                    const int b = rough.bgra[i + 0];
                                    const int g = rough.bgra[i + 1];
                                    const int r = rough.bgra[i + 2];
                                    const int lum = (r * 77 + g * 150 + b * 29 + 128) >> 8;
                                    rough.bgra[i + 2] = static_cast<std::uint8_t>(255 - lum);
                                }
                                hasRough = true;
                            }
                            const bool hasMetal = LoadMap(p, t, "m", metal, &metalLoadedRank);
                            const std::size_t actualSplitRank =
                                std::max({aoLoadedRank, roughLoadedRank, metalLoadedRank});
                            // A packed map wins ties against the split maps that actually loaded.
                            if (actualSplitRank < splitRank && packedRank > 0 &&
                                packedRank >= actualSplitRank &&
                                tryLoadPackedOrm(actualSplitRank)) {
                                packedLoaded = true;
                            }
                            if (!packedLoaded && !uploadFailed) {
                                const bool hasHeight = allowHeight && LoadMap(p, t, "h", height);
                                const std::uint8_t channels =
                                    PackORM(hasAo ? &ao : nullptr, hasRough ? &rough : nullptr,
                                            hasMetal ? &metal : nullptr, orm,
                                            hasHeight ? &height : nullptr);
                                if (channels) {
                                    const std::uint64_t id =
                                        uploadMap(ImageToTextureData(std::move(orm), false, false));
                                    if (id != 0) loaded = {id, channels, false};
                                    else uploadFailed = true;
                                }
                            }
                        }

                        if (!uploadFailed) sharedOrm_.emplace(k, loaded);
                        return loaded;
                    };

                    const bool ownAllowHeight =
                        heightEnabled_ && !merged.skinMaskInOrmAlpha.value_or(false);
                    bool ormAssigned = false;
                    if (hasOwnOrmMaps(pkg, tex)) {
                        const SharedOrmEntry ownOrm = loadOwnOrm(pkg, tex, key, ownAllowHeight);
                        if (ownOrm.ormId != 0) {
                            result.ormId = ownOrm.ormId;
                            result.ormChannels = ownOrm.ormChannels;
                            result.ormHasSkinMask = ownOrm.ormHasSkinMask;
                            ormAssigned = true;
                        }
                    } else {
                        if (merged.ormFrom) {
                            std::string refPkg;
                            std::string refTex;
                            if (ParseSidecarRef(*merged.ormFrom, pkg, refPkg, refTex)) {
                                const std::string refKey = Lower(refPkg + "." + refTex);
                                if (refKey != key) {
                                    const MaterialOverrides refMerged =
                                        mergedIniFor(refPkg, refTex);
                                    const bool refAllowHeight =
                                        heightEnabled_ &&
                                        !refMerged.skinMaskInOrmAlpha.value_or(false);
                                    const SharedOrmEntry refOrm =
                                        loadOwnOrm(refPkg, refTex, refKey, refAllowHeight);
                                    if (refOrm.ormId != 0) {
                                        result.ormId = refOrm.ormId;
                                        result.ormChannels = refOrm.ormChannels;
                                        result.ormHasSkinMask = refOrm.ormHasSkinMask;
                                        ormAssigned = true;
                                    }
                                }
                            }
                        }
                        if (!ormAssigned) {
                            const SharedOrmEntry ownOrm =
                                loadOwnOrm(pkg, tex, key, ownAllowHeight);
                            if (ownOrm.ormId != 0) {
                                result.ormId = ownOrm.ormId;
                                result.ormChannels = ownOrm.ormChannels;
                                result.ormHasSkinMask = ownOrm.ormHasSkinMask;
                            }
                        }
                    }

                    SidecarTextureData emissive;
                    if (!result.emissiveId &&
                        LoadGpuTexture(pkg, tex, "e", kEmissiveFormats,
                                       /*forceOpaqueZeroAlpha=*/false, /*emissiveMode=*/true,
                                       emissive)) {
                        result.emissiveId = uploadMap(emissive);
                    }
                }
            }
            // Other engine ids can still hold the failed result.
            if (named != byName_.end()) {
                for (auto& cached : byCacheId_) {
                    if (cached.second.nameKey != key) continue;
                    cached.second.result = result;
                    if (stream_) stream_->Refresh(cached.first, cached.second.ticket, result);
                }
            }
            named = byName_.insert_or_assign(key, NamedEntry{std::move(result), state}).first;
        }
        const auto cached = byCacheId_.emplace(engineCacheId, CacheEntry{named->second.result, key});
        return cached.first->second.result;
    } catch (const fs::filesystem_error& e) {
        LogFailure(tex.c_str(), e.code().message().c_str());
    } catch (const std::exception& e) {
        LogFailure(tex.c_str(), e.what());
    }
    try {
        const std::string key = Lower(pkg + "." + tex);
        byName_.emplace(key, NamedEntry{{}, UploadState::Failed});
        return byCacheId_.emplace(engineCacheId, CacheEntry{SidecarLookupResult{}, key}).first->second.result;
    } catch (const std::exception&) {
        static const SidecarLookupResult kMiss{};
        return kMiss;
    }
}

void SidecarStore::LogFailure(const char* what, const char* error) const {
    if (!log_) return;
    char msg[512];
    std::snprintf(msg, sizeof(msg), "UrGLDrv: sidecar %.200s failed: %.200s", what, error);
    Emit(msg);
}

} // namespace urgl
