// Exercise the PNG writer without initializing a video device.
#include "../src/abi/linux_3374/screenshot.h"

#include <climits>
#include <cstring>
#include <sys/stat.h>

#define CHECK(expr) do { if (!(expr)) { std::fprintf(stderr, "FAIL: %s\n", #expr); \
                                       std::abort(); } } while (false)

struct SDL_Surface;
namespace {
constexpr int sizes[][2] = {{7, 3}, {1, 1}, {257, 65}};
struct InterruptedReadback {
    std::uintptr_t address = 0;
    void ReadPixels(int, int, std::uint8_t* p, bool) {
        address = reinterpret_cast<std::uintptr_t>(p);
        p[0] = 1;
        throw 1;
    }
};

struct Readback {
    unsigned calls = 0;
    void ReadPixels(int w, int h, std::uint8_t* p, bool flipped) {
        CHECK(!flipped && calls < 3 && w == sizes[calls][0] && h == sizes[calls][1]);
        ++calls;
        for (int y = 0; y < h; ++y) {
            for (int x = 0; x < w; ++x) {
                *p++ = static_cast<std::uint8_t>(x + 42);
                *p++ = static_cast<std::uint8_t>(y);
                *p++ = static_cast<std::uint8_t>(x ^ y);
                *p++ = 0; // BGRX, never transparent
            }
        }
    }
};
}

int main(int argc, char** argv) {
    using urgl_linux::Screenshots;
    CHECK(Screenshots::PlainShot(L" \tsHoT\r\n") && !Screenshots::PlainShot(nullptr));
    for (const auto* s : {L"", L"sh", L"shot foo", L"shotx", L"shot|quit", L"shot ../bad"})
        CHECK(!Screenshots::PlainShot(s));
    CHECK(argc == 2);
    auto* lib = dlopen(argv[1], RTLD_NOW | RTLD_GLOBAL);
    CHECK(lib);
    char dir[] = "/tmp/urgl-shot-XXXXXX";
    CHECK(mkdtemp(dir));
    CHECK(setenv("URGL_SHOT_DIR", dir, 1) == 0);
    Readback backend;
    if (dlsym(lib, "SDL_SavePNG_IO")) {
        const std::string prefix = std::string(dir) + "/Shot0000";
        const auto first = prefix + "0.png";
        CHECK(::symlink("absent", first.c_str()) == 0);
        {
            Screenshots shots;
            CHECK(shots.Request(L"SHOT"));
            CHECK(!shots.Present(backend, INT_MAX, INT_MAX));
            CHECK(!backend.calls);
            // The frame must be returned to the OS even when no worker starts.
            InterruptedReadback interrupted;
            CHECK(shots.Request(L"SHOT") && !shots.Present(interrupted, 1024, 512));
            unsigned char state = 0;
            CHECK(interrupted.address != 0);
            CHECK(::mincore(reinterpret_cast<void*>(interrupted.address), 1, &state) == -1
                  && errno == ENOMEM);
            for (int n = 1; n <= 3; ++n) {
                CHECK(shots.Request(L"shot") &&
                      shots.Present(backend, sizes[n - 1][0], sizes[n - 1][1]));
                if (n < 3) CHECK(shots.Finish());
            }
        } // joins the third write before dlclose
        CHECK(backend.calls == 3);
        using Load = SDL_Surface* (*)(const char*);
        using Pixel = bool (*)(SDL_Surface*, int, int, std::uint8_t*, std::uint8_t*,
                               std::uint8_t*, std::uint8_t*);
        using Destroy = void (*)(SDL_Surface*);
        const auto load = reinterpret_cast<Load>(dlsym(lib, "SDL_LoadPNG"));
        const auto pixel = reinterpret_cast<Pixel>(dlsym(lib, "SDL_ReadSurfacePixel"));
        const auto destroy = reinterpret_cast<Destroy>(dlsym(lib, "SDL_DestroySurface"));
        CHECK(load && pixel && destroy);
        CHECK(::access(first.c_str(), F_OK) == -1 && ::unlink(first.c_str()) == 0);
        for (int i = 1; i <= 3; ++i) {
            const auto path = prefix + std::to_string(i) + ".png";
            struct stat st{};
            CHECK(!::lstat(path.c_str(), &st) && S_ISREG(st.st_mode) && (st.st_mode & 0777) == 0600);
            auto* f = std::fopen(path.c_str(), "rb");
            unsigned char header[24]{};
            CHECK(f && std::fread(header, 1, sizeof(header), f) == sizeof(header));
            const int w = sizes[i - 1][0], h = sizes[i - 1][1];
            CHECK(!std::memcmp(header, "\x89PNG\r\n\x1a\n", 8) &&
                  header[18] * 256 + header[19] == w && header[23] == h);
            CHECK(!std::fclose(f));
            auto* surface = load(path.c_str());
            CHECK(surface);
            for (int y = 0; y < h; ++y) {
                for (int x = 0; x < w; ++x) {
                    std::uint8_t r, g, b, a;
                    CHECK(pixel(surface, x, y, &r, &g, &b, &a));
                    CHECK(r == static_cast<std::uint8_t>(x ^ y) && g == y &&
                          b == static_cast<std::uint8_t>(x + 42) && a == 255);
                }
            }
            destroy(surface);
            CHECK(!::unlink(path.c_str()));
        }
    } else {
        CHECK(!Screenshots{}.Request(L"shot"));
    }
    CHECK(::rmdir(dir) == 0 && dlclose(lib) == 0);
}
