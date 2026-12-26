#pragma once

#include <chrono>
#include <filesystem>
#include <string>
#include <system_error>

inline std::filesystem::path MakeTestDir(const char* prefix) {
    namespace fs = std::filesystem;
    std::error_code ec;
    const auto root = fs::temp_directory_path(ec);
    if (ec) return {};
    const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
    const auto base = prefix + std::to_string(stamp) + "-";
    for (int i = 0; i < 100; ++i) {
        const auto path = root / (base + std::to_string(i));
        // Only the process that created the directory may use or remove it.
        if (fs::create_directory(path, ec)) return path;
        if (ec && ec != std::errc::file_exists) break;
    }
    return {};
}
