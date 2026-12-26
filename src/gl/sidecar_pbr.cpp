#include "sidecar_pbr.h"

#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <exception>
#include <fstream>
#include <system_error>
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

void DecodeDxt5Alpha(const std::uint8_t* src, std::uint8_t (&texels)[16][4]) {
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
        texels[i][3] = static_cast<std::uint8_t>(pal[(bits >> (3 * i)) & 7u]);
    }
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

bool ParseBool(std::string_view s, bool& out) {
    const std::string v = Lower(s);
    if (v == "1" || v == "true") out = true;
    else if (v == "0" || v == "false") out = false;
    else return false;
    return true;
}

} // namespace

bool DecodeTGA(const std::uint8_t* data, std::size_t size, Image& out) {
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
    if (gray ? bpp != 8 : (bpp != 24 && bpp != 32)) return false;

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
        dst[3] = (bpp == 32) ? src[3] : 255;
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
    out = std::move(decoded);
    return true;
}

bool DecodeDDS(const std::uint8_t* data, std::size_t size, Image& out) {
    if (!data || size < 128 || std::memcmp(data, "DDS ", 4) != 0) return false;
    if (Le32(data + 4) != 124 || Le32(data + 76) != 32) return false;
    const std::uint32_t h = Le32(data + 12);
    const std::uint32_t w = Le32(data + 16);
    if (Le32(data + 112) & (0x200u | 0x200000u)) return false; // cubemap or volume
    const std::uint32_t pfFlags = Le32(data + 80);
    const std::uint8_t* pixels = data + 128;
    const std::size_t available = size - 128;

    if (pfFlags & 0x4u) { // DDPF_FOURCC
        const std::uint8_t* cc = data + 84;
        const bool dxt1 = std::memcmp(cc, "DXT1", 4) == 0;
        const bool dxt3 = std::memcmp(cc, "DXT3", 4) == 0;
        const bool dxt5 = std::memcmp(cc, "DXT5", 4) == 0;
        if (!dxt1 && !dxt3 && !dxt5) return false;
        if (!ValidDimensions(w, h)) return false;
        const std::size_t blockBytes = dxt1 ? 8 : 16;
        const std::size_t bw = (w + 3) / 4;
        const std::size_t bh = (h + 3) / 4;
        if (bw * bh * blockBytes > available || !Allocate(out, w, h)) return false;
        for (std::size_t by = 0; by < bh; ++by) {
            for (std::size_t bx = 0; bx < bw; ++bx) {
                const std::uint8_t* block = pixels + (by * bw + bx) * blockBytes;
                std::uint8_t texels[16][4];
                DecodeColorBlock(dxt1 ? block : block + 8, dxt1, texels);
                if (dxt3) DecodeDxt3Alpha(block, texels);
                if (dxt5) DecodeDxt5Alpha(block, texels);
                for (std::size_t y = 0; y < 4 && by * 4 + y < h; ++y) {
                    for (std::size_t x = 0; x < 4 && bx * 4 + x < w; ++x) {
                        std::memcpy(out.bgra.data() + ((by * 4 + y) * w + bx * 4 + x) * 4,
                                    texels[y * 4 + x], 4);
                    }
                }
            }
        }
        return true;
    }

    constexpr std::uint32_t kDdpfRgb = 0x40u;
    constexpr std::uint32_t kDdpfLuminance = 0x20000u;
    if (!(pfFlags & (kDdpfRgb | kDdpfLuminance))) return false; // RGB or luminance
    const bool isLuminance = ((pfFlags & kDdpfLuminance) != 0) && ((pfFlags & kDdpfRgb) == 0);
    const std::uint32_t bits = Le32(data + 88);
    if (bits != 8 && bits != 24 && bits != 32) return false;
    const std::uint32_t rMask = Le32(data + 92);
    const std::uint32_t gMask = Le32(data + 96);
    const std::uint32_t bMask = Le32(data + 100);
    const std::uint32_t aMask = (pfFlags & 0x1u) ? Le32(data + 104) : 0u; // DDPF_ALPHAPIXELS
    const bool badMasks = isLuminance ? (rMask == 0) : (rMask == 0 && gMask == 0 && bMask == 0);
    if (badMasks || !ValidDimensions(w, h)) return false;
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
    return true;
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
    std::vector<Image> mips;
    mips.push_back(std::move(base));
    while (mips.back().width > 1 || mips.back().height > 1) {
        mips.push_back(DownsampleHalf(mips.back()));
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
    if (o.flipNormalY) flipNormalY = o.flipNormalY;
}

void MaterialsIni::Parse(std::string_view text) {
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
        const auto number = [&](std::optional<float>& dst, float lo, float hi) {
            if (ParseFloat(value, f)) dst = std::clamp(f, lo, hi);
        };
        if (key == "roughness") number(one.roughness, 0.0f, 1.0f);
        else if (key == "metallic") number(one.metallic, 0.0f, 1.0f);
        else if (key == "normalstrength") number(one.normalStrength, 0.0f, 8.0f);
        else if (key == "specularscale") number(one.specularScale, 0.0f, 16.0f);
        else if (key == "alphacutout") number(one.alphaCutout, 0.0f, 1.0f);
        else if (key == "pomscale") number(one.pomScale, 0.0f, 0.1f);
        else if (key == "bareskinmatte" && ParseBool(value, b)) one.bareSkinMatte = b;
        else if (key == "flipnormaly" && ParseBool(value, b)) one.flipNormalY = b;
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

void SidecarStore::ScanArchive(const fs::path& archivePath, std::size_t& remainingBudget) {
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
                if (list.size() >= kMaxPackCandidatesPerPath) list.erase(list.begin());
                list.push_back(ZipMapEntry{archiveIdx, std::move(e)});
            }
        } else if (remainingBudget > 0) {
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
        LogFailure(name.c_str(), "pack sidecar entries exceeded 8192 limit; remainder ignored");
    }

    if (iniEntry) {
        std::vector<std::uint8_t> bytes;
        if (ReadZipEntryFromFile(archivePath, *iniEntry, kMaxIniBytes, bytes)) {
            MaterialsIni parsed;
            parsed.Parse({reinterpret_cast<const char*>(bytes.data()), bytes.size()});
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
    std::size_t archiveBudget = kMaxScanEntries;
    for (const DiscoveredArchive& entry : archivePaths) {
        try {
            ScanArchive(entry.path, archiveBudget);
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
            parsed.Parse({reinterpret_cast<const char*>(bytes.data()), bytes.size()});
            if (!parsed.Empty()) inis_.push_back(std::move(parsed));
        }
    }
    if (log_ && truncated) {
        log_("UrGLDrv: TexturesPBR/ has more than 8192 entries; the rest are ignored");
    }
    if (log_ && (!files_.empty() || !zipFiles_.empty())) {
        char msg[256];
        std::snprintf(msg, sizeof(msg),
                      "UrGLDrv: %zu loose + %zu pack sidecar PBR textures found (%zu pack(s))",
                      files_.size(), zipFiles_.size(), archives_.size());
        log_(msg);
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
    const auto it = byCacheId_.find(engineCacheId);
    if (it == byCacheId_.end()) return;
    // Normal engine evictions can reuse named uploads. A lost GL upload cannot.
    if (lostUpload) {
        const auto& lost = it->second.result;
        if (const auto named = byName_.find(it->second.nameKey); named != byName_.end()) {
            const auto& entry = named->second;
            if (entry.diffuseId == lost.diffuseId && entry.normalId == lost.normalId &&
                entry.ormId == lost.ormId && entry.emissiveId == lost.emissiveId) {
                byName_.erase(named);
            }
        }
    }
    byCacheId_.erase(it);
}

void SidecarStore::Clear() {
    files_.clear();
    archives_.clear();
    zipFiles_.clear();
    inis_.clear();
    byName_.clear();
    byCacheId_.clear();
    loaded_ = false;
}

const SidecarLookupResult* SidecarStore::Find(std::uint64_t engineCacheId) const {
    const auto it = byCacheId_.find(engineCacheId);
    return it == byCacheId_.end() ? nullptr : &it->second.result;
}

bool SidecarStore::HasMap(const std::string& pkg, const std::string& tex, char suffix) const {
    const std::string base = Lower(tex) + "_" + Lower(std::string_view(&suffix, 1));
    for (const std::string& prefix : {Lower(pkg) + "/", std::string()}) {
        for (const char* ext : {".dds", ".tga"}) {
            const std::string key = prefix + base + ext;
            if (files_.count(key) || zipFiles_.count(key)) return true;
        }
    }
    return false;
}

bool SidecarStore::LoadMap(const std::string& pkg, const std::string& tex, char suffix,
                           Image& out) const {
    const std::string base = Lower(tex) + "_" + Lower(std::string_view(&suffix, 1));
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
                return true;
            }
            if (log_) {
                char msg[512];
                std::string name;
                if (!safeStr(it->second.filename(), name)) name = "(unknown)";
                std::snprintf(msg, sizeof(msg), "UrGLDrv: cannot load sidecar %.400s",
                              name.c_str());
                log_(msg);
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
            return true;
        }
        if (log_) {
            char msg[512];
            std::snprintf(msg, sizeof(msg), "UrGLDrv: cannot load pack sidecar %.400s",
                          match.entry.name.c_str());
            log_(msg);
        }
    }
    return false;
}

std::uint64_t SidecarStore::Upload(Image image, const UploadFn& upload) {
    const std::uint64_t id = nextId_++;
    return upload(id, BuildMipChain(std::move(image))) ? id : 0;
}

const SidecarLookupResult& SidecarStore::Resolve(std::uint64_t engineCacheId,
                                                 const std::string& pkg, const std::string& tex,
                                                 const UploadFn& upload) {
    if (const SidecarLookupResult* known = Find(engineCacheId)) return *known;

    // No exception may escape into the engine; a failed load is remembered as a miss.
    try {
        if (!loaded_) Load();

        const std::string key = Lower(pkg + "." + tex);
        auto named = byName_.find(key);
        if (named == byName_.end()) {
            SidecarLookupResult result;
            if (!tex.empty()) {
                if (diffuseEnabled_) {
                    Image diffuse;
                    if (LoadMap(pkg, tex, 'd', diffuse)) {
                        bool anyAlphaLt255 = false;
                        bool anyAlphaGt0 = false;
                        for (std::size_t i = 3; i < diffuse.bgra.size(); i += 4) {
                            const std::uint8_t a = diffuse.bgra[i];
                            if (a < 255) anyAlphaLt255 = true;
                            if (a > 0) anyAlphaGt0 = true;
                            if (anyAlphaLt255 && anyAlphaGt0) break;
                        }
                        if (anyAlphaLt255 && !anyAlphaGt0) {
                            // 32-bit opaque TGA/DDS exported with all-zero alpha: treat as opaque.
                            for (std::size_t i = 3; i < diffuse.bgra.size(); i += 4) {
                                diffuse.bgra[i] = 255;
                            }
                            anyAlphaLt255 = false;
                        }
                        result.diffuseWidth = diffuse.width;
                        result.diffuseHeight = diffuse.height;
                        result.diffuseHasAlpha = anyAlphaLt255;
                        result.diffuseId = Upload(std::move(diffuse), upload);
                    }
                }

                if (pbrEnabled_) {
                    MaterialOverrides merged;
                    for (const MaterialsIni& src : inis_) {
                        merged.Merge(src.Find(pkg, tex));
                    }
                    result.ini = merged;

                    Image normal;
                    if (LoadMap(pkg, tex, 'n', normal)) {
                        result.normalId = Upload(std::move(normal), upload);
                    }

                    Image ao, rough, metal, height, orm;
                    const bool hasAo = LoadMap(pkg, tex, 'a', ao);
                    bool hasRough = LoadMap(pkg, tex, 'r', rough);
                    // Specular / gloss maps stand in only when there is no _R file at all.
                    if (!HasMap(pkg, tex, 'r') && LoadMap(pkg, tex, 's', rough)) {
                        for (std::size_t i = 0; i + 3 < rough.bgra.size(); i += 4) {
                            const int b = rough.bgra[i + 0];
                            const int g = rough.bgra[i + 1];
                            const int r = rough.bgra[i + 2];
                            const int lum = (r * 77 + g * 150 + b * 29 + 128) >> 8;
                            rough.bgra[i + 2] = static_cast<std::uint8_t>(255 - lum);
                        }
                        hasRough = true;
                    }
                    const bool hasMetal = LoadMap(pkg, tex, 'm', metal);
                    const bool hasHeight = heightEnabled_ && LoadMap(pkg, tex, 'h', height);
                    const std::uint8_t channels =
                        PackORM(hasAo ? &ao : nullptr, hasRough ? &rough : nullptr,
                                hasMetal ? &metal : nullptr, orm,
                                hasHeight ? &height : nullptr);
                    if (channels) {
                        result.ormId = Upload(std::move(orm), upload);
                        if (result.ormId) result.ormChannels = channels;
                    }

                    Image emissive;
                    if (LoadMap(pkg, tex, 'e', emissive)) {
                        // The self-illumination mask reads alpha: black texels leave lighting alone.
                        for (std::size_t i = 0; i + 3 < emissive.bgra.size(); i += 4) {
                            emissive.bgra[i + 3] = std::max(
                                {emissive.bgra[i], emissive.bgra[i + 1], emissive.bgra[i + 2]});
                        }
                        result.emissiveId = Upload(std::move(emissive), upload);
                    }
                }
            }
            named = byName_.emplace(key, result).first;
        }
        return byCacheId_.emplace(engineCacheId, CacheEntry{named->second, key}).first->second.result;
    } catch (const fs::filesystem_error& e) {
        LogFailure(tex.c_str(), e.code().message().c_str());
    } catch (const std::exception& e) {
        LogFailure(tex.c_str(), e.what());
    }
    try {
        const std::string key = Lower(pkg + "." + tex);
        byName_.emplace(key, SidecarLookupResult{});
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
    log_(msg);
}

} // namespace urgl
