// Player settings: [UrGLDrv.UrGLRenderDevice] in UT2004.ini / UrGLDrv.ini, overridden by
// URGL_* environment variables. No GL and no engine dependencies.
#pragma once

#include <filesystem>
#include <optional>
#include <string_view>
#include <vector>

namespace urgl {

struct Config {
    int msaa = 0; // 0, 2, 4, 8
    bool bloom = false;
    bool vsync = false;
    int anisotropy = 8; // 1..16
    bool sidecarPbr = true;
    bool sidecarDiffuse = true;
    bool streamSidecars = true;
    bool menuPreviewPbr = true; // studio PBR lighting for 3D UI/menu previews (SpinnyDude/SpinnyWeap)
    bool pom = false;
    float pomScale = 0.035f; // 0..0.1
    bool specularAA = true;
    bool skinScatter = true;
    bool ambientIbl = false;
    bool bicubicLightmaps = true;
    int toneMap = 0;                 // 0 = off, 1 = ACES filmic, 2 = AgX minimal fit, 3 = Neutral HDR
    float exposure = 1.0f;           // 0.1..8.0 (applied when toneMap != 0)
    bool alphaToCoverage = false;
    bool softParticles = false;      // depth-faded particle intersections
    float softParticleDepth = 24.0f; // 1.0..256.0 world/view units
    bool gtao = false;               // depth-based GTAO contact shadows
    float gtaoStrength = 0.75f;      // 0.0..1.5
    float gtaoRadius = 24.0f;        // 1.0..256.0 world/view units
    bool ssr = false;                // screen-space reflections (optional MRT gbuf)
    float ssrStrength = 1.0f;        // 0.0..1.0
    bool fxaa = false;               // HUD-protected FXAA
    float sharpen = 0.0f;            // 0.0..1.0 AMD FidelityFX CAS (0 = off)
    float bloomThreshold = 0.8f;     // 0.0..16.0
    float bloomIntensity = 0.5f;     // 0.0..4.0
    bool oneXBlending = false;       // UE1 1X lightmap blending (no 2X boost)
    int detailMax = 2;               // 1..3 UE1 detail texture cascade octaves
    // UE1 see-through HUD pictures cover what is behind them instead of only adding light.
    // Unset: what the game's own OpenGL renderer does (on for v469, off for v436).
    std::optional<bool> shaderAlphaHud{};
};

// Same contract as std::getenv; replaceable so tests need not touch the process environment.
using EnvFn = const char* (*)(const char*);
// Receives warnings about bad values; stderr when null.
using ConfigLogFn = void (*)(const char*);

// Reads a process switch using EnvValueEnables.
bool EnvFlagSet(const char* name);

// How URGL_* switches are read: trim whitespace, then reject empty values, "0", "false", "off" or "no".
bool EnvValueEnables(std::string_view value);

// Parses a trimmed boolean in either INI file. Invalid values leave out unchanged.
bool ParseIniBool(std::string_view s, bool& out);

// Applies the keys of the [UrGLDrv.UrGLRenderDevice] section; invalid values are ignored.
// Accepts ANSI, UTF-8 and UTF-16LE (with BOM) text.
void ParseConfigIni(std::string_view text, Config& config);

// Applies URGL_MSAA, URGL_BLOOM, URGL_VSYNC, URGL_ANISOTROPY and URGL_SIDECAR_PBR.
void ApplyConfigEnv(Config& config, EnvFn env = nullptr);

// Reads the INI files in order (missing or over 1 MB: skipped), then the environment.
Config LoadConfig(const std::vector<std::filesystem::path>& iniFiles, EnvFn env = nullptr,
                  ConfigLogFn log = nullptr);

// Searches next to this library, then the working directory and its System/ folder,
// then ~/.ut2004/System/ on Linux.
Config LoadConfig(ConfigLogFn log = nullptr);

#ifndef _WIN32
// The player's home folder by its real path; empty when there is none.
std::filesystem::path HomeDir();
#endif

} // namespace urgl
