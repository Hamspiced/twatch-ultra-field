// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include <array>
#include <cstddef>
#include <cstring>
#include <string_view>

namespace field::upload_flow {
class OwnedExport {
public:
    enum class Delete { removed, missing, retry };
    enum class Cleanup { done, pending, abandoned };
    using Remove = Delete (*)(void*, const char*);
    static constexpr unsigned maximum_attempts = 8;

    // Call ONLY after this actor successfully creates the exact file with O_EXCL.
    bool claim(std::string_view path) {
        if (owned() || blocked_ || !valid(path)) return false;
        std::memcpy(path_.data(), path.data(), path.size());
        path_[path.size()] = 0;
        attempts_ = 0;
        return true;
    }
    bool owned() const { return path_[0] != 0; }
    bool blocked() const { return blocked_; }
    const char* path() const { return path_.data(); }
    Cleanup cleanup(bool medium_present, bool readers_closed, Remove remove, void* context) {
        if (!owned()) return Cleanup::done;
        // Do not retry this path on a subsequently inserted/replacement card.
        if (!medium_present) { forget(); return Cleanup::abandoned; }
        if (!readers_closed) return Cleanup::pending;
        const auto result = remove ? remove(context, path()) : Delete::retry;
        if (result == Delete::removed || result == Delete::missing) {
            forget(); return Cleanup::done;
        }
        if (++attempts_ < maximum_attempts) return Cleanup::pending;
        // Release the hardware lease, but prevent additional leaks this boot.
        blocked_ = true; forget(); return Cleanup::abandoned;
    }
private:
    std::array<char, 64> path_{};
    unsigned attempts_{0};
    bool blocked_{false};
    void forget() { path_.fill(0); attempts_ = 0; }
    static bool valid(std::string_view path) {
        if (path.size() != 40 || path.substr(0, 11) != "/sd/upload-" ||
            path[27] != '-' || path.substr(36) != ".csv") return false;
        for (std::size_t i = 11; i < 36; ++i) {
            if (i == 27) continue;
            const char c = path[i];
            if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'))) return false;
        }
        return true;
    }
};
} // namespace field::upload_flow
