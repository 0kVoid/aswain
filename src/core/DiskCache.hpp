#pragma once

#include <chrono>
#include <cstdint>
#include <filesystem>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>

namespace our::core {

class DiskCache {
public:
    DiskCache(std::filesystem::path cacheDir, uint64_t maxBytes);

    std::optional<std::string> getText(std::string_view key, std::chrono::seconds maxAge) const;
    bool putText(std::string_view key, std::string_view value);
    void invalidate(std::string_view key);

    void setMaxBytes(uint64_t maxBytes);
    uint64_t totalBytes() const;
    void clear();

private:
    [[nodiscard]] std::filesystem::path keyToPath(std::string_view key) const;
    void evictIfNeededLocked();

    mutable std::mutex mutex_;
    std::filesystem::path cacheDir_;
    uint64_t maxBytes_;
};

}  // namespace our::core
