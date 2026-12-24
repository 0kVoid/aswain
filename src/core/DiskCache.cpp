#include "core/DiskCache.hpp"

#include <algorithm>
#include <fstream>
#include <iomanip>
#include <sstream>
#include <system_error>
#include <vector>

namespace our::core {

namespace {

uint64_t fnv1a64(std::string_view text) noexcept {
    uint64_t hash = 14695981039346656037ULL;
    for (unsigned char c : text) {
        hash ^= c;
        hash *= 1099511628211ULL;
    }
    return hash;
}

}  // namespace

DiskCache::DiskCache(std::filesystem::path cacheDir, uint64_t maxBytes)
    : cacheDir_(std::move(cacheDir)), maxBytes_(maxBytes) {
    std::error_code ec;
    std::filesystem::create_directories(cacheDir_, ec);
}

std::filesystem::path DiskCache::keyToPath(std::string_view key) const {
    std::ostringstream oss;
    oss << std::hex << std::setw(16) << std::setfill('0') << fnv1a64(key) << ".cache";
    return cacheDir_ / oss.str();
}

std::optional<std::string> DiskCache::getText(std::string_view key, std::chrono::seconds maxAge) const {
    std::scoped_lock lock(mutex_);
    const auto path = keyToPath(key);
    std::error_code ec;
    if (!std::filesystem::exists(path, ec)) {
        return std::nullopt;
    }
    if (maxAge.count() > 0) {
        const auto mtime = std::filesystem::last_write_time(path, ec);
        if (!ec) {
            const auto now = std::filesystem::file_time_type::clock::now();
            if (now - mtime > maxAge) {
                return std::nullopt;
            }
        }
    }
    std::ifstream ifs(path, std::ios::binary);
    if (!ifs.is_open()) {
        return std::nullopt;
    }
    std::string content((std::istreambuf_iterator<char>(ifs)), std::istreambuf_iterator<char>());
    if (content.empty()) {
        return std::nullopt;
    }
    return content;
}

bool DiskCache::putText(std::string_view key, std::string_view value) {
    std::scoped_lock lock(mutex_);
    std::error_code ec;
    std::filesystem::create_directories(cacheDir_, ec);
    const auto path = keyToPath(key);
    const auto tmp = path.string() + ".tmp";
    {
        std::ofstream ofs(tmp, std::ios::binary | std::ios::trunc);
        if (!ofs.is_open()) {
            return false;
        }
        ofs.write(value.data(), static_cast<std::streamsize>(value.size()));
        if (!ofs.good()) {
            return false;
        }
    }
    std::filesystem::rename(tmp, path, ec);
    if (ec) {
        std::filesystem::remove(path, ec);
        ec.clear();
        std::filesystem::rename(tmp, path, ec);
    }
    evictIfNeededLocked();
    return !ec;
}

void DiskCache::invalidate(std::string_view key) {
    std::scoped_lock lock(mutex_);
    std::error_code ec;
    std::filesystem::remove(keyToPath(key), ec);
}

void DiskCache::setMaxBytes(uint64_t maxBytes) {
    std::scoped_lock lock(mutex_);
    maxBytes_ = maxBytes;
    evictIfNeededLocked();
}

uint64_t DiskCache::totalBytes() const {
    std::scoped_lock lock(mutex_);
    uint64_t total = 0;
    std::error_code ec;
    for (const auto& entry : std::filesystem::directory_iterator(cacheDir_, ec)) {
        if (entry.is_regular_file(ec)) {
            total += entry.file_size(ec);
        }
    }
    return total;
}

void DiskCache::clear() {
    std::scoped_lock lock(mutex_);
    std::error_code ec;
    for (const auto& entry : std::filesystem::directory_iterator(cacheDir_, ec)) {
        if (entry.is_regular_file(ec)) {
            std::filesystem::remove(entry.path(), ec);
        }
    }
}

void DiskCache::evictIfNeededLocked() {
    if (maxBytes_ == 0) {
        return;
    }
    struct Entry {
        std::filesystem::path path;
        uint64_t size;
        std::filesystem::file_time_type mtime;
    };
    std::vector<Entry> entries;
    uint64_t total = 0;
    std::error_code ec;
    for (const auto& item : std::filesystem::directory_iterator(cacheDir_, ec)) {
        if (item.is_regular_file(ec)) {
            const uint64_t sz = item.file_size(ec);
            const auto mt = item.last_write_time(ec);
            total += sz;
            entries.push_back(Entry{item.path(), sz, mt});
        }
    }
    if (total <= maxBytes_) {
        return;
    }
    std::sort(entries.begin(), entries.end(), [](const Entry& a, const Entry& b) {
        return a.mtime < b.mtime;
    });
    for (const auto& e : entries) {
        if (total <= maxBytes_) {
            break;
        }
        std::filesystem::remove(e.path, ec);
        if (!ec && total >= e.size) {
            total -= e.size;
        }
    }
}

}  // namespace our::core
