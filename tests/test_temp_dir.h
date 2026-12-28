#pragma once

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <string>
#include <system_error>

// Makes a new directory that only this test uses. Ends the test when it cannot: with an empty
// path, the test would write into the working directory.
inline std::filesystem::path MakeTestDir(const char* prefix) {
    namespace fs = std::filesystem;
    std::error_code ec;
    const auto root = fs::temp_directory_path(ec);
    const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
    const auto base = prefix + std::to_string(stamp) + "-";
    for (int i = 0; !ec && i < 100; ++i) {
        const auto path = root / (base + std::to_string(i));
        // Only the process that created the directory may use or remove it.
        if (fs::create_directory(path, ec)) return path;
        if (ec == std::errc::file_exists) ec.clear();
    }
    std::fprintf(stderr, "FAIL: cannot create a temporary directory\n");
    std::exit(1);
}
