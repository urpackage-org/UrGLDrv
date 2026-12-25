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

    ParseConfigIni("\xEF\xBB\xBF[Engine.Engine]\r\nMSAA=8\r\n[urgldrv.URGLRENDERDEVICE]\r\n"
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

    gEnv = {{"URGL_MSAA", "0"}, {"URGL_BLOOM", "0"}, {"URGL_VSYNC", "false"},
            {"URGL_ANISOTROPY", "99"}, {"URGL_SIDECAR_PBR", "1"}};
    ApplyConfigEnv(c, &FakeEnv);
    CHECK(c.msaa == 0 && !c.bloom && !c.vsync && c.anisotropy == 16 && c.sidecarPbr);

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
    std::error_code ec;
    fs::remove_all(pattern, ec);

    if (failures) return 1;
    std::printf("all checks passed\n");
    return 0;
}
