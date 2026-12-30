// Sidecar PBR textures (TexturesPBR/) and UrGLDrv_Materials.ini. No GL and no engine
// dependencies: pixels are handed to the caller through an upload callback.
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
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

enum class SidecarPixelFormat : std::uint8_t {
    BGRA8 = 0, // uncompressed 8-bit B, G, R, A (TexFormat::RGBA8)
    DXT1 = 1,
    DXT3 = 2,
    DXT5 = 3,
    BC4 = 4,
    BC5 = 5,
    BC7 = 6,
};

struct SidecarMip {
    int width = 0;
    int height = 0;
    std::vector<std::uint8_t> bytes;
};

struct SidecarTextureData {
    SidecarPixelFormat format = SidecarPixelFormat::BGRA8;
    std::vector<SidecarMip> mips;
    bool hasAlpha = false;
    bool hasAlphaChannel = false; // true only when the source format actually encodes an alpha channel
    bool allZeroAlpha = false;
};

#if defined(_WIN32) && !defined(_WIN64)
// Keep 32-bit process address space safe from 8K RGBA+mip allocations (~341 MB each).
constexpr int kMaxSidecarDimension = 4096;
#else
constexpr int kMaxSidecarDimension = 8192;
#endif

// Uncompressed or RLE TGA: 24/32-bit color or 8/16-bit grayscale with optional alpha.
bool DecodeTGA(const std::uint8_t* data, std::size_t size, Image& out);
// Top mip of a DDS file: DXT1/DXT3/DXT5/BC4/BC5, legacy raw 32/24/8-bit or L8A8,
// or DX10 RGBA8/BGRA8/R8.
bool DecodeDDS(const std::uint8_t* data, std::size_t size, Image& out);
// Compressed 2D DDS (DXT1/DXT3/DXT5/BC4/BC5/BC7, legacy FourCC or DX10) with fitting mips.
bool ParseCompressedDDS(const std::uint8_t* data, std::size_t size, SidecarTextureData& out,
                        int maxDimension = sizeof(void*) == 4 ? 2048 : kMaxSidecarDimension);

// Bits for the ORM channels that came from a real map.
constexpr std::uint8_t kOrmHasAo = 1;
constexpr std::uint8_t kOrmHasRoughness = 2;
constexpr std::uint8_t kOrmHasMetallic = 4;
constexpr std::uint8_t kOrmHasHeight = 8;

// R = AO (255 if absent), G = roughness (140), B = metallic (0), A = height (255 if absent).
// Each source is read from its red channel and nearest-resampled to the largest input size.
// Returns the channel bits.
std::uint8_t PackORM(const Image* ao, const Image* roughness, const Image* metallic, Image& out,
                     const Image* height = nullptr);

// Box-filtered chain down to 1x1; element 0 is the input.
std::vector<Image> BuildMipChain(Image base);
std::vector<Image> BuildMipChain(Image base, bool preserveAlphaCoverage, float cutoff = 0.5f);

// Box-filters an image down by halves until both dimensions are <= maxDim.
void DownsampleToMaxDimension(Image& img, int maxDim);

// Self-contained CRC-32 (IEEE 802.3), RFC 1951 raw inflate, and ZIP central directory reader
// (Store method 0 and Deflate method 8) used for .zip / .upbr PBR packs.
std::uint32_t Crc32(const std::uint8_t* data, std::size_t size);
bool InflateRaw(const std::uint8_t* src, std::size_t srcSize, std::size_t maxOutBytes,
                std::vector<std::uint8_t>& out);

struct ZipEntryInfo {
    std::string name; // validated, normalized ('/' separators, no path traversal)
    std::uint16_t method = 0;
    std::uint32_t crc32 = 0;
    std::uint32_t compSize = 0;
    std::uint32_t uncompSize = 0;
    std::uint64_t localHeaderOffset = 0;
};

// Parses a ZIP archive in memory (EOCD + Central Directory). Rejects path traversal and NULs.
bool ParseZipCentralDirectory(const std::uint8_t* data, std::size_t size,
                              std::vector<ZipEntryInfo>& out);
bool ExtractZipEntryFromMemory(const std::uint8_t* zipData, std::size_t zipSize,
                               const ZipEntryInfo& entry, std::size_t maxOutBytes,
                               std::vector<std::uint8_t>& out);

// "Texture Pkg.Grp.Name" or "Texture Pkg.Name" -> ("Pkg", "Name").
bool ParseUTextureFullName(const char* fullName, std::string& outPkg, std::string& outTex);

struct MaterialOverrides {
    std::optional<float> roughness;
    std::optional<float> metallic;
    std::optional<float> normalStrength;
    std::optional<float> specularScale;
    std::optional<float> alphaCutout;
    std::optional<float> pomScale;
    std::optional<bool> bareSkinMatte;
    std::optional<bool> skinMaskInOrmAlpha;
    std::optional<bool> flipNormalY;
    std::optional<bool> pbrReplaceCombiner;
    std::optional<bool> emissiveOverride;
    std::optional<float> emissiveScale;
    std::optional<std::array<float, 3>> rimColor;
    std::optional<float> rimStrength;
    std::optional<float> rimPower;
    std::optional<bool> eyeProfile;
    std::optional<float> eyeAmbientLift;
    std::optional<bool> hairProfile;
    std::optional<float> hairShift;
    std::optional<float> sheen;
    std::optional<std::array<float, 3>> sheenColor;
    std::optional<float> sheenRoughness;
    std::optional<float> clearcoat;
    std::optional<float> clearcoatRoughness;
    std::optional<std::string> normalFrom;
    std::optional<std::string> ormFrom;

    void Merge(const MaterialOverrides& higherPriority);
    // True when any key that only matters to PBR shading is set.
    bool RequestsPbr() const {
        const bool hasRim = rimStrength.value_or(0.0f) > 0.0f && rimColor.has_value() &&
                            ((*rimColor)[0] > 0.0f || (*rimColor)[1] > 0.0f ||
                             (*rimColor)[2] > 0.0f);
        return HasPbrRmOverride() || bareSkinMatte.value_or(false) || hasRim ||
               eyeAmbientLift.value_or(0.0f) > 0.0f;
    }
    // True for explicit surface controls or active character profiles and layers.
    bool HasPbrRmOverride() const {
        return roughness || metallic || specularScale || eyeProfile.value_or(false) ||
               hairProfile.value_or(false) || sheen.value_or(0.0f) > 0.0f ||
               clearcoat.value_or(0.0f) > 0.0f;
    }
};

class MaterialsIni {
public:
    using InvalidBoolFn = std::function<void(const std::string& key, std::string_view value)>;
    // Later calls override keys set by earlier ones. Names are case-insensitive.
    void Parse(std::string_view text, const InvalidBoolFn& invalidBool = {});
    // [TexName] overlaid with [Package.TexName].
    MaterialOverrides Find(const std::string& pkg, const std::string& tex) const;
    bool Empty() const { return sections_.empty(); }
    void Clear() { sections_.clear(); }

private:
    std::unordered_map<std::string, MaterialOverrides> sections_;
};

struct SidecarLookupResult {
    std::uint64_t diffuseId = 0;
    bool diffuseHasAlpha = false;
    int diffuseWidth = 0;
    int diffuseHeight = 0;
    std::uint64_t normalId = 0; // texture cache ids handed to the upload callback; 0 = none
    std::uint64_t ormId = 0;
    std::uint64_t emissiveId = 0;
    std::uint8_t ormChannels = 0;
    // True only when ormId came from a single packed _ORM with a real alpha channel and no
    // _ORMH / split map / merged _H height provenance.
    bool ormHasSkinMask = false;
    MaterialOverrides ini;
};

// Ids for sidecar textures. Engine cache ids never reach this range.
constexpr std::uint64_t kSidecarCacheIdBase = 0xF5DC000000000000ull;

// Lookup cache. The sidecar folder (and any .zip/.upbr packs inside it) is indexed once
// (and again only after Clear()), so looking a texture up does no filesystem I/O unless a
// matching file has to be loaded.
class SidecarStore {
public:
    using LogFn = void (*)(const char*);
    // Receives a mip chain (BGRA8 or GPU block-compressed); returns false on upload failure.
    using UploadFn = std::function<bool(std::uint64_t cacheId, const SidecarTextureData& tex)>;

    explicit SidecarStore(LogFn log = nullptr);
    ~SidecarStore();

    // Optional UT2004 streaming. Resolve returns stock until the entire material is ready.
    // PumpUploads borrows the callback for this call only. A null map cancels a stale transfer.
    enum class TransferStatus { Pending, Ready, Failed };
    using StreamUploadFn = std::function<TransferStatus(std::uint64_t, const SidecarTextureData*,
                                                        bool clampU, bool clampV)>;
    void EnableStreaming(bool s3tcSupported);
    bool Streaming() const { return stream_ != nullptr; }
    bool PumpUploads(const StreamUploadFn& upload);

    // Overrides the default search locations. INI files are read in order.
    void Configure(std::filesystem::path root, std::vector<std::filesystem::path> iniFiles);

    // Feature gates applied during Resolve(). Call before the first Resolve() or call Clear().
    void SetPbrEnabled(bool enable) { if (!stream_) pbrEnabled_ = enable; }
    void SetDiffuseEnabled(bool enable) { if (!stream_) diffuseEnabled_ = enable; }
    void SetHeightEnabled(bool enable) { if (!stream_) heightEnabled_ = enable; }
    void SetS3tcUploadEnabled(bool enable) { if (!stream_) s3tcUploadEnabled_ = enable; }

    // False when there are no sidecar files, pack entries, or INI overrides at all.
    bool Active();

    const SidecarLookupResult* Find(std::uint64_t engineCacheId) const;
    // Loads (once per package.texture) and remembers the result, including "nothing found".
    const SidecarLookupResult& Resolve(std::uint64_t engineCacheId, const std::string& pkg,
                                       const std::string& tex, const UploadFn& upload,
                                       bool clampU = false, bool clampV = false);
    void Forget(std::uint64_t engineCacheId, bool lostUpload = false);
    void Clear();

private:
    struct Stream;
    std::unique_ptr<Stream> stream_;
    bool streamFailed_ = false;
    void Emit(const char* message) const;
    void ForgetNow(std::uint64_t id, bool lostUpload);
    const SidecarLookupResult& ResolveNow(std::uint64_t id, const std::string& pkg,
                                          const std::string& tex, const UploadFn& upload);
    static constexpr std::size_t kMaxPackCandidatesPerPath = 8;

    struct ZipMapEntry {
        std::size_t archiveIndex = 0;
        ZipEntryInfo entry;
    };

    void ConfigureFromEnvironment();
    void Load();
    void ScanArchive(const std::filesystem::path& archivePath, std::size_t& remainingBudget,
                     const MaterialsIni::InvalidBoolFn& invalidBool);
    bool HasMap(const std::string& pkg, const std::string& tex, std::string_view suffix) const;
    std::size_t MapRank(const std::string& pkg, const std::string& tex,
                        std::string_view suffix) const;
    bool LoadMap(const std::string& pkg, const std::string& tex, std::string_view suffix,
                 Image& out, std::size_t* outLoadedRank = nullptr) const;
    bool LoadGpuTexture(const std::string& pkg, const std::string& tex, std::string_view suffix,
                        std::uint8_t allowedCompressedMask, bool forceOpaqueZeroAlpha,
                        bool emissiveMode, SidecarTextureData& out,
                        std::size_t* outLoadedRank = nullptr, float cutoff = 0.5f) const;
    void LogFailure(const char* what, const char* error) const;

    struct CacheEntry {
        SidecarLookupResult result;
        std::string nameKey;
        std::uint64_t ticket = 0; // streaming generation for alias refresh
    };

    LogFn log_;
    bool configured_ = false;
    bool loaded_ = false;
    bool pbrEnabled_ = true;
    bool diffuseEnabled_ = true;
    bool heightEnabled_ = true;
    bool s3tcUploadEnabled_ = true;
    std::filesystem::path root_;
    std::vector<std::filesystem::path> iniFiles_;
    std::unordered_map<std::string, std::filesystem::path> files_; // loose files (highest priority)
    std::vector<std::filesystem::path> archives_;
    // .zip/.upbr candidates per path, ordered lowest -> highest archive priority.
    std::unordered_map<std::string, std::vector<ZipMapEntry>> zipFiles_;
    // Per-source INI tables, ordered lowest-priority pack -> highest-priority pack -> loose files.
    std::vector<MaterialsIni> inis_;
    enum class UploadState { Complete, Failed, Retry };
    struct NamedEntry {
        SidecarLookupResult result;
        UploadState state;
    };
    std::unordered_map<std::string, NamedEntry> byName_;
    struct SharedOrmEntry {
        std::uint64_t ormId = 0;
        std::uint8_t ormChannels = 0;
        bool ormHasSkinMask = false;
    };
    // Maps lower(pkg.tex) to that texture's OWN uploaded normal / ORM map (never following
    // NormalFrom / OrmFrom) so references share GPU cache ids with max depth 1 and no cycles.
    std::unordered_map<std::string, std::uint64_t> sharedNormalIds_;
    std::unordered_map<std::string, SharedOrmEntry> sharedOrm_;
    std::unordered_map<std::uint64_t, CacheEntry> byCacheId_;
    std::uint64_t nextId_ = kSidecarCacheIdBase;
};

} // namespace urgl
