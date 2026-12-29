// libFuzzer target for the image, INI, texture-name and .upbr/.zip pack parsers. The first
// byte picks the parser. Build from the repository root:
//   clang++ -std=c++20 -g -O1 -fsanitize=fuzzer,address,undefined -fno-sanitize-recover=all
//     tests/fuzz_parsers.cpp src/gl/sidecar_pbr.cpp src/gl/urgl_config.cpp -ldl -o fuzz_parsers
#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "../src/gl/sidecar_pbr.h"
#include "../src/gl/urgl_config.h"

namespace {

void Require(bool condition) {
    if (!condition) std::abort(); // not assert(): must survive NDEBUG
}

bool InRange(const std::optional<float>& v, float hi) {
    return !v || (std::isfinite(*v) && *v >= 0.0f && *v <= hi);
}

void CheckDecode(bool ok, const urgl::Image& img) {
    if (ok) {
        Require(img.width > 0 && img.height > 0);
        Require(img.width <= urgl::kMaxSidecarDimension);
        Require(img.height <= urgl::kMaxSidecarDimension);
        Require(img.bgra.size() ==
                static_cast<std::size_t>(img.width) * static_cast<std::size_t>(img.height) * 4u);
    } else {
        Require(img.width == 0 && img.height == 0 && img.bgra.empty());
    }
}

// Names in a pack become lookup keys: no way out of the pack, one kind of separator.
bool IsPlainEntryName(std::string_view name) {
    if (name.empty() || name.front() == '/') return false;
    if (name.find('\\') != std::string_view::npos) return false;
    if (name.find('\0') != std::string_view::npos) return false;
    for (std::size_t start = 0; start <= name.size();) {
        const std::size_t end = std::min(name.find('/', start), name.size());
        if (name.substr(start, end - start) == "..") return false;
        start = end + 1;
    }
    return true;
}

constexpr std::size_t kMaxUnpacked = 1u << 16;

} // namespace

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size) {
    if (size == 0) return 0;
    const unsigned which = data[0] % 8u;
    const std::uint8_t* body = data + 1;
    const std::size_t length = size - 1;
    const std::string_view text(reinterpret_cast<const char*>(body), length);

    switch (which) {
    case 0: {
        urgl::Image img;
        const bool ok = urgl::DecodeTGA(body, length, img);
        CheckDecode(ok, img);
        break;
    }
    case 1: {
        urgl::Image img;
        const bool ok = urgl::DecodeDDS(body, length, img);
        CheckDecode(ok, img);
        break;
    }
    case 2: {
        urgl::SidecarTextureData comp;
        if (urgl::ParseCompressedDDS(body, length, comp)) {
            Require(!comp.mips.empty() && comp.mips.size() <= 16u);
            Require(comp.mips[0].width > 0 && comp.mips[0].width <= urgl::kMaxSidecarDimension);
            Require(comp.mips[0].height > 0 && comp.mips[0].height <= urgl::kMaxSidecarDimension);
        }
        break;
    }
    case 3: {
        urgl::MaterialsIni ini;
        ini.Parse(text);
        const urgl::MaterialOverrides found = ini.Find("Pkg", "Skin");
        Require(InRange(found.roughness, 1.0f));
        Require(InRange(found.metallic, 1.0f));
        Require(InRange(found.normalStrength, 8.0f));
        Require(InRange(found.specularScale, 16.0f));
        Require(InRange(found.alphaCutout, 1.0f));
        break;
    }
    case 4: {
        urgl::Config config;
        urgl::ParseConfigIni(text, config);
        Require(config.msaa == 0 || config.msaa == 2 || config.msaa == 4 || config.msaa == 8);
        Require(config.anisotropy >= 1 && config.anisotropy <= 16);
        break;
    }
    case 5: {
        const std::string name(text); // null-terminated copy
        std::string pkg;
        std::string tex;
        if (urgl::ParseUTextureFullName(name.c_str(), pkg, tex)) {
            Require(!pkg.empty() && !tex.empty());
            Require(pkg.find_first_of(" /\\.") == std::string::npos);
            Require(tex.find_first_of(" /\\.") == std::string::npos);
        } else {
            Require(pkg.empty() && tex.empty());
        }
        break;
    }
    case 6: {
        std::vector<std::uint8_t> out;
        (void)urgl::InflateRaw(body, length, kMaxUnpacked, out);
        Require(out.size() <= kMaxUnpacked);
        break;
    }
    default: {
        std::vector<urgl::ZipEntryInfo> entries;
        if (!urgl::ParseZipCentralDirectory(body, length, entries)) break;
        for (const urgl::ZipEntryInfo& entry : entries) {
            Require(IsPlainEntryName(entry.name));
            std::vector<std::uint8_t> out;
            if (urgl::ExtractZipEntryFromMemory(body, length, entry, kMaxUnpacked, out)) {
                Require(out.size() == entry.uncompSize && out.size() <= kMaxUnpacked);
            }
        }
        break;
    }
    }
    return 0;
}
