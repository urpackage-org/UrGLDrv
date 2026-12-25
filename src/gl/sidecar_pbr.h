// Sidecar PBR textures (TexturesPBR/) and UrGLDrv_Materials.ini. No GL and no engine
// dependencies: pixels are handed to the caller through an upload callback.
#pragma once

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace urgl {

// Decoded 8-bit image, top row first, 4 bytes per pixel in B, G, R, A order
// (the layout TexFormat::RGBA8 uploads).
struct Image {
    int width = 0;
    int height = 0;
    std::vector<std::uint8_t> bgra;
};

#if defined(_WIN32) && !defined(_WIN64)
// Keep 32-bit process address space safe from 8K RGBA+mip allocations (~341 MB each).
constexpr int kMaxSidecarDimension = 4096;
#else
constexpr int kMaxSidecarDimension = 8192;
#endif

// Uncompressed or RLE TGA: 24-bit, 32-bit or 8-bit grayscale.
bool DecodeTGA(const std::uint8_t* data, std::size_t size, Image& out);
// Top mip of a DDS file: DXT1/DXT3/DXT5 or uncompressed 32/24/8-bit (no DX10 header).
bool DecodeDDS(const std::uint8_t* data, std::size_t size, Image& out);

// Bits for the ORM channels that came from a real map.
constexpr std::uint8_t kOrmHasAo = 1;
constexpr std::uint8_t kOrmHasRoughness = 2;
constexpr std::uint8_t kOrmHasMetallic = 4;

// R = AO (255 if absent), G = roughness (140), B = metallic (0). Each source is read from its
// red channel and nearest-resampled to the largest input size. Returns the channel bits.
std::uint8_t PackORM(const Image* ao, const Image* roughness, const Image* metallic, Image& out);

// Box-filtered chain down to 1x1; element 0 is the input.
std::vector<Image> BuildMipChain(Image base);

// "Texture Pkg.Grp.Name" or "Texture Pkg.Name" -> ("Pkg", "Name").
bool ParseUTextureFullName(const char* fullName, std::string& outPkg, std::string& outTex);

struct MaterialOverrides {
    std::optional<float> roughness;
    std::optional<float> metallic;
    std::optional<float> normalStrength;
    std::optional<float> specularScale;
    std::optional<float> alphaCutout;
    std::optional<bool> bareSkinMatte;
    std::optional<bool> flipNormalY;

    void Merge(const MaterialOverrides& higherPriority);
    // True when any key that only matters to PBR shading is set.
    bool RequestsPbr() const {
        return roughness || metallic || specularScale || bareSkinMatte.value_or(false);
    }
};

class MaterialsIni {
public:
    // Later calls override keys set by earlier ones. Names are case-insensitive.
    void Parse(std::string_view text);
    // [TexName] overlaid with [Package.TexName].
    MaterialOverrides Find(const std::string& pkg, const std::string& tex) const;
    bool Empty() const { return sections_.empty(); }
    void Clear() { sections_.clear(); }

private:
    std::unordered_map<std::string, MaterialOverrides> sections_;
};

struct SidecarLookupResult {
    std::uint64_t normalId = 0; // texture cache ids handed to the upload callback; 0 = none
    std::uint64_t ormId = 0;
    std::uint64_t emissiveId = 0;
    std::uint8_t ormChannels = 0;
    MaterialOverrides ini;
};

// Ids for sidecar textures. Engine cache ids never reach this range.
constexpr std::uint64_t kSidecarCacheIdBase = 0xF5DC000000000000ull;

// Lookup cache. The sidecar folder is listed once (and again only after Clear()), so
// looking a texture up does no filesystem I/O unless a matching file has to be loaded.
class SidecarStore {
public:
    using LogFn = void (*)(const char*);
    // Receives a mip chain; returns false if the texture could not be created.
    using UploadFn = std::function<bool(std::uint64_t cacheId, const std::vector<Image>& mips)>;

    explicit SidecarStore(LogFn log = nullptr) : log_(log) {}

    // Overrides the default search locations. INI files are read in order.
    void Configure(std::filesystem::path root, std::vector<std::filesystem::path> iniFiles);

    // False when there are no sidecar files and no INI overrides at all.
    bool Active();

    const SidecarLookupResult* Find(std::uint64_t engineCacheId) const;
    // Loads (once per package.texture) and remembers the result, including "nothing found".
    const SidecarLookupResult& Resolve(std::uint64_t engineCacheId, const std::string& pkg,
                                       const std::string& tex, const UploadFn& upload);
    void Forget(std::uint64_t engineCacheId, bool lostUpload = false);
    void Clear();

private:
    void ConfigureFromEnvironment();
    void Load();
    bool HasMap(const std::string& pkg, const std::string& tex, char suffix) const;
    bool LoadMap(const std::string& pkg, const std::string& tex, char suffix, Image& out) const;
    std::uint64_t Upload(Image image, const UploadFn& upload);
    void LogFailure(const char* what, const char* error) const;

    struct CacheEntry {
        SidecarLookupResult result;
        std::string nameKey;
    };

    LogFn log_;
    bool configured_ = false;
    bool loaded_ = false;
    std::filesystem::path root_;
    std::vector<std::filesystem::path> iniFiles_;
    std::unordered_map<std::string, std::filesystem::path> files_; // lowercase relative name
    MaterialsIni ini_;
    std::unordered_map<std::string, SidecarLookupResult> byName_;
    std::unordered_map<std::uint64_t, CacheEntry> byCacheId_;
    std::uint64_t nextId_ = kSidecarCacheIdBase;
};

} // namespace urgl
