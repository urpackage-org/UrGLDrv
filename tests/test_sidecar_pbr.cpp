// Sidecar loader: name parsing, TGA/DDS decode, ORM packing, INI and lookup caching.
// Every file is created in a fresh temp directory; real game folders are never touched.
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <initializer_list>
#include <new>
#include <string>
#include <vector>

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
    out[14] = static_cast<std::uint8_t>(h);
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
    std::vector<Image> firstUpload;
    const SidecarStore::UploadFn upload = [&](std::uint64_t id, const std::vector<Image>& mips) {
        CHECK(id >= kSidecarCacheIdBase);
        if (uploads++ == 0) firstUpload = mips;
        return true;
    };
    CHECK(store.Find(1) == nullptr);
    const SidecarLookupResult& hit = store.Resolve(1, "PKG", "Skin", upload);
    CHECK(hit.normalId && hit.ormId && hit.emissiveId && hit.ormChannels == kOrmHasRoughness);
    CHECK(uploads == 3);
    CHECK(!firstUpload.empty() && Pixel(firstUpload[0], 0, 0, 1, 1, 1, 255)); // package wins
    store.Resolve(2, "Pkg", "Skin", upload); // another cache id, same texture: no reload
    CHECK(uploads == 3 && store.Find(2) != nullptr);

    const auto oldId = hit.normalId;
    store.Forget(1, true);
    CHECK(!store.Find(1) && store.Find(2));
    CHECK(store.Resolve(1, "Pkg", "Skin", upload).normalId != oldId && uploads == 6);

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
    const SidecarStore::UploadFn failing = [](std::uint64_t, const std::vector<Image>&) -> bool {
        throw std::bad_alloc();
    };
    CHECK(!store.Resolve(5, "Pkg", "Skin", failing).normalId && store.Find(5) != nullptr);
    const int before = uploads;
    CHECK(!store.Resolve(6, "Pkg", "Skin", upload).normalId && uploads == before);

    // INI only, then nothing at all.
    const fs::path ini = dir / "UrGLDrv_Materials.ini";
    WriteFile(ini, Bytes{'[', 'S', ']', '\n', 'M', 'e', 't', 'a', 'l', 'l', 'i', 'c', '=', '1'});
    store.Configure(dir / "missing", {ini});
    CHECK(store.Active());
    CHECK(store.Resolve(4, "Pkg", "S", upload).ini.metallic.has_value());
    store.Configure(dir / "missing", {});
    CHECK(!store.Active());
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
    const SidecarStore::UploadFn upload = [&](std::uint64_t, const std::vector<Image>& mips) {
        orm = mips.at(0);
        return true;
    };
    CHECK(store.Resolve(1, "Pkg", "Gloss", upload).ormChannels == kOrmHasRoughness);
    CHECK(!orm.bgra.empty() && Pixel(orm, 0, 0, 0, 55, 255, 255));
    CHECK(store.Resolve(2, "Pkg", "Both", upload).ormChannels == kOrmHasRoughness);
    CHECK(!orm.bgra.empty() && Pixel(orm, 0, 0, 0, 30, 255, 255));
}

} // namespace

int main() {
    TestNames();
    TestTga();
    TestDds();
    TestMalformed();
    TestOrm();
    TestIni();

    std::string pattern = (fs::temp_directory_path() / "urgl-sidecar-XXXXXX").string();
    if (!mkdtemp(pattern.data())) {
        std::printf("FAIL: cannot create temp dir\n");
        return 1;
    }
    TestStore(pattern);
    TestSpecular(pattern);
    std::error_code ec;
    fs::remove_all(pattern, ec);

    if (failures) return 1;
    std::printf("all checks passed\n");
    return 0;
}
