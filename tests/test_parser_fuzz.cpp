// Parser robustness: hand-written malformed inputs plus a seeded mutation loop over the image
// and INI parsers. Portable (no POSIX calls). Files are only written inside a fresh temp
// directory. Best run under ASan/UBSan: inputs are copied into exact-size buffers.
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <exception>
#include <filesystem>
#include <fstream>
#include <initializer_list>
#include <optional>
#include <random>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

#include "../src/gl/sidecar_pbr.h"
#include "../src/gl/urgl_config.h"

static int failures = 0;
#define CHECK(x)                                                          \
    do {                                                                  \
        if (!(x)) {                                                       \
            std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #x);      \
            ++failures;                                                   \
        }                                                                 \
    } while (0)

namespace {

using namespace urgl;
namespace fs = std::filesystem;
using Bytes = std::vector<std::uint8_t>;

constexpr int kMax = kMaxSidecarDimension;

// --- builders ----------------------------------------------------------------

void Put16(Bytes& b, std::size_t at, std::uint32_t v) {
    for (int i = 0; i < 2; ++i) b[at + i] = static_cast<std::uint8_t>(v >> (8 * i));
}

void Put32(Bytes& b, std::size_t at, std::uint32_t v) {
    for (int i = 0; i < 4; ++i) b[at + i] = static_cast<std::uint8_t>(v >> (8 * i));
}

void Append(Bytes& b, std::size_t count, int value) {
    b.insert(b.end(), count, static_cast<std::uint8_t>(value));
}

void Append(Bytes& b, std::initializer_list<int> values) {
    for (int v : values) b.push_back(static_cast<std::uint8_t>(v));
}

Bytes Tga(int type, int w, int h, int bpp, int descriptor = 0x20) {
    Bytes out(18, 0);
    out[2] = static_cast<std::uint8_t>(type);
    Put16(out, 12, static_cast<std::uint32_t>(w));
    Put16(out, 14, static_cast<std::uint32_t>(h));
    out[16] = static_cast<std::uint8_t>(bpp);
    out[17] = static_cast<std::uint8_t>(descriptor);
    return out;
}

Bytes DdsHeader(std::uint32_t w, std::uint32_t h) {
    Bytes out(128, 0);
    std::memcpy(out.data(), "DDS ", 4);
    Put32(out, 4, 124);
    Put32(out, 12, h);
    Put32(out, 16, w);
    Put32(out, 76, 32);
    return out;
}

Bytes DdsFourCC(std::uint32_t w, std::uint32_t h, const char* cc, std::size_t payload) {
    Bytes out = DdsHeader(w, h);
    Put32(out, 80, 0x4);
    std::memcpy(out.data() + 84, cc, 4);
    Append(out, payload, 0x5a);
    return out;
}

Bytes DdsRaw(std::uint32_t w, std::uint32_t h, std::uint32_t bits, std::size_t payload) {
    Bytes out = DdsHeader(w, h);
    Put32(out, 80, 0x41); // RGB | ALPHAPIXELS
    Put32(out, 88, bits);
    Put32(out, 92, bits == 8 ? 0xffu : 0x00ff0000u);
    Put32(out, 96, bits == 8 ? 0u : 0x0000ff00u);
    Put32(out, 100, bits == 8 ? 0u : 0x000000ffu);
    Put32(out, 104, bits == 32 ? 0xff000000u : 0u);
    Append(out, payload, 0x7f);
    return out;
}

Bytes ToBytes(std::string_view s) { return Bytes(s.begin(), s.end()); }

std::string_view View(const Bytes& b) {
    return {reinterpret_cast<const char*>(b.data()), b.size()};
}

std::string Utf16Le(std::string_view ascii) {
    std::string out = "\xFF\xFE";
    for (char c : ascii) {
        out.push_back(c);
        out.push_back('\0');
    }
    return out;
}

// --- invariants --------------------------------------------------------------

bool ImageEmpty(const Image& img) {
    return img.width == 0 && img.height == 0 && img.bgra.empty();
}

bool ImageSound(const Image& img) {
    return img.width > 0 && img.height > 0 && img.width <= kMax && img.height <= kMax &&
           img.bgra.size() ==
               static_cast<std::size_t>(img.width) * static_cast<std::size_t>(img.height) * 4u;
}

using DecodeFn = bool (*)(const std::uint8_t*, std::size_t, Image&);

// Always decodes into a fresh Image from an exact-size copy, and checks the result.
bool Decode(DecodeFn decode, const Bytes& input, Image& img) {
    const Bytes exact(input.begin(), input.end());
    img = Image{};
    const bool ok = decode(exact.data(), exact.size(), img);
    if (ok) {
        const bool sound = ImageSound(img);
        CHECK(sound);
        return sound;
    }
    CHECK(ImageEmpty(img));
    return false;
}

bool Rejects(DecodeFn decode, const Bytes& input) {
    Image img;
    return !Decode(decode, input, img) && ImageEmpty(img);
}

bool Accepts(DecodeFn decode, const Bytes& input) {
    Image img;
    return Decode(decode, input, img);
}

bool ConfigSound(const Config& c) {
    return (c.msaa == 0 || c.msaa == 2 || c.msaa == 4 || c.msaa == 8) && c.anisotropy >= 1 &&
           c.anisotropy <= 16 && std::isfinite(c.pomScale) && c.pomScale >= 0.0f &&
           c.pomScale <= 0.1f;
}

bool IsDefault(const Config& c) {
    const Config d;
    return c.msaa == d.msaa && c.bloom == d.bloom && c.vsync == d.vsync &&
           c.anisotropy == d.anisotropy && c.sidecarPbr == d.sidecarPbr &&
           c.sidecarDiffuse == d.sidecarDiffuse && c.menuPreviewPbr == d.menuPreviewPbr &&
           c.pom == d.pom && c.pomScale == d.pomScale &&
           c.specularAA == d.specularAA && c.skinScatter == d.skinScatter &&
           c.ambientIbl == d.ambientIbl && c.bicubicLightmaps == d.bicubicLightmaps &&
           c.alphaToCoverage == d.alphaToCoverage;
}

bool InRange(const std::optional<float>& v, float hi) {
    return !v || (std::isfinite(*v) && *v >= 0.0f && *v <= hi);
}

bool OverridesSound(const MaterialOverrides& m) {
    return InRange(m.roughness, 1.0f) && InRange(m.metallic, 1.0f) &&
           InRange(m.normalStrength, 8.0f) && InRange(m.specularScale, 16.0f) &&
           InRange(m.alphaCutout, 1.0f) && InRange(m.pomScale, 0.1f);
}

// --- TGA ---------------------------------------------------------------------

void TestTgaMalformed() {
    Image none;
    CHECK(!DecodeTGA(nullptr, 0, none) && ImageEmpty(none));

    Bytes valid = Tga(2, 1, 1, 24);
    Append(valid, {1, 2, 3});
    CHECK(Accepts(DecodeTGA, valid));
    for (std::size_t n = 0; n < valid.size(); ++n) {
        CHECK(Rejects(DecodeTGA, Bytes(valid.begin(), valid.begin() + static_cast<long>(n))));
    }

    // Dimensions. The payload is large enough that only the size limit can reject it.
    CHECK(Rejects(DecodeTGA, Tga(2, 0, 0, 24)));
    CHECK(Rejects(DecodeTGA, Tga(2, 0, 1, 24)));
    CHECK(Rejects(DecodeTGA, Tga(2, 1, 0, 24)));
    for (const bool wide : {true, false}) {
        Bytes t = Tga(3, wide ? kMax + 1 : 1, wide ? 1 : kMax + 1, 8);
        Append(t, static_cast<std::size_t>(kMax) + 1, 9);
        CHECK(Rejects(DecodeTGA, t));
        Put16(t, wide ? 12 : 14, static_cast<std::uint32_t>(kMax));
        CHECK(Accepts(DecodeTGA, t));
    }

    // Unsupported depths and image types.
    for (const int bpp : {0, 1, 15, 16, 48, 255}) {
        Bytes t = Tga(2, 1, 1, bpp);
        Append(t, 64, 1);
        CHECK(Rejects(DecodeTGA, t));
    }
    for (const int type : {0, 1, 9, 32, 33, 255}) { // 1 and 9 are color-mapped
        Bytes t = Tga(type, 1, 1, 24);
        Append(t, 8, 1);
        CHECK(Rejects(DecodeTGA, t));
    }

    // A true-color image may carry a color map, which is skipped.
    Bytes mapped = Tga(2, 1, 1, 24);
    mapped[1] = 1;
    Put16(mapped, 5, 2);
    mapped[7] = 24;
    Append(mapped, 6, 0xee);
    Append(mapped, {1, 2, 3});
    Image img;
    CHECK(Decode(DecodeTGA, mapped, img) && img.bgra[0] == 1 && img.bgra[2] == 3);
    Put16(mapped, 5, 0xffff);
    mapped[7] = 255;
    CHECK(Rejects(DecodeTGA, mapped));
    mapped[1] = 2;
    CHECK(Rejects(DecodeTGA, mapped));

    // RLE packets that overrun the image or stop inside a pixel.
    Bytes over = Tga(10, 2, 1, 24);
    Append(over, {0x82, 1, 2, 3});
    CHECK(Rejects(DecodeTGA, over));
    Bytes overLiteral = Tga(10, 1, 1, 24);
    Append(overLiteral, {0x01, 1, 2, 3, 4, 5, 6});
    CHECK(Rejects(DecodeTGA, overLiteral));
    Bytes cut = Tga(10, 2, 1, 32);
    Append(cut, {0x01, 1, 2, 3, 4, 5, 6});
    CHECK(Rejects(DecodeTGA, cut));
    Bytes cutRun = Tga(10, 2, 1, 32);
    Append(cutRun, {0x00, 1, 2, 3, 4, 0x80, 5, 6});
    CHECK(Rejects(DecodeTGA, cutRun));
    Bytes noHeader = Tga(10, 2, 1, 24);
    Append(noHeader, {0x00, 1, 2, 3});
    CHECK(Rejects(DecodeTGA, noHeader));

    // ID field longer than the buffer.
    Bytes id = valid;
    id[0] = 255;
    CHECK(Rejects(DecodeTGA, id));

    // All four origins: the first stored pixel lands in the matching corner.
    for (const int descriptor : {0x00, 0x10, 0x20, 0x30}) {
        Bytes t = Tga(2, 2, 2, 24, descriptor);
        Append(t, {1, 1, 1, 2, 2, 2, 3, 3, 3, 4, 4, 4});
        const int x = (descriptor & 0x10) ? 1 : 0;
        const int y = (descriptor & 0x20) ? 0 : 1;
        CHECK(Decode(DecodeTGA, t, img) && img.bgra[static_cast<std::size_t>(y * 2 + x) * 4] == 1);
    }
}

// --- DDS ---------------------------------------------------------------------

void TestDdsMalformed() {
    Image none;
    CHECK(!DecodeDDS(nullptr, 0, none) && ImageEmpty(none));

    const Bytes valid = DdsRaw(1, 1, 32, 4);
    CHECK(Accepts(DecodeDDS, valid));
    for (const std::size_t n : {0u, 3u, 4u, 18u, 127u, 128u, 131u}) {
        CHECK(Rejects(DecodeDDS, Bytes(valid.begin(), valid.begin() + static_cast<long>(n))));
    }

    Bytes bad = valid;
    bad[3] = 'X';
    CHECK(Rejects(DecodeDDS, bad));
    for (const std::uint32_t v : {0u, 123u, 125u, 0xffffffffu}) {
        bad = valid;
        Put32(bad, 4, v); // dwSize
        CHECK(Rejects(DecodeDDS, bad));
    }
    for (const std::uint32_t v : {0u, 31u, 33u, 0xffffffffu}) {
        bad = valid;
        Put32(bad, 76, v); // ddpfSize
        CHECK(Rejects(DecodeDDS, bad));
    }
    for (const std::uint32_t caps : {0x200u, 0xfe00u, 0x200000u}) {
        bad = valid;
        Put32(bad, 112, caps); // cubemap / volume
        CHECK(Rejects(DecodeDDS, bad));
    }

    // Overflowing and oversized dimensions, compressed and uncompressed.
    const std::uint32_t over = static_cast<std::uint32_t>(kMax) + 1;
    CHECK(Rejects(DecodeDDS, DdsRaw(0, 0, 32, 4)));
    CHECK(Rejects(DecodeDDS, DdsRaw(0xffffffffu, 0xffffffffu, 32, 64)));
    CHECK(Rejects(DecodeDDS, DdsRaw(over, 1, 8, over)));
    CHECK(Rejects(DecodeDDS, DdsRaw(1, over, 8, over)));
    CHECK(Accepts(DecodeDDS, DdsRaw(static_cast<std::uint32_t>(kMax), 1, 8, over)));
    for (const char* cc : {"DXT1", "DXT3", "DXT5"}) {
        CHECK(Rejects(DecodeDDS, DdsFourCC(0, 0, cc, 64)));
        CHECK(Rejects(DecodeDDS, DdsFourCC(0xffffffffu, 0xffffffffu, cc, 64)));
        CHECK(Rejects(DecodeDDS, DdsFourCC(over, 4, cc, (over + 3u) / 4u * 16u)));
    }

    for (const char* cc : {"DX10", "DXT2", "DXT4", "BC6H", "dxt1", "\0\0\0\0"}) {
        CHECK(Rejects(DecodeDDS, DdsFourCC(4, 4, cc, 64)));
    }
    // ATI1 (BC4) and ATI2 (BC5) are supported by DecodeDDS; 1 byte short must fail.
    CHECK(Accepts(DecodeDDS, DdsFourCC(5, 5, "ATI1", 32)));
    CHECK(Rejects(DecodeDDS, DdsFourCC(5, 5, "ATI1", 31)));
    CHECK(Accepts(DecodeDDS, DdsFourCC(5, 5, "ATI2", 64)));
    CHECK(Rejects(DecodeDDS, DdsFourCC(5, 5, "ATI2", 63)));

    // 5x5 is 2x2 blocks: one byte short must fail.
    for (const char* cc : {"DXT1", "DXT3", "DXT5"}) {
        const std::size_t payload = std::strcmp(cc, "DXT1") == 0 ? 32 : 64;
        CHECK(Accepts(DecodeDDS, DdsFourCC(5, 5, cc, payload)));
        CHECK(Rejects(DecodeDDS, DdsFourCC(5, 5, cc, payload - 1)));
    }

    for (const std::uint32_t bits : {8u, 24u, 32u}) {
        const std::size_t payload = 3u * 3u * (bits / 8u);
        const Bytes good = DdsRaw(3, 3, bits, payload);
        CHECK(Accepts(DecodeDDS, good));
        CHECK(Rejects(DecodeDDS, DdsRaw(3, 3, bits, payload - 1)));

        Bytes m = good;
        for (std::size_t at = 92; at <= 104; at += 4) Put32(m, at, 0);
        CHECK(Rejects(DecodeDDS, m)); // no red mask
        Put32(m, 92, 0xffu);
        CHECK(Accepts(DecodeDDS, m)); // other masks may be empty

        // Shifted, single-bit, full-width, gapped and out-of-range masks.
        for (const std::uint32_t mask :
             {0x1u, 0x80000000u, 0xffffffffu, 0x80000001u, 0x0000ff00u, 0xff000000u}) {
            m = good;
            for (std::size_t at = 92; at <= 104; at += 4) Put32(m, at, mask);
            if (bits < 32 && (mask >> bits) != 0) {
                CHECK(Rejects(DecodeDDS, m));
            } else {
                CHECK(Accepts(DecodeDDS, m));
            }
        }
    }
    for (const std::uint32_t bits : {0u, 1u, 16u, 64u, 0xffffffffu}) {
        CHECK(Rejects(DecodeDDS, DdsRaw(1, 1, bits, 16)));
    }
}

// --- PackORM / BuildMipChain --------------------------------------------------
// Both trust bgra to match width x height, so only consistent (or never-read) images go in.

void TestPackAndMips() {
    Image out;
    CHECK(PackORM(nullptr, nullptr, nullptr, out) == 0 && ImageEmpty(out));

    const Image none;
    CHECK(PackORM(&none, &none, &none, out) == 0 && ImageEmpty(out));
    const Image negative{-1, -1, {}};
    CHECK(PackORM(&negative, nullptr, nullptr, out) == 0 && ImageEmpty(out));
    const Image huge{kMax + 1, 1, {}};
    CHECK(PackORM(&huge, nullptr, nullptr, out) == 0 && ImageEmpty(out));

    const Image tall{1, 7, Bytes(28, 11)};
    const Image wide{5, 1, Bytes(20, 22)};
    CHECK(PackORM(&tall, &wide, nullptr, out) == (kOrmHasAo | kOrmHasRoughness));
    CHECK(out.width == 5 && out.height == 7 && ImageSound(out));

    const std::vector<Image> empty = BuildMipChain(Image{});
    CHECK(empty.size() == 1 && ImageEmpty(empty[0]));

    for (const auto& size : {Image{1, 1, {}}, Image{7, 1, {}}, Image{1, 7, {}}, Image{5, 3, {}},
                             Image{kMax, 1, {}}}) {
        Image base = size;
        base.bgra.assign(static_cast<std::size_t>(base.width) * base.height * 4u, 255);
        const std::vector<Image> mips = BuildMipChain(std::move(base));
        CHECK(!mips.empty() && mips.back().width == 1 && mips.back().height == 1);
        for (const Image& mip : mips) {
            CHECK(ImageSound(mip));
            CHECK(!mip.bgra.empty() && mip.bgra.back() == 255);
        }
    }
}

// --- texture names -------------------------------------------------------------

// Checks the output contract and returns the parser's result.
bool Name(const char* full) {
    std::string pkg = "stale";
    std::string tex = "stale";
    const bool ok = ParseUTextureFullName(full, pkg, tex);
    if (ok) {
        CHECK(!pkg.empty() && !tex.empty());
        CHECK(pkg.find_first_of(" /\\.") == std::string::npos);
        CHECK(tex.find_first_of(" /\\.") == std::string::npos);
    } else {
        CHECK(pkg.empty() && tex.empty());
    }
    return ok;
}

void TestNamesMalformed() {
    CHECK(!Name(nullptr));
    for (const char* bad :
         {"", " ", "..", "/", "\\", ".", "Texture", "Texture ", "Texture .", "Texture ..",
          "Texture /", "Texture \\", "Texture ...", " Pkg.Tex", "Texture  Pkg.Tex",
          "Texture Pkg.Tex ", "Texture Pkg.T ex", "Texture .Tex", "Texture Pkg.",
          "Texture Pkg..", "Texture ../Pkg.Tex", "Texture Pkg./Tex", "Texture Pkg.\\Tex",
          "Texture Pkg.Grp/../Tex"}) {
        CHECK(!Name(bad));
    }
    CHECK(Name("Texture a..b"));
    CHECK(Name("Texture a.b.c.d.e.f"));

    const std::string part(100 * 1024, 'x');
    CHECK(Name(("Texture " + part + "." + part).c_str()));
    CHECK(!Name(part.c_str()));
    CHECK(!Name(("Texture " + part).c_str()));
    CHECK(Name(("Texture P" + std::string(100 * 1024, '.') + "T").c_str()));
}

// --- INI -----------------------------------------------------------------------

constexpr std::string_view kSection = "[UrGLDrv.UrGLRenderDevice]";

Config ParseConfig(std::string_view text) {
    const Bytes exact = ToBytes(text); // no terminator for an over-read to lean on
    Config config;
    ParseConfigIni(View(exact), config);
    CHECK(ConfigSound(config));
    return config;
}

MaterialOverrides ParseMaterial(std::string_view text) {
    const Bytes exact = ToBytes(text);
    MaterialsIni ini;
    ini.Parse(View(exact));
    const MaterialOverrides found = ini.Find("Pkg", "Skin");
    CHECK(OverridesSound(found));
    return found;
}

void TestConfigIniMalformed() {
    const std::string section(kSection);
    CHECK(IsDefault(ParseConfig("")));
    CHECK(ParseConfig(section + "\nAlphaToCoverage=Yes\n").alphaToCoverage);
    CHECK(ParseConfig("\xEF\xBB\xBF" + section + "\nmsaa=4\n").msaa == 4);
    CHECK(IsDefault(ParseConfig("\xEF\xBB\xBF")));
    CHECK(IsDefault(ParseConfig("\xEF\xBB")));
    CHECK(IsDefault(ParseConfig("\xFF\xFE")));
    CHECK(IsDefault(ParseConfig("\xFF")));

    std::string wide = Utf16Le(section + "\r\nmsaa=4");
    CHECK(ParseConfig(wide).msaa == 4);
    wide.push_back('x'); // odd byte count: the stray byte is dropped
    CHECK(ParseConfig(wide).msaa == 4);
    wide.resize(wide.size() - 2); // cuts the last character in half
    CHECK(IsDefault(ParseConfig(wide)));

    std::string nul = section + "\nmsaa=4";
    nul.push_back('\0');
    nul += "\nanisotropy=2\n";
    nul.push_back('\0');
    nul += "bloom=1\n";
    const Config afterNul = ParseConfig(nul);
    CHECK(afterNul.msaa == 0 && afterNul.anisotropy == 2 && !afterNul.bloom);

    const Config longLine = ParseConfig(section + "\nmsaa=" + std::string(100 * 1024, '9') +
                                        "\nanisotropy=4\n");
    CHECK(longLine.msaa == 0 && longLine.anisotropy == 4);
    CHECK(IsDefault(ParseConfig(std::string(100 * 1024, '['))));

    CHECK(IsDefault(ParseConfig("[UrGLDrv.UrGLRenderDevice\nmsaa=4\n")));
    CHECK(IsDefault(ParseConfig("[\nmsaa=4\n")));
    CHECK(IsDefault(ParseConfig(section + "\n[Other\nmsaa=4\n")));
    CHECK(IsDefault(ParseConfig(section + "\n=\n=5\nmsaa=\nbloom=\n===\nmsaa\n")));

    for (const char* value : {"NaN", "nan", "Inf", "-Inf", "1e309", "-2147483649", "2147483648",
                              "4x", "0x4", "-4"}) {
        const std::string v = value;
        CHECK(IsDefault(ParseConfig(section + "\nmsaa=" + v + "\nanisotropy=" + v +
                                    "\nbloom=" + v + "\n")));
    }

    CHECK(ParseConfig(section + "\r\nmsaa=2\nanisotropy=3\r\n\r\n\rbloom=1\r\n").msaa == 2);
    CHECK(ParseConfig(section + "\r\nmsaa=2\nanisotropy=3\r\n").anisotropy == 3);
    ParseConfig(section + "\rmsaa=4\r"); // CR only: must simply not crash
}

// Fake environment: every URGL_* variable reads as this value.
const char* g_envValue = nullptr;
const char* FakeEnv(const char*) { return g_envValue; }

void TestConfigEnvMalformed() {
    for (const char* value : {"", "   ", "\t\r\n", "NaN", "Inf", "-Inf", "1e309", "-2147483649",
                              "99999999999999999999", "=", "4x", "-1", "3", "17", "0"}) {
        g_envValue = value;
        Config config;
        ApplyConfigEnv(config, FakeEnv);
        CHECK(ConfigSound(config));
    }
    const std::string longValue(100 * 1024, '9');
    g_envValue = longValue.c_str();
    Config config;
    ApplyConfigEnv(config, FakeEnv);
    CHECK(config.msaa == 0 && config.anisotropy == 8);

    g_envValue = nullptr;
    config = Config{};
    ApplyConfigEnv(config, FakeEnv);
    CHECK(IsDefault(config));
}

void TestMaterialsIniMalformed() {
    CHECK(!ParseMaterial("").RequestsPbr());
    CHECK(ParseMaterial("\xEF\xBB\xBF[Skin]\nmetallic=1").metallic.has_value());
    CHECK(!ParseMaterial("\xFF\xFE").RequestsPbr());
    CHECK(!ParseMaterial("\xFF").RequestsPbr());

    std::string wide = Utf16Le("[Skin]\r\nmetallic=1");
    wide.push_back('x');
    CHECK(ParseMaterial(wide).metallic.has_value());

    std::string nul = "[Skin]\nroughness=0.5";
    nul.push_back('\0');
    nul += "\nmetallic=1\n";
    const MaterialOverrides afterNul = ParseMaterial(nul);
    CHECK(!afterNul.roughness && afterNul.metallic);

    const auto layers = ParseMaterial(
        "[Skin]\nEyeProfile=1\nEyeAmbientLift=0\nHairProfile=yes\nHairShift=-0.4\n"
        "Sheen=2\nSheenColor=0,0.5,2\nSheenRoughness=0.3\nClearcoat=1\nClearcoatRoughness=0.06\n");
    CHECK(layers.eyeProfile == true && layers.eyeAmbientLift == 0.0f &&
          layers.hairProfile == true && layers.hairShift == -0.4f && layers.sheen == 2.0f &&
          layers.sheenColor && layers.sheenRoughness == 0.3f && layers.clearcoat == 1.0f &&
          layers.clearcoatRoughness == 0.06f);

    const MaterialOverrides longLine = ParseMaterial(
        "[Skin]\nroughness=" + std::string(100 * 1024, 'a') + "\nmetallic=1\n");
    CHECK(!longLine.roughness && longLine.metallic);

    CHECK(!ParseMaterial("[Skin\nmetallic=1\n").metallic);
    CHECK(!ParseMaterial("[Skin]\n[Other\nmetallic=1\n").metallic);
    CHECK(!ParseMaterial("[]\nmetallic=1\n[\nmetallic=1\n").metallic);
    CHECK(!ParseMaterial("[Skin]\n=\n=1\nmetallic=\nroughness\n").RequestsPbr());

    for (const char* value : {"NaN", "nan", "Inf", "-Inf", "1e309", "-1e309", "+", "++1"}) {
        const std::string v = value;
        const MaterialOverrides bad =
            ParseMaterial("[Skin]\nroughness=" + v + "\nmetallic=" + v + "\nnormalstrength=" + v +
                          "\nspecularscale=" + v + "\nalphacutout=" + v + "\n");
        CHECK(!bad.roughness && !bad.metallic && !bad.normalStrength && !bad.specularScale &&
              !bad.alphaCutout);
    }
    const MaterialOverrides low = ParseMaterial("[Skin]\nroughness=-2147483649\n");
    CHECK(low.roughness && *low.roughness == 0.0f);

    const MaterialOverrides mixed =
        ParseMaterial("[Skin]\r\nroughness=1\nmetallic=1\r\n\r\n\ralphacutout=1\r\n");
    CHECK(mixed.roughness && mixed.metallic && mixed.alphaCutout);
    ParseMaterial("[Skin]\rmetallic=1\r"); // CR only: must simply not crash
}

// --- SidecarStore ---------------------------------------------------------------

// A new directory under the system temp folder, removed when it goes out of scope.
struct TempDir {
    fs::path path;

    TempDir() {
        std::random_device random;
        const fs::path base = fs::temp_directory_path();
        for (int attempt = 0; attempt < 100 && path.empty(); ++attempt) {
            const auto ticks = std::chrono::steady_clock::now().time_since_epoch().count();
            const fs::path candidate = base / ("urgl-fuzz-" + std::to_string(random()) + "-" +
                                               std::to_string(ticks));
            if (fs::create_directory(candidate)) path = candidate;
        }
    }
    ~TempDir() {
        std::error_code ec;
        if (!path.empty()) {
            fs::remove_all(path, ec);
            CHECK(!ec);
        }
    }
    TempDir(const TempDir&) = delete;
    TempDir& operator=(const TempDir&) = delete;
};

void WriteFile(const fs::path& path, const Bytes& bytes) {
    std::ofstream out(path, std::ios::binary);
    out.write(reinterpret_cast<const char*>(bytes.data()),
              static_cast<std::streamsize>(bytes.size()));
    out.close();
    CHECK(out.good());
}

int g_loadFailures = 0;
void CountLog(const char* message) {
    if (std::strstr(message, "cannot load sidecar")) ++g_loadFailures;
}

void TestStoreCorrupt() {
    const TempDir temp;
    CHECK(!temp.path.empty());
    if (temp.path.empty()) return;

    const fs::path root = temp.path / "TexturesPBR";
    fs::create_directories(root / "Pkg");
    fs::create_directories(root / "Dir_N.tga"); // a folder that looks like a map

    Bytes goodTga = Tga(2, 1, 1, 24);
    Append(goodTga, {1, 2, 3});

    WriteFile(root / "Bad_N.dds", ToBytes("DDS not really"));
    WriteFile(root / "Bad_R.tga", Tga(10, 64, 64, 32));
    WriteFile(root / "Bad_E.dds", DdsFourCC(8, 8, "DXT5", 63));
    WriteFile(root / "Bad_S.tga", goodTga); // ignored because an _R file exists
    WriteFile(root / "Pkg" / "Bad_A.tga", Bytes(17, 0xff));
    WriteFile(root / "Pkg" / "Bad_M.dds", DdsRaw(0xffffffffu, 0xffffffffu, 32, 4));
    WriteFile(root / "Empty_N.tga", Bytes{});
    WriteFile(root / "Mix_N.dds", ToBytes("junk"));
    WriteFile(root / "Mix_N.tga", goodTga);

    const fs::path ini = root / "UrGLDrv_Materials.ini";
    std::string text = "\xEF\xBB\xBF[Broken\nmetallic=1\n=\n[Bad]\nroughness=NaN\n";
    text.push_back('\0');
    text += std::string(100 * 1024, '[') + "\nmetallic=0.5\n";
    WriteFile(ini, ToBytes(text));

    // Over the 1 MB limit: skipped as a whole.
    const fs::path bigIni = temp.path / "big.ini";
    WriteFile(bigIni, ToBytes("[Bad]\nalphacutout=1\n" + std::string(1024 * 1024, ';')));

    g_loadFailures = 0;
    SidecarStore store(CountLog);
    store.Configure(root, {ini, bigIni, root, temp.path / "missing.ini"});
    CHECK(store.Active());

    int uploads = 0;
    const SidecarStore::UploadFn upload = [&](std::uint64_t, const SidecarTextureData& tex) {
        ++uploads;
        CHECK(!tex.mips.empty());
        if (tex.format == SidecarPixelFormat::BGRA8) {
            for (const SidecarMip& mip : tex.mips) {
                CHECK(ImageSound(Image{mip.width, mip.height, mip.bytes}));
            }
        }
        return true;
    };

    const SidecarLookupResult bad = store.Resolve(1, "Pkg", "Bad", upload);
    CHECK(!bad.normalId && !bad.ormId && !bad.emissiveId && !bad.ormChannels);
    CHECK(uploads == 0);
    CHECK(g_loadFailures == 5);
    CHECK(OverridesSound(bad.ini));
    CHECK(!bad.ini.roughness && !bad.ini.alphaCutout);
    CHECK(bad.ini.metallic && *bad.ini.metallic == 0.5f);

    CHECK(!store.Resolve(2, "Pkg", "Empty", upload).normalId && uploads == 0);
    CHECK(!store.Resolve(3, "Pkg", "Dir", upload).normalId && uploads == 0);
    CHECK(store.Resolve(4, "Pkg", "Mix", upload).normalId != 0 && uploads == 1);

    const std::string longName(100 * 1024, 'n');
    CHECK(!store.Resolve(5, "", "", upload).normalId);
    CHECK(!store.Resolve(6, "..", "..", upload).normalId);
    CHECK(!store.Resolve(7, longName, longName, upload).normalId);

    // Refused uploads must not leave ids behind.
    store.Clear();
    const SidecarStore::UploadFn refuse = [](std::uint64_t, const SidecarTextureData&) {
        return false;
    };
    CHECK(!store.Resolve(8, "Pkg", "Mix", refuse).normalId);

    // A root that is a file, not a folder.
    store.Configure(ini, {});
    CHECK(!store.Active());
    CHECK(!store.Resolve(9, "Pkg", "Mix", upload).normalId);
}

// --- seeded mutation loop -------------------------------------------------------

struct XorShift64 {
    std::uint64_t state;
    std::uint64_t Next() {
        state ^= state << 13;
        state ^= state >> 7;
        state ^= state << 17;
        return state;
    }
    std::size_t Below(std::size_t n) { return static_cast<std::size_t>(Next() % n); }
};

constexpr std::size_t kMaxMutantBytes = 4096;

Bytes Mutate(XorShift64& rng, const std::vector<Bytes>& seeds,
             const std::vector<std::size_t>& fields) {
    Bytes b = seeds[rng.Below(seeds.size())];
    const std::size_t rounds = 1 + rng.Below(4);
    for (std::size_t r = 0; r < rounds; ++r) {
        switch (rng.Below(5)) {
        case 0: // bit flip
            if (!b.empty()) {
                const std::size_t at = rng.Below(b.size());
                b[at] = static_cast<std::uint8_t>(b[at] ^ (1u << rng.Below(8)));
            }
            break;
        case 1: // truncation
            b.resize(rng.Below(b.size() + 1));
            break;
        case 2: { // splice a piece of another seed in
            const Bytes& other = seeds[rng.Below(seeds.size())];
            const std::size_t from = rng.Below(other.size());
            const std::size_t count = 1 + rng.Below(other.size() - from);
            const std::size_t at = rng.Below(b.size() + 1);
            const auto first = other.begin() + static_cast<long>(from);
            b.insert(b.begin() + static_cast<long>(at), first, first + static_cast<long>(count));
            break;
        }
        case 3: { // header tweak with a boundary value
            const std::uint32_t values[] = {0, 1, 2, 3, 4, 8, 10, 11, 16, 24, 32, 124, 127, 128,
                                            255, 256, 0x200, 0x7fff, 0x8000, 0xffff,
                                            static_cast<std::uint32_t>(kMax),
                                            static_cast<std::uint32_t>(kMax) + 1,
                                            0x7fffffff, 0x80000000u, 0xffffffffu};
            const std::size_t at = fields[rng.Below(fields.size())];
            const std::uint32_t v = values[rng.Below(sizeof(values) / sizeof(values[0]))];
            const std::size_t width = std::size_t{1} << rng.Below(3);
            for (std::size_t i = 0; i < width && at + i < b.size(); ++i) {
                b[at + i] = static_cast<std::uint8_t>(v >> (8 * i));
            }
            break;
        }
        default: // random byte
            if (!b.empty()) b[rng.Below(b.size())] = static_cast<std::uint8_t>(rng.Next());
            break;
        }
        if (b.size() > kMaxMutantBytes) b.resize(kMaxMutantBytes);
    }
    return b;
}

void TestZipAndDeflateMalformed() {
    Bytes out;
    std::vector<ZipEntryInfo> entries;
    CHECK(!ParseZipCentralDirectory(nullptr, 0, entries));
    CHECK(!ParseZipCentralDirectory(Bytes(21, 0).data(), 21, entries));
    CHECK(!InflateRaw(nullptr, 1, 64, out));

    // Invalid BTYPE = 3, truncated stored block, mismatched NLEN.
    CHECK(!InflateRaw(Bytes{0x07}.data(), 1, 64, out));
    CHECK(!InflateRaw(Bytes{0x01, 0x04, 0x00, 0xFB, 0xFF, 0x41}.data(), 6, 64, out));
    CHECK(!InflateRaw(Bytes{0x01, 0x01, 0x00, 0x00, 0x00, 0x41}.data(), 6, 64, out));

    // Zip bomb: fixed Huffman repeating 1 byte 256 times (zlib wbits=-15), capped strictly at 32 bytes.
    const Bytes bomb = {0x73, 0x74, 0x1C, 0xD9, 0x00, 0x00};
    CHECK(InflateRaw(bomb.data(), bomb.size(), 512, out) && out.size() == 256);
    CHECK(!InflateRaw(bomb.data(), bomb.size(), 32, out));

    // Corrupt dynamic Huffman header (HLIT/HDIST truncated or invalid code lengths).
    CHECK(!InflateRaw(Bytes{0x05, 0xFF, 0xFF}.data(), 3, 64, out));

    // Incomplete code-length Huffman tree in dynamic block: bfinal=1, btype=2, hlit=0 (257),
    // hdist=0 (1), hclen=0 (4 code-len entries: 16,17,18,0). Giving lengths {1,0,0,0} has left=1
    // (incomplete) which RFC 1951 / zlib rejects for the code-length alphabet.
    // Bits LSB-first: 1 (bfinal) | 10 (btype=2) | 00000 (hlit) | 00000 (hdist) | 0000 (hclen)
    //                 | 001 (len[16]=1) | 000 | 000 | 000 = 0x05, 0x00, 0x02, 0x00.
    CHECK(!InflateRaw(Bytes{0x05, 0x00, 0x02, 0x00}.data(), 4, 64, out));

    // Oversubscribed code-length Huffman tree: len[16]=1, len[17]=1, len[18]=1 (3 codes of len 1).
    // Bits LSB-first: 101 | 00000 | 00000 | 0000 | 001 | 001 | 001 | 000 = 0x05, 0x00, 0x92, 0x00.
    CHECK(!InflateRaw(Bytes{0x05, 0x00, 0x92, 0x00}.data(), 4, 64, out));

    // Truncated ZIP EOCD / bogus central dir offset & size.
    Bytes badZip(40, 0);
    Put32(badZip, 18, 0x06054B50u); // EOCD at 18 -> 22 bytes total
    Put16(badZip, 18 + 8, 1);
    Put16(badZip, 18 + 10, 1);
    Put32(badZip, 18 + 12, 999); // cdSize > eocdOffset
    Put32(badZip, 18 + 16, 0);
    CHECK(!ParseZipCentralDirectory(badZip.data(), badZip.size(), entries));

    // Valid minimal ZIP seed for mutation fuzzing below.
    Bytes goodZip;
    const std::string name = "Pkg/Tex_N.tga";
    const Bytes payload = {1, 2, 3, 4};
    const std::uint32_t crc = Crc32(payload.data(), payload.size());
    const auto push16 = [&](std::uint16_t v) {
        goodZip.push_back(static_cast<std::uint8_t>(v & 0xFFu));
        goodZip.push_back(static_cast<std::uint8_t>((v >> 8) & 0xFFu));
    };
    const auto push32 = [&](std::uint32_t v) {
        for (int i = 0; i < 4; ++i) goodZip.push_back(static_cast<std::uint8_t>((v >> (8 * i)) & 0xFFu));
    };
    push32(0x04034B50u);
    push16(20);
    push16(0);
    push16(0);
    push16(0);
    push16(0);
    push32(crc);
    push32(static_cast<std::uint32_t>(payload.size()));
    push32(static_cast<std::uint32_t>(payload.size()));
    push16(static_cast<std::uint16_t>(name.size()));
    push16(0);
    goodZip.insert(goodZip.end(), name.begin(), name.end());
    goodZip.insert(goodZip.end(), payload.begin(), payload.end());
    const std::uint32_t cdOff = static_cast<std::uint32_t>(goodZip.size());
    push32(0x02014B50u);
    push16(20);
    push16(20);
    push16(0);
    push16(0);
    push16(0);
    push16(0);
    push32(crc);
    push32(static_cast<std::uint32_t>(payload.size()));
    push32(static_cast<std::uint32_t>(payload.size()));
    push16(static_cast<std::uint16_t>(name.size()));
    push16(0);
    push16(0);
    push16(0);
    push16(0);
    push32(0);
    push32(0);
    goodZip.insert(goodZip.end(), name.begin(), name.end());
    const std::uint32_t cdSize = static_cast<std::uint32_t>(goodZip.size()) - cdOff;
    push32(0x06054B50u);
    push16(0);
    push16(0);
    push16(1);
    push16(1);
    push32(cdSize);
    push32(cdOff);
    push16(0);

    CHECK(ParseZipCentralDirectory(goodZip.data(), goodZip.size(), entries) && entries.size() == 1);
    CHECK(ExtractZipEntryFromMemory(goodZip.data(), goodZip.size(), entries[0], 64, out) &&
          out == payload);
    // Every prefix of goodZip must fail cleanly without OOB reads.
    for (std::size_t n = 0; n < goodZip.size(); ++n) {
        std::vector<ZipEntryInfo> e;
        CHECK(!ParseZipCentralDirectory(goodZip.data(), n, e));
    }

    // The extra field of the local header moves the data. The last three bytes end up outside.
    Bytes moved = goodZip;
    const std::size_t dataAt = moved.size() - 1;
    Put16(moved, 28, static_cast<std::uint16_t>(dataAt - 30 - name.size()));
    moved.resize(dataAt);
    moved.insert(moved.end(), payload.begin(), payload.end());
    CHECK(ExtractZipEntryFromMemory(moved.data(), moved.size(), entries[0], 64, out));
    CHECK(!ExtractZipEntryFromMemory(moved.data(), moved.size() - 3, entries[0], 64, out));
}

void TestMutations() {
    std::vector<Bytes> tga;
    for (const int bpp : {24, 32}) {
        Bytes raw = Tga(2, 4, 4, bpp);
        Append(raw, static_cast<std::size_t>(16 * bpp / 8), 0x33);
        tga.push_back(raw);
        Bytes rle = Tga(10, 4, 4, bpp, 0x10);
        Append(rle, {0x8f});
        Append(rle, static_cast<std::size_t>(bpp / 8), 0x44);
        tga.push_back(rle);
    }
    Bytes gray = Tga(3, 4, 4, 8, 0);
    Append(gray, 16, 0x55);
    tga.push_back(gray);
    Bytes grayRle = Tga(11, 4, 1, 8);
    Append(grayRle, {0x03, 1, 2, 3, 4});
    tga.push_back(grayRle);

    Bytes dx10Bc7(148 + 16, 0);
    std::memcpy(dx10Bc7.data(), "DDS ", 4);
    Put32(dx10Bc7, 4, 124); Put32(dx10Bc7, 12, 4); Put32(dx10Bc7, 16, 4);
    Put32(dx10Bc7, 76, 32); Put32(dx10Bc7, 80, 4); std::memcpy(dx10Bc7.data() + 84, "DX10", 4);
    Put32(dx10Bc7, 128, 98); Put32(dx10Bc7, 132, 3); Put32(dx10Bc7, 140, 1);
    dx10Bc7[148] = 0x40; // valid BC7 mode 6 block
    Bytes dx10Bc5 = dx10Bc7;
    Put32(dx10Bc5, 128, 83);
    const std::vector<Bytes> dds = {
        DdsFourCC(8, 8, "DXT1", 32), DdsFourCC(5, 5, "DXT3", 64), DdsFourCC(4, 4, "DXT5", 16),
        DdsFourCC(4, 4, "ATI1", 8),  DdsFourCC(4, 4, "ATI2", 16), dx10Bc7,
        dx10Bc5,                     DdsRaw(4, 4, 8, 16),         DdsRaw(3, 3, 24, 27),
        DdsRaw(2, 2, 32, 16)};

    const std::string section(kSection);
    const std::vector<Bytes> config = {
        ToBytes(section + "\r\nmsaa=4\r\nanisotropy=16\r\nbloom=true\r\n"),
        ToBytes("\xEF\xBB\xBF; c\n" + section + "\nusevsync=1\nsidecarpbr=0\n"),
        ToBytes(Utf16Le(section + "\nmsaa=8\n"))};

    const std::vector<Bytes> materials = {
        ToBytes("[Skin]\r\nroughness=0.5\r\nmetallic=1\r\nbareskinmatte=true\r\n"),
        ToBytes("[pkg.skin]\nnormalstrength=2 # c\nspecularscale=+3\nalphacutout=0.1\n"
                "flipnormaly=0\n"),
        ToBytes(Utf16Le("[Skin]\nroughness=1e2\n"))};

    const std::vector<Bytes> deflates = {
        {0x01, 0x04, 0x00, 0xFB, 0xFF, 0x41, 0x42, 0x43, 0x44},
        {0xCB, 0x48, 0xCD, 0xC9, 0xC9, 0x57, 0xC8, 0x00, 0x91, 0x00},
        {0x73, 0x74, 0x1C, 0xD9, 0x00, 0x00},
        {0x05, 0xC1, 0x01, 0x01, 0x03, 0x41, 0x0C, 0x04, 0x21, 0xAD, 0xCC, 0xE6, 0xBE, 0xFE, 0x1D,
         0x14, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0xAA, 0xAA, 0xAA, 0xAA,
         0xAA, 0xAA, 0xAA, 0xAA, 0xAA, 0xAA, 0xB6, 0x6D, 0xDB, 0xB6, 0x6D, 0xDB, 0xB6, 0xED, 0xEE,
         0xEE, 0xEE, 0xEE, 0xEE, 0xBD, 0xF7, 0xDE, 0xF7, 0x7D, 0xBF, 0xDF, 0x1F}};
    Bytes zipSeed;
    {
        const std::string zn = "Pkg/A_N.tga";
        const Bytes zp = {1, 2, 3, 4};
        const std::uint32_t zc = Crc32(zp.data(), zp.size());
        const auto p16 = [&](std::uint16_t v) {
            zipSeed.push_back(static_cast<std::uint8_t>(v & 0xFFu));
            zipSeed.push_back(static_cast<std::uint8_t>((v >> 8) & 0xFFu));
        };
        const auto p32 = [&](std::uint32_t v) {
            for (int k = 0; k < 4; ++k) zipSeed.push_back(static_cast<std::uint8_t>(v >> (8 * k)));
        };
        p32(0x04034B50u); p16(20); p16(0); p16(0); p16(0); p16(0);
        p32(zc); p32(4); p32(4); p16(static_cast<std::uint16_t>(zn.size())); p16(0);
        zipSeed.insert(zipSeed.end(), zn.begin(), zn.end());
        zipSeed.insert(zipSeed.end(), zp.begin(), zp.end());
        const std::uint32_t cdo = static_cast<std::uint32_t>(zipSeed.size());
        p32(0x02014B50u); p16(20); p16(20); p16(0); p16(0); p16(0); p16(0);
        p32(zc); p32(4); p32(4); p16(static_cast<std::uint16_t>(zn.size()));
        p16(0); p16(0); p16(0); p16(0); p32(0); p32(0);
        zipSeed.insert(zipSeed.end(), zn.begin(), zn.end());
        const std::uint32_t cds = static_cast<std::uint32_t>(zipSeed.size()) - cdo;
        p32(0x06054B50u); p16(0); p16(0); p16(1); p16(1); p32(cds); p32(cdo); p16(0);
    }
    const std::vector<Bytes> zips = {zipSeed};
    const std::vector<std::size_t> tgaFields = {0, 1, 2, 5, 7, 12, 14, 16, 17};
    const std::vector<std::size_t> ddsFields = {4,  8,  12, 16, 20,  28,  76,  80,
                                                84, 88, 92, 96, 100, 104, 112, 128, 132, 136, 140};
    const std::vector<std::size_t> textFields = {0, 1, 2, 3, 8, 16, 27};
    const std::vector<std::size_t> zipFields = {0, 8, 10, 18, 22, 26, 28, 45, 55, 65, 85, 105};

    constexpr std::uint64_t kSeed = 0x9E3779B97F4A7C15ull;
    constexpr int kRounds = 2000; // per format
    XorShift64 rng{kSeed};
    int tgaDecoded = 0;
    int ddsDecoded = 0;

    for (int i = 0; i < kRounds; ++i) {
        const int before = failures;
        Image img;
        if (Decode(DecodeTGA, Mutate(rng, tga, tgaFields), img)) ++tgaDecoded;
        const Bytes ddsMut = Mutate(rng, dds, ddsFields);
        if (Decode(DecodeDDS, ddsMut, img)) ++ddsDecoded;
        SidecarTextureData comp;
        if (ParseCompressedDDS(ddsMut.data(), ddsMut.size(), comp)) {
            CHECK(!comp.mips.empty() && comp.mips.size() <= 16);
            CHECK(comp.mips[0].width > 0 && comp.mips[0].width <= kMaxSidecarDimension);
            CHECK(comp.mips[0].height > 0 && comp.mips[0].height <= kMaxSidecarDimension);
        }
        ParseConfig(View(Mutate(rng, config, textFields)));
        ParseMaterial(View(Mutate(rng, materials, textFields)));
        Bytes infOut;
        const Bytes defMut = Mutate(rng, deflates, textFields);
        if (InflateRaw(defMut.data(), defMut.size(), 1024, infOut)) {
            CHECK(infOut.size() <= 1024);
        }
        std::vector<ZipEntryInfo> zEntries;
        const Bytes zipMut = Mutate(rng, zips, zipFields);
        if (ParseZipCentralDirectory(zipMut.data(), zipMut.size(), zEntries)) {
            for (const ZipEntryInfo& ze : zEntries) {
                CHECK(ze.name.find("..") == std::string::npos);
                ExtractZipEntryFromMemory(zipMut.data(), zipMut.size(), ze, 1024, infOut);
            }
        }
        if (failures != before) {
            std::printf("mutation seed 0x%llx, iteration %d\n",
                        static_cast<unsigned long long>(kSeed), i);
            return;
        }
    }
    // Guards against mutants that never get past the header checks.
    CHECK(tgaDecoded > 0 && ddsDecoded > 0);
}

} // namespace

int main() {
    try {
        TestTgaMalformed();
        TestDdsMalformed();
        TestPackAndMips();
        TestNamesMalformed();
        TestConfigIniMalformed();
        TestConfigEnvMalformed();
        TestMaterialsIniMalformed();
        TestStoreCorrupt();
        TestZipAndDeflateMalformed();
        TestMutations();
    } catch (const std::exception& e) {
        std::printf("FAIL: unexpected exception: %s\n", e.what());
        return 1;
    }

    if (failures) return 1;
    std::printf("all checks passed\n");
    return 0;
}
