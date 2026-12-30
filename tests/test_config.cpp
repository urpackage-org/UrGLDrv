// Settings: INI parsing and environment precedence. Files live in a fresh temp directory.
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <map>
#include <string>

#include "test_temp_dir.h"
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

std::map<std::string, std::string> gEnv;

const char* FakeEnv(const char* name) {
    const auto it = gEnv.find(name);
    return it == gEnv.end() ? nullptr : it->second.c_str();
}

std::string gLogged;
void Keep(const char* line) { gLogged.append(line).push_back('\n'); }

void TestParse() {
    Config c;
    CHECK(!c.alphaToCoverage);
    CHECK(c.msaa == 0 && !c.bloom && !c.vsync && c.anisotropy == 8 && c.sidecarPbr &&
          c.sidecarDiffuse && c.streamSidecars && c.menuPreviewPbr && !c.pom && c.pomScale > 0.034f &&
          c.pomScale < 0.036f &&
          c.specularAA && c.skinScatter && !c.ambientIbl && c.bicubicLightmaps &&
          c.toneMap == 0 && c.exposure > 0.99f && c.exposure < 1.01f && !c.softParticles &&
          c.softParticleDepth > 23.9f && c.softParticleDepth < 24.1f && !c.gtao &&
          c.gtaoStrength > 0.74f && c.gtaoStrength < 0.76f && c.gtaoRadius > 23.9f &&
          c.gtaoRadius < 24.1f && !c.ssr && c.ssrStrength > 0.99f && c.ssrStrength < 1.01f &&
          !c.fxaa && c.sharpen == 0.0f && c.bloomThreshold > 0.79f && c.bloomThreshold < 0.81f &&
          c.bloomIntensity > 0.49f && c.bloomIntensity < 0.51f && !c.oneXBlending &&
          c.detailMax == 2 && !c.shaderAlphaHud.has_value());

    ParseConfigIni("\xEF\xBB\xBF[Engine.Engine]\r\nMSAA=8\r\n[ urgldrv.URGLRENDERDEVICE ]\r\n"
                   "; comment\r\nMSAA = 4\r\nBloom=True\r\nBloomThreshold=1.25\r\n"
                   "BloomIntensity=0.35\r\nUseVSync=1\r\nAnisotropy=16\r\n"
                   "SidecarPBR=false\r\nSidecarDiffuse=false\r\nStreamSidecars=false\r\nMenuPreviewPBR=false\r\n"
                   "POM=true\r\nPOMScale=0.05\r\n"
                   "SpecularAA=0\r\nSkinScatter=false\r\nAmbientIBL=1\r\n"
                   "BicubicLightmaps=false\r\nToneMap=3\r\nExposure=1.75\r\n"
                   "SoftParticles=true\r\nSoftParticleDepth=48.5\r\n"
                   "GTAO=true\r\nGTAOStrength=1.2\r\nGTAORadius=36.0\r\n"
                   "SSR=1\r\nSSRStrength=0.65\r\nFXAA=true\r\nSharpen=0.45\r\n"
                   "OneXBlending=true\r\nDetailMax=3\r\nShaderAlphaHUD=False\r\n"
                   "[Other]\r\nMSAA=2\r\n",
                   c);
    CHECK(c.msaa == 4 && c.bloom && c.bloomThreshold > 1.24f && c.bloomThreshold < 1.26f &&
          c.bloomIntensity > 0.34f && c.bloomIntensity < 0.36f && c.vsync && c.anisotropy == 16 &&
          !c.sidecarPbr && !c.sidecarDiffuse && !c.streamSidecars && !c.menuPreviewPbr && c.pom &&
          c.pomScale > 0.049f &&
          c.pomScale < 0.051f && !c.specularAA && !c.skinScatter && c.ambientIbl &&
          !c.bicubicLightmaps && c.toneMap == 3 && c.exposure > 1.74f && c.exposure < 1.76f &&
          c.softParticles && c.softParticleDepth > 48.4f && c.softParticleDepth < 48.6f &&
          c.gtao && c.gtaoStrength > 1.19f && c.gtaoStrength < 1.21f && c.gtaoRadius > 35.9f &&
          c.gtaoRadius < 36.1f && c.ssr && c.ssrStrength > 0.64f && c.ssrStrength < 0.66f &&
          c.fxaa && c.sharpen > 0.44f && c.sharpen < 0.46f && c.oneXBlending &&
          c.detailMax == 3 && c.shaderAlphaHud == false);

    // Invalid values leave the current setting alone; out-of-range floats clamp to bounds.
    ParseConfigIni("[UrGLDrv.UrGLRenderDevice]\nMSAA=3\nBloom=maybe\n"
                   "MenuPreviewPBR=maybe\n"
                   "BloomThreshold=nan\nBloomThreshold=99.0\nBloomIntensity=inf\n"
                   "BloomIntensity=9.0\nAnisotropy=17\n"
                   "Anisotropy=0\nAnisotropy=4x\nPOMScale=nan\nPOMScale=9.0\n"
                   "ToneMap=4\nToneMap=-1\nToneMap=aces\nExposure=nan\nExposure=20.0\n"
                   "SoftParticles=maybe\nSoftParticleDepth=inf\nSoftParticleDepth=0.25\n"
                   "GTAO=maybe\nGTAOStrength=nan\nGTAOStrength=5.0\nGTAORadius=bad\n"
                   "GTAORadius=999.0\nSSR=nope\nSSRStrength=inf\nSSRStrength=-2.0\n"
                   "FXAA=maybe\nSharpen=nan\nSharpen=3.0\n"
                   "OneXBlending=maybe\nDetailMax=0\nDetailMax=bad\nShaderAlphaHUD=maybe\n",
                   c);
    CHECK(c.msaa == 4 && c.bloom && !c.menuPreviewPbr &&
          c.bloomThreshold >= 15.99f && c.bloomThreshold <= 16.01f &&
          c.bloomIntensity >= 3.99f && c.bloomIntensity <= 4.01f && c.anisotropy == 16 &&
          c.pomScale > 0.099f && c.pomScale <= 0.1001f && c.toneMap == 3 && c.exposure > 7.99f &&
          c.exposure <= 8.001f && c.softParticles && c.softParticleDepth >= 0.999f &&
          c.softParticleDepth <= 1.001f && c.gtao && c.gtaoStrength >= 1.499f &&
          c.gtaoStrength <= 1.501f && c.gtaoRadius >= 255.9f && c.gtaoRadius <= 256.1f &&
          c.ssr && c.ssrStrength == 0.0f && c.fxaa && c.sharpen >= 0.999f && c.sharpen <= 1.001f &&
          c.oneXBlending && c.detailMax == 1 && c.shaderAlphaHud == false);

    std::string wide = "\xFF\xFE";
    for (const char ch : std::string("[UrGLDrv.UrGLRenderDevice]\r\nMSAA=8\r\n")) {
        wide.push_back(ch);
        wide.push_back('\0');
    }
    ParseConfigIni(wide, c);
    CHECK(c.msaa == 8);
}

void TestIniValues() {
    Config c;
    ParseConfigIni("[UrGLDrv.UrGLRenderDevice]\nBloom= YeS ; comment\nUseVSync=oN\n"
                   "SidecarPBR=nO\nSidecarDiffuse=OfF\n",
                   c);
    CHECK(c.bloom && c.vsync && !c.sidecarPbr && !c.sidecarDiffuse);

    ParseConfigIni("[UrGLDrv.UrGLRenderDevice]\nBloom=no\nBloom=unknown\nBloom=\n"
                   "SidecarPBR=maybe\nSidecarPBR=on\nSidecarDiffuse=maybe\n",
                   c);
    CHECK(!c.bloom && c.sidecarPbr && !c.sidecarDiffuse);

    ParseConfigIni("[UrGLDrv.UrGLRenderDevice]\nShaderAlphaHUD=maybe\n", c);
    CHECK(!c.shaderAlphaHud.has_value());
    ParseConfigIni("[UrGLDrv.UrGLRenderDevice]\nShaderAlphaHUD=True\n", c);
    CHECK(c.shaderAlphaHud == true);

    for (const std::string value : {"4x", "", "nan", "inf", "+-0.5",
                                    "9999999999999999999999999999999999999999"}) {
        Config defaults;
        ParseConfigIni("[UrGLDrv.UrGLRenderDevice]\nDetailMax=" + value + "\nExposure=" + value, defaults);
        CHECK(defaults.detailMax == 2 && defaults.exposure == 1.0f);
    }
    ParseConfigIni("[UrGLDrv.UrGLRenderDevice]\nExposure=+1.5\n", c);
    CHECK(c.exposure == 1.5f);
}

int SetEnv(const char* name, const char* value) {
#if defined(_WIN32)
    return _putenv_s(name, value ? value : "");
#else
    return value ? setenv(name, value, 1) : unsetenv(name);
#endif
}

void TestEnv() {
    Config c{4, true, true, 16, false};
    gEnv.clear();
    ApplyConfigEnv(c, &FakeEnv);
    CHECK(c.msaa == 4 && c.bloom && c.vsync && c.anisotropy == 16 && !c.sidecarPbr);

    c.anisotropy = 4;
    gEnv = {{"URGL_MSAA", "0"}, {"URGL_BLOOM", "0"}, {"URGL_VSYNC", "false"},
            {"URGL_ANISOTROPY", "99"}, {"URGL_SIDECAR_PBR", "1"}};
    ApplyConfigEnv(c, &FakeEnv);
    CHECK(c.msaa == 0 && !c.bloom && !c.vsync && c.anisotropy == 16 && c.sidecarPbr);

    c.bloom = c.vsync = true;
    gEnv = {{"URGL_MSAA", " 4 "}, {"URGL_BLOOM", "0 "}, {"URGL_VSYNC", "false "}};
    ApplyConfigEnv(c, &FakeEnv);
    CHECK(c.msaa == 4 && !c.bloom && !c.vsync);
    for (const char* value : {"false", "off", "no", "  ", " 0 ", "", " OFF "}) {
        CHECK(SetEnv("URGL_TEST_FLAG", value) == 0);
        CHECK(!EnvFlagSet("URGL_TEST_FLAG"));
    }
    CHECK(SetEnv("URGL_TEST_FLAG", " yes ") == 0 && EnvFlagSet("URGL_TEST_FLAG"));
    CHECK(SetEnv("URGL_TEST_FLAG", nullptr) == 0);

    // Empty counts as unset.
    gEnv = {{"URGL_BLOOM", ""}, {"URGL_ANISOTROPY", "junk"}};
    ApplyConfigEnv(c, &FakeEnv);
    CHECK(!c.bloom && c.anisotropy == 16);

    // Phase 3.2 env overrides.
    c.streamSidecars = true;
    gEnv = {{"URGL_STREAM_SIDECARS", "off"}, {"URGL_SIDECAR_DIFFUSE", "0"}, {"URGL_POM", "1"}, {"URGL_POM_SCALE", "0.08"},
            {"URGL_SPECULAR_AA", "false"}, {"URGL_SKIN_SCATTER", "off"},
            {"URGL_AMBIENT_IBL", "yes"},   {"URGL_BICUBIC_LIGHTMAPS", "0"}};
    ApplyConfigEnv(c, &FakeEnv);
    CHECK(!c.streamSidecars && !c.sidecarDiffuse && c.pom && c.pomScale > 0.079f && c.pomScale < 0.081f &&
          !c.specularAA && !c.skinScatter && c.ambientIbl && !c.bicubicLightmaps);
    gEnv = {{"URGL_POM_SCALE", "-5.0"}};
    ApplyConfigEnv(c, &FakeEnv);
    CHECK(c.pomScale == 0.0f);
    gEnv = {{"URGL_POM_SCALE", "notanumber"}};
    ApplyConfigEnv(c, &FakeEnv);
    CHECK(c.pomScale == 0.0f);

    // Phase 3.3 env overrides.
    gEnv = {{"URGL_TONEMAP", "1"}, {"URGL_EXPOSURE", "2.5"},
            {"URGL_SOFT_PARTICLES", "true"}, {"URGL_SOFT_PARTICLE_DEPTH", "64"}};
    ApplyConfigEnv(c, &FakeEnv);
    CHECK(c.toneMap == 1 && c.exposure > 2.49f && c.exposure < 2.51f &&
          c.softParticles && c.softParticleDepth > 63.9f && c.softParticleDepth < 64.1f);
    gEnv = {{"URGL_TONEMAP", "9"}, {"URGL_EXPOSURE", "0.01"},
            {"URGL_SOFT_PARTICLES", "0"}, {"URGL_SOFT_PARTICLE_DEPTH", "999"}};
    ApplyConfigEnv(c, &FakeEnv);
    CHECK(c.toneMap == 1 && c.exposure >= 0.099f && c.exposure <= 0.101f &&
          !c.softParticles && c.softParticleDepth >= 255.9f && c.softParticleDepth <= 256.1f);
    gEnv = {{"URGL_TONEMAP", "3"}, {"URGL_EXPOSURE", "bad"}, {"URGL_SOFT_PARTICLE_DEPTH", "bad"},
            {"URGL_BLOOM_THRESHOLD", "1.5"}, {"URGL_BLOOM_INTENSITY", "0.4"}};
    ApplyConfigEnv(c, &FakeEnv);
    CHECK(c.toneMap == 3 && c.exposure >= 0.099f && c.exposure <= 0.101f &&
          c.softParticleDepth >= 255.9f && c.softParticleDepth <= 256.1f &&
          c.bloomThreshold > 1.49f && c.bloomThreshold < 1.51f &&
          c.bloomIntensity > 0.39f && c.bloomIntensity < 0.41f);
    gEnv = {{"URGL_TONEMAP", "4"}, {"URGL_BLOOM_THRESHOLD", "-2.0"},
            {"URGL_BLOOM_INTENSITY", "12.0"}};
    ApplyConfigEnv(c, &FakeEnv);
    CHECK(c.toneMap == 3 && c.bloomThreshold == 0.0f &&
          c.bloomIntensity >= 3.99f && c.bloomIntensity <= 4.01f);
    gEnv = {{"URGL_BLOOM_THRESHOLD", "bad"}, {"URGL_BLOOM_INTENSITY", "bad"}};
    ApplyConfigEnv(c, &FakeEnv);
    CHECK(c.bloomThreshold == 0.0f && c.bloomIntensity >= 3.99f && c.bloomIntensity <= 4.01f);

    // Phase 3.4 env overrides.
    gEnv = {{"URGL_GTAO", "1"},          {"URGL_GTAO_STRENGTH", "1.1"},
            {"URGL_GTAO_RADIUS", "48"},  {"URGL_SSR", "true"},
            {"URGL_SSR_STRENGTH", "0.7"},{"URGL_FXAA", "yes"},
            {"URGL_SHARPEN", "0.35"}};
    ApplyConfigEnv(c, &FakeEnv);
    CHECK(c.gtao && c.gtaoStrength > 1.09f && c.gtaoStrength < 1.11f &&
          c.gtaoRadius > 47.9f && c.gtaoRadius < 48.1f && c.ssr &&
          c.ssrStrength > 0.69f && c.ssrStrength < 0.71f && c.fxaa &&
          c.sharpen > 0.34f && c.sharpen < 0.36f);
    gEnv = {{"URGL_GTAO", "0"},           {"URGL_GTAO_STRENGTH", "-1.0"},
            {"URGL_GTAO_RADIUS", "0.1"},  {"URGL_SSR", "off"},
            {"URGL_SSR_STRENGTH", "9.0"}, {"URGL_FXAA", "false"},
            {"URGL_SHARPEN", "-0.5"}};
    ApplyConfigEnv(c, &FakeEnv);
    CHECK(!c.gtao && c.gtaoStrength == 0.0f && c.gtaoRadius >= 0.999f && c.gtaoRadius <= 1.001f &&
          !c.ssr && c.ssrStrength >= 0.999f && c.ssrStrength <= 1.001f && !c.fxaa &&
          c.sharpen == 0.0f);
    gEnv = {{"URGL_GTAO_STRENGTH", "bad"}, {"URGL_GTAO_RADIUS", "bad"},
            {"URGL_SSR_STRENGTH", "bad"},  {"URGL_SHARPEN", "bad"}};
    ApplyConfigEnv(c, &FakeEnv);
    CHECK(c.gtaoStrength == 0.0f && c.gtaoRadius >= 0.999f && c.gtaoRadius <= 1.001f &&
          c.ssrStrength >= 0.999f && c.sharpen == 0.0f);

    // UE1 OneXBlending, DetailMax and ShaderAlphaHUD env overrides.
    gEnv = {{"URGL_ONE_X_BLENDING", "1"}, {"URGL_DETAIL_MAX", "3"}, {"URGL_MENU_PREVIEW_PBR", "0"}};
    ApplyConfigEnv(c, &FakeEnv);
    CHECK(c.oneXBlending && c.detailMax == 3 && !c.menuPreviewPbr && !c.shaderAlphaHud.has_value());
    gEnv = {{"URGL_ONE_X_BLENDING", "off"}, {"URGL_DETAIL_MAX", "99"}, {"URGL_MENU_PREVIEW_PBR", "yes"}};
    ApplyConfigEnv(c, &FakeEnv);
    CHECK(!c.oneXBlending && c.detailMax == 3 && c.menuPreviewPbr);
    gEnv = {{"URGL_DETAIL_MAX", "-5"}, {"URGL_SHADER_ALPHA_HUD", "off"}};
    ApplyConfigEnv(c, &FakeEnv);
    CHECK(c.detailMax == 1 && c.shaderAlphaHud == false);
    gEnv = {{"URGL_DETAIL_MAX", "bad"}, {"URGL_SHADER_ALPHA_HUD", "1"}};
    ApplyConfigEnv(c, &FakeEnv);
    CHECK(c.detailMax == 1 && c.shaderAlphaHud == true);
}

void TestLoad(const fs::path& dir) {
    std::ofstream(dir / "UT2004.ini")
        << "[UrGLDrv.UrGLRenderDevice]\nMSAA=2\nBloom=True\nUseVSync=maybe\n";
    std::ofstream(dir / "UrGLDrv.ini") << "[UrGLDrv.UrGLRenderDevice]\nMSAA=8\nusevsync=maybe\n";
    std::ofstream(dir / "Huge.ini")
        << "[UrGLDrv.UrGLRenderDevice]\nUseVSync=1\n" << std::string(1024 * 1024, ';');

    gEnv.clear();
    Config c = LoadConfig({dir / "UT2004.ini", dir / "UrGLDrv.ini", dir / "Huge.ini",
                           dir / "missing.ini"},
                          &FakeEnv);
    CHECK(c.msaa == 8 && c.bloom && !c.vsync);

    // A bad switch is reported once, in the game's log.
    gLogged.clear();
    LoadConfig({dir / "UT2004.ini", dir / "UrGLDrv.ini"}, &FakeEnv, &Keep);
    CHECK(gLogged == "UrGLDrv: invalid INI boolean for usevsync; keeping previous value\n");

    gEnv = {{"URGL_MSAA", "4"}};
    c = LoadConfig({dir / "UT2004.ini", dir / "UrGLDrv.ini"}, &FakeEnv);
    CHECK(c.msaa == 4 && c.bloom);

    const auto coverageIni = dir / "Coverage.ini";
    for (const char* value : {"True", "False", "Yes", "No"}) {
        const bool enabled = value[0] == 'T' || value[0] == 'Y';
        std::ofstream(coverageIni) << "[UrGLDrv.UrGLRenderDevice]\nAlphaToCoverage="
                                   << (enabled ? "False" : "True") << "\nAlphaToCoverage=" << value;
        gEnv.clear();
        CHECK(LoadConfig({coverageIni}, &FakeEnv).alphaToCoverage == enabled);
        gEnv = {{"URGL_ALPHA_TO_COVERAGE", enabled ? "0" : "1"}};
        CHECK(LoadConfig({coverageIni}, &FakeEnv).alphaToCoverage != enabled);
    }
    std::ofstream(coverageIni) << "[UrGLDrv.UrGLRenderDevice]\nAlphaToCoverage=True\n"
                                 "AlphaToCoverage=maybe\nAlphaToCoverage=bad\n";
    gEnv.clear();
    gLogged.clear();
    CHECK(LoadConfig({coverageIni}, &FakeEnv, &Keep).alphaToCoverage);
    CHECK(gLogged == "UrGLDrv: invalid INI boolean for alphatocoverage; keeping previous value\n");

    // Explicit MenuPreviewPBR INI-vs-env precedence in both directions.
    std::ofstream(dir / "MenuOff.ini") << "[UrGLDrv.UrGLRenderDevice]\nMenuPreviewPBR=False\n";
    std::ofstream(dir / "MenuOn.ini") << "[UrGLDrv.UrGLRenderDevice]\nMenuPreviewPBR=True\n";
    gEnv = {{"URGL_MENU_PREVIEW_PBR", "1"}};
    c = LoadConfig({dir / "MenuOff.ini"}, &FakeEnv);
    CHECK(c.menuPreviewPbr);
    gEnv = {{"URGL_MENU_PREVIEW_PBR", "0"}};
    c = LoadConfig({dir / "MenuOn.ini"}, &FakeEnv);
    CHECK(!c.menuPreviewPbr);
}

void TestHomeFallback(const fs::path& dir) {
    const auto original = fs::current_path();
    const auto home = fs::absolute(dir);
    fs::create_directories(home / "game" / "System");
    fs::current_path(home / "game");
    CHECK(SetEnv("URGL_MSAA", nullptr) == 0);
    CHECK(SetEnv("URGL_BLOOM", nullptr) == 0);
    CHECK(SetEnv("URGL_ANISOTROPY", nullptr) == 0);
#if !defined(_WIN32)
    CHECK(SetEnv("HOME", home.c_str()) == 0);
#endif
    std::ofstream("UT2004.ini") << "[UrGLDrv.UrGLRenderDevice]\nBloom=True\n";
    std::ofstream("System/UrGLDrv.ini") << "[UrGLDrv.UrGLRenderDevice]\nMSAA=2\nAnisotropy=4\n";
    const auto local = LoadConfig();
    CHECK(local.bloom && local.msaa == 2 && local.anisotropy == 4);
    fs::remove("UT2004.ini");
    fs::remove("System/UrGLDrv.ini");

    // UT99 UnrealTournament.ini must NOT override UT2004 LoadConfig() (UT99 uses LoadUt99Config).
    std::ofstream("UT2004.ini") << "[UrGLDrv.UrGLRenderDevice]\nBloom=False\nMSAA=2\n";
    std::ofstream("UnrealTournament.ini") << "[UrGLDrv.UrGLRenderDevice]\nBloom=True\nMSAA=8\n";
    const auto ut2004Only = LoadConfig();
    CHECK(!ut2004Only.bloom && ut2004Only.msaa == 2);
    fs::remove("UT2004.ini");
    fs::remove("UnrealTournament.ini");

#if !defined(_WIN32)
    const auto system = home / ".ut2004" / "System";
    fs::create_directories(system);
    std::ofstream(system / "UT2004.ini") << "[UrGLDrv.UrGLRenderDevice]\nBloom=True\n";
    std::ofstream(system / "UrGLDrv.ini") << "[UrGLDrv.UrGLRenderDevice]\nMSAA=8\n";
    // User UT99 files under ~/.utpg/System must not bleed into UT2004 LoadConfig().
    const auto utpg = home / ".utpg" / "System";
    fs::create_directories(utpg);
    std::ofstream(utpg / "UnrealTournament.ini") << "[UrGLDrv.UrGLRenderDevice]\nBloom=False\n";
    std::ofstream(utpg / "UrGLDrv.ini") << "[UrGLDrv.UrGLRenderDevice]\nMSAA=0\n";
    const auto config = LoadConfig();
    CHECK(config.bloom && config.msaa == 8);
    // Shipping System/UrGLDrv.ini supplies defaults, while user home UrGLDrv.ini overlays them.
    std::ofstream("System/UrGLDrv.ini") << "[UrGLDrv.UrGLRenderDevice]\nMSAA=2\nAnisotropy=4\n";
    const auto overlaid = LoadConfig();
    CHECK(overlaid.msaa == 8 && overlaid.anisotropy == 4);
    // The same through a link to the home folder; a missing one leaves the shipped settings.
    fs::create_directory_symlink(home, home / "link");
    CHECK(SetEnv("HOME", (home / "link").c_str()) == 0);
    CHECK(LoadConfig().msaa == 8);
    CHECK(SetEnv("HOME", (home / "missing").c_str()) == 0);
    CHECK(LoadConfig().msaa == 2);
#endif
    fs::current_path(original);
}

} // namespace

int main() {
    TestParse();
    TestIniValues();
    TestEnv();

    const auto dir = MakeTestDir("urgl-config-");
    TestLoad(dir);
    TestHomeFallback(dir);
    std::error_code ec;
    fs::remove_all(dir, ec);

    if (failures) return 1;
    std::printf("all checks passed\n");
    return 0;
}
