#include "sidecar_pbr.h"

#include <algorithm>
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

    if (!(pfFlags & (0x40u | 0x20000u))) return false; // RGB or luminance
    const std::uint32_t bits = Le32(data + 88);
    if (bits != 8 && bits != 24 && bits != 32) return false;
    const std::uint32_t rMask = Le32(data + 92);
    const std::uint32_t gMask = Le32(data + 96);
    const std::uint32_t bMask = Le32(data + 100);
    const std::uint32_t aMask = (pfFlags & 0x1u) ? Le32(data + 104) : 0u; // DDPF_ALPHAPIXELS
    if (rMask == 0 || !ValidDimensions(w, h)) return false;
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
            dst[1] = (bits == 8) ? dst[2] : Masked(pixel, gMask, 0);
            dst[0] = (bits == 8) ? dst[2] : Masked(pixel, bMask, 0);
            dst[3] = Masked(pixel, aMask, 255);
        }
    }
    return true;
}

std::uint8_t PackORM(const Image* ao, const Image* roughness, const Image* metallic, Image& out) {
    const Image* sources[3] = {ao, roughness, metallic};
    int w = 0;
    int h = 0;
    for (const Image* s : sources) {
        if (!s) continue;
        w = std::max(w, s->width);
        h = std::max(h, s->height);
    }
    if (!Allocate(out, static_cast<std::uint32_t>(w), static_cast<std::uint32_t>(h))) return 0;

    constexpr std::uint8_t kDefaults[3] = {255, 140, 0};
    constexpr int kDstOffset[3] = {2, 1, 0}; // R, G, B within BGRA
    std::uint8_t channels = 0;
    for (std::size_t i = 3; i < out.bgra.size(); i += 4) out.bgra[i] = 255;
    for (int c = 0; c < 3; ++c) {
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

std::vector<Image> BuildMipChain(Image base) {
    std::vector<Image> mips;
    mips.push_back(std::move(base));
    while (mips.back().width > 1 || mips.back().height > 1) {
        const Image& src = mips.back();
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
        mips.push_back(std::move(dst));
    }
    return mips;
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

void SidecarStore::Load() {
    if (!configured_) ConfigureFromEnvironment();
    loaded_ = true;

    const auto isMap = [&](const fs::path& p) {
        std::string raw;
        if (!safeStr(p.extension(), raw)) return false;
        const std::string ext = Lower(raw);
        return ext == ".dds" || ext == ".tga";
    };
    struct DiscoveredFile {
        std::string key;
        std::string sortPath;
        fs::path path;
    };
    std::vector<DiscoveredFile> discovered;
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
        } else if (fs::is_regular_file(st) && isMap(it->path())) {
            std::string sortPath;
            if (!safeStr(it->path(), sortPath)) continue;
            discovered.push_back({name, std::move(sortPath), it->path()});
        }
    }

    // Sort before capping so discovery never depends on filesystem directory order.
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

    for (const fs::path& ini : iniFiles_) {
        std::vector<std::uint8_t> bytes;
        if (ReadFile(ini, kMaxIniBytes, bytes)) {
            ini_.Parse({reinterpret_cast<const char*>(bytes.data()), bytes.size()});
        }
    }
    if (log_ && truncated) {
        log_("UrGLDrv: TexturesPBR/ has more than 8192 entries; the rest are ignored");
    }
    if (log_ && !files_.empty()) {
        char msg[256];
        std::snprintf(msg, sizeof(msg), "UrGLDrv: %zu sidecar PBR textures found", files_.size());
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
    return !files_.empty() || !ini_.Empty();
}

void SidecarStore::Forget(std::uint64_t engineCacheId, bool lostUpload) {
    const auto it = byCacheId_.find(engineCacheId);
    if (it == byCacheId_.end()) return;
    // Normal engine evictions can reuse named uploads. A lost GL upload cannot.
    if (lostUpload) {
        const auto& lost = it->second.result;
        if (const auto named = byName_.find(it->second.nameKey); named != byName_.end()) {
            const auto& entry = named->second;
            if (entry.normalId == lost.normalId && entry.ormId == lost.ormId &&
                entry.emissiveId == lost.emissiveId) {
                byName_.erase(named);
            }
        }
    }
    byCacheId_.erase(it);
}

void SidecarStore::Clear() {
    files_.clear();
    ini_.Clear();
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
            if (files_.count(prefix + base + ext)) return true;
        }
    }
    return false;
}

bool SidecarStore::LoadMap(const std::string& pkg, const std::string& tex, char suffix,
                           Image& out) const {
    const std::string base = Lower(tex) + "_" + Lower(std::string_view(&suffix, 1));
    for (const std::string& prefix : {Lower(pkg) + "/", std::string()}) {
        for (const char* ext : {".dds", ".tga"}) {
            const auto it = files_.find(prefix + base + ext);
            if (it == files_.end()) continue;
            std::vector<std::uint8_t> bytes;
            if (ReadFile(it->second, kMaxMapBytes, bytes) &&
                (ext[1] == 'd' ? DecodeDDS(bytes.data(), bytes.size(), out)
                               : DecodeTGA(bytes.data(), bytes.size(), out))) {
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
                result.ini = ini_.Find(pkg, tex);

                Image normal;
                if (LoadMap(pkg, tex, 'n', normal)) {
                    result.normalId = Upload(std::move(normal), upload);
                }

                Image ao, rough, metal, orm;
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
                const std::uint8_t channels =
                    PackORM(hasAo ? &ao : nullptr, hasRough ? &rough : nullptr,
                            hasMetal ? &metal : nullptr, orm);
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
