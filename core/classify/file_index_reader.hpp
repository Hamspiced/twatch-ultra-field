// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include "sd_lookup.hpp"
#include <cstdio>
#include <limits>

namespace wardrive::classify {
// Handles are opened/closed by the SD lease owner at fixed trusted asset paths.
// No Arduino mount, bus, allocation, or global filesystem state is changed here.
class FileIndexReader final : public IndexReader {
public:
    void attach(Database database, std::FILE* file, std::uint64_t length) {
        const auto index = static_cast<unsigned>(database);
        if (index < 1 || index > 3) return;
        files_[index - 1] = file;
        lengths_[index - 1] = file ? length : 0;
    }
    std::uint64_t size(Database database) const override {
        const auto index = static_cast<unsigned>(database);
        return index >= 1 && index <= 3 ? lengths_[index - 1] : 0;
    }
    bool read_at(Database database, std::uint64_t offset, std::uint8_t* out, std::size_t count) override {
        const auto index = static_cast<unsigned>(database);
        if (index < 1 || index > 3 || !out || !files_[index - 1] ||
            offset > size(database) || count > size(database) - offset ||
            offset > static_cast<std::uint64_t>(std::numeric_limits<long>::max())) return false;
        return std::fseek(files_[index - 1], static_cast<long>(offset), SEEK_SET) == 0 &&
            std::fread(out, 1, count, files_[index - 1]) == count;
    }
private:
    std::array<std::FILE*, 3> files_{};
    std::array<std::uint64_t, 3> lengths_{};
};
}
