#include "urgl_config.h"

#include <algorithm>
#include <charconv>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <set>
#include <string>
#include <system_error>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <dlfcn.h>
#endif

namespace urgl {

namespace fs = std::filesystem;

namespace {

constexpr std::uintmax_t kMaxIniBytes = 1024u * 1024u;

std::string Lower(std::string_view s) {
    std::string out(s);
    for (char& c : out) {
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    }
    return out;
}

std::string_view Trim(std::string_view s) {
    const auto space = [](char c) { return c == ' ' || (c >= '\t' && c <= '\r'); };
    while (!s.empty() && space(s.front())) s.remove_prefix(1);
    while (!s.empty() && space(s.back())) s.remove_suffix(1);
    return s;
}

bool ParseInt(std::string_view s, int& out) {
    int value = 0;
    const auto res = std::from_chars(s.data(), s.data() + s.size(), value);
    if (res.ec != std::errc{} || res.ptr != s.data() + s.size()) return false;
    out = value;
    return true;
}

bool ParseFloat(std::string_view s, float& out) {
    if (!s.empty() && s.front() == '+') {
        s.remove_prefix(1);
        if (s.empty() || s.front() == '-') return false;
    }
    float value = 0.0f;
    const auto res = std::from_chars(s.data(), s.data() + s.size(), value);
    if (res.ec != std::errc{} || res.ptr != s.data() + s.size() || !std::isfinite(value)) {
        return false;
    }
    out = value;
    return true;
}

// Unreal saves an INI as UTF-16LE once it holds non-ANSI text. The settings are all ASCII.
std::string NarrowUtf16(std::string_view text) {
    std::string out;
    out.reserve(text.size() / 2);
    for (std::size_t i = 2; i + 1 < text.size(); i += 2) {
        out.push_back(text[i + 1] == '\0' ? text[i] : '?');
    }
    return out;
}

bool ReadIni(const fs::path& path, std::string& out) {
    std::error_code ec;
    const std::uintmax_t size = fs::file_size(path, ec);
    if (ec || size == 0 || size > kMaxIniBytes) return false;
    std::ifstream in(path, std::ios::binary);
    if (!in) return false;
    out.resize(static_cast<std::size_t>(size));
    in.read(out.data(), static_cast<std::streamsize>(out.size()));
    return in.gcount() == static_cast<std::streamsize>(out.size());
}

// Folder holding this DLL / .so; empty when unknown.
fs::path ModuleDir() {
#ifdef _WIN32
    HMODULE module = nullptr;
    wchar_t path[MAX_PATH];
    if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                                GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                            reinterpret_cast<LPCWSTR>(&ModuleDir), &module)) {
        return {};
    }
    const DWORD length = GetModuleFileNameW(module, path, MAX_PATH);
    if (length == 0 || length >= MAX_PATH) return {};
    return fs::path(path).parent_path();
#else
    Dl_info info{};
    if (!dladdr(reinterpret_cast<const void*>(&ModuleDir), &info) || !info.dli_fname) return {};
    return fs::path(info.dli_fname).parent_path();
#endif
}

bool SamePath(const fs::path& a, const fs::path& b) {
    if (a == b) return true;
    std::error_code ec;
    return fs::equivalent(a, b, ec) && !ec;
}

void AppendUniqueIni(std::vector<fs::path>& inis, const fs::path& candidate) {
    if (candidate.empty()) return;
    std::error_code ec;
    if (!fs::is_regular_file(candidate, ec) || ec) return;
    for (const fs::path& existing : inis) {
        if (SamePath(existing, candidate)) return;
    }
    inis.push_back(candidate);
}

fs::path FindIni(const fs::path& moduleDir, const char* name) {
    std::error_code ec;
    if (!moduleDir.empty() && fs::is_regular_file(moduleDir / name, ec) && !ec) {
        return moduleDir / name;
    }
    if (fs::is_regular_file(name, ec) && !ec) return name;
    return fs::path("System") / name;
}

} // namespace

bool ParseIniBool(std::string_view s, bool& out) {
    const std::string v = Lower(s);
    if (v == "1" || v == "true" || v == "yes" || v == "on") out = true;
    else if (v == "0" || v == "false" || v == "no" || v == "off") out = false;
    else return false;
    return true;
}

bool EnvValueEnables(std::string_view value) {
    const std::string v = Lower(Trim(value));
    return !v.empty() && v != "0" && v != "false" && v != "off" && v != "no";
}

bool EnvFlagSet(const char* name) {
    const char* value = std::getenv(name);
    return value && EnvValueEnables(value);
}

namespace {

void ParseConfigIni(std::string_view text, Config& config, std::set<std::string>& warned,
                    ConfigLogFn log) {
    // Old installations can store the INI as UTF-16. Keep the converted buffer
    // alive until the parser has finished using the views into it.
    std::string narrowed;
    if (text.substr(0, 2) == "\xFF\xFE") {
        narrowed = NarrowUtf16(text);
        text = narrowed;
    } else if (text.substr(0, 3) == "\xEF\xBB\xBF") {
        text.remove_prefix(3);
    }
    // Several renderers can share one INI and use identical key names.
    // Only apply a setting while the UrGLDrv section is active.
    bool inSection = false;
    while (!text.empty()) {
        const std::size_t eol = text.find('\n');
        std::string_view line = text.substr(0, eol);
        text.remove_prefix(eol == std::string_view::npos ? text.size() : eol + 1);
        line = Trim(line.substr(0, line.find(';')));
        if (line.empty()) continue;
        if (line.front() == '[') {
            inSection = line.back() == ']' &&
                        Lower(Trim(line.substr(1, line.size() - 2))) == "urgldrv.urglrenderdevice";
            continue;
        }
        const std::size_t eq = line.find('=');
        if (!inSection || eq == std::string_view::npos) continue;
        const std::string key = Lower(Trim(line.substr(0, eq)));
        const std::string_view value = Trim(line.substr(eq + 1));
        const auto parseBool = [&](auto& setting) {
            bool parsed = false;
            if (ParseIniBool(value, parsed)) {
                setting = parsed;
            } else if (warned.insert(key).second) {
                const std::string message =
                    "UrGLDrv: invalid INI boolean for " + key + "; keeping previous value";
                if (log) log(message.c_str());
                else std::fprintf(stderr, "%s\n", message.c_str());
            }
        };
        int n = 0;
        float f = 0.0f;
        if (key == "msaa") {
            if (ParseInt(value, n) && (n == 0 || n == 2 || n == 4 || n == 8)) config.msaa = n;
        } else if (key == "anisotropy") {
            if (ParseInt(value, n) && n >= 1 && n <= 16) config.anisotropy = n;
        } else if (key == "bloom") {
            parseBool(config.bloom);
        } else if (key == "bloomthreshold") {
            if (ParseFloat(value, f)) config.bloomThreshold = std::clamp(f, 0.0f, 16.0f);
        } else if (key == "bloomintensity") {
            if (ParseFloat(value, f)) config.bloomIntensity = std::clamp(f, 0.0f, 4.0f);
        } else if (key == "usevsync") {
            parseBool(config.vsync);
        } else if (key == "sidecarpbr") {
            parseBool(config.sidecarPbr);
        } else if (key == "sidecardiffuse") {
            parseBool(config.sidecarDiffuse);
        } else if (key == "streamsidecars") {
            parseBool(config.streamSidecars);
        } else if (key == "menupreviewpbr") {
            parseBool(config.menuPreviewPbr);
        } else if (key == "pom") {
            parseBool(config.pom);
        } else if (key == "pomscale") {
            if (ParseFloat(value, f)) config.pomScale = std::clamp(f, 0.0f, 0.1f);
        } else if (key == "specularaa") {
            parseBool(config.specularAA);
        } else if (key == "skinscatter") {
            parseBool(config.skinScatter);
        } else if (key == "ambientibl") {
            parseBool(config.ambientIbl);
        } else if (key == "bicubiclightmaps") {
            parseBool(config.bicubicLightmaps);
        } else if (key == "tonemap") {
            if (ParseInt(value, n) && n >= 0 && n <= 3) config.toneMap = n;
        } else if (key == "exposure") {
            if (ParseFloat(value, f)) config.exposure = std::clamp(f, 0.1f, 8.0f);
        } else if (key == "alphatocoverage") {
            parseBool(config.alphaToCoverage);
        } else if (key == "softparticles") {
            parseBool(config.softParticles);
        } else if (key == "softparticledepth") {
            if (ParseFloat(value, f)) config.softParticleDepth = std::clamp(f, 1.0f, 256.0f);
        } else if (key == "gtao") {
            parseBool(config.gtao);
        } else if (key == "gtaostrength") {
            if (ParseFloat(value, f)) config.gtaoStrength = std::clamp(f, 0.0f, 1.5f);
        } else if (key == "gtaoradius") {
            if (ParseFloat(value, f)) config.gtaoRadius = std::clamp(f, 1.0f, 256.0f);
        } else if (key == "ssr") {
            parseBool(config.ssr);
        } else if (key == "ssrstrength") {
            if (ParseFloat(value, f)) config.ssrStrength = std::clamp(f, 0.0f, 1.0f);
        } else if (key == "fxaa") {
            parseBool(config.fxaa);
        } else if (key == "sharpen") {
            if (ParseFloat(value, f)) config.sharpen = std::clamp(f, 0.0f, 1.0f);
        } else if (key == "onexblending") {
            parseBool(config.oneXBlending);
        } else if (key == "detailmax") {
            if (ParseInt(value, n)) config.detailMax = std::clamp(n, 1, 3);
        } else if (key == "shaderalphahud") {
            parseBool(config.shaderAlphaHud);
        }
    }
}

} // namespace

void ParseConfigIni(std::string_view text, Config& config) {
    std::set<std::string> warned;
    ParseConfigIni(text, config, warned, nullptr);
}

void ApplyConfigEnv(Config& config, EnvFn env) {
    const auto get = [env](const char* name) -> std::string_view {
        const char* value = env ? env(name) : std::getenv(name);
        return value ? Trim(value) : std::string_view{};
    };
    if (const auto v = get("URGL_MSAA"); !v.empty()) {
        int n = 0;
        if (ParseInt(v, n) && (n == 0 || n == 2 || n == 4 || n == 8)) config.msaa = n;
    }
    if (const auto v = get("URGL_BLOOM"); !v.empty()) config.bloom = EnvValueEnables(v);
    if (const auto v = get("URGL_BLOOM_THRESHOLD"); !v.empty()) {
        float f = 0.0f;
        if (ParseFloat(v, f)) config.bloomThreshold = std::clamp(f, 0.0f, 16.0f);
    }
    if (const auto v = get("URGL_BLOOM_INTENSITY"); !v.empty()) {
        float f = 0.0f;
        if (ParseFloat(v, f)) config.bloomIntensity = std::clamp(f, 0.0f, 4.0f);
    }
    if (const auto v = get("URGL_VSYNC"); !v.empty()) config.vsync = EnvValueEnables(v);
    if (const auto v = get("URGL_ANISOTROPY"); !v.empty()) {
        int n = 0;
        if (ParseInt(v, n)) config.anisotropy = std::clamp(n, 1, 16);
    }
    if (const auto v = get("URGL_SIDECAR_PBR"); !v.empty()) config.sidecarPbr = EnvValueEnables(v);
    if (const auto v = get("URGL_SIDECAR_DIFFUSE"); !v.empty())
        config.sidecarDiffuse = EnvValueEnables(v);
    if (const auto v = get("URGL_STREAM_SIDECARS"); !v.empty())
        config.streamSidecars = EnvValueEnables(v);
    if (const auto v = get("URGL_MENU_PREVIEW_PBR"); !v.empty())
        config.menuPreviewPbr = EnvValueEnables(v);
    if (const auto v = get("URGL_POM"); !v.empty()) config.pom = EnvValueEnables(v);
    if (const auto v = get("URGL_POM_SCALE"); !v.empty()) {
        float f = 0.0f;
        if (ParseFloat(v, f)) config.pomScale = std::clamp(f, 0.0f, 0.1f);
    }
    if (const auto v = get("URGL_SPECULAR_AA"); !v.empty()) config.specularAA = EnvValueEnables(v);
    if (const auto v = get("URGL_SKIN_SCATTER"); !v.empty())
        config.skinScatter = EnvValueEnables(v);
    if (const auto v = get("URGL_AMBIENT_IBL"); !v.empty()) config.ambientIbl = EnvValueEnables(v);
    if (const auto v = get("URGL_BICUBIC_LIGHTMAPS"); !v.empty())
        config.bicubicLightmaps = EnvValueEnables(v);
    if (const auto v = get("URGL_TONEMAP"); !v.empty()) {
        int n = 0;
        if (ParseInt(v, n) && n >= 0 && n <= 3) config.toneMap = n;
    }
    if (const auto v = get("URGL_EXPOSURE"); !v.empty()) {
        float f = 0.0f;
        if (ParseFloat(v, f)) config.exposure = std::clamp(f, 0.1f, 8.0f);
    }
    if (const auto v = get("URGL_ALPHA_TO_COVERAGE"); !v.empty())
        config.alphaToCoverage = EnvValueEnables(v);
    if (const auto v = get("URGL_SOFT_PARTICLES"); !v.empty())
        config.softParticles = EnvValueEnables(v);
    if (const auto v = get("URGL_SOFT_PARTICLE_DEPTH"); !v.empty()) {
        float f = 0.0f;
        if (ParseFloat(v, f)) config.softParticleDepth = std::clamp(f, 1.0f, 256.0f);
    }
    if (const auto v = get("URGL_GTAO"); !v.empty()) config.gtao = EnvValueEnables(v);
    if (const auto v = get("URGL_GTAO_STRENGTH"); !v.empty()) {
        float f = 0.0f;
        if (ParseFloat(v, f)) config.gtaoStrength = std::clamp(f, 0.0f, 1.5f);
    }
    if (const auto v = get("URGL_GTAO_RADIUS"); !v.empty()) {
        float f = 0.0f;
        if (ParseFloat(v, f)) config.gtaoRadius = std::clamp(f, 1.0f, 256.0f);
    }
    if (const auto v = get("URGL_SSR"); !v.empty()) config.ssr = EnvValueEnables(v);
    if (const auto v = get("URGL_SSR_STRENGTH"); !v.empty()) {
        float f = 0.0f;
        if (ParseFloat(v, f)) config.ssrStrength = std::clamp(f, 0.0f, 1.0f);
    }
    if (const auto v = get("URGL_FXAA"); !v.empty()) config.fxaa = EnvValueEnables(v);
    if (const auto v = get("URGL_SHARPEN"); !v.empty()) {
        float f = 0.0f;
        if (ParseFloat(v, f)) config.sharpen = std::clamp(f, 0.0f, 1.0f);
    }
    if (const auto v = get("URGL_ONE_X_BLENDING"); !v.empty())
        config.oneXBlending = EnvValueEnables(v);
    if (const auto v = get("URGL_SHADER_ALPHA_HUD"); !v.empty())
        config.shaderAlphaHud = EnvValueEnables(v);
    if (const auto v = get("URGL_DETAIL_MAX"); !v.empty()) {
        int n = 0;
        if (ParseInt(v, n)) config.detailMax = std::clamp(n, 1, 3);
    }
}

Config LoadConfig(const std::vector<fs::path>& iniFiles, EnvFn env, ConfigLogFn log) {
    Config config;
    // No exception may escape into the engine; an unreadable file leaves the defaults.
    try {
        std::set<std::string> warned;
        for (const fs::path& ini : iniFiles) {
            std::string text;
            if (ReadIni(ini, text)) ParseConfigIni(text, config, warned, log);
        }
    } catch (...) {
    }
    ApplyConfigEnv(config, env);
    return config;
}

#ifndef _WIN32
fs::path HomeDir() {
    const char* home = std::getenv("HOME");
    if (!home || !*home) return {};
    std::error_code ec;
    fs::path dir = fs::canonical(home, ec);
    return ec ? fs::path{} : dir;
}
#endif

Config LoadConfig(ConfigLogFn log) {
    std::vector<fs::path> inis;
    try {
        const fs::path dir = ModuleDir();
        AppendUniqueIni(inis, FindIni(dir, "UT2004.ini"));
#ifndef _WIN32
        const fs::path home = HomeDir();
        if (!home.empty()) AppendUniqueIni(inis, home / ".ut2004" / "System" / "UT2004.ini");
#endif
        AppendUniqueIni(inis, FindIni(dir, "UrGLDrv.ini"));
#ifndef _WIN32
        // Overlay user-home UrGLDrv.ini after shipping System/UrGLDrv.ini.
        if (!home.empty()) AppendUniqueIni(inis, home / ".ut2004" / "System" / "UrGLDrv.ini");
#endif
    } catch (...) {
    }
    return LoadConfig(inis, nullptr, log);
}

} // namespace urgl
