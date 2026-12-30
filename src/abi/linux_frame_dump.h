#pragma once

#include <cstdio>
#include <fcntl.h>
#include <string>
#include <string_view>
#include <unistd.h>

namespace urgl {
// The optional PPM capture is a new, owner-only file. Resolve each directory
// relative to its open parent so a renamed component cannot redirect the next open.
static inline FILE* OpenFrameDump(const char* path) {
    if (!path || !*path) return nullptr;
    std::string name(path);
    constexpr int dirFlags = O_PATH | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC;
    int dir = ::open(name.front() == '/' ? "/" : ".", dirFlags);
    if (dir < 0) return nullptr;
    std::size_t start = 0;
    for (;;) {
        const auto slash = name.find('/', start);
        if (slash == std::string::npos) break;
        name[slash] = '\0';
        const char* component = name.c_str() + start;
        if (*component && std::string_view(component) != ".") {
            const int next = std::string_view(component) == ".." ? -1 :
                ::openat(dir, component, dirFlags);
            ::close(dir);
            if (next < 0) return nullptr;
            dir = next;
        }
        start = slash + 1;
    }
    const char* file = name.c_str() + start;
    const std::string_view leaf(file);
    int fd = -1;
    if (!leaf.empty() && leaf != "." && leaf != "..") {
        fd = ::openat(dir, file, O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600);
    }
    ::close(dir);
    if (fd < 0) return nullptr;
    FILE* stream = ::fdopen(fd, "wb");
    if (!stream) ::close(fd);
    return stream;
}
} // namespace urgl
