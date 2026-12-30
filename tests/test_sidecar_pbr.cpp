// Sidecar loader: name parsing, TGA/DDS decode, ORM packing, INI and lookup caching.
// Every file is created in a fresh temp directory; real game folders are never touched.
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <initializer_list>
#include <mutex>
#include <new>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "test_temp_dir.h"
#include "../src/gl/sidecar_pbr.h"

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

bool Near(float a, float b) { return std::fabs(a - b) < 1e-5f; }

bool Pixel(const Image& img, int x, int y, int b, int g, int r, int a) {
    const std::uint8_t* p = img.bgra.data() + (y * img.width + x) * 4;
    return p[0] == b && p[1] == g && p[2] == r && p[3] == a;
}

Bytes Tga(int type, int w, int h, int bpp, int descriptor, std::initializer_list<int> body) {
    Bytes out(18, 0);
    out[2] = static_cast<std::uint8_t>(type);
    out[12] = static_cast<std::uint8_t>(w);
    out[13] = static_cast<std::uint8_t>(w >> 8);
    out[14] = static_cast<std::uint8_t>(h);
    out[15] = static_cast<std::uint8_t>(h >> 8);
    out[16] = static_cast<std::uint8_t>(bpp);
    out[17] = static_cast<std::uint8_t>(descriptor);
    for (int v : body) out.push_back(static_cast<std::uint8_t>(v));
    return out;
}

void Put32(Bytes& b, std::size_t at, std::uint32_t v) {
    for (int i = 0; i < 4; ++i) b[at + i] = static_cast<std::uint8_t>(v >> (8 * i));
}

Bytes DdsHeader(int w, int h) {
    Bytes out(128, 0);
    std::memcpy(out.data(), "DDS ", 4);
    Put32(out, 4, 124);
    Put32(out, 12, static_cast<std::uint32_t>(h));
    Put32(out, 16, static_cast<std::uint32_t>(w));
    Put32(out, 76, 32);
    return out;
}

void WriteFile(const fs::path& path, const Bytes& bytes) {
    std::ofstream out(path, std::ios::binary);
    out.write(reinterpret_cast<const char*>(bytes.data()),
              static_cast<std::streamsize>(bytes.size()));
}

void TestNames() {
    std::string pkg, tex;
    CHECK(ParseUTextureFullName("Texture Pkg.Grp.TexName", pkg, tex));
    CHECK(pkg == "Pkg" && tex == "TexName");
    CHECK(ParseUTextureFullName("Texture Pkg.TexName", pkg, tex));
    CHECK(pkg == "Pkg" && tex == "TexName");
    CHECK(!ParseUTextureFullName("Pkg.TexName", pkg, tex));
    CHECK(!ParseUTextureFullName("Texture TexName", pkg, tex));
    CHECK(!ParseUTextureFullName("Texture Pkg.", pkg, tex));
    CHECK(!ParseUTextureFullName("Texture ../x.y", pkg, tex));
    CHECK(!ParseUTextureFullName(nullptr, pkg, tex));
    CHECK(pkg.empty() && tex.empty());
}

void TestTga() {
    Image img;
    // 24-bit, bottom-up (default origin): the first stored row is the bottom one.
    Bytes t = Tga(2, 1, 2, 24, 0, {1, 2, 3, 4, 5, 6});
    CHECK(DecodeTGA(t.data(), t.size(), img));
    CHECK(img.width == 1 && img.height == 2);
    CHECK(Pixel(img, 0, 0, 4, 5, 6, 255) && Pixel(img, 0, 1, 1, 2, 3, 255));

    t = Tga(2, 2, 1, 32, 0x28, {1, 2, 3, 4, 5, 6, 7, 8});
    CHECK(DecodeTGA(t.data(), t.size(), img));
    CHECK(Pixel(img, 0, 0, 1, 2, 3, 4) && Pixel(img, 1, 0, 5, 6, 7, 8));

    // RLE: a run of 3 (crossing the row end) followed by one literal.
    t = Tga(10, 2, 2, 24, 0x20, {0x82, 9, 8, 7, 0x00, 1, 2, 3});
    CHECK(DecodeTGA(t.data(), t.size(), img));
    CHECK(Pixel(img, 0, 0, 9, 8, 7, 255) && Pixel(img, 0, 1, 9, 8, 7, 255));
    CHECK(Pixel(img, 1, 1, 1, 2, 3, 255));

    t = Tga(10, 2, 1, 32, 0x28, {0x81, 1, 2, 3, 4});
    CHECK(DecodeTGA(t.data(), t.size(), img) && Pixel(img, 1, 0, 1, 2, 3, 4));

    t = Tga(3, 2, 1, 8, 0x20, {10, 200});
    CHECK(DecodeTGA(t.data(), t.size(), img));
    CHECK(Pixel(img, 0, 0, 10, 10, 10, 255) && Pixel(img, 1, 0, 200, 200, 200, 255));

    // Truncated data, an overlong run and a short header are rejected.
    t = Tga(2, 2, 2, 24, 0, {1, 2, 3});
    CHECK(!DecodeTGA(t.data(), t.size(), img));
    t = Tga(10, 1, 1, 24, 0, {0x85, 1, 2, 3});
    CHECK(!DecodeTGA(t.data(), t.size(), img));
    CHECK(!DecodeTGA(t.data(), 10, img));

    Image empty;
    t = Tga(10, 2, 1, 24, 0, {0x80, 1, 2, 3, 0x80, 4});
    CHECK(!DecodeTGA(t.data(), t.size(), empty));
    CHECK(empty.width == 0 && empty.height == 0 && empty.bgra.empty());
}

void TestLegacyDdsMasks() {
    Image img;
    Bytes gray = DdsHeader(3, 1);
    Put32(gray, 80, 0x20000);
    Put32(gray, 88, 8);
    for (int offset : {92, 96, 100}) Put32(gray, offset, 0xff000000u); // Pillow L
    gray.insert(gray.end(), {0, 97, 255});
    CHECK(DecodeDDS(gray.data(), gray.size(), img) && Pixel(img, 0, 0, 0, 0, 0, 255) &&
          Pixel(img, 1, 0, 97, 97, 97, 255) && Pixel(img, 2, 0, 255, 255, 255, 255));

    Bytes la = DdsHeader(1, 1);
    Put32(la, 80, 0x20001);
    Put32(la, 88, 16);
    Put32(la, 92, 0xff);
    la.insert(la.end(), {81, 33});
    for (auto alpha : {0xff00u, 0xff000000u}) {
        Put32(la, 104, alpha);
        Put32(la, 96, alpha == 0xff00u ? 0 : 0xff);
        Put32(la, 100, alpha == 0xff00u ? 0 : 0xff);
        CHECK(DecodeDDS(la.data(), la.size(), img) && Pixel(img, 0, 0, 81, 81, 81, 33));
        CHECK(!DecodeDDS(la.data(), la.size() - 1, img));
    }

    for (int bits : {24, 32}) {
        Bytes rgb = DdsHeader(1, 1);
        Put32(rgb, 80, bits == 24 ? 0x40 : 0x41);
        Put32(rgb, 88, bits);
        Put32(rgb, 92, 0xff0000);
        Put32(rgb, 96, 0xff00);
        Put32(rgb, 100, 0xff);
        rgb.insert(rgb.end(), {7, 8, 9});
        if (bits == 32) {
            Put32(rgb, 104, 0xff000000u);
            rgb.push_back(10);
        }
        CHECK(DecodeDDS(rgb.data(), rgb.size(), img) &&
              Pixel(img, 0, 0, 7, 8, 9, bits == 24 ? 255 : 10));
        if (bits == 24) {
            Put32(rgb, 80, 0x41); // claims alpha, but 24-bit pixels have no room for it
            Put32(rgb, 104, 0xff000000u);
            CHECK(DecodeDDS(rgb.data(), rgb.size(), img) && Pixel(img, 0, 0, 7, 8, 9, 255));
            Put32(rgb, 92, 0xff000000u);
            CHECK(!DecodeDDS(rgb.data(), rgb.size(), img));
        }
    }
}

void TestDds() {
    Image img;
    for (int bits : {24, 8}) {
        Bytes padded = DdsHeader(1, 2);
        Put32(padded, 8, 8); // DDSD_PITCH
        Put32(padded, 20, 4);
        Put32(padded, 80, bits == 8 ? 0x20000 : 0x40);
        Put32(padded, 88, bits);
        Put32(padded, 92, 255);
        if (bits == 24) {
            Put32(padded, 96, 0xff00);
            Put32(padded, 100, 0xff0000);
        }
        padded.insert(padded.end(), {1, 2, 3, 99, 4, 5, 6});
        padded.resize(128 + 4 + bits / 8);
        CHECK(DecodeDDS(padded.data(), padded.size(), img));
        CHECK(Pixel(img, 0, 1, bits == 8 ? 4 : 6, bits == 8 ? 4 : 5, 4, 255));
        CHECK(!DecodeDDS(padded.data(), padded.size() - 1, img));
        Put32(padded, 20, 0xffffffffu);
        CHECK(!DecodeDDS(padded.data(), padded.size(), img));
        if (bits == 24) {
            Put32(padded, 20, 2);
            CHECK(!DecodeDDS(padded.data(), padded.size(), img));
        }
    }
    Bytes d = DdsHeader(1, 1);
    Put32(d, 80, 0x41); // RGB | ALPHAPIXELS
    Put32(d, 88, 32);
    Put32(d, 92, 0x000000ffu);
    Put32(d, 96, 0x0000ff00u);
    Put32(d, 100, 0x00ff0000u);
    Put32(d, 104, 0xff000000u);
    d.insert(d.end(), {10, 20, 30, 40}); // R, G, B, A in file order
    CHECK(DecodeDDS(d.data(), d.size(), img) && Pixel(img, 0, 0, 30, 20, 10, 40));
    CHECK(!DecodeDDS(d.data(), d.size() - 1, img));
    for (auto caps : {0x200, 0x200000}) {
        Put32(d, 112, caps);
        CHECK(!DecodeDDS(d.data(), d.size(), img));
    }
    Put32(d, 112, 0);
    Put32(d, 80, 1);
    CHECK(!DecodeDDS(d.data(), d.size(), img));

    Bytes x = DdsHeader(4, 4);
    Put32(x, 80, 0x4);
    std::memcpy(x.data() + 84, "DXT1", 4);
    // c0 = pure red > c1 = pure blue; texel 0 uses c0, texel 1 uses c1.
    x.insert(x.end(), {0x00, 0xf8, 0x1f, 0x00, 0x04, 0x00, 0x00, 0x00});
    CHECK(DecodeDDS(x.data(), x.size(), img));
    CHECK(Pixel(img, 0, 0, 0, 0, 255, 255) && Pixel(img, 1, 0, 255, 0, 0, 255));
    CHECK(!DecodeDDS(x.data(), x.size() - 1, img));

    Bytes five = DdsHeader(4, 4);
    Put32(five, 80, 0x4);
    std::memcpy(five.data() + 84, "DXT5", 4);
    five.insert(five.end(), {128, 0, 0, 0, 0, 0, 0, 0});
    five.insert(five.end(), {0x00, 0xf8, 0x00, 0xf8, 0, 0, 0, 0});
    CHECK(DecodeDDS(five.data(), five.size(), img) && Pixel(img, 3, 3, 0, 0, 255, 128));

    // 8-bit DDPF_RGB (RGB332) must decode distinct R/G/B channels rather than grayscale.
    Bytes rgb332 = DdsHeader(4, 1);
    Put32(rgb332, 80, 0x40); // DDPF_RGB (no DDPF_LUMINANCE)
    Put32(rgb332, 88, 8);
    Put32(rgb332, 92, 0xE0);
    Put32(rgb332, 96, 0x1C);
    Put32(rgb332, 100, 0x03);
    rgb332.insert(rgb332.end(), {0xE0, 0x1C, 0x03, 0xA9});
    CHECK(DecodeDDS(rgb332.data(), rgb332.size(), img));
    CHECK(Pixel(img, 0, 0, 0, 0, 255, 255));
    CHECK(Pixel(img, 1, 0, 0, 255, 0, 255));
    CHECK(Pixel(img, 2, 0, 255, 0, 0, 255));
    CHECK(Pixel(img, 3, 0, 85, 72, 182, 255));
}

// Huge headers with little data must be refused before any pixel memory is allocated.
void TestMalformed() {
    Image img;
    const auto untouched = [&img] { return img.width == 0 && img.bgra.empty(); };

    for (const int type : {2, 10}) {
        Bytes t = Tga(type, 0, 0, 32, 0, {0x81, 1, 2, 3, 4});
        t[13] = t[15] = 0x20; // 8192x8192
        CHECK(!DecodeTGA(t.data(), t.size(), img) && untouched());
    }
    // 129 pixels need at least two RLE packets.
    Bytes rle = Tga(10, 129, 1, 24, 0, {0xff, 1, 2, 3});
    CHECK(!DecodeTGA(rle.data(), rle.size(), img) && untouched());

    Bytes dxt = DdsHeader(8192, 8192);
    Put32(dxt, 80, 0x4);
    std::memcpy(dxt.data() + 84, "DXT5", 4);
    dxt.resize(dxt.size() + 16, 0);
    CHECK(!DecodeDDS(dxt.data(), dxt.size(), img) && untouched());
    Put32(dxt, 16, 0xffffffffu);
    CHECK(!DecodeDDS(dxt.data(), dxt.size(), img) && untouched());

    Bytes raw = DdsHeader(8192, 8192);
    Put32(raw, 80, 0x40);
    Put32(raw, 88, 32);
    Put32(raw, 92, 0x00ff0000u);
    raw.resize(raw.size() + 4, 0);
    CHECK(!DecodeDDS(raw.data(), raw.size(), img) && untouched());
    CHECK(!DecodeDDS(raw.data(), 127, img) && untouched());
}

void TestOrm() {
    Image ao{1, 1, {0, 0, 50, 255}};
    Image rough{2, 1, {0, 0, 60, 255, 0, 0, 70, 255}};
    Image out;
    CHECK(PackORM(&ao, &rough, nullptr, out) == (kOrmHasAo | kOrmHasRoughness));
    CHECK(out.width == 2 && out.height == 1);
    CHECK(Pixel(out, 0, 0, 0, 60, 50, 255) && Pixel(out, 1, 0, 0, 70, 50, 255));
    CHECK(PackORM(nullptr, nullptr, &ao, out) == kOrmHasMetallic);
    CHECK(Pixel(out, 0, 0, 50, 140, 255, 255));
    CHECK(PackORM(nullptr, nullptr, nullptr, out) == 0);

    const std::vector<Image> mips = BuildMipChain(Image{4, 2, Bytes(32, 100)});
    CHECK(mips.size() == 3 && mips[2].width == 1 && mips[2].height == 1);
    CHECK(Pixel(mips[2], 0, 0, 100, 100, 100, 100));
}

void TestIni() {
    MaterialsIni ini;
    std::string wide = "\xFF\xFE";
    for (char ch : std::string("[Wide]\r\nRoughness=0.5abc\r\nMetallic=1x\r\nAlphaCutout=0.5")) {
        wide.push_back(ch);
        wide.push_back('\0');
    }
    ini.Parse(wide);
    const auto parsed = ini.Find("Pkg", "Wide");
    CHECK(parsed.alphaCutout && Near(*parsed.alphaCutout, 0.5f));
    CHECK(!parsed.roughness && !parsed.metallic);
    ini.Parse("\xEF\xBB\xBF; comment\r\n[Skin]\r\nRoughness=0.7 ; note\r\nMetallic = 0.2\r\n"
              "BareSkinMatte=1\r\n[pkg.SKIN]\r\nroughness=0.9\r\nAlphaCutout=0.25\r\n"
              "FlipNormalY=true\r\nNormalStrength=2\r\nSpecularScale=oops\r\n");
    const MaterialOverrides scoped = ini.Find("Pkg", "Skin");
    CHECK(scoped.roughness && Near(*scoped.roughness, 0.9f));
    CHECK(scoped.metallic && Near(*scoped.metallic, 0.2f));
    CHECK(scoped.bareSkinMatte.value_or(false) && scoped.flipNormalY.value_or(false));
    CHECK(scoped.alphaCutout && Near(*scoped.alphaCutout, 0.25f));
    CHECK(scoped.normalStrength && Near(*scoped.normalStrength, 2.0f));
    CHECK(!scoped.specularScale && scoped.RequestsPbr());
    const MaterialOverrides other = ini.Find("Other", "Skin");
    CHECK(other.roughness && Near(*other.roughness, 0.7f) && !other.alphaCutout);
    CHECK(!ini.Find("Pkg", "None").RequestsPbr());
}

void TestMaterialBooleans(const fs::path& dir) {
    for (const std::string word : {"1", "TrUe", "YeS", "oN", "0", "FaLsE", "nO", "OfF"}) {
        const bool expected = word == "1" || word == "TrUe" || word == "YeS" || word == "oN";
        MaterialsIni ini;
        ini.Parse("[Body]\nSkinMaskInOrmAlpha=" + word + "\nFlipNormalY=" + word +
                  "\nBareSkinMatte=" + word + "\nPbrReplaceCombiner=" + word +
                  "\nEmissiveOverride=" + word + "\nFlipNormalY=invalid\n");
        const auto body = ini.Find("Pkg", "Body");
        CHECK(body.skinMaskInOrmAlpha == expected && body.flipNormalY == expected);
        CHECK(body.bareSkinMatte == expected && body.pbrReplaceCombiner == expected &&
              body.emissiveOverride == expected);
    }
    const fs::path path = dir / "InvalidBool.ini";
    const std::string text = "[Body]\nFlipNormalY=1\nFlipNormalY=bad\nFlipNormalY=bad\n";
    WriteFile(path, Bytes(text.begin(), text.end()));
    static int warnings = 0;
    SidecarStore store([](const char* msg) {
        if (std::strstr(msg, "flipnormaly")) ++warnings;
    });
    store.Configure(dir / "missing", {path, path});
    CHECK(store.Active());
    CHECK(warnings == 1);
}

void TestStore(const fs::path& dir) {
    const fs::path root = dir / "TexturesPBR";
    fs::create_directories(root / "Pkg");
    const Bytes packaged = Tga(2, 1, 1, 24, 0, {1, 1, 1});
    const Bytes flat = Tga(2, 1, 1, 24, 0, {2, 2, 2});
    WriteFile(root / "Pkg" / "Skin_N.tga", packaged);
    WriteFile(root / "skin_n.tga", flat);
    WriteFile(root / "Skin_R.tga", flat);
    WriteFile(root / "Skin_E.tga", flat);

    SidecarStore store;
    store.Configure(root, {});
    CHECK(store.Active());

    int uploads = 0;
    SidecarTextureData firstUpload;
    const SidecarStore::UploadFn upload = [&](std::uint64_t id, const SidecarTextureData& tex) {
        CHECK(id >= kSidecarCacheIdBase);
        if (uploads++ == 0) firstUpload = tex;
        return true;
    };
    CHECK(store.Find(1) == nullptr);
    const SidecarLookupResult& hit = store.Resolve(1, "PKG", "Skin", upload);
    CHECK(hit.normalId && hit.ormId && hit.emissiveId && hit.ormChannels == kOrmHasRoughness);
    CHECK(uploads == 3);
    CHECK(firstUpload.format == SidecarPixelFormat::BGRA8 && !firstUpload.mips.empty());
    Image firstImg{firstUpload.mips[0].width, firstUpload.mips[0].height, firstUpload.mips[0].bytes};
    CHECK(Pixel(firstImg, 0, 0, 1, 1, 1, 255)); // package wins
    store.Resolve(2, "Pkg", "Skin", upload); // another cache id, same texture: no reload
    CHECK(uploads == 3 && store.Find(2) != nullptr);

    const auto oldId = hit.normalId;
    store.Forget(1, true);
    CHECK(!store.Find(1) && store.Find(2));
    CHECK(store.Resolve(1, "Pkg", "Skin", upload).normalId != oldId && uploads == 6);
    CHECK(store.Find(2) && store.Find(1) && store.Find(2)->normalId == store.Find(1)->normalId);

    // Misses are remembered, and the folder is not listed again until Clear().
    const SidecarLookupResult& miss = store.Resolve(3, "Pkg", "Plain", upload);
    CHECK(!miss.normalId && !miss.ormId && !miss.emissiveId && store.Find(3) != nullptr);
    WriteFile(root / "Plain_N.tga", flat);
    store.Forget(3);
    CHECK(store.Find(3) == nullptr);
    CHECK(!store.Resolve(3, "Pkg", "Plain", upload).normalId);
    store.Clear();
    CHECK(store.Resolve(3, "Pkg", "Plain", upload).normalId != 0);

    // A throwing load stays inside the store and is remembered as a miss.
    store.Clear();
    const SidecarStore::UploadFn failing = [](std::uint64_t, const SidecarTextureData&) -> bool {
        throw std::bad_alloc();
    };
    CHECK(!store.Resolve(5, "Pkg", "Skin", failing).normalId && store.Find(5) != nullptr);
    const int before = uploads;
    CHECK(!store.Resolve(6, "Pkg", "Skin", upload).normalId && uploads == before);
    store.Forget(5);
    const auto recovered = store.Resolve(5, "Pkg", "Skin", upload);
    CHECK(recovered.normalId && uploads == before + 3);
    CHECK(store.Find(6) && store.Find(6)->normalId == recovered.normalId);
    CHECK(store.Resolve(6, "Pkg", "Skin", upload).normalId == recovered.normalId);
    CHECK(uploads == before + 3);

    // INI only, then nothing at all.
    const fs::path ini = dir / "UrGLDrv_Materials.ini";
    WriteFile(ini, Bytes{'[', 'S', ']', '\n', 'M', 'e', 't', 'a', 'l', 'l', 'i', 'c', '=', '1'});
    store.Configure(dir / "missing", {ini});
    CHECK(store.Active());
    CHECK(store.Resolve(4, "Pkg", "S", upload).ini.metallic.has_value());
    store.Configure(dir / "missing", {});
    CHECK(!store.Active());
}

void TestRetryAfterForget(const fs::path& dir) {
    const fs::path root = dir / "Retry";
    fs::create_directories(root);
    const Bytes map = Tga(2, 1, 1, 24, 0, {1, 2, 3});
    WriteFile(root / "One_N.tga", map);
    for (const char* name : {"All_D.tga", "All_N.tga", "All_ORM.tga", "All_E.tga"}) {
        WriteFile(root / name, map);
    }
    SidecarStore store;
    store.Configure(root, {});
    int calls = 0;
    int failAt = 1;
    const auto upload = [&](std::uint64_t, const SidecarTextureData&) { return ++calls != failAt; };
    CHECK(!store.Resolve(1, "Pkg", "One", upload).normalId);
    CHECK(!store.Resolve(1, "Pkg", "One", upload).normalId && calls == 1);
    store.Forget(1);
    CHECK(store.Resolve(1, "Pkg", "One", upload).normalId && calls == 2);

    for (failAt = 1; failAt <= 4; ++failAt) {
        store.Clear();
        calls = 0;
        const auto first = store.Resolve(2, "Pkg", "All", upload);
        store.Resolve(3, "PKG", "all", upload);
        CHECK(calls == 4);
        store.Forget(2);
        const auto retry = store.Resolve(2, "pkg", "ALL", upload);
        CHECK(retry.diffuseId && retry.normalId && retry.ormId && retry.emissiveId);
        const auto other = store.Resolve(3, "Pkg", "All", upload);
        CHECK(other.diffuseId == retry.diffuseId && other.normalId == retry.normalId &&
              other.ormId == retry.ormId && other.emissiveId == retry.emissiveId);
        CHECK(calls == 5);
        CHECK(!first.diffuseId || first.diffuseId == retry.diffuseId);
        CHECK(!first.normalId || first.normalId == retry.normalId);
        CHECK(!first.ormId || first.ormId == retry.ormId);
        CHECK(!first.emissiveId || first.emissiveId == retry.emissiveId);
        store.Forget(2);
        store.Resolve(2, "Pkg", "All", upload);
        CHECK(calls == 5);
    }

    // When a retry brings back only some of the maps, every user of the texture gets those.
    store.Clear();
    calls = 0;
    const auto partly = [&](std::uint64_t, const SidecarTextureData&) {
        ++calls;
        return calls != 1 && calls != 2 && calls != 6; // _D and _N, later _N once more
    };
    CHECK(!store.Resolve(2, "Pkg", "All", partly).diffuseId);
    CHECK(!store.Resolve(3, "Pkg", "All", partly).diffuseId);
    store.Forget(2);
    const auto partial = store.Resolve(2, "Pkg", "All", partly);
    CHECK(partial.diffuseId && !partial.normalId && calls == 6);
    CHECK(store.Resolve(3, "Pkg", "All", partly).diffuseId == partial.diffuseId);
}

using TransferStatus = SidecarStore::TransferStatus;

template <class Done>
bool PumpStreamUntil(SidecarStore& store, const SidecarStore::StreamUploadFn& upload, Done done) {
    using namespace std::chrono_literals;
    const auto deadline = std::chrono::steady_clock::now() + 3s;
    do {
        if (!store.PumpUploads(upload)) return false;
        if (done()) return true;
        std::this_thread::sleep_for(1ms);
    } while (std::chrono::steady_clock::now() < deadline);
    return false;
}

bool UsesStock(const SidecarLookupResult& value) {
    return !value.diffuseId && !value.normalId && !value.ormId && !value.emissiveId &&
           !value.ini.roughness && !value.ini.metallic;
}

void TestStreamingPublication(const fs::path& dir, bool failEmissive) {
    const fs::path root = dir / (failEmissive ? "StreamingFailure" : "StreamingPublication");
    fs::create_directories(root);
    const fs::path ini = root / "Materials.ini";
    std::ofstream(ini) << "[Pkg.Skin]\nRoughness=0.25\n[Pkg.IniOnly]\nMetallic=0.75\n";
    WriteFile(root / "Skin_N.tga", Tga(2, 1, 1, 24, 0, {1, 2, 3}));
    WriteFile(root / "Skin_E.tga", Tga(2, 1, 1, 24, 0, {4, 5, 6}));

    SidecarStore store;
    store.Configure(root, {ini});
    store.EnableStreaming(false);
    if (!store.Streaming()) {
        CHECK(store.Streaming());
        return;
    }
    const auto renderThread = std::this_thread::get_id();
    const auto syncUpload = [](std::uint64_t, const SidecarTextureData&) {
        CHECK(false);
        return false;
    };
    CHECK(UsesStock(store.Resolve(1, "Pkg", "Skin", syncUpload, true, false)));
    CHECK(UsesStock(store.Resolve(2, "PKG", "skin", syncUpload, true, false)));
    CHECK(UsesStock(store.Resolve(3, "Pkg", "IniOnly", syncUpload)));
    std::uint64_t normal = 0;
    std::uint64_t emissive = 0;
    bool releaseNormal = false;
    bool releaseEmissive = false;
    const auto upload = [&](std::uint64_t id, const SidecarTextureData* map, bool u, bool v) {
        CHECK(std::this_thread::get_id() == renderThread);
        CHECK(id >= kSidecarCacheIdBase && u && !v);
        CHECK(store.Find(1) && UsesStock(*store.Find(1)));
        if (!map || map->mips.empty() || map->mips[0].bytes.empty()) {
            CHECK(false);
            return TransferStatus::Failed;
        }
        const auto blue = map->mips[0].bytes[0];
        CHECK(blue == 1 || blue == 4);
        auto& slot = blue == 1 ? normal : emissive;
        CHECK(!slot || slot == id);
        slot = id;
        if (blue == 1) return releaseNormal ? TransferStatus::Ready : TransferStatus::Pending;
        if (!releaseEmissive) return TransferStatus::Pending;
        return failEmissive ? TransferStatus::Failed : TransferStatus::Ready;
    };
    CHECK(PumpStreamUntil(store, upload, [&] { return normal != 0; }));
    CHECK(!emissive && store.Find(1) && UsesStock(*store.Find(1)));
    releaseNormal = true;
    CHECK(PumpStreamUntil(store, upload, [&] { return emissive != 0; }));
    CHECK(emissive != normal && store.Find(1) && UsesStock(*store.Find(1)));
    releaseEmissive = true;
    // FIFO publication of the INI-only material proves both earlier draws have finished.
    CHECK(PumpStreamUntil(store, upload, [&] {
        const auto* marker = store.Find(3);
        return marker && marker->ini.metallic == 0.75f;
    }));
    const auto* iniOnly = store.Find(3);
    CHECK(iniOnly && !iniOnly->diffuseId && !iniOnly->normalId && !iniOnly->ormId &&
          !iniOnly->emissiveId);
    for (const auto id : {1, 2}) {
        const auto* hit = store.Find(id);
        CHECK(hit && hit->normalId == normal && hit->emissiveId == (failEmissive ? 0 : emissive) &&
              hit->ini.roughness == 0.25f);
    }
    if (!failEmissive) return;

    const auto rejected = emissive;
    emissive = 0;
    failEmissive = false;
    store.Forget(1);
    CHECK(UsesStock(store.Resolve(1, "Pkg", "Skin", syncUpload, true, false)));
    CHECK(PumpStreamUntil(store, upload, [&] {
        const auto* hit = store.Find(1);
        return hit && hit->normalId && hit->emissiveId && hit->ini.roughness == 0.25f;
    }));
    CHECK(emissive && emissive != rejected);
    for (const auto id : {1, 2}) {
        const auto* retried = store.Find(id);
        CHECK(retried && retried->normalId == normal && retried->emissiveId == emissive &&
              retried->ini.roughness == 0.25f);
    }
}

void TestStreamingCancellation(const fs::path& dir) {
    using namespace std::chrono_literals;
    const fs::path root = dir / "StreamingCancellation";
    fs::create_directories(root);
    for (const auto* name : {"Set_D.tga", "Set_N.tga", "Set_ORM.tga"}) {
        WriteFile(root / name, Tga(2, 1, 1, 24, 0, {7, 8, 9}));
    }
    WriteFile(root / "Old_N.tga", Tga(2, 1, 1, 24, 0, {1, 2, 3}));
    WriteFile(root / "New_N.tga", Tga(2, 1, 1, 24, 0, {4, 5, 6}));
    SidecarStore store;
    store.Configure(root, {});
    store.EnableStreaming(false);
    if (!store.Streaming()) {
        CHECK(store.Streaming());
        return;
    }
    const auto syncUpload = [](std::uint64_t, const SidecarTextureData&) {
        CHECK(false);
        return false;
    };
    store.Resolve(1, "Pkg", "Old", syncUpload, true, false);
    std::uint64_t oldId = 0;
    const auto pause = [&](std::uint64_t id, const SidecarTextureData* map, bool u, bool v) {
        CHECK(map && u && !v);
        oldId = id;
        return TransferStatus::Pending;
    };
    CHECK(PumpStreamUntil(store, pause, [&] { return oldId != 0; }));
    store.Forget(1);
    CHECK(!store.Find(1));
    CHECK(UsesStock(store.Resolve(1, "Pkg", "New", syncUpload, false, true)));

    int cancellations = 0;
    std::uint64_t newId = 0;
    std::uint8_t expectedBlue = 4;
    const auto replace = [&](std::uint64_t id, const SidecarTextureData* map, bool u, bool v) {
        if (!map) {
            CHECK(id == oldId);
            ++cancellations;
            return TransferStatus::Failed;
        }
        CHECK(id != oldId && !u && v && !map->mips.empty() && !map->mips[0].bytes.empty() &&
              map->mips[0].bytes[0] == expectedBlue);
        newId = id;
        return TransferStatus::Ready;
    };
    const auto published = [&] {
        const auto* hit = store.Find(1);
        return hit && hit->normalId != 0;
    };
    CHECK(PumpStreamUntil(store, replace, published));
    CHECK(cancellations == 1 && newId && store.Find(1) && store.Find(1)->normalId == newId);

    store.Forget(1);
    store.Resolve(1, "Pkg", "Old", syncUpload, true, false);
    oldId = 0;
    CHECK(PumpStreamUntil(store, pause, [&] { return oldId != 0; }));
    // Bound Clear itself, since a missed wakeup would otherwise hang the executable.
    std::mutex mutex;
    std::condition_variable wake;
    bool cleared = false;
    std::thread watchdog([&] {
        std::unique_lock lock(mutex);
        if (!wake.wait_for(lock, 5s, [&] { return cleared; })) {
            std::fprintf(stderr, "Timed out clearing a blocked sidecar transfer\n");
            std::abort();
        }
    });
    store.Clear();
    {
        std::lock_guard lock(mutex);
        cleared = true;
    }
    wake.notify_one();
    watchdog.join();

    CHECK(!store.Streaming() && !store.Find(1));
    store.EnableStreaming(false);
    CHECK(store.Streaming());
    store.Resolve(1, "Pkg", "New", syncUpload, false, true);
    CHECK(PumpStreamUntil(store, replace, published));
    CHECK(cancellations == 1 && newId && store.Find(1) && store.Find(1)->normalId == newId);

    // The second engine ID already waiting for this name must survive the first one's eviction.
    store.Forget(1);
    CHECK(UsesStock(store.Resolve(1, "Pkg", "Old", syncUpload, true, false)));
    oldId = 0;
    CHECK(PumpStreamUntil(store, pause, [&] { return oldId != 0; }));
    CHECK(UsesStock(store.Resolve(2, "Pkg", "Old", syncUpload, false, true)));
    store.Forget(1);
    CHECK(!store.Find(1));
    expectedBlue = 1;
    newId = 0;
    CHECK(PumpStreamUntil(store, replace, [&] {
        const auto* hit = store.Find(2);
        return hit && hit->normalId != 0;
    }));
    CHECK(cancellations == 2 && newId && store.Find(2) && store.Find(2)->normalId == newId);
    CHECK(!store.Find(1));

    // Cancelling the first map must not cache the remaining maps as missing.
    store.Resolve(3, "Pkg", "Set", syncUpload, true, false);
    oldId = 0;
    CHECK(PumpStreamUntil(store, pause, [&] { return oldId != 0; }));
    store.Resolve(4, "Pkg", "Set", syncUpload, false, true);
    store.Forget(3);
    expectedBlue = 7;
    CHECK(PumpStreamUntil(store, replace, [&] {
        const auto* hit = store.Find(4);
        return hit && hit->diffuseId != 0;
    }));
    const auto* hit = store.Find(4);
    CHECK(cancellations == 3 && !store.Find(3));
    CHECK(hit && hit->normalId && hit->ormId);
}

void TestStreamingFallback(const fs::path& dir) {
    const fs::path root = dir / "StreamingFallback";
    fs::create_directories(root);
    WriteFile(root / "First_N.tga", Tga(2, 1, 1, 24, 0, {1, 2, 3}));
    WriteFile(root / "Second_N.tga", Tga(2, 1, 1, 24, 0, {4, 5, 6}));
    SidecarStore store;
    store.Configure(root, {});
    store.EnableStreaming(false);
    if (!store.Streaming()) {
        CHECK(false);
        return;
    }
    store.Resolve(1, "Pkg", "First", {});
    std::uint64_t committed = 0;
    const auto ready = [&](std::uint64_t id, const SidecarTextureData*, bool, bool) {
        committed = id;
        return TransferStatus::Ready;
    };
    CHECK(PumpStreamUntil(store, ready, [&] {
        return committed && store.Find(1) && store.Find(1)->normalId == committed;
    }));

    // A throwing upload must wake the blocked worker and keep existing GL IDs reusable.
    store.Resolve(2, "Pkg", "Second", {});
    bool parked = false;
    CHECK(PumpStreamUntil(store, [&](auto...) {
        parked = true;
        return TransferStatus::Pending;
    }, [&] { return parked; }));
    CHECK(!store.PumpUploads([](auto...) -> TransferStatus { throw std::bad_alloc(); }));
    store.EnableStreaming(false);
    CHECK(!store.Streaming());
    int calls = 0;
    const auto upload = [&](std::uint64_t, const SidecarTextureData&) {
        ++calls;
        return true;
    };
    CHECK(store.Resolve(1, "Pkg", "First", upload).normalId == committed && calls == 0);
    CHECK(store.Resolve(2, "Pkg", "Second", upload).normalId != 0 && calls == 1);
}

// _S is inverted into roughness, and only when there is no _R.
void TestSpecular(const fs::path& dir) {
    const fs::path root = dir / "SpecPBR";
    fs::create_directories(root);
    WriteFile(root / "Gloss_S.tga", Tga(2, 1, 1, 24, 0, {200, 200, 200}));
    WriteFile(root / "Both_S.tga", Tga(2, 1, 1, 24, 0, {200, 200, 200}));
    WriteFile(root / "Both_R.tga", Tga(2, 1, 1, 24, 0, {30, 30, 30}));

    SidecarStore store;
    store.Configure(root, {});
    Image orm;
    const SidecarStore::UploadFn upload = [&](std::uint64_t, const SidecarTextureData& tex) {
        orm = Image{tex.mips.at(0).width, tex.mips.at(0).height, tex.mips.at(0).bytes};
        return true;
    };
    CHECK(store.Resolve(1, "Pkg", "Gloss", upload).ormChannels == kOrmHasRoughness);
    CHECK(!orm.bgra.empty() && Pixel(orm, 0, 0, 0, 55, 255, 255));
    CHECK(store.Resolve(2, "Pkg", "Both", upload).ormChannels == kOrmHasRoughness);
    CHECK(!orm.bgra.empty() && Pixel(orm, 0, 0, 0, 30, 255, 255));
}

// Build a minimal valid ZIP archive from (name, payload, method) entries.
// Supports method 0 (Store) and method 8 (Deflate using a stored RFC 1951 block or raw deflate).
struct ZipBuildEntry {
    std::string name;
    Bytes rawPayload;
    std::uint16_t method = 0;
    Bytes precompressed; // if non-empty and method==8, used directly as deflate bitstream
};

void PushLe16(Bytes& out, std::uint16_t v) {
    out.push_back(static_cast<std::uint8_t>(v & 0xFFu));
    out.push_back(static_cast<std::uint8_t>((v >> 8) & 0xFFu));
}

void PushLe32(Bytes& out, std::uint32_t v) {
    for (int i = 0; i < 4; ++i) out.push_back(static_cast<std::uint8_t>((v >> (8 * i)) & 0xFFu));
}

Bytes DeflateStoredBlock(const Bytes& raw) {
    Bytes out;
    std::size_t off = 0;
    do {
        const std::size_t chunk = std::min<std::size_t>(raw.size() - off, 65535u);
        const bool last = (off + chunk == raw.size());
        out.push_back(last ? 0x01u : 0x00u); // BFINAL | BTYPE=00
        PushLe16(out, static_cast<std::uint16_t>(chunk));
        PushLe16(out, static_cast<std::uint16_t>(chunk ^ 0xFFFFu));
        out.insert(out.end(), raw.begin() + static_cast<std::ptrdiff_t>(off),
                   raw.begin() + static_cast<std::ptrdiff_t>(off + chunk));
        off += chunk;
    } while (off < raw.size());
    return out;
}

Bytes BuildZip(const std::vector<ZipBuildEntry>& entries) {
    Bytes zip;
    struct CdRec {
        std::string name;
        std::uint16_t method;
        std::uint32_t crc;
        std::uint32_t compSize;
        std::uint32_t uncompSize;
        std::uint32_t lfhOff;
    };
    std::vector<CdRec> cds;
    for (const ZipBuildEntry& e : entries) {
        const std::uint32_t crc = Crc32(e.rawPayload.data(), e.rawPayload.size());
        Bytes comp = (e.method == 0)
            ? e.rawPayload
            : (!e.precompressed.empty() ? e.precompressed : DeflateStoredBlock(e.rawPayload));
        const std::uint32_t lfhOff = static_cast<std::uint32_t>(zip.size());
        PushLe32(zip, 0x04034B50u);
        PushLe16(zip, 20);
        PushLe16(zip, 0);
        PushLe16(zip, e.method);
        PushLe16(zip, 0);
        PushLe16(zip, 0);
        PushLe32(zip, crc);
        PushLe32(zip, static_cast<std::uint32_t>(comp.size()));
        PushLe32(zip, static_cast<std::uint32_t>(e.rawPayload.size()));
        PushLe16(zip, static_cast<std::uint16_t>(e.name.size()));
        PushLe16(zip, 0);
        zip.insert(zip.end(), e.name.begin(), e.name.end());
        zip.insert(zip.end(), comp.begin(), comp.end());
        cds.push_back({e.name, e.method, crc, static_cast<std::uint32_t>(comp.size()),
                       static_cast<std::uint32_t>(e.rawPayload.size()), lfhOff});
    }
    const std::uint32_t cdOff = static_cast<std::uint32_t>(zip.size());
    for (const CdRec& c : cds) {
        PushLe32(zip, 0x02014B50u);
        PushLe16(zip, 20);
        PushLe16(zip, 20);
        PushLe16(zip, 0);
        PushLe16(zip, c.method);
        PushLe16(zip, 0);
        PushLe16(zip, 0);
        PushLe32(zip, c.crc);
        PushLe32(zip, c.compSize);
        PushLe32(zip, c.uncompSize);
        PushLe16(zip, static_cast<std::uint16_t>(c.name.size()));
        PushLe16(zip, 0);
        PushLe16(zip, 0);
        PushLe16(zip, 0);
        PushLe16(zip, 0);
        PushLe32(zip, 0);
        PushLe32(zip, c.lfhOff);
        zip.insert(zip.end(), c.name.begin(), c.name.end());
    }
    const std::uint32_t cdSize = static_cast<std::uint32_t>(zip.size()) - cdOff;
    PushLe32(zip, 0x06054B50u);
    PushLe16(zip, 0);
    PushLe16(zip, 0);
    PushLe16(zip, static_cast<std::uint16_t>(cds.size()));
    PushLe16(zip, static_cast<std::uint16_t>(cds.size()));
    PushLe32(zip, cdSize);
    PushLe32(zip, cdOff);
    PushLe16(zip, 0);
    return zip;
}

void TestPackLimits(const fs::path& dir) {
    const fs::path root = dir / "PackLimits";
    fs::create_directories(root);
    const Bytes early = Tga(2, 1, 1, 24, 0, {11, 11, 11});
    const Bytes late = Tga(2, 1, 1, 24, 0, {22, 22, 22});
    WriteFile(root / "B.UPBR", BuildZip({{"pKg/Extra_N.TGA", late, 0, {}},
                                        {"pkg/t0_n.tga", late, 0, {}}}));
    std::vector<ZipBuildEntry> entries;
    for (int i = 0; i < 8192; ++i) {
        entries.push_back({"Pkg/T" + std::to_string(i) + "_N.tga", early, 0, {}});
    }
    WriteFile(root / "a.upbr", BuildZip(entries));
    SidecarStore store;
    store.Configure(root, {});
    int pixel = 0;
    const auto upload = [&](std::uint64_t, const SidecarTextureData& tex) {
        pixel = tex.mips.front().bytes.front();
        return true;
    };
    CHECK(store.Resolve(1, "Pkg", "T8191", upload).normalId && pixel == 11);
    CHECK(store.Resolve(2, "Pkg", "Extra", upload).normalId && pixel == 22);
    CHECK(store.Resolve(3, "Pkg", "T0", upload).normalId && pixel == 22);

    entries.push_back({"Pkg/Over_N.tga", early, 0, {}});
    WriteFile(root / "a.upbr", BuildZip(entries));
    static int refusals = 0;
    SidecarStore capped([](const char* msg) {
        if (std::strstr(msg, "limit")) ++refusals;
    });
    capped.Configure(root, {});
    CHECK(!capped.Resolve(4, "Pkg", "Over", upload).normalId && refusals == 1);
    CHECK(capped.Resolve(5, "Pkg", "Extra", upload).normalId && pixel == 22);
}

void TestZipAndDiffuseHeight(const fs::path& dir) {
    // 1. Test RFC 1951 fixed-Huffman (BTYPE=1) and dynamic-Huffman (BTYPE=2) deflate streams.
    //    zlib raw deflate (wbits=-15) for "hello hello" (11 bytes):
    const Bytes fixedDeflate = {0xCB, 0x48, 0xCD, 0xC9, 0xC9, 0x57, 0xC8, 0x00, 0x91, 0x00};
    Bytes inflated;
    CHECK(InflateRaw(fixedDeflate.data(), fixedDeflate.size(), 64, inflated));
    CHECK(std::string(inflated.begin(), inflated.end()) == "hello hello");
    // Dynamic Huffman (BTYPE=2): "a"*80 + "b"*40 + "c"*20 + "d"*10 + "e"*5 + "f"*3 + "g"*2 (160B)
    const Bytes dynDeflate = {0x05, 0xC1, 0x01, 0x01, 0x03, 0x41, 0x0C, 0x04, 0x21, 0xAD, 0xCC, 0xE6,
                              0xBE, 0xFE, 0x1D, 0x14, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
                              0x00, 0x00, 0xAA, 0xAA, 0xAA, 0xAA, 0xAA, 0xAA, 0xAA, 0xAA, 0xAA, 0xAA,
                              0xB6, 0x6D, 0xDB, 0xB6, 0x6D, 0xDB, 0xB6, 0xED, 0xEE, 0xEE, 0xEE, 0xEE,
                              0xEE, 0xBD, 0xF7, 0xDE, 0xF7, 0x7D, 0xBF, 0xDF, 0x1F};
    CHECK(InflateRaw(dynDeflate.data(), dynDeflate.size(), 256, inflated));
    CHECK(inflated.size() == 160 && Crc32(inflated.data(), inflated.size()) == 0x6044BDA2u);
    // Zip-bomb protection: output cap smaller than expanded length must reject cleanly.
    CHECK(!InflateRaw(fixedDeflate.data(), fixedDeflate.size(), 8, inflated));
    CHECK(!InflateRaw(dynDeflate.data(), dynDeflate.size(), 64, inflated));

    // 2. Test PackORM with _H height channel (BGRA alpha) + default 255 when absent.
    Image ao{1, 1, {0, 0, 200, 255}};
    Image height{1, 1, {0, 0, 77, 255}};
    Image orm;
    CHECK(PackORM(&ao, nullptr, nullptr, orm) == kOrmHasAo);
    CHECK(Pixel(orm, 0, 0, 0, 140, 200, 255));
    CHECK(PackORM(&ao, nullptr, nullptr, orm, &height) == (kOrmHasAo | kOrmHasHeight));
    CHECK(Pixel(orm, 0, 0, 0, 140, 200, 77));

    // 3. Test DownsampleToMaxDimension.
    Image big{8, 4, std::vector<std::uint8_t>(8 * 4 * 4, 128)};
    DownsampleToMaxDimension(big, 2);
    CHECK(big.width == 2 && big.height == 1);

    // 4. Test .zip + .upbr pack loading, alphabetical override, loose-file override,
    //    per-pack UrGLDrv_Materials.ini + loose INI override, path-traversal rejection,
    //    _D diffuse (with alpha detection) and _H height packing.
    const fs::path root = dir / "PackPBR";
    fs::create_directories(root / "Pkg");

    const Bytes diffAlphaTga = Tga(2, 2, 1, 32, 0x20, {10, 20, 30, 128, 40, 50, 60, 255});
    const Bytes heightTga = Tga(3, 1, 1, 8, 0x20, {90});
    const Bytes pack1Normal = Tga(2, 1, 1, 24, 0, {11, 11, 11});
    const Bytes pack2Normal = Tga(2, 1, 1, 24, 0, {22, 22, 22});
    const Bytes looseNormal = Tga(2, 1, 1, 24, 0, {33, 33, 33});
    const Bytes evilNormal = Tga(2, 1, 1, 24, 0, {99, 99, 99});
    const std::string pack1IniStr = "[Pkg.Brick]\nRoughness=0.2\nPOMScale=0.04\n";
    const std::string pack2IniStr = "[Pkg.Brick]\nRoughness=0.4\n";
    const std::string looseIniStr = "[Pkg.Brick]\nRoughness=0.6\n";

    // Archive 01_base.zip (method 0 Store) + malicious path-traversal & NUL entries.
    std::string nulName = "Pkg/Nul_N.tga";
    nulName[3] = '\0';
    WriteFile(root / "01_base.zip",
              BuildZip({{"Pkg/Brick_N.tga", pack1Normal, 0, {}},
                        {"Pkg/Brick_D.tga", diffAlphaTga, 8, {}},
                        {"Pkg/Brick_H.tga", heightTga, 8, {}},
                        {"UrGLDrv_Materials.ini", Bytes(pack1IniStr.begin(), pack1IniStr.end()), 8, {}},
                        {"../Escape_N.tga", evilNormal, 0, {}},
                        {"/Abs_N.tga", evilNormal, 0, {}},
                        {"C:/Drive_N.tga", evilNormal, 0, {}},
                        {nulName, evilNormal, 0, {}}}));

    // Archive 02_override.upbr (Deflate): overrides Brick_N and Brick Roughness.
    WriteFile(root / "02_override.upbr",
              BuildZip({{"TexturesPBR/Pkg/Brick_N.tga", pack2Normal, 8, {}},
                        {"TexturesPBR/UrGLDrv_Materials.ini",
                         Bytes(pack2IniStr.begin(), pack2IniStr.end()), 8, {}}}));

    // Loose INI overrides both archives, while POMScale=0.04 from 01_base.zip survives.
    const fs::path looseIni = root / "UrGLDrv_Materials.ini";
    WriteFile(looseIni, Bytes(looseIniStr.begin(), looseIniStr.end()));

    SidecarStore store;
    store.Configure(root, {looseIni});
    CHECK(store.Active());

    std::unordered_map<std::uint64_t, Image> uploaded;
    const SidecarStore::UploadFn upload = [&](std::uint64_t id, const SidecarTextureData& tex) {
        uploaded[id] = Image{tex.mips.at(0).width, tex.mips.at(0).height, tex.mips.at(0).bytes};
        return true;
    };

    const SidecarLookupResult& r = store.Resolve(10, "Pkg", "Brick", upload);
    CHECK(r.diffuseId != 0 && r.diffuseHasAlpha && r.diffuseWidth == 2 && r.diffuseHeight == 1);
    CHECK(r.normalId != 0 && Pixel(uploaded[r.normalId], 0, 0, 22, 22, 22, 255)); // 02_override.upbr wins over 01_base.zip
    CHECK(r.ormId != 0 && r.ormChannels == kOrmHasHeight);
    CHECK(Pixel(uploaded[r.ormId], 0, 0, 0, 140, 255, 90)); // height in alpha channel
    CHECK(r.ini.roughness && Near(*r.ini.roughness, 0.6f)); // loose INI wins over both packs
    CHECK(r.ini.pomScale && Near(*r.ini.pomScale, 0.04f));  // inherited from 01_base.zip INI
    CHECK(!r.ini.RequestsPbr() || r.ini.roughness.has_value());

    // Malicious path-traversal / NUL entries were explicitly rejected.
    CHECK(!store.Resolve(11, "Pkg", "Escape", upload).normalId);
    CHECK(!store.Resolve(12, "", "Abs", upload).normalId);
    CHECK(!store.Resolve(13, "", "Drive", upload).normalId);

    // Loose file overrides .upbr pack, and Forget(lostUpload=true) checks diffuseId too.
    WriteFile(root / "Pkg" / "Brick_N.tga", looseNormal);
    store.Clear();
    const SidecarLookupResult& r2 = store.Resolve(20, "Pkg", "Brick", upload);
    CHECK(r2.normalId != 0 && Pixel(uploaded[r2.normalId], 0, 0, 33, 33, 33, 255));
    const auto oldDiff = r2.diffuseId;
    store.Forget(20, true);
    CHECK(store.Resolve(20, "Pkg", "Brick", upload).diffuseId != oldDiff);

    // SetHeightEnabled(false) skips _H map loading cleanly.
    store.Clear();
    store.SetHeightEnabled(false);
    const SidecarLookupResult& rNoH = store.Resolve(21, "Pkg", "Brick", upload);
    CHECK(rNoH.ormId == 0 && rNoH.ormChannels == 0 && rNoH.diffuseId != 0);

    // 5. Audit regressions: duplicate INI entries (only last applied), pack override order
    //    (later pack flat .tga beats earlier pack pkg/ .dds), 32-bit all-zero-alpha TGA treated
    //    as opaque, and corrupt archive does not block loose files.
    const fs::path auditRoot = dir / "AuditPacks";
    fs::create_directories(auditRoot / "Pkg");

    // 32-bit uncompressed DDS for earlier pack (Pkg/Hero_N.dds = (10, 20, 30, 255)).
    Bytes earlyDds = DdsHeader(1, 1);
    Put32(earlyDds, 80, 0x41); // DDPF_RGB | DDPF_ALPHAPIXELS
    Put32(earlyDds, 88, 32);
    Put32(earlyDds, 92, 0x00ff0000);
    Put32(earlyDds, 96, 0x0000ff00);
    Put32(earlyDds, 100, 0x000000ff);
    Put32(earlyDds, 104, 0xff000000);
    earlyDds.insert(earlyDds.end(), {10, 20, 30, 255});
    const Bytes lateFlatTga = Tga(2, 1, 1, 24, 0, {77, 88, 99});
    const Bytes zeroAlphaDiff = Tga(2, 2, 1, 32, 0x20, {12, 34, 56, 0, 78, 90, 12, 0});

    const std::string dupIni1 = "[Pkg.Hero]\nMetallic=0.9\nRoughness=0.1\n";
    const std::string dupIni2 = "[Pkg.Hero]\nRoughness=0.75\n";
    WriteFile(auditRoot / "01_early.zip",
              BuildZip({{"Pkg/Hero_N.dds", earlyDds, 0, {}},
                        {"Pkg/ZeroA_D.tga", zeroAlphaDiff, 0, {}},
                        {"UrGLDrv_Materials.ini", Bytes(dupIni1.begin(), dupIni1.end()), 0, {}},
                        {"UrGLDrv_Materials.ini", Bytes(dupIni2.begin(), dupIni2.end()), 0, {}}}));
    WriteFile(auditRoot / "02_late.upbr",
              BuildZip({{"Hero_N.tga", lateFlatTga, 0, {}}}));
    // Corrupt archive alongside a valid loose map: loose map must still load cleanly.
    WriteFile(auditRoot / "00_corrupt.zip", Bytes{0x50, 0x4B, 0x05, 0x06, 0xFF, 0xFF});
    WriteFile(auditRoot / "Pkg" / "LooseOk_N.tga", lateFlatTga);

    SidecarStore auditStore;
    auditStore.Configure(auditRoot, {});
    CHECK(auditStore.Active());
    std::unordered_map<std::uint64_t, Image> auditUp;
    const SidecarStore::UploadFn auditUpload = [&](std::uint64_t id, const SidecarTextureData& tex) {
        auditUp[id] = Image{tex.mips.at(0).width, tex.mips.at(0).height, tex.mips.at(0).bytes};
        return true;
    };
    const SidecarLookupResult& hero = auditStore.Resolve(30, "Pkg", "Hero", auditUpload);
    // Later pack's flat .tga beats earlier pack's Pkg/ .dds!
    CHECK(hero.normalId != 0 && Pixel(auditUp[hero.normalId], 0, 0, 77, 88, 99, 255));
    // Duplicate INI in 01_early.zip: ONLY the last entry was parsed (Metallic=0.9 was skipped!).
    CHECK(hero.ini.roughness && Near(*hero.ini.roughness, 0.75f));
    CHECK(!hero.ini.metallic.has_value());

    // 32-bit TGA with all-zero alpha is treated as opaque (diffuseHasAlpha=false, alpha=255).
    const SidecarLookupResult& zeroA = auditStore.Resolve(31, "Pkg", "ZeroA", auditUpload);
    CHECK(zeroA.diffuseId != 0 && !zeroA.diffuseHasAlpha);
    CHECK(Pixel(auditUp[zeroA.diffuseId], 0, 0, 12, 34, 56, 255));
    CHECK(Pixel(auditUp[zeroA.diffuseId], 1, 0, 78, 90, 12, 255));

    // Loose file still loads despite 00_corrupt.zip.
    const SidecarLookupResult& loose = auditStore.Resolve(32, "Pkg", "LooseOk", auditUpload);
    CHECK(loose.normalId != 0 && Pixel(auditUp[loose.normalId], 0, 0, 77, 88, 99, 255));

    // 6. Release-gate regressions:
    //    (a) Corrupt newer pack entry falls back to valid earlier pack entry.
    //    (b) Loose [Texture] INI overrides packed [Package.Texture] INI while keeping other keys.
    const fs::path prioRoot = dir / "PackFallbackAndIni";
    fs::create_directories(prioRoot);
    const Bytes validEarlyNormal = Tga(2, 1, 1, 24, 0, {44, 55, 66});
    const Bytes badTga = {0x00, 0x00, 0x02, 0x00};
    const std::string packPrecIni = "[Pkg.Wall]\nRoughness=0.2\nPOMScale=0.05\n";
    const std::string loosePrecIni =
        "[Wall]\nRoughness=0.85\n[Both]\nRoughness=0.3\n[Pkg.Both]\nRoughness=0.9\n";
    WriteFile(prioRoot / "01_valid.zip",
              BuildZip({{"Pkg/Fallback_N.tga", validEarlyNormal, 0, {}},
                        {"Pkg/CrcFail_N.tga", validEarlyNormal, 0, {}},
                        {"UrGLDrv_Materials.ini",
                         Bytes(packPrecIni.begin(), packPrecIni.end()), 0, {}}}));
    // Corrupt TGA payload in higher-priority pack + corrupt Deflate stream in another entry.
    Bytes badCrcZip = BuildZip({{"Pkg/Fallback_N.tga", badTga, 0, {}},
                                {"Pkg/CrcFail_N.tga", validEarlyNormal, 0, {}}});
    // Flip a byte inside the CrcFail_N.tga stored payload so CRC-32 verification fails.
    const std::string marker = "Pkg/CrcFail_N.tga";
    for (std::size_t i = 0; i + marker.size() + 1 < badCrcZip.size(); ++i) {
        if (std::memcmp(badCrcZip.data() + i, marker.data(), marker.size()) == 0) {
            badCrcZip[i + marker.size() + 1] ^= 0xFFu;
            break;
        }
    }
    WriteFile(prioRoot / "02_bad.upbr", badCrcZip);
    const fs::path prioLooseIni = prioRoot / "UrGLDrv_Materials.ini";
    WriteFile(prioLooseIni, Bytes(loosePrecIni.begin(), loosePrecIni.end()));

    SidecarStore prioStore;
    prioStore.Configure(prioRoot, {prioLooseIni});
    CHECK(prioStore.Active());
    std::unordered_map<std::uint64_t, Image> prioUp;
    const SidecarStore::UploadFn prioUpload = [&](std::uint64_t id, const SidecarTextureData& tex) {
        prioUp[id] = Image{tex.mips.at(0).width, tex.mips.at(0).height, tex.mips.at(0).bytes};
        return true;
    };
    const SidecarLookupResult& fb = prioStore.Resolve(40, "Pkg", "Fallback", prioUpload);
    CHECK(fb.normalId != 0 && Pixel(prioUp[fb.normalId], 0, 0, 44, 55, 66, 255));
    const SidecarLookupResult& crcFb = prioStore.Resolve(41, "Pkg", "CrcFail", prioUpload);
    CHECK(crcFb.normalId != 0 && Pixel(prioUp[crcFb.normalId], 0, 0, 44, 55, 66, 255));
    const SidecarLookupResult& wallIni = prioStore.Resolve(42, "Pkg", "Wall", prioUpload);
    CHECK(wallIni.ini.roughness && Near(*wallIni.ini.roughness, 0.85f));
    CHECK(wallIni.ini.pomScale && Near(*wallIni.ini.pomScale, 0.05f));
    const SidecarLookupResult& bothIni = prioStore.Resolve(43, "Pkg", "Both", prioUpload);
    CHECK(bothIni.ini.roughness && Near(*bothIni.ini.roughness, 0.9f));
}

void WriteBits128(std::uint8_t blk[16], int bitPos, int count, std::uint32_t val) {
    for (int i = 0; i < count; ++i) {
        const int p = bitPos + i;
        if ((val >> i) & 1u) blk[p >> 3] |= static_cast<std::uint8_t>(1u << (p & 7));
        else blk[p >> 3] &= static_cast<std::uint8_t>(~(1u << (p & 7)));
    }
}

Bytes Bc4SolidBlock(std::uint8_t v) { return Bytes{v, v, 0, 0, 0, 0, 0, 0}; }

Bytes Bc5SolidBlock(std::uint8_t x, std::uint8_t y) {
    return Bytes{x, x, 0, 0, 0, 0, 0, 0, y, y, 0, 0, 0, 0, 0, 0};
}

Bytes Bc7Mode6SolidBlock(std::uint8_t r, std::uint8_t g, std::uint8_t b, std::uint8_t a) {
    std::uint8_t blk[16]{};
    WriteBits128(blk, 0, 7, 0x40u); // mode 6
    WriteBits128(blk, 7, 7, r >> 1);
    WriteBits128(blk, 14, 7, r >> 1);
    WriteBits128(blk, 21, 7, g >> 1);
    WriteBits128(blk, 28, 7, g >> 1);
    WriteBits128(blk, 35, 7, b >> 1);
    WriteBits128(blk, 42, 7, b >> 1);
    WriteBits128(blk, 49, 7, a >> 1);
    WriteBits128(blk, 56, 7, a >> 1);
    WriteBits128(blk, 63, 1, a & 1u);
    WriteBits128(blk, 64, 1, a & 1u);
    return Bytes(blk, blk + 16);
}

std::uint32_t Le32_test(const Bytes& b, std::size_t at) {
    return static_cast<std::uint32_t>(b[at]) | (static_cast<std::uint32_t>(b[at + 1]) << 8) |
           (static_cast<std::uint32_t>(b[at + 2]) << 16) |
           (static_cast<std::uint32_t>(b[at + 3]) << 24);
}

Bytes DdsFourCC(int w, int h, const char* cc, std::uint32_t mipCount, const Bytes& payload) {
    Bytes out = DdsHeader(w, h);
    if (mipCount > 1) {
        Put32(out, 8, Le32_test(out, 8) | 0x20000u);
        Put32(out, 28, mipCount);
    }
    Put32(out, 80, 0x4u);
    std::memcpy(out.data() + 84, cc, 4);
    out.insert(out.end(), payload.begin(), payload.end());
    return out;
}

Bytes DdsDx10(int w, int h, std::uint32_t dxgi, std::uint32_t mipCount, const Bytes& payload,
              std::uint32_t dim = 3u, std::uint32_t misc = 0u, std::uint32_t arraySize = 1u) {
    Bytes out = DdsHeader(w, h);
    if (mipCount > 1) {
        Put32(out, 8, Le32_test(out, 8) | 0x20000u);
        Put32(out, 28, mipCount);
    }
    Put32(out, 80, 0x4u);
    std::memcpy(out.data() + 84, "DX10", 4);
    const std::size_t dx10At = out.size();
    out.resize(dx10At + 20, 0);
    Put32(out, dx10At + 0, dxgi);
    Put32(out, dx10At + 4, dim);
    Put32(out, dx10At + 8, misc);
    Put32(out, dx10At + 12, arraySize);
    out.insert(out.end(), payload.begin(), payload.end());
    return out;
}

void TestRawLayouts() {
    Image img;
    for (unsigned fmt : {28u, 29u, 87u, 91u}) {
        const bool rgba = fmt == 28 || fmt == 29;
        Bytes pixels = DdsDx10(4, 4, fmt, 1, Bytes(64, 0));
        Put32(pixels, pixels.size() - 4, 0x281e140au);
        CHECK(DecodeDDS(pixels.data(), pixels.size(), img) &&
              Pixel(img, 3, 3, rgba ? 30 : 10, 20, rgba ? 10 : 30, 40));
        CHECK(!DecodeDDS(pixels.data(), pixels.size() - 1, img));
    }
    Bytes gray = DdsDx10(1, 2, 61, 1, {17, 0, 0, 0, 83});
    Put32(gray, 8, 8);
    Put32(gray, 20, 4);
    CHECK(DecodeDDS(gray.data(), gray.size(), img) && Pixel(img, 0, 1, 83, 83, 83, 255));
    CHECK(!DecodeDDS(gray.data(), 147, img));
    for (int at : {132, 136, 140}) {
        Bytes bad = gray;
        Put32(bad, at, 4);
        CHECK(!DecodeDDS(bad.data(), bad.size(), img));
    }

    const Bytes la = Tga(3, 2, 1, 16, 0x28, {30, 70, 90, 120});
    CHECK(DecodeTGA(la.data(), la.size(), img) && Pixel(img, 0, 0, 30, 30, 30, 70) &&
          Pixel(img, 1, 0, 90, 90, 90, 120));
    CHECK(!DecodeTGA(la.data(), la.size() - 1, img));
    const Bytes rle = Tga(11, 2, 1, 16, 8, {0x81, 44, 99});
    CHECK(DecodeTGA(rle.data(), rle.size(), img) && Pixel(img, 1, 0, 44, 44, 44, 99));
    CHECK(!DecodeTGA(rle.data(), rle.size() - 1, img));
}

void TestCompressedMipLimit() {
    SidecarTextureData parsed;
    const Bytes single = DdsFourCC(4096, 1, "ATI1", 1, Bytes(8192, 17));
    CHECK(!ParseCompressedDDS(single.data(), single.size(), parsed, 2048));
    CHECK(parsed.mips.empty());
    Bytes payload(8192 + 4096, 17);
    payload[8192] = 42;
    const Bytes chain = DdsFourCC(1, 4096, "ATI1", 2, payload);
    CHECK(!ParseCompressedDDS(chain.data(), chain.size() - 1, parsed, 2048));
    CHECK(!ParseCompressedDDS(chain.data(), chain.size(), parsed, 1024));
    CHECK(ParseCompressedDDS(chain.data(), chain.size(), parsed, 2048) &&
          parsed.mips.size() == 1 && parsed.mips[0].height == 2048 &&
          parsed.mips[0].width == 1 && parsed.mips[0].bytes.front() == 42);

    // BC7 cannot be shrunk on the CPU: the smallest mip in the file is used, not dropped.
    const Bytes bc7 = DdsDx10(4096, 1, 98, 2, Bytes(16384 + 8192, 0x40));
    CHECK(ParseCompressedDDS(bc7.data(), bc7.size(), parsed, 1024) && parsed.mips.size() == 1 &&
          parsed.mips[0].width == 2048);
    CHECK(ParseCompressedDDS(bc7.data(), bc7.size() - 1, parsed, 1024) &&
          parsed.mips.size() == 1 && parsed.mips[0].width == 4096);
}

void TestCompressedAndPackedOrm(const fs::path& dir) {
    // 1. ParseCompressedDDS: legacy FourCC + DX10 + full mip chains + rejection cases.
    {
        Bytes bc5Mips;
        // 8x8 (4 blocks) + 4x4 (1) + 2x2 (1) + 1x1 (1) = 7 blocks
        for (int i = 0; i < 7; ++i) {
            const Bytes blk = Bc5SolidBlock(128, 128);
            bc5Mips.insert(bc5Mips.end(), blk.begin(), blk.end());
        }
        const Bytes ati2 = DdsFourCC(8, 8, "ATI2", 4, bc5Mips);
        SidecarTextureData parsed;
        CHECK(ParseCompressedDDS(ati2.data(), ati2.size(), parsed));
        CHECK(parsed.format == SidecarPixelFormat::BC5 && parsed.mips.size() == 4);
        CHECK(parsed.mips[0].width == 8 && parsed.mips[3].width == 1);
        CHECK(!parsed.hasAlpha && !parsed.allZeroAlpha);

        // Truncated mip 0 fails; truncated mip 2 stops cleanly at 2 mips.
        CHECK(!ParseCompressedDDS(ati2.data(), 128 + 32, parsed));
        const std::size_t twoMipsSize = 128 + 5 * 16;
        CHECK(ParseCompressedDDS(ati2.data(), twoMipsSize + 4, parsed));
        CHECK(parsed.mips.size() == 2);

        // DX10 BC4, BC5, BC7 (UNORM + SRGB), and invalid resourceDimension/cubemap/arraySize.
        const Bytes bc4Dx10 = DdsDx10(4, 4, 80u, 1, Bc4SolidBlock(200));
        CHECK(ParseCompressedDDS(bc4Dx10.data(), bc4Dx10.size(), parsed) &&
              parsed.format == SidecarPixelFormat::BC4);
        const Bytes bc7Srgb = DdsDx10(4, 4, 99u, 1, Bc7Mode6SolidBlock(200, 150, 100, 255));
        CHECK(ParseCompressedDDS(bc7Srgb.data(), bc7Srgb.size(), parsed) &&
              parsed.format == SidecarPixelFormat::BC7 && !parsed.hasAlpha && !parsed.allZeroAlpha);

        const Bytes badDim = DdsDx10(4, 4, 98u, 1, Bc7Mode6SolidBlock(1, 2, 3, 255), 4u, 0u, 1u);
        const Bytes badCube = DdsDx10(4, 4, 98u, 1, Bc7Mode6SolidBlock(1, 2, 3, 255), 3u, 4u, 1u);
        const Bytes badArr = DdsDx10(4, 4, 98u, 1, Bc7Mode6SolidBlock(1, 2, 3, 255), 3u, 0u, 2u);
        CHECK(!ParseCompressedDDS(badDim.data(), badDim.size(), parsed));
        CHECK(!ParseCompressedDDS(badCube.data(), badCube.size(), parsed));
        CHECK(!ParseCompressedDDS(badArr.data(), badArr.size(), parsed));

        // Reserved BC7 mode 0x00 is rejected.
        const Bytes badBc7 = DdsDx10(4, 4, 98u, 1, Bytes(16, 0));
        CHECK(!ParseCompressedDDS(badBc7.data(), badBc7.size(), parsed));
    }

    // 2. Exact BC7 alpha detection across modes 0..7 and rotation bits.
    {
        SidecarTextureData parsed;
        // Modes 0..3: always opaque.
        for (int mode = 0; mode <= 3; ++mode) {
            Bytes blk(16, 0);
            blk[0] = static_cast<std::uint8_t>(1u << mode);
            const Bytes dds = DdsDx10(4, 4, 98u, 1, blk);
            CHECK(ParseCompressedDDS(dds.data(), dds.size(), parsed) && !parsed.hasAlpha);
        }
        // Mode 4 rot=0 opaque vs alpha, rot=1 opaque vs alpha.
        {
            std::uint8_t b[16]{};
            WriteBits128(b, 0, 5, 0x10u);
            WriteBits128(b, 38, 6, 63u);
            WriteBits128(b, 44, 6, 63u);
            Bytes dds = DdsDx10(4, 4, 98u, 1, Bytes(b, b + 16));
            CHECK(ParseCompressedDDS(dds.data(), dds.size(), parsed) && !parsed.hasAlpha);
            // Unused A1=10 with all selectors=0 still decodes to 255 (opaque); selecting A1 triggers alpha.
            WriteBits128(b, 44, 6, 10u);
            dds = DdsDx10(4, 4, 98u, 1, Bytes(b, b + 16));
            CHECK(ParseCompressedDDS(dds.data(), dds.size(), parsed) && !parsed.hasAlpha);
            WriteBits128(b, 83, 3, 7u); // texel 1 uses 3-bit alpha index 7 -> A1=10
            dds = DdsDx10(4, 4, 98u, 1, Bytes(b, b + 16));
            CHECK(ParseCompressedDDS(dds.data(), dds.size(), parsed) && parsed.hasAlpha &&
                  !parsed.allZeroAlpha);

            std::memset(b, 0, 16);
            WriteBits128(b, 0, 5, 0x10u);
            WriteBits128(b, 5, 2, 1u); // swap R with A
            WriteBits128(b, 8, 5, 31u);
            WriteBits128(b, 13, 5, 31u);
            dds = DdsDx10(4, 4, 98u, 1, Bytes(b, b + 16));
            CHECK(ParseCompressedDDS(dds.data(), dds.size(), parsed) && !parsed.hasAlpha);
            WriteBits128(b, 13, 5, 5u);
            WriteBits128(b, 51, 2, 3u); // texel 1 uses 2-bit color index 3 -> R1=5 (swapped to A)
            dds = DdsDx10(4, 4, 98u, 1, Bytes(b, b + 16));
            CHECK(ParseCompressedDDS(dds.data(), dds.size(), parsed) && parsed.hasAlpha);
        }
        // Mode 5 rot=0 and rot=2 opaque vs alpha.
        {
            std::uint8_t b[16]{};
            WriteBits128(b, 0, 6, 0x20u);
            WriteBits128(b, 50, 8, 255u);
            WriteBits128(b, 58, 8, 255u);
            Bytes dds = DdsDx10(4, 4, 98u, 1, Bytes(b, b + 16));
            CHECK(ParseCompressedDDS(dds.data(), dds.size(), parsed) && !parsed.hasAlpha);
            WriteBits128(b, 58, 8, 120u);
            WriteBits128(b, 98, 2, 3u); // texel 1 alpha index 3 -> A1=120
            dds = DdsDx10(4, 4, 98u, 1, Bytes(b, b + 16));
            CHECK(ParseCompressedDDS(dds.data(), dds.size(), parsed) && parsed.hasAlpha);

            std::memset(b, 0, 16);
            WriteBits128(b, 0, 6, 0x20u);
            WriteBits128(b, 6, 2, 2u); // swap G with A
            WriteBits128(b, 22, 7, 127u);
            WriteBits128(b, 29, 7, 127u);
            dds = DdsDx10(4, 4, 98u, 1, Bytes(b, b + 16));
            CHECK(ParseCompressedDDS(dds.data(), dds.size(), parsed) && !parsed.hasAlpha);
            WriteBits128(b, 29, 7, 40u);
            WriteBits128(b, 67, 2, 3u); // texel 1 color index 3 -> G1=40 (swapped to A)
            dds = DdsDx10(4, 4, 98u, 1, Bytes(b, b + 16));
            CHECK(ParseCompressedDDS(dds.data(), dds.size(), parsed) && parsed.hasAlpha);
        }
        // Mode 6 opaque, semi-transparent, all-zero alpha.
        {
            const Bytes dOpaque = DdsDx10(4, 4, 98u, 1, Bc7Mode6SolidBlock(100, 120, 140, 255));
            const Bytes dSemi = DdsDx10(4, 4, 98u, 1, Bc7Mode6SolidBlock(100, 120, 140, 128));
            const Bytes dZero = DdsDx10(4, 4, 98u, 1, Bc7Mode6SolidBlock(100, 120, 140, 0));
            CHECK(ParseCompressedDDS(dOpaque.data(), dOpaque.size(), parsed) && !parsed.hasAlpha &&
                  !parsed.allZeroAlpha);
            CHECK(ParseCompressedDDS(dSemi.data(), dSemi.size(), parsed) && parsed.hasAlpha &&
                  !parsed.allZeroAlpha);
            CHECK(ParseCompressedDDS(dZero.data(), dZero.size(), parsed) && parsed.hasAlpha &&
                  parsed.allZeroAlpha);
        }
        // Mode 7 opaque vs alpha.
        {
            std::uint8_t b[16]{};
            WriteBits128(b, 0, 8, 0x80u);
            for (int s = 0; s < 4; ++s) {
                WriteBits128(b, 74 + s * 5, 5, 31u);
                WriteBits128(b, 94 + s, 1, 1u);
            }
            Bytes dds = DdsDx10(4, 4, 98u, 1, Bytes(b, b + 16));
            CHECK(ParseCompressedDDS(dds.data(), dds.size(), parsed) && !parsed.hasAlpha);
            WriteBits128(b, 74 + 10, 5, 12u);
            dds = DdsDx10(4, 4, 98u, 1, Bytes(b, b + 16));
            CHECK(ParseCompressedDDS(dds.data(), dds.size(), parsed) && parsed.hasAlpha);
        }
    }

    // 3. CPU DecodeDDS for BC4 & BC5 (legacy + DX10).
    {
        Image img;
        const Bytes bc4 = DdsFourCC(4, 4, "ATI1", 1, Bc4SolidBlock(180));
        CHECK(DecodeDDS(bc4.data(), bc4.size(), img) && Pixel(img, 0, 0, 180, 180, 180, 255));
        const Bytes bc5 = DdsDx10(4, 4, 83u, 1, Bc5SolidBlock(128, 128));
        CHECK(DecodeDDS(bc5.data(), bc5.size(), img));
        // Flat normal (128, 128) -> Z ~= 255
        CHECK(img.bgra[2] == 128 && img.bgra[1] == 128 && img.bgra[0] >= 254 &&
              img.bgra[3] == 255);
    }

    // 4. SidecarStore: direct GPU BC5/BC7 upload, _ORM / _ORMH precedence, _E rules, S3TC fallback.
    const fs::path root = dir / "CompressedPBR";
    fs::create_directories(root / "Pkg");

    const Bytes bc7DiffOpaque = DdsDx10(4, 4, 98u, 1, Bc7Mode6SolidBlock(200, 100, 50, 255));
    const Bytes bc7DiffAlpha = DdsDx10(4, 4, 98u, 1, Bc7Mode6SolidBlock(200, 100, 50, 128));
    const Bytes bc7DiffZeroA = DdsDx10(4, 4, 98u, 1, Bc7Mode6SolidBlock(200, 100, 50, 0));
    const Bytes bc5Norm = DdsDx10(4, 4, 83u, 1, Bc5SolidBlock(128, 128));
    const Bytes bc4BadNorm = DdsDx10(4, 4, 80u, 1, Bc4SolidBlock(128));
    const Bytes bc7OrmOpaque = DdsDx10(4, 4, 98u, 1, Bc7Mode6SolidBlock(220, 100, 240, 255));
    const Bytes bc7OrmAlpha = DdsDx10(4, 4, 98u, 1, Bc7Mode6SolidBlock(220, 100, 240, 96));
    const Bytes bc7EmissAlpha = DdsDx10(4, 4, 98u, 1, Bc7Mode6SolidBlock(255, 180, 20, 200));
    const Bytes bc7EmissOpaque = DdsDx10(4, 4, 98u, 1, Bc7Mode6SolidBlock(255, 180, 20, 255));
    // Opaque DXT1 block: red (0xF800) > blue (0x001F), all indices 0.
    const Bytes dxt1Opaque = DdsFourCC(4, 4, "DXT1", 1, Bytes{0x00, 0xF8, 0x1F, 0x00, 0, 0, 0, 0});
    // DXT5 block with all-zero alpha: a0=0, a1=0, all indices=0.
    const Bytes dxt5ZeroA =
        DdsFourCC(4, 4, "DXT5", 1, Bytes{0, 0, 0, 0, 0, 0, 0, 0, 0x00, 0xF8, 0x1F, 0x00, 0, 0, 0, 0});

    // Pack 01: valid compressed PBR set + fallback ORM.
    WriteFile(root / "01_base.upbr",
              BuildZip({{"Pkg/Armor_D.dds", bc7DiffOpaque, 8, {}},
                        {"Pkg/Armor_N.dds", bc5Norm, 8, {}},
                        {"Pkg/Armor_ORM.dds", bc7OrmOpaque, 8, {}},
                        {"Pkg/Armor_E.dds", bc7EmissAlpha, 8, {}},
                        {"Pkg/Wall_ORMH.dds", bc7OrmAlpha, 8, {}},
                        {"Pkg/Wall_D.dds", bc7DiffAlpha, 8, {}},
                        {"Pkg/OpaqueE_E.dds", bc7EmissOpaque, 8, {}},
                        {"Pkg/DxtE_E.dds", dxt1Opaque, 8, {}},
                        {"Pkg/ZeroDxt5_D.dds", dxt5ZeroA, 8, {}},
                        {"Pkg/ZeroBc7_D.dds", bc7DiffZeroA, 8, {}},
                        {"Pkg/BadFmt_N.dds", bc4BadNorm, 8, {}},
                        {"Pkg/BadFmt_D.dds", bc5Norm, 8, {}},
                        {"Pkg/FbOrm_ORM.dds", bc7OrmOpaque, 8, {}},
                        {"Pkg/LooseOverride_ORM.dds", bc7OrmOpaque, 8, {}}}));
    // Pack 02: corrupt FbOrm_ORM.dds must fall back to pack 01's valid BC7 ORM!
    WriteFile(root / "02_corrupt.upbr",
              BuildZip({{"Pkg/FbOrm_ORM.dds", Bytes{0x44, 0x44, 0x53, 0x20, 0x00}, 0, {}}}));
    // Loose _R overrides pack _ORM for LooseOverride; loose opaque _ORM.tga + BC4 _H merges height!
    WriteFile(root / "Pkg" / "LooseOverride_R.dds", DdsFourCC(4, 4, "ATI1", 1, Bc4SolidBlock(90)));
    WriteFile(root / "Pkg" / "MergeH_ORM.tga", Tga(2, 2, 2, 24, 0x20,
                                                   {20, 100, 210, 20, 100, 210,
                                                    20, 100, 210, 20, 100, 210}));
    WriteFile(root / "Pkg" / "MergeH_H.dds", DdsFourCC(4, 4, "ATI1", 1, Bc4SolidBlock(77)));

    SidecarStore store;
    store.Configure(root, {});
    std::unordered_map<std::uint64_t, SidecarTextureData> ups;
    const SidecarStore::UploadFn upFn = [&](std::uint64_t id, const SidecarTextureData& tex) {
        ups[id] = tex;
        return true;
    };

    // Armor: BC7 opaque _D, BC5 _N, BC7 opaque _ORM (no height), BC7 alpha _E — all direct GPU!
    const SidecarLookupResult& armor = store.Resolve(100, "Pkg", "Armor", upFn);
    CHECK(armor.diffuseId && !armor.diffuseHasAlpha &&
          ups[armor.diffuseId].format == SidecarPixelFormat::BC7);
    CHECK(armor.normalId && ups[armor.normalId].format == SidecarPixelFormat::BC5);
    CHECK(armor.ormId && ups[armor.ormId].format == SidecarPixelFormat::BC7);
    CHECK(armor.ormChannels == (kOrmHasAo | kOrmHasRoughness | kOrmHasMetallic));
    CHECK(armor.emissiveId && ups[armor.emissiveId].format == SidecarPixelFormat::BC7);

    // Wall: BC7 alpha _D + BC7 _ORMH (includes height).
    const SidecarLookupResult& wall = store.Resolve(101, "Pkg", "Wall", upFn);
    CHECK(wall.diffuseId && wall.diffuseHasAlpha &&
          ups[wall.diffuseId].format == SidecarPixelFormat::BC7);
    CHECK(wall.ormId && ups[wall.ormId].format == SidecarPixelFormat::BC7);
    CHECK(wall.ormChannels == (kOrmHasAo | kOrmHasRoughness | kOrmHasMetallic | kOrmHasHeight));

    // Opaque BC7 _E skipped cleanly; opaque DXT1 _E falls back to BGRA8 with synthesized alpha.
    CHECK(store.Resolve(102, "Pkg", "OpaqueE", upFn).emissiveId == 0);
    const SidecarLookupResult& dxtE = store.Resolve(103, "Pkg", "DxtE", upFn);
    CHECK(dxtE.emissiveId && ups[dxtE.emissiveId].format == SidecarPixelFormat::BGRA8);
    CHECK(ups[dxtE.emissiveId].mips[0].bytes[3] == 255); // max(R=255,G=0,B=0)

    // All-zero alpha DXT5 _D falls back to BGRA8 alpha=255; all-zero BC7 _D sets hasAlpha=false.
    const SidecarLookupResult& z5 = store.Resolve(104, "Pkg", "ZeroDxt5", upFn);
    CHECK(z5.diffuseId && !z5.diffuseHasAlpha &&
          ups[z5.diffuseId].format == SidecarPixelFormat::BGRA8);
    CHECK(ups[z5.diffuseId].mips[0].bytes[3] == 255);
    const SidecarLookupResult& z7 = store.Resolve(105, "Pkg", "ZeroBc7", upFn);
    CHECK(z7.diffuseId && !z7.diffuseHasAlpha &&
          ups[z7.diffuseId].format == SidecarPixelFormat::BC7);

    // Disallowed formats (BC4 as _N, BC5 as _D) are rejected.
    const SidecarLookupResult& badFmt = store.Resolve(106, "Pkg", "BadFmt", upFn);
    CHECK(!badFmt.normalId && !badFmt.diffuseId);

    // Corrupt higher-priority pack _ORM falls back to lower-priority pack's BC7 _ORM.
    const SidecarLookupResult& fbOrm = store.Resolve(107, "Pkg", "FbOrm", upFn);
    CHECK(fbOrm.ormId && ups[fbOrm.ormId].format == SidecarPixelFormat::BC7);

    // Loose BC4 _R beats packed _ORM; MergeH merges loose opaque _ORM.tga + BC4 _H.dds.
    const SidecarLookupResult& looseR = store.Resolve(108, "Pkg", "LooseOverride", upFn);
    CHECK(looseR.ormId && looseR.ormChannels == kOrmHasRoughness &&
          ups[looseR.ormId].format == SidecarPixelFormat::BGRA8);
    CHECK(ups[looseR.ormId].mips[0].bytes[1] == 90);
    const SidecarLookupResult& mergeH = store.Resolve(109, "Pkg", "MergeH", upFn);
    CHECK(mergeH.ormId &&
          mergeH.ormChannels == (kOrmHasAo | kOrmHasRoughness | kOrmHasMetallic | kOrmHasHeight));
    CHECK(ups[mergeH.ormId].mips[0].bytes[3] == 77);

    // SetS3tcUploadEnabled(false): multi-mip DXT1 _D falls back to BGRA8 while BC5/BC7 stay
    // compressed; single-mip DXT1 _D always synthesizes mips via BGRA8 even with S3TC enabled.
    Bytes dxt1MultiPayload;
    for (int i = 0; i < 3; ++i) {
        dxt1MultiPayload.insert(dxt1MultiPayload.end(),
                                {0x00, 0xF8, 0x1F, 0x00, 0, 0, 0, 0});
    }
    const Bytes dxt1Multi = DdsFourCC(4, 4, "DXT1", 3, dxt1MultiPayload);
    WriteFile(root / "Pkg" / "S3tcSingle_D.dds", dxt1Opaque);
    WriteFile(root / "Pkg" / "S3tcMulti_D.dds", dxt1Multi);
    Bytes opaqueRed;
    for (int i = 0; i < 3; ++i) {
        opaqueRed.insert(opaqueRed.end(), {255, 255, 255, 255, 255, 255, 255, 255,
                                           0, 0xf8, 0, 0, 0, 0, 0, 0});
    }
    WriteFile(root / "Pkg" / "Dxt3_D.dds", DdsFourCC(4, 4, "DXT3", 3, opaqueRed));
    WriteFile(root / "Pkg" / "Dxt5_D.dds", DdsDx10(4, 4, 77, 3, opaqueRed));
    store.Clear();
    store.SetS3tcUploadEnabled(true);
    const SidecarLookupResult& singleDxt = store.Resolve(110, "Pkg", "S3tcSingle", upFn);
    CHECK(singleDxt.diffuseId && ups[singleDxt.diffuseId].format == SidecarPixelFormat::BGRA8 &&
          ups[singleDxt.diffuseId].mips.size() == 3);
    const SidecarLookupResult& multiDxt = store.Resolve(111, "Pkg", "S3tcMulti", upFn);
    CHECK(multiDxt.diffuseId && ups[multiDxt.diffuseId].format == SidecarPixelFormat::DXT1 &&
          ups[multiDxt.diffuseId].mips.size() == 3);

    store.Clear();
    store.SetS3tcUploadEnabled(false);
    const SidecarLookupResult& noS3tc = store.Resolve(112, "Pkg", "S3tcMulti", upFn);
    CHECK(noS3tc.diffuseId && ups[noS3tc.diffuseId].format == SidecarPixelFormat::BGRA8);
    for (const auto id : {noS3tc.diffuseId, store.Resolve(114, "Pkg", "Dxt3", upFn).diffuseId,
                          store.Resolve(115, "Pkg", "Dxt5", upFn).diffuseId}) {
        const auto& decoded = ups[id];
        CHECK(id && decoded.format == SidecarPixelFormat::BGRA8 && decoded.mips.size() == 3 &&
              decoded.mips.back().bytes == Bytes({0, 0, 255, 255}));
    }
    const SidecarLookupResult& keepBc = store.Resolve(113, "Pkg", "Armor", upFn);
    CHECK(keepBc.normalId && ups[keepBc.normalId].format == SidecarPixelFormat::BC5);
    CHECK(keepBc.diffuseId && ups[keepBc.diffuseId].format == SidecarPixelFormat::BC7);

    // 5. Cross-family audit regressions:
    //    (a) All-zero-alpha BC7 _E is skipped; DXT5 _E always computes alpha=max(R,G,B).
    //    (b) All-zero-alpha BC7 _ORM does NOT enable kOrmHasHeight.
    //    (c) Loose _H + pack BC7 _ORM keeps the BC7 _ORM (never downgrades to older pack TGA).
    //    (d) Broken loose _R falls back to pack _ORM.
    //    (e) Corrupt pack-3 _ORM yields to pack-2 _R instead of falling back to pack-1 _ORM.
    const fs::path regRoot = dir / "AuditReg";
    fs::create_directories(regRoot / "Pkg");
    const Bytes oldTgaOrm = Tga(2, 2, 2, 24, 0x20, {10, 20, 30, 10, 20, 30, 10, 20, 30, 10, 20, 30});
    const Bytes bc7OrmZeroA = DdsDx10(4, 4, 98u, 1, Bc7Mode6SolidBlock(220, 100, 240, 0));
    const Bytes bc7EmissZeroA = DdsDx10(4, 4, 98u, 1, Bc7Mode6SolidBlock(255, 180, 20, 0));
    WriteFile(regRoot / "01_old.upbr",
              BuildZip({{"Pkg/KeepBc7_ORM.tga", oldTgaOrm, 0, {}},
                        {"Pkg/RankGap_ORM.dds", bc7OrmOpaque, 0, {}},
                        {"Pkg/ZeroOrm_ORM.dds", bc7OrmZeroA, 0, {}},
                        {"Pkg/ZeroE_E.dds", bc7EmissZeroA, 0, {}},
                        {"Pkg/Dxt5E_E.dds", dxt5ZeroA, 0, {}},
                        {"Pkg/BrokenR_ORM.dds", bc7OrmOpaque, 0, {}}}));
    WriteFile(regRoot / "02_mid.upbr",
              BuildZip({{"Pkg/KeepBc7_ORM.dds", bc7OrmOpaque, 0, {}},
                        {"Pkg/RankGap_R.dds", DdsFourCC(4, 4, "ATI1", 1, Bc4SolidBlock(66)), 0, {}}}));
    WriteFile(regRoot / "03_bad.upbr",
              BuildZip({{"Pkg/RankGap_ORM.dds", Bytes{0x44, 0x44, 0x53, 0x20}, 0, {}}}));
    WriteFile(regRoot / "Pkg" / "KeepBc7_H.dds", DdsFourCC(4, 4, "ATI1", 1, Bc4SolidBlock(99)));
    WriteFile(regRoot / "Pkg" / "BrokenR_R.dds", Bytes{0x00, 0x01, 0x02});

    SidecarStore regStore;
    regStore.Configure(regRoot, {});
    std::unordered_map<std::uint64_t, SidecarTextureData> regUps;
    const SidecarStore::UploadFn regUpFn = [&](std::uint64_t id, const SidecarTextureData& tex) {
        regUps[id] = tex;
        return true;
    };
    const SidecarLookupResult& zeroE = regStore.Resolve(200, "Pkg", "ZeroE", regUpFn);
    CHECK(zeroE.emissiveId == 0);
    const SidecarLookupResult& dxt5E = regStore.Resolve(201, "Pkg", "Dxt5E", regUpFn);
    CHECK(dxt5E.emissiveId && regUps[dxt5E.emissiveId].format == SidecarPixelFormat::BGRA8 &&
          regUps[dxt5E.emissiveId].mips[0].bytes[3] == 255);
    const SidecarLookupResult& zeroOrm = regStore.Resolve(202, "Pkg", "ZeroOrm", regUpFn);
    CHECK(zeroOrm.ormId && zeroOrm.ormChannels == (kOrmHasAo | kOrmHasRoughness | kOrmHasMetallic));
    const SidecarLookupResult& keepBc7 = regStore.Resolve(203, "Pkg", "KeepBc7", regUpFn);
    CHECK(keepBc7.ormId && regUps[keepBc7.ormId].format == SidecarPixelFormat::BC7);
    const SidecarLookupResult& brokenR = regStore.Resolve(204, "Pkg", "BrokenR", regUpFn);
    CHECK(brokenR.ormId && regUps[brokenR.ormId].format == SidecarPixelFormat::BC7);
    const SidecarLookupResult& rankGap = regStore.Resolve(205, "Pkg", "RankGap", regUpFn);
    CHECK(rankGap.ormId && rankGap.ormChannels == kOrmHasRoughness &&
          regUps[rankGap.ormId].format == SidecarPixelFormat::BGRA8 &&
          regUps[rankGap.ormId].mips[0].bytes[1] == 66);

    // 6. Codex audit regressions:
    //    (a) BC7 mode 6 with A0=0, A1=255 and all selectors = 0 is detected as allZeroAlpha!
    //    (b) Corrupt rank-3 _ORMH does NOT fall back to rank-1 _ORMH over valid rank-2 _ORM.
    //    (c) Corrupt loose _H does NOT merge an older pack's _H into a newer _ORM.
    //    (d) Broken loose _R + older pack _A yields to newer pack _ORM.
    //    (e) The packed map still wins when both valid maps have the same rank.
    {
        std::uint8_t blk[16]{};
        WriteBits128(blk, 0, 7, 0x40u); // mode 6
        WriteBits128(blk, 49, 7, 0u);   // A0 = 0
        WriteBits128(blk, 56, 7, 127u); // A1 = 255 (unused because all selectors = 0)
        WriteBits128(blk, 63, 1, 0u);
        WriteBits128(blk, 64, 1, 1u);
        const Bytes unusedEpDds = DdsDx10(4, 4, 98u, 1, Bytes(blk, blk + 16));
        SidecarTextureData parsed;
        CHECK(ParseCompressedDDS(unusedEpDds.data(), unusedEpDds.size(), parsed));
        CHECK(parsed.hasAlpha && parsed.allZeroAlpha);

        // Flip texel 1 selector to 15 (A1=255) -> no longer allZeroAlpha!
        WriteBits128(blk, 68, 4, 15u);
        const Bytes usedEpDds = DdsDx10(4, 4, 98u, 1, Bytes(blk, blk + 16));
        CHECK(ParseCompressedDDS(usedEpDds.data(), usedEpDds.size(), parsed));
        CHECK(parsed.hasAlpha && !parsed.allZeroAlpha);
    }

    const fs::path cxRoot = dir / "CodexReg";
    fs::create_directories(cxRoot / "Pkg");
    const Bytes oldH = DdsFourCC(4, 4, "ATI1", 1, Bc4SolidBlock(55));
    const Bytes oldA = DdsFourCC(4, 4, "ATI1", 1, Bc4SolidBlock(44));
    const Bytes midOrmTga = Tga(2, 2, 2, 24, 0x20, {11, 22, 33, 11, 22, 33, 11, 22, 33, 11, 22, 33});
    WriteFile(cxRoot / "01_old.upbr",
              BuildZip({{"Pkg/OrmhInv_ORMH.dds", bc7OrmAlpha, 0, {}},
                        {"Pkg/StaleH_H.dds", oldH, 0, {}},
                        {"Pkg/OldSplit_A.dds", oldA, 0, {}}}));
    WriteFile(cxRoot / "02_mid.upbr",
              BuildZip({{"Pkg/OrmhInv_ORM.dds", bc7OrmOpaque, 0, {}},
                        {"Pkg/StaleH_ORM.tga", midOrmTga, 0, {}},
                        {"Pkg/OldSplit_ORM.dds", bc7OrmOpaque, 0, {}},
                        {"Pkg/Tie_ORM.dds", bc7OrmOpaque, 0, {}},
                        {"Pkg/Tie_A.dds", oldA, 0, {}}}));
    WriteFile(cxRoot / "03_bad.upbr",
              BuildZip({{"Pkg/OrmhInv_ORMH.dds", Bytes{0x44, 0x44, 0x53, 0x20}, 0, {}}}));
    WriteFile(cxRoot / "Pkg" / "StaleH_H.dds", Bytes{0x44, 0x44, 0x53, 0x20});
    WriteFile(cxRoot / "Pkg" / "OldSplit_R.dds", Bytes{0x44, 0x44, 0x53, 0x20});
    WriteFile(cxRoot / "Pkg" / "Tie_R.dds", Bytes{0x44, 0x44, 0x53, 0x20});

    SidecarStore cxStore;
    cxStore.Configure(cxRoot, {});
    std::unordered_map<std::uint64_t, SidecarTextureData> cxUps;
    const SidecarStore::UploadFn cxUpFn = [&](std::uint64_t id, const SidecarTextureData& tex) {
        cxUps[id] = tex;
        return true;
    };
    // Rank-2 valid _ORM (no height) beats rank-1 fallback _ORMH when rank-3 _ORMH is corrupt.
    const SidecarLookupResult& inv = cxStore.Resolve(300, "Pkg", "OrmhInv", cxUpFn);
    CHECK(inv.ormId && inv.ormChannels == (kOrmHasAo | kOrmHasRoughness | kOrmHasMetallic));
    // Corrupt loose _H does NOT merge pack-1's stale _H into pack-2's _ORM.
    const SidecarLookupResult& staleH = cxStore.Resolve(301, "Pkg", "StaleH", cxUpFn);
    CHECK(staleH.ormId && staleH.ormChannels == (kOrmHasAo | kOrmHasRoughness | kOrmHasMetallic));
    // Corrupt loose _R + pack-1 _A yields to pack-2 BC7 _ORM.
    const SidecarLookupResult& oldSplit = cxStore.Resolve(302, "Pkg", "OldSplit", cxUpFn);
    CHECK(oldSplit.ormId && cxUps[oldSplit.ormId].format == SidecarPixelFormat::BC7);
    const SidecarLookupResult& tie = cxStore.Resolve(303, "Pkg", "Tie", cxUpFn);
    CHECK(tie.ormId && cxUps[tie.ormId].format == SidecarPixelFormat::BC7 &&
          tie.ormChannels == (kOrmHasAo | kOrmHasRoughness | kOrmHasMetallic));
}

void TestCharacterOverrides() {
    MaterialsIni ini;
    ini.Parse(
        "[Low]\nEyeProfile=0\nEyeAmbientLift=-1\nHairProfile=no\nHairShift=-2\n"
        "Sheen=-1\nSheenColor=-1,0.5,5\nSheenRoughness=-1\nClearcoat=-1\nClearcoatRoughness=0\n"
        "[High]\nEyeProfile=yes\nEyeAmbientLift=3\nHairProfile=1\nHairShift=2\n"
        "Sheen=4\nSheenColor=3,-2,1\nSheenRoughness=2\nClearcoat=2\nClearcoatRoughness=2\n"
        "[Eye]\nEyeProfile=1\n[Hair]\nHairProfile=1\n[Cloth]\nSheen=0.1\n[Coat]\nClearcoat=0.1\n"
        "[Lift]\nEyeAmbientLift=0.2\n[Shift]\nHairShift=0.4\n[Tint]\nSheenColor=1,1,1\n"
        "[ClothWidth]\nSheenRoughness=0.5\n[CoatWidth]\nClearcoatRoughness=0.2\n");

    MaterialOverrides merged;
    merged.Merge(ini.Find("Pkg", "High"));
    CHECK(merged.eyeProfile == true && merged.eyeAmbientLift == 1.0f);
    CHECK(merged.hairProfile == true && merged.hairShift == 1.0f);
    CHECK(merged.sheen == 2.0f && merged.sheenRoughness == 1.0f);
    CHECK(merged.sheenColor && (*merged.sheenColor)[0] == 2.0f &&
          (*merged.sheenColor)[1] == 0.0f && (*merged.sheenColor)[2] == 1.0f);
    CHECK(merged.clearcoat == 1.0f && merged.clearcoatRoughness == 1.0f);
    CHECK(merged.RequestsPbr() && merged.HasPbrRmOverride());

    // Explicit zero and false must replace active layers, even across INI files.
    merged.Merge(ini.Find("Pkg", "Low"));
    CHECK(merged.eyeProfile == false && merged.eyeAmbientLift == 0.0f);
    CHECK(merged.hairProfile == false && merged.hairShift == -1.0f);
    CHECK(merged.sheen == 0.0f && merged.sheenRoughness == 0.05f);
    CHECK(merged.sheenColor && (*merged.sheenColor)[0] == 0.0f &&
          (*merged.sheenColor)[1] == 0.5f && (*merged.sheenColor)[2] == 2.0f);
    CHECK(merged.clearcoat == 0.0f && merged.clearcoatRoughness == 0.045f);
    CHECK(!merged.RequestsPbr() && !merged.HasPbrRmOverride());

    for (const char* name : {"Eye", "Hair", "Cloth", "Coat"}) {
        const auto layer = ini.Find("Pkg", name);
        CHECK(layer.RequestsPbr() && layer.HasPbrRmOverride());
    }
    const auto lift = ini.Find("Pkg", "Lift");
    CHECK(lift.RequestsPbr() && !lift.HasPbrRmOverride());
    for (const char* name : {"Shift", "Tint", "ClothWidth", "CoatWidth"}) {
        const auto tuning = ini.Find("Pkg", name);
        CHECK(!tuning.RequestsPbr() && !tuning.HasPbrRmOverride());
    }
}

void TestOddMips() {
    for (const auto& [w, h] : {std::pair{3, 1}, std::pair{1, 3}}) {
        Image line{w, h, Bytes{0, 0, 0, 255, 0, 0, 0, 255, 255, 0, 0, 255}};
        CHECK(BuildMipChain(line).at(1).bgra == Bytes({85, 0, 0, 255}));
    }
    // A 5-to-2 reduction splits the middle column between the two output texels.
    Image middle{5, 1, Bytes(5 * 4, 0)};
    middle.bgra[2 * 4] = 255;
    CHECK(BuildMipChain(middle).at(1).bgra == Bytes({51, 0, 0, 0, 51, 0, 0, 0}));

    Image edge{5, 5, Bytes(5 * 5 * 4, 0)};
    for (int i = 0; i < 5; ++i) {
        edge.bgra[(4 * 5 + i) * 4 + 3] = 255;
        edge.bgra[(i * 5 + 4) * 4 + 3] = 255;
    }
    const auto mips = BuildMipChain(edge);
    CHECK(mips.size() == 3);
    const Bytes expected{0, 0, 0, 0, 0, 0, 0, 102, 0, 0, 0, 102, 0, 0, 0, 163};
    CHECK(mips.at(1).width == 2 && mips.at(1).height == 2 && mips.at(1).bgra == expected);
    CHECK(mips.back().bgra == Bytes({0, 0, 0, 92}));
    DownsampleToMaxDimension(edge, 2);
    CHECK(edge.bgra == expected);
}

void TestCutoutMips(const fs::path& dir) {
    Image img{32, 32, std::vector<std::uint8_t>(32 * 32 * 4, 255)};
    for (int alpha : {255, 0}) {
        for (std::size_t i = 3; i < img.bgra.size(); i += 4)
            img.bgra[i] = static_cast<std::uint8_t>(alpha);
        const auto chain = BuildMipChain(img, true);
        CHECK(chain.size() == 6);
        for (const auto& mip : chain) {
            for (std::size_t i = 3; i < mip.bgra.size(); i += 4) CHECK(mip.bgra[i] == alpha);
        }
    }

    // Dense strands on the left (3/4), single-pixel strands at top right (1/2),
    // empty at bottom right. Box filtering rounds half-covered texels up to 128.
    for (int y = 0; y < 32; ++y) {
        for (int x = 0; x < 32; ++x) {
            const bool strand = x < 16 ? (x % 2 == 0 || y % 2 == 0) : (y < 16 && x % 2 == 0);
            img.bgra[(y * 32 + x) * 4 + 3] = strand ? 255 : 0;
        }
    }
    const auto coveredPixels = [](const Image& mip) {
        int count = 0;
        for (std::size_t i = 3; i < mip.bgra.size(); i += 4)
            if (mip.bgra[i] >= 128) ++count;
        return count;
    };
    const auto coverage = [&](const Image& mip) {
        return static_cast<float>(coveredPixels(mip)) / static_cast<float>(mip.width * mip.height);
    };
    const auto kept = BuildMipChain(img, true);
    const auto box = BuildMipChain(img, false);
    CHECK(kept.size() == 6 && box.size() == 6);
    if (kept.size() != 6 || box.size() != 6) return;
    CHECK(kept.front().bgra == img.bgra && box.front().bgra == img.bgra);
    const float target = coverage(img);
    CHECK(target == 0.5f);
    for (std::size_t i = 1; i <= 4; ++i) {
        CHECK(kept[i].width == (32 >> i) && kept[i].height == (32 >> i));
        const float error = std::abs(coverage(kept[i]) - target);
        CHECK(error <= 0.05f && error < std::abs(coverage(box[i]) - target));
    }

    // Add a solid quadrant. Only the half-covered texels need to cross the threshold.
    for (int y = 16; y < 32; ++y)
        for (int x = 16; x < 32; ++x) img.bgra[(y * 32 + x) * 4 + 3] = 255;
    const auto solid = BuildMipChain(img, true);
    const Image& first = solid.at(1);
    std::printf("Cutout mip: solid=%d dense=%d sparse=%d\n",
                first.bgra.back(), first.bgra[3], first.bgra[15 * 4 + 3]);
    // The first mip has one texel for every four source texels.
    CHECK(first.width * 2 == img.width && first.height * 2 == img.height);
    CHECK(4 * coveredPixels(first) == coveredPixels(img));
    CHECK(first.bgra.back() == 255 && first.bgra[3] == 191 && first.bgra[15 * 4 + 3] < 128);

    for (const float cutoff : {0.0f, 0.3f, 0.6f, 0.75f, 1.0f}) {
        const auto custom = BuildMipChain(img, true, cutoff);
        const auto& pixels = custom.at(1).bgra;
        CHECK(pixels.back() == 255);
        if (cutoff > 0.0f && cutoff < 1.0f) {
            CHECK(pixels[3] > cutoff * 255.0f && pixels[15 * 4 + 3] <= cutoff * 255.0f);
        } else {
            CHECK(pixels == BuildMipChain(img, false).at(1).bgra);
        }
    }

    // A package override must reach the CPU mip generator before the diffuse upload.
    const auto root = dir / "Cutout";
    fs::create_directories(root / "Pkg");
    Bytes tga = Tga(2, 32, 32, 32, 0x28, {});
    tga.insert(tga.end(), img.bgra.begin(), img.bgra.end());
    WriteFile(root / "Pkg" / "Hair_D.tga", tga);
    constexpr int wide = 4096;
    Bytes wideTga = Tga(2, wide, 32, 32, 0x28, {});
    for (std::size_t y = 0; y < 32; ++y) {
        const auto row = img.bgra.begin() + y * 32 * 4;
        for (int x = 0; x < wide; x += 32)
            wideTga.insert(wideTga.end(), row, row + 32 * 4);
    }
    WriteFile(root / "Pkg" / "WideHair_D.tga", wideTga);
    const auto ini = root / "Materials.ini";
    std::ofstream(ini) << "[Pkg.Hair]\nAlphaCutout=0.75\n[Pkg.WideHair]\nAlphaCutout=0.75\n";
    SidecarStore store;
    store.Configure(root, {ini});
    const auto& result = store.Resolve(1, "Pkg", "Hair",
        [&](std::uint64_t, const SidecarTextureData& data) {
            CHECK(data.mips.at(1).bytes == BuildMipChain(img, true, 0.75f).at(1).bgra);
            return true;
        });
    CHECK(result.diffuseId != 0 && result.ini.alphaCutout == 0.75f);
    const auto& wideResult = store.Resolve(2, "Pkg", "WideHair",
        [&](std::uint64_t, const SidecarTextureData& data) {
            constexpr bool capped = sizeof(void*) == 4;
            CHECK(data.mips.front().width == (capped ? wide / 2 : wide));
            const auto& firstMip = data.mips.at(capped ? 0 : 1);
            CHECK(firstMip.width == wide / 2 && firstMip.height == 16);
            CHECK(firstMip.bytes[3] == 192 && firstMip.bytes[15 * 4 + 3] == 128);
            CHECK(firstMip.bytes.back() == 255 && data.hasAlpha);
            return true;
        });
    CHECK(wideResult.diffuseId && wideResult.ini.alphaCutout == 0.75f);

    // Continuous smooth-alpha gradient (translucent glass/fade) must NOT be coverage-scaled.
    Image smooth{32, 32, std::vector<std::uint8_t>(32 * 32 * 4, 255)};
    for (int y = 0; y < 32; ++y) {
        for (int x = 0; x < 32; ++x) {
            smooth.bgra[(y * 32 + x) * 4 + 3] = static_cast<std::uint8_t>(40 + x * 6);
        }
    }
    const auto smoothPreserved = BuildMipChain(smooth, true);
    const auto smoothBox = BuildMipChain(smooth, false);
    CHECK(smoothPreserved.size() == smoothBox.size());
    for (std::size_t i = 0; i < smoothPreserved.size(); ++i) {
        CHECK(smoothPreserved[i].bgra == smoothBox[i].bgra);
    }
}

void TestV032SidecarFeatures(const fs::path& dir) {
    // 1. INI parsing, clamping, validation, and RequestsPbr() for all 5 v0.3.2 keys.
    MaterialsIni ini;
    ini.Parse(
        "[Base]\n"
        "PbrReplaceCombiner=true\n"
        "EmissiveOverride=1\n"
        "EmissiveScale=99.0\n"
        "SkinMaskInOrmAlpha=true\n"
        "RimColor=0.2, 5.0, -1.0\n"
        "RimStrength=8.0\n"
        "RimPower=0.1\n"
        "NormalFrom=Reaper_Body_D\n"
        "OrmFrom=OtherPkg.Reaper_Body_D\n"
        "[Pkg.Base]\n"
        "PbrReplaceCombiner=0\n"
        "EmissiveOverride=false\n"
        "EmissiveScale=-2.0\n"
        "SkinMaskInOrmAlpha=0\n"
        "RimPower=32.0\n"
        "[Bad]\n"
        "RimColor=1,2\n"
        "NormalFrom=../evil\n"
        "OrmFrom=a/b\n"
        "[Bad2]\n"
        "RimColor=1,2,3,4\n"
        "NormalFrom=a\\b\n"
        "OrmFrom=a..b\n"
        "[Bad3]\n"
        "RimColor=x,y,z\n"
        "NormalFrom=Pkg.Grp.Sub.Tex\n"
        "OrmFrom=.leading\n"
        "[Bad4]\n"
        "NormalFrom=trailing.\n"
        "OrmFrom=bad\x07" "name\n"
        "[RimOnly]\n"
        "RimColor=0.5,0.2,0.1\n"
        "RimStrength=1.0\n"
        "[RimZero]\n"
        "RimColor=0,0,0\n"
        "RimStrength=2.0\n"
        "[RimZeroStr]\n"
        "RimColor=1,1,1\n"
        "RimStrength=0.0\n");
    const MaterialOverrides base = ini.Find("Other", "Base");
    CHECK(base.pbrReplaceCombiner.has_value() && *base.pbrReplaceCombiner);
    CHECK(base.emissiveOverride.has_value() && *base.emissiveOverride);
    CHECK(base.emissiveScale.has_value() && *base.emissiveScale == 16.0f);
    CHECK(base.skinMaskInOrmAlpha.has_value() && *base.skinMaskInOrmAlpha);
    CHECK(base.rimColor.has_value() && (*base.rimColor)[0] == 0.2f &&
          (*base.rimColor)[1] == 4.0f && (*base.rimColor)[2] == 0.0f);
    CHECK(base.rimStrength.has_value() && *base.rimStrength == 4.0f);
    CHECK(base.rimPower.has_value() && *base.rimPower == 0.5f);
    CHECK(base.normalFrom.has_value() && *base.normalFrom == "Reaper_Body_D");
    CHECK(base.ormFrom.has_value() && *base.ormFrom == "OtherPkg.Reaper_Body_D");

    const MaterialOverrides scoped = ini.Find("Pkg", "Base");
    CHECK(scoped.pbrReplaceCombiner.has_value() && !*scoped.pbrReplaceCombiner);
    CHECK(scoped.emissiveOverride.has_value() && !*scoped.emissiveOverride);
    CHECK(scoped.emissiveScale.has_value() && *scoped.emissiveScale == 0.0f);
    CHECK(scoped.skinMaskInOrmAlpha.has_value() && !*scoped.skinMaskInOrmAlpha);
    CHECK(scoped.rimPower.has_value() && *scoped.rimPower == 16.0f);

    for (const char* badName : {"Bad", "Bad2", "Bad3", "Bad4"}) {
        const MaterialOverrides bad = ini.Find("Pkg", badName);
        CHECK(!bad.rimColor.has_value());
        CHECK(!bad.normalFrom.has_value());
        CHECK(!bad.ormFrom.has_value());
    }
    // Embedded NUL byte inside NormalFrom / OrmFrom must be rejected.
    {
        MaterialsIni nulIni;
        std::string txt("[Nul]\nNormalFrom=ab");
        txt.push_back('\0');
        txt += "cd\nOrmFrom=ef";
        txt.push_back('\0');
        txt += "gh\n";
        nulIni.Parse(txt);
        const MaterialOverrides n = nulIni.Find("Pkg", "Nul");
        CHECK(!n.normalFrom.has_value() && !n.ormFrom.has_value());
    }
    CHECK(ini.Find("Pkg", "RimOnly").RequestsPbr());
    CHECK(!ini.Find("Pkg", "RimZero").RequestsPbr());
    CHECK(!ini.Find("Pkg", "RimZeroStr").RequestsPbr());

    // 2. NormalFrom / OrmFrom cacheId sharing, cross-pkg, own-map precedence, max depth 1,
    //    cycle safety, and SkinMaskInOrmAlpha suppressing _H merge into opaque _ORM.
    const fs::path root = dir / "V032";
    fs::create_directories(root / "Pkg");
    fs::create_directories(root / "Other");
    const Bytes nTga = Tga(2, 2, 2, 24, 0x20,
                           {255, 128, 128, 255, 128, 128, 255, 128, 128, 255, 128, 128});
    const Bytes nOwnTga = Tga(2, 2, 2, 24, 0x20,
                              {250, 120, 130, 250, 120, 130, 250, 120, 130, 250, 120, 130});
    const Bytes dTga = Tga(2, 2, 2, 24, 0x20,
                           {20, 40, 60, 20, 40, 60, 20, 40, 60, 20, 40, 60});
    const Bytes ormOpaque = Tga(2, 2, 2, 24, 0x20,
                                {0, 100, 255, 0, 100, 255, 0, 100, 255, 0, 100, 255});
    const Bytes ormAlpha = Tga(2, 2, 2, 32, 0x28,
                               {0, 100, 255, 180, 0, 100, 255, 180,
                                0, 100, 255, 180, 0, 100, 255, 180});
    const Bytes hTga = Tga(2, 2, 2, 24, 0x20,
                           {40, 40, 40, 40, 40, 40, 40, 40, 40, 40, 40, 40});
    WriteFile(root / "Pkg" / "Reaper_Body_D_N.tga", nTga);
    WriteFile(root / "Pkg" / "Reaper_Body_D_ORM.tga", ormAlpha);
    WriteFile(root / "Pkg" / "Reaper_Body_D_0_D.tga", dTga);
    WriteFile(root / "Pkg" / "HasOwn_N.tga", nOwnTga);
    WriteFile(root / "Pkg" / "HasOwn_ORM.tga", ormOpaque);
    WriteFile(root / "Pkg" / "ChainC_N.tga", nTga);
    WriteFile(root / "Pkg" / "ChainC_ORM.tga", ormOpaque);
    WriteFile(root / "Pkg" / "SkinOpaque_ORM.tga", ormOpaque);
    WriteFile(root / "Pkg" / "SkinOpaque_H.tga", hTga);
    WriteFile(root / "Other" / "Shared_N.tga", nTga);
    WriteFile(root / "Other" / "Shared_ORM.tga", ormAlpha);

    const fs::path iniPath = root / "UrGLDrv_Materials.ini";
    const std::string iniText =
        "[Pkg.Reaper_Body_D_0]\n"
        "NormalFrom=Reaper_Body_D\n"
        "OrmFrom=Reaper_Body_D\n"
        "[Pkg.CrossVar]\n"
        "NormalFrom=Other.Shared\n"
        "OrmFrom=Other.Shared\n"
        "[Pkg.GroupVar]\n"
        "NormalFrom=OTHER.Body.shared\n"
        "OrmFrom=other.Body.SHARED\n"
        "[Pkg.HasOwn]\n"
        "NormalFrom=Reaper_Body_D\n"
        "OrmFrom=Reaper_Body_D\n"
        "[Pkg.Self]\n"
        "NormalFrom=Self\n"
        "OrmFrom=Self\n"
        "[Pkg.CycA]\n"
        "NormalFrom=CycB\n"
        "OrmFrom=CycB\n"
        "[Pkg.CycB]\n"
        "NormalFrom=CycA\n"
        "OrmFrom=CycA\n"
        "[Pkg.ChainA]\n"
        "NormalFrom=ChainB\n"
        "OrmFrom=ChainB\n"
        "[Pkg.ChainB]\n"
        "NormalFrom=ChainC\n"
        "OrmFrom=ChainC\n"
        "[Pkg.SkinOpaque]\n"
        "SkinMaskInOrmAlpha=true\n";
    WriteFile(iniPath, Bytes(iniText.begin(), iniText.end()));

    SidecarStore store;
    store.Configure(root, {iniPath});
    int uploads = 0;
    std::unordered_map<std::uint64_t, SidecarTextureData> ups;
    const SidecarStore::UploadFn upFn = [&](std::uint64_t id, const SidecarTextureData& tex) {
        ++uploads;
        ups[id] = tex;
        return true;
    };

    // Variant resolved BEFORE base: shares exact cacheId and uploads _N/_ORM only once.
    const SidecarLookupResult var0 = store.Resolve(1, "Pkg", "Reaper_Body_D_0", upFn);
    CHECK(var0.diffuseId != 0 && var0.normalId != 0 && var0.ormId != 0);
    const int uploadsAfterVar = uploads;
    CHECK(uploadsAfterVar == 3); // _D + shared _N + shared _ORM
    const SidecarLookupResult baseRes = store.Resolve(2, "Pkg", "Reaper_Body_D", upFn);
    CHECK(baseRes.normalId == var0.normalId);
    CHECK(baseRes.ormId == var0.ormId);
    CHECK(baseRes.ormChannels == var0.ormChannels);
    CHECK(uploads == uploadsAfterVar); // zero duplicate uploads!

    // Cross-package reference works and shares cacheId.
    const SidecarLookupResult crossVar = store.Resolve(3, "Pkg", "CrossVar", upFn);
    const SidecarLookupResult crossBase = store.Resolve(4, "Other", "Shared", upFn);
    CHECK(crossVar.normalId != 0 && crossVar.normalId == crossBase.normalId);
    CHECK(crossVar.ormId != 0 && crossVar.ormId == crossBase.ormId);
    const int beforeGroup = uploads;
    const auto group = store.Resolve(30, "pkg", "GroupVar", upFn);
    CHECK(group.normalId == crossBase.normalId);
    CHECK(group.ormId == crossBase.ormId);
    CHECK(uploads == beforeGroup);

    // Own maps always win over NormalFrom / OrmFrom.
    const SidecarLookupResult own = store.Resolve(5, "Pkg", "HasOwn", upFn);
    CHECK(own.normalId != 0 && own.normalId != baseRes.normalId);
    CHECK(own.ormId != 0 && own.ormId != baseRes.ormId);

    // Self-cycle and 2-cycle terminate safely with 0.
    const SidecarLookupResult self = store.Resolve(6, "Pkg", "Self", upFn);
    CHECK(self.normalId == 0 && self.ormId == 0);
    const SidecarLookupResult cycA = store.Resolve(7, "Pkg", "CycA", upFn);
    const SidecarLookupResult cycB = store.Resolve(8, "Pkg", "CycB", upFn);
    CHECK(cycA.normalId == 0 && cycA.ormId == 0 && cycB.normalId == 0 && cycB.ormId == 0);

    // Max depth 1 (order-independent): ChainA -> ChainB -> ChainC gives ChainA=0, ChainB=ChainC.
    const SidecarLookupResult chA = store.Resolve(9, "Pkg", "ChainA", upFn);
    const SidecarLookupResult chB = store.Resolve(10, "Pkg", "ChainB", upFn);
    const SidecarLookupResult chC = store.Resolve(11, "Pkg", "ChainC", upFn);
    CHECK(chA.normalId == 0 && chA.ormId == 0);
    CHECK(chB.normalId != 0 && chB.normalId == chC.normalId);
    CHECK(chB.ormId != 0 && chB.ormId == chC.ormId);

    // Reverse order check (ChainB first, then ChainA) produces identical max-depth-1 result.
    store.Clear();
    const SidecarLookupResult chB2 = store.Resolve(10, "Pkg", "ChainB", upFn);
    const SidecarLookupResult chA2 = store.Resolve(9, "Pkg", "ChainA", upFn);
    CHECK(chB2.normalId != 0 && chB2.ormId != 0);
    CHECK(chA2.normalId == 0 && chA2.ormId == 0);

    // SkinMaskInOrmAlpha=true prevents _H merge into opaque _ORM and keeps kOrmHasHeight clear.
    const SidecarLookupResult skinOp = store.Resolve(12, "Pkg", "SkinOpaque", upFn);
    CHECK(skinOp.ormId != 0);
    CHECK((skinOp.ormChannels & kOrmHasHeight) == 0);
    CHECK(!skinOp.ormHasSkinMask);
    CHECK(ups[skinOp.ormId].mips[0].bytes[3] == 255); // _H (40) was NOT merged into alpha!

    // Forget(..., lostUpload=true) drops shared id so next Resolve re-uploads cleanly.
    const SidecarLookupResult vBefore = store.Resolve(20, "Pkg", "Reaper_Body_D_0", upFn);
    store.Forget(20, true);
    store.Forget(21, true);
    const SidecarLookupResult bAfter = store.Resolve(22, "Pkg", "Reaper_Body_D", upFn);
    CHECK(bAfter.normalId != 0 && bAfter.normalId != vBefore.normalId);
    CHECK(bAfter.ormId != 0 && bAfter.ormId != vBefore.ormId);

    // 3. H1/H2/Low regression checks: explicit ormHasSkinMask provenance and lone _H + OrmFrom.
    const fs::path provRoot = dir / "SkinMaskProv";
    fs::create_directories(provRoot / "Pkg");
    const Bytes dxt1Opaque = DdsFourCC(4, 4, "DXT1", 1, Bytes{0x00, 0xF8, 0x1F, 0x00, 0, 0, 0, 0});
    const Bytes dxt1Punch = DdsFourCC(4, 4, "DXT1", 1, Bytes{0x00, 0x00, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF});
    Bytes dxt3Payload(16, 0x88);
    const Bytes dxt3Orm = DdsFourCC(4, 4, "DXT3", 1, dxt3Payload);
    Bytes dxt5Payload(16, 0);
    dxt5Payload[0] = 180;
    dxt5Payload[1] = 180;
    const Bytes dxt5Orm = DdsFourCC(4, 4, "DXT5", 1, dxt5Payload);
    Bytes dxt5MultiPayload;
    for (int i = 0; i < 3; ++i) dxt5MultiPayload.insert(dxt5MultiPayload.end(), dxt5Payload.begin(), dxt5Payload.end());
    const Bytes dxt5MultiOrm = DdsFourCC(4, 4, "DXT5", 3, dxt5MultiPayload);
    Bytes bc7Mode3Block(16, 0);
    bc7Mode3Block[0] = 0x08u; // mode 3 (opaque, no alpha channel)
    const Bytes bc7OpaqueOrm = DdsDx10(4, 4, 98u, 1, bc7Mode3Block);
    const Bytes bc7AlphaOrm = DdsDx10(4, 4, 98u, 1, Bc7Mode6SolidBlock(220, 100, 180, 128));
    Bytes rgbaDds = DdsHeader(2, 2);
    Put32(rgbaDds, 80, 0x41u); // DDPF_RGB | DDPF_ALPHAPIXELS
    Put32(rgbaDds, 88, 32u);
    Put32(rgbaDds, 92, 0x00FF0000u);
    Put32(rgbaDds, 96, 0x0000FF00u);
    Put32(rgbaDds, 100, 0x000000FFu);
    Put32(rgbaDds, 104, 0xFF000000u);
    for (int i = 0; i < 4; ++i) rgbaDds.insert(rgbaDds.end(), {10, 100, 255, 180});
    Bytes xrgbDds = DdsHeader(2, 2);
    Put32(xrgbDds, 80, 0x40u); // DDPF_RGB (no alpha)
    Put32(xrgbDds, 88, 32u);
    Put32(xrgbDds, 92, 0x00FF0000u);
    Put32(xrgbDds, 96, 0x0000FF00u);
    Put32(xrgbDds, 100, 0x000000FFu);
    for (int i = 0; i < 4; ++i) xrgbDds.insert(xrgbDds.end(), {10, 100, 255, 180});

    WriteFile(provRoot / "Pkg" / "Dxt1Orm_ORM.dds", dxt1Opaque);
    WriteFile(provRoot / "Pkg" / "Dxt1Punch_ORM.dds", dxt1Punch);
    WriteFile(provRoot / "Pkg" / "Tga24Orm_ORM.tga", ormOpaque);
    WriteFile(provRoot / "Pkg" / "XrgbOrm_ORM.dds", xrgbDds);
    WriteFile(provRoot / "Pkg" / "Bc7Opaque_ORM.dds", bc7OpaqueOrm);
    WriteFile(provRoot / "Pkg" / "Ormh32_ORMH.tga", ormAlpha);
    WriteFile(provRoot / "Pkg" / "OrmhBc7_ORMH.dds", bc7AlphaOrm);
    WriteFile(provRoot / "Pkg" / "SplitArm_A.tga", hTga);
    WriteFile(provRoot / "Pkg" / "SplitArm_R.tga", hTga);
    WriteFile(provRoot / "Pkg" / "SplitArm_M.tga", hTga);
    WriteFile(provRoot / "Pkg" / "Dxt5Single_ORM.dds", dxt5Orm);
    WriteFile(provRoot / "Body_ORM.dds", dxt5Orm);
    WriteFile(provRoot / "Base_ORM.dds", dxt5Orm);
    WriteFile(provRoot / "Pkg" / "Dxt5Multi_ORM.dds", dxt5MultiOrm);
    WriteFile(provRoot / "Pkg" / "Dxt3Orm_ORM.dds", dxt3Orm);
    WriteFile(provRoot / "Pkg" / "Tga32Orm_ORM.tga", ormAlpha);
    WriteFile(provRoot / "Pkg" / "RgbaDds_ORM.dds", rgbaDds);
    WriteFile(provRoot / "Pkg" / "Bc7Alpha_ORM.dds", bc7AlphaOrm);
    WriteFile(provRoot / "Pkg" / "MergedHBase_ORM.tga", ormOpaque);
    WriteFile(provRoot / "Pkg" / "MergedHBase_H.tga", hTga);
    WriteFile(provRoot / "Pkg" / "LoneHVar_H.tga", hTga);
    WriteFile(provRoot / "Pkg" / "GoodBase_ORM.tga", ormAlpha);

    const fs::path provIni = provRoot / "UrGLDrv_Materials.ini";
    const std::string provIniText =
        "[Players.Body]\nSkinMaskInOrmAlpha=True\n"
        "[Players.Team]\nOrmFrom=Other.Group.BASE\nSkinMaskInOrmAlpha=Yes\n"
        "[Pkg.Dxt1Orm]\nSkinMaskInOrmAlpha=true\n"
        "[Pkg.Dxt1Punch]\nSkinMaskInOrmAlpha=true\n"
        "[Pkg.Tga24Orm]\nSkinMaskInOrmAlpha=true\n"
        "[Pkg.XrgbOrm]\nSkinMaskInOrmAlpha=true\n"
        "[Pkg.Bc7Opaque]\nSkinMaskInOrmAlpha=true\n"
        "[Pkg.Ormh32]\nSkinMaskInOrmAlpha=true\n"
        "[Pkg.OrmhBc7]\nSkinMaskInOrmAlpha=true\n"
        "[Pkg.SplitArm]\nSkinMaskInOrmAlpha=true\n"
        "[Pkg.Dxt5Single]\nSkinMaskInOrmAlpha=true\n"
        "[Pkg.Dxt5Multi]\nSkinMaskInOrmAlpha=true\n"
        "[Pkg.Dxt3Orm]\nSkinMaskInOrmAlpha=true\n"
        "[Pkg.Tga32Orm]\nSkinMaskInOrmAlpha=true\n"
        "[Pkg.RgbaDds]\nSkinMaskInOrmAlpha=true\n"
        "[Pkg.Bc7Alpha]\nSkinMaskInOrmAlpha=true\n"
        "[Pkg.VarFromOrmh]\nOrmFrom=Ormh32\nSkinMaskInOrmAlpha=true\n"
        "[Pkg.VarFromMergedH]\nOrmFrom=MergedHBase\nSkinMaskInOrmAlpha=true\n"
        "[Pkg.LoneHVar]\nOrmFrom=GoodBase\nSkinMaskInOrmAlpha=true\n"
        "[Pkg.GoodBase]\nSkinMaskInOrmAlpha=true\n"
        "[Pkg.LoneHMissing]\nOrmFrom=NoSuchBase\n";
    WriteFile(provIni, Bytes(provIniText.begin(), provIniText.end()));
    WriteFile(provRoot / "Pkg" / "LoneHMissing_H.tga", hTga);

    SidecarStore provStore;
    provStore.Configure(provRoot, {provIni});
    std::unordered_map<std::uint64_t, SidecarTextureData> provUps;
    const SidecarStore::UploadFn provUp = [&](std::uint64_t id, const SidecarTextureData& tex) {
        provUps[id] = tex;
        return true;
    };
    // H1: non-alpha / _ORMH / split maps must have ormHasSkinMask == false.
    CHECK(!provStore.Resolve(100, "Pkg", "Dxt1Orm", provUp).ormHasSkinMask);
    CHECK(!provStore.Resolve(101, "Pkg", "Dxt1Punch", provUp).ormHasSkinMask);
    CHECK(!provStore.Resolve(102, "Pkg", "Tga24Orm", provUp).ormHasSkinMask);
    CHECK(!provStore.Resolve(103, "Pkg", "XrgbOrm", provUp).ormHasSkinMask);
    CHECK(!provStore.Resolve(104, "Pkg", "Bc7Opaque", provUp).ormHasSkinMask);
    const SidecarLookupResult ormh32 = provStore.Resolve(105, "Pkg", "Ormh32", provUp);
    CHECK(ormh32.ormId != 0 && !ormh32.ormHasSkinMask && (ormh32.ormChannels & kOrmHasHeight) == 0);
    const SidecarLookupResult ormhBc7 = provStore.Resolve(106, "Pkg", "OrmhBc7", provUp);
    CHECK(ormhBc7.ormId != 0 && !ormhBc7.ormHasSkinMask && (ormhBc7.ormChannels & kOrmHasHeight) == 0);
    const SidecarLookupResult splitArm = provStore.Resolve(107, "Pkg", "SplitArm", provUp);
    CHECK(splitArm.ormId != 0 && !splitArm.ormHasSkinMask);
    // H1: packed _ORM with real alpha channel must have ormHasSkinMask == true.
    CHECK(provStore.Resolve(108, "Pkg", "Dxt5Single", provUp).ormHasSkinMask);
    CHECK(provStore.Resolve(121, "Players", "Body", provUp).ormHasSkinMask);
    const auto team = provStore.Resolve(122, "Players", "Team", provUp);
    CHECK(team.ormHasSkinMask && team.ini.skinMaskInOrmAlpha == true);
    CHECK(team.ormId && team.ormId == provStore.Resolve(123, "Other", "Base", provUp).ormId);
    CHECK(provStore.Resolve(109, "Pkg", "Dxt5Multi", provUp).ormHasSkinMask);
    CHECK(provStore.Resolve(110, "Pkg", "Dxt3Orm", provUp).ormHasSkinMask);
    CHECK(provStore.Resolve(111, "Pkg", "Tga32Orm", provUp).ormHasSkinMask);
    CHECK(provStore.Resolve(112, "Pkg", "RgbaDds", provUp).ormHasSkinMask);
    CHECK(provStore.Resolve(113, "Pkg", "Bc7Alpha", provUp).ormHasSkinMask);
    // H2: OrmFrom pointing at _ORMH or _H-merged _ORM must NOT set ormHasSkinMask (both orders).
    const SidecarLookupResult fromOrmh = provStore.Resolve(114, "Pkg", "VarFromOrmh", provUp);
    CHECK(fromOrmh.ormId != 0 && !fromOrmh.ormHasSkinMask);
    const SidecarLookupResult fromMergedFirst =
        provStore.Resolve(115, "Pkg", "VarFromMergedH", provUp);
    CHECK(fromMergedFirst.ormId != 0 && !fromMergedFirst.ormHasSkinMask);
    provStore.Clear();
    const SidecarLookupResult mergedBase = provStore.Resolve(116, "Pkg", "MergedHBase", provUp);
    CHECK(mergedBase.ormId != 0 && (mergedBase.ormChannels & kOrmHasHeight) != 0 &&
          !mergedBase.ormHasSkinMask);
    const SidecarLookupResult fromMergedSecond =
        provStore.Resolve(117, "Pkg", "VarFromMergedH", provUp);
    CHECK(fromMergedSecond.ormId == mergedBase.ormId && !fromMergedSecond.ormHasSkinMask);
    // Low #3: lone _H on team skin does NOT block OrmFrom; missing OrmFrom still falls back to _H.
    const SidecarLookupResult loneHVar = provStore.Resolve(118, "Pkg", "LoneHVar", provUp);
    const SidecarLookupResult goodBase = provStore.Resolve(119, "Pkg", "GoodBase", provUp);
    CHECK(loneHVar.ormId != 0 && loneHVar.ormId == goodBase.ormId && loneHVar.ormHasSkinMask);
    const SidecarLookupResult loneHMiss = provStore.Resolve(120, "Pkg", "LoneHMissing", provUp);
    CHECK(loneHMiss.ormId != 0 && loneHMiss.ormChannels == kOrmHasHeight &&
          !loneHMiss.ormHasSkinMask);
}

} // namespace

int main() {
    TestNames();
    TestTga();
    TestDds();
    TestLegacyDdsMasks();
    TestRawLayouts();
    TestCompressedMipLimit();
    TestMalformed();
    TestOrm();
    TestIni();
    TestCharacterOverrides();
    TestOddMips();

    const auto dir = MakeTestDir("urgl-sidecar-");
    TestCutoutMips(dir);
    TestMaterialBooleans(dir);
    TestStore(dir);
    TestRetryAfterForget(dir);
    TestStreamingPublication(dir, false);
    TestStreamingPublication(dir, true);
    TestStreamingCancellation(dir);
    TestStreamingFallback(dir);
    TestSpecular(dir);
    TestZipAndDiffuseHeight(dir);
    TestPackLimits(dir);
    TestCompressedAndPackedOrm(dir);
    TestV032SidecarFeatures(dir);
    std::error_code ec;
    fs::remove_all(dir, ec);

    if (failures) return 1;
    std::printf("all checks passed\n");
    return 0;
}
