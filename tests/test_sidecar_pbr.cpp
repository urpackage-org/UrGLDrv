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
    const SidecarStore::UploadFn upload = [&](std::uint64_t id, const std::vector<Image>& mips) {
        uploaded[id] = mips.at(0);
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
    const SidecarStore::UploadFn auditUpload = [&](std::uint64_t id, const std::vector<Image>& mips) {
        auditUp[id] = mips.at(0);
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
    const SidecarStore::UploadFn prioUpload = [&](std::uint64_t id, const std::vector<Image>& mips) {
        prioUp[id] = mips.at(0);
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

} // namespace

int main() {
    TestNames();
    TestTga();
    TestDds();
    TestMalformed();
    TestOrm();
    TestIni();

    const auto dir = MakeTestDir("urgl-sidecar-");
    if (dir.empty()) {
        std::printf("FAIL: cannot create temp dir\n");
        return 1;
    }
    TestStore(dir);
    TestSpecular(dir);
    TestZipAndDiffuseHeight(dir);
    std::error_code ec;
    fs::remove_all(dir, ec);

    if (failures) return 1;
    std::printf("all checks passed\n");
    return 0;
}
