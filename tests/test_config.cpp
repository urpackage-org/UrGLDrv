// Settings: INI parsing and environment precedence. Files live in a fresh temp directory.
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <map>
#include <string>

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

void TestParse() {
    Config c;
    CHECK(c.msaa == 0 && !c.bloom && !c.vsync && c.anisotropy == 8 && c.sidecarPbr);

    ParseConfigIni("\xEF\xBB\xBF[Engine.Engine]\r\nMSAA=8\r\n[ urgldrv.URGLRENDERDEVICE ]\r\n"
                   "; comment\r\nMSAA = 4\r\nBloom=True\r\nUseVSync=1\r\nAnisotropy=16\r\n"
                   "SidecarPBR=false\r\n[Other]\r\nMSAA=2\r\n",
                   c);
    CHECK(c.msaa == 4 && c.bloom && c.vsync && c.anisotropy == 16 && !c.sidecarPbr);

    // Invalid values leave the current setting alone.
    ParseConfigIni("[UrGLDrv.UrGLRenderDevice]\nMSAA=3\nBloom=maybe\nAnisotropy=17\n"
                   "Anisotropy=0\nAnisotropy=4x\n",
                   c);
    CHECK(c.msaa == 4 && c.bloom && c.anisotropy == 16);

    std::string wide = "\xFF\xFE";
    for (const char ch : std::string("[UrGLDrv.UrGLRenderDevice]\r\nMSAA=8\r\n")) {
        wide.push_back(ch);
        wide.push_back('\0');
    }
    ParseConfigIni(wide, c);
    CHECK(c.msaa == 8);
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
        CHECK(setenv("URGL_TEST_FLAG", value, 1) == 0);
        CHECK(!EnvFlagSet("URGL_TEST_FLAG"));
    }
    CHECK(setenv("URGL_TEST_FLAG", " yes ", 1) == 0 && EnvFlagSet("URGL_TEST_FLAG"));
    unsetenv("URGL_TEST_FLAG");

    // Empty counts as unset.
    gEnv = {{"URGL_BLOOM", ""}, {"URGL_ANISOTROPY", "junk"}};
    ApplyConfigEnv(c, &FakeEnv);
    CHECK(!c.bloom && c.anisotropy == 16);
}

void TestLoad(const fs::path& dir) {
    std::ofstream(dir / "UT2004.ini") << "[UrGLDrv.UrGLRenderDevice]\nMSAA=2\nBloom=True\n";
    std::ofstream(dir / "UrGLDrv.ini") << "[UrGLDrv.UrGLRenderDevice]\nMSAA=8\n";
    std::ofstream(dir / "Huge.ini")
        << "[UrGLDrv.UrGLRenderDevice]\nUseVSync=1\n" << std::string(1024 * 1024, ';');

    gEnv.clear();
    Config c = LoadConfig({dir / "UT2004.ini", dir / "UrGLDrv.ini", dir / "Huge.ini",
                           dir / "missing.ini"},
                          &FakeEnv);
    CHECK(c.msaa == 8 && c.bloom && !c.vsync);

    gEnv = {{"URGL_MSAA", "4"}};
    c = LoadConfig({dir / "UT2004.ini", dir / "UrGLDrv.ini"}, &FakeEnv);
    CHECK(c.msaa == 4 && c.bloom);
}

void TestHomeFallback(const fs::path& dir) {
    const auto original = fs::current_path();
    const auto home = fs::absolute(dir);
    const auto system = home / ".ut2004" / "System";
    fs::create_directories(system);
    fs::create_directories(home / "game" / "System");
    fs::current_path(home / "game");
    CHECK(setenv("HOME", home.c_str(), 1) == 0);
    unsetenv("URGL_MSAA");
    unsetenv("URGL_BLOOM");
    std::ofstream(system / "UT2004.ini") << "[UrGLDrv.UrGLRenderDevice]\nBloom=True\n";
    std::ofstream(system / "UrGLDrv.ini") << "[UrGLDrv.UrGLRenderDevice]\nMSAA=8\n";
    const auto config = LoadConfig();
    CHECK(config.bloom && config.msaa == 8);
    // Shipping System/UrGLDrv.ini supplies defaults, while user home UrGLDrv.ini overlays them.
    std::ofstream("System/UrGLDrv.ini") << "[UrGLDrv.UrGLRenderDevice]\nMSAA=2\nAnisotropy=4\n";
    const auto overlaid = LoadConfig();
    CHECK(overlaid.msaa == 8 && overlaid.anisotropy == 4);
    fs::current_path(original);
}

} // namespace

int main() {
    TestParse();
    TestEnv();

    std::string pattern = (fs::temp_directory_path() / "urgl-config-XXXXXX").string();
    if (!mkdtemp(pattern.data())) {
        std::printf("FAIL: cannot create temp dir\n");
        return 1;
    }
    TestLoad(pattern);
    TestHomeFallback(pattern);
    std::error_code ec;
    fs::remove_all(pattern, ec);

    if (failures) return 1;
    std::printf("all checks passed\n");
    return 0;
}
