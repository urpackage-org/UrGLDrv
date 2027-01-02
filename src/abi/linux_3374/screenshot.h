#pragma once

#include "../linux_frame_dump.h"

#include <algorithm>
#include <cerrno>
#include <cstdlib>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <cwchar>
#include <dlfcn.h>
#include <future>
#include <memory>
#include <string>
#include <sys/mman.h>
#include <utility>
#if __has_include(<png.h>) && !defined(URGL_SCREENSHOT_SDL_ONLY)
#include <png.h>
#endif

namespace urgl_linux {

// The 3374 screenshot thread retains an RGB allocation per PNG in Core.so.
// Support an explicit private capture directory, leaving stock masks, counters
// and named shots alone. Only the render thread touches GL and the device.
class Screenshots {
    // Repeated heap allocations for variable-sized frames can leave several
    // full frames resident after free. Give each capture its own mapping.
    struct Unmap {
        std::size_t bytes;
        void operator()(std::uint8_t* p) const noexcept { ::munmap(p, bytes); }
    };
    using Pixels = std::unique_ptr<std::uint8_t, Unmap>;
    static Pixels Map(std::size_t bytes) {
        void* p = ::mmap(nullptr, bytes, PROT_READ | PROT_WRITE,
                         MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        if (p == MAP_FAILED) return Pixels(nullptr, Unmap{0});
        if (!p) ::munmap(p, bytes);
        return Pixels(static_cast<std::uint8_t*>(p), Unmap{bytes});
    }
    using Crc = std::uint32_t (*)(std::uint32_t, const void*, std::size_t);
    Crc crc_ = nullptr;

    static void Put32(std::uint8_t* dst, std::uint32_t value) {
        for (int i = 3; i >= 0; --i) {
            dst[i] = static_cast<std::uint8_t>(value);
            value >>= 8;
        }
    }

    // Without libpng, SDL's compression and dynamic output stream may retain
    // full frames in the process heap. Build the scanlines in the readback
    // mapping instead. Each row needs one additional byte for the PNG filter.
    static bool Fallback(FILE* f, Crc crc, int w, int h, std::uint8_t* data) {
        const auto row = std::size_t(w) * 4;
        const auto bytes = (row + 1) * h;
        bool sub = false;
#if !defined(URGL_SCREENSHOT_STORED_ONLY)
        // zlib is optional too. Its one-shot API uses unsigned long on Linux.
        std::unique_ptr<void, int (*)(void*)> z(
            ::dlopen("libz.so.1", RTLD_LOCAL | RTLD_NOW), ::dlclose);
        using Compress = int (*)(std::uint8_t*, unsigned long*, const std::uint8_t*, unsigned long, int);
        auto pack = z ? reinterpret_cast<Compress>(::dlsym(z.get(), "compress2")) : nullptr;
        sub = pack != nullptr;
#endif
        for (int y = h; y-- > 0;) {
            auto* line = data + (row + 1) * y;
            std::memmove(line + 1, data + row * y, row);
            line[0] = sub ? 1 : 0;
            for (std::size_t i = 1; i <= row; i += 4) {
                std::swap(line[i], line[i + 2]);
                line[i + 3] = 255;
            }
            // PNG Sub predicts each byte from the preceding pixel. Walk
            // backwards so the predictor still sees the original channel.
            if (sub) {
                for (auto i = row; i > 4; --i)
                    line[i] = static_cast<std::uint8_t>(line[i] - line[i - 4]);
            }
        }
        const auto write = [f](const void* p, std::size_t n) {
            return n == 0 || std::fwrite(p, 1, n, f) == n;
        };
        const auto chunk = [&](const char* type, const void* p, std::size_t n) {
            std::uint8_t length[4], sum[4];
            Put32(length, static_cast<std::uint32_t>(n));
            const auto initial = crc(0, type, 4);
            Put32(sum, n ? crc(initial, p, n) : initial);
            return write(length, 4) && write(type, 4) && write(p, n) && write(sum, 4);
        };
        std::uint8_t header[13] = {};
        Put32(header, w);
        Put32(header + 4, h);
        header[8] = 8;
        header[9] = 6; // RGBA
        if (!write("\x89PNG\r\n\x1a\n", 8) || !chunk("IHDR", header, sizeof(header)))
            return false;

#if !defined(URGL_SCREENSHOT_STORED_ONLY)
        if (pack) {
            const auto limit = bytes + bytes / 8 + 128;
            auto packed = Map(limit);
            unsigned long n = limit;
            if (packed && pack(packed.get(), &n, data, bytes, 1) == 0 && n && n < bytes)
                return chunk("IDAT", packed.get(), n) && chunk("IEND", nullptr, 0);
        }
#endif
        // No compression library. Emit a single zlib stream of stored DEFLATE
        // blocks, each in its own IDAT chunk. Memory stays independent of size.
        std::uint8_t block[32768 + 5];
        if (!chunk("IDAT", "\x78\x01", 2)) return false;
        std::uint32_t a = 1, b = 0;
        for (std::size_t pos = 0; pos < bytes;) {
            const auto n = std::min<std::size_t>(32768, bytes - pos);
            block[0] = pos + n == bytes ? 1 : 0;
            block[1] = static_cast<std::uint8_t>(n);
            block[2] = static_cast<std::uint8_t>(n >> 8);
            block[3] = static_cast<std::uint8_t>(~block[1]);
            block[4] = static_cast<std::uint8_t>(~block[2]);
            std::memcpy(block + 5, data + pos, n);
            for (std::size_t i = 0; i < n; ++i) {
                a = (a + data[pos + i]) % 65521u;
                b = (b + a) % 65521u;
            }
            if (!chunk("IDAT", block, n + 5)) return false;
            pos += n;
        }
        Put32(block, (b << 16) | a);
        return chunk("IDAT", block, 4) && chunk("IEND", nullptr, 0);
    }

    std::string directory_;
    unsigned next_ = 0;
    bool pending_ = false;
    std::future<unsigned> writer_;

    template<class Copy>
    static unsigned Publish(const std::string& directory, unsigned next, Copy copy) {
        while (next < 100000) {
            char leaf[32];
            std::snprintf(leaf, sizeof(leaf), "/Shot%05u.png", next++);
            FILE* f = urgl::OpenFrameDump((directory + leaf).c_str());
            if (!f) {
                if (errno == EEXIST) continue;
                return 0;
            }
            const bool ok = copy(f);
            return std::fclose(f) == 0 && ok ? next : 0;
        }
        return 0;
    }

    // Return the next unused index on success, or zero on error. The worker
    // owns all its inputs and cannot outlive the renderer's loaded SDL.
    static unsigned Write(Crc crc, const std::string& directory, unsigned next,
                          int w, int h, Pixels pixels) {
#if defined(PNG_SIMPLIFIED_WRITE_BGR_SUPPORTED) && defined(PNG_IMAGE_PNG_SIZE_MAX) && \
    !defined(URGL_SCREENSHOT_SDL_ONLY)
        // libpng can encode rows directly into a bounded destination. Resolve
        // it on the worker so a missing optional library never blocks loading.
        std::unique_ptr<void, int (*)(void*)> lib(
            ::dlopen("libpng16.so.16", RTLD_LOCAL | RTLD_NOW), ::dlclose);
        if (lib) {
            auto encode = reinterpret_cast<decltype(&png_image_write_to_memory)>(
                ::dlsym(lib.get(), "png_image_write_to_memory"));
            auto release = reinterpret_cast<decltype(&png_image_free)>(
                ::dlsym(lib.get(), "png_image_free"));
            if (encode && release) {
                png_image image{};
                image.version = PNG_IMAGE_VERSION;
                image.width = w;
                image.height = h;
                image.format = PNG_FORMAT_BGRA;
                image.flags = PNG_IMAGE_FLAG_FAST;
                const png_alloc_size_t limit = PNG_IMAGE_PNG_SIZE_MAX(image);
                auto output = Map(limit);
                if (!output) return 0;
                // The fourth readback byte is unused, just as for SDL's BGRX.
                for (std::size_t i = 3; i < std::size_t(w) * h * 4; i += 4)
                    pixels.get()[i] = 255;
                auto size = limit;
                const int ok = encode(&image, output.get(), &size, 0, pixels.get(), 0, nullptr);
                release(&image);
                if (!ok || !size || size > limit) return 0;
                return Publish(directory, next, [&](FILE* f) {
                    return std::fwrite(output.get(), 1, size, f) == size;
                });
            }
        }
#endif
        return Publish(directory, next, [&](FILE* f) {
            return Fallback(f, crc, w, h, pixels.get());
        });
    }

public:
    ~Screenshots() {
        if (writer_.valid() && !Finish())
            std::fprintf(stderr, "UrGLDrv: failed to save final PNG\n");
    }

    bool Finish() noexcept {
        try {
            if (!writer_.valid()) return true;
            const unsigned next = writer_.get();
            if (!next) return false;
            next_ = next;
            return true;
        } catch (...) {
            return false;
        }
    }

    static bool PlainShot(const wchar_t* command) {
        if (!command) return false;
        command += std::wcsspn(command, L" \t");
        return ::wcsncasecmp(command, L"shot", 4) == 0 &&
               !command[4 + std::wcsspn(command + 4, L" \t\r\n")];
    }

    bool Request(const wchar_t* command) noexcept {
        if (!PlainShot(command)) return false;
        const char* dir = std::getenv("URGL_SHOT_DIR");
        if (!dir || *dir != '/') return false;
        try {
            if (pending_) return true;
            // Preserve the opt-in SDL 3.4 boundary for existing installations.
            if (!dlsym(RTLD_DEFAULT, "SDL_SavePNG_IO")) return false;
            crc_ = reinterpret_cast<Crc>(dlsym(RTLD_DEFAULT, "SDL_crc32"));
            if (!crc_) return false;
            directory_ = dir;
            pending_ = true;
            return true;
        } catch (...) {
            return false;
        }
    }

    // At most one encoder and one pending request, even if a key repeats.
    template<class Backend>
    bool Present(Backend& backend, int w, int h) noexcept {
        try {
            if (writer_.valid()) {
                if (writer_.wait_for(std::chrono::seconds(0)) != std::future_status::ready)
                    return true;
                if (!Finish()) return false;
            }
            if (!pending_) return true;
            pending_ = false;
            if (w <= 0 || h <= 0 || std::int64_t(w) * h > 16 * 1024 * 1024) return false;
            auto pixels = Map((std::size_t(w) * 4 + 1) * h);
            if (!pixels) return false;
            backend.ReadPixels(w, h, pixels.get(), false);
            writer_ = std::async(std::launch::async, Write, crc_, directory_, next_,
                                 w, h, std::move(pixels));
            return true;
        } catch (...) {
            return false;
        }
    }
};

} // namespace urgl_linux
