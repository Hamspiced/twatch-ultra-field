// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include "sd_sessions/session.hpp"
#include "ultra_board.hpp"
#include <atomic>
#include <vector>
#include <cstdio>
namespace fake {
inline std::atomic<bool> sd_present{true}, sd_block{false}, sd_write_fail{false};
inline std::atomic<unsigned> sd_seals{0}, sd_mounts{0};
inline std::vector<std::uint8_t> sd_journal;
inline thread_local bool fs_spi_locked = false;
inline std::atomic<unsigned> field_handles{0};
inline std::atomic<unsigned> canonical_handles{0};
inline std::atomic<unsigned> field_test_id{0};
inline std::atomic<unsigned> sd_existing_names{0};
}
namespace field::arduino {
class SdPowerDomain {
public:
    explicit SdPowerDomain(UltraBoard&) {}
    bool acquire(unsigned) { powered_ = true; return true; }
    void release(unsigned) { powered_ = false; }
    void idle_tick() {}
    bool powered() const { return powered_; }
private:
    bool powered_ = false;
};
class ArduinoSdFilesystem final : public sessions::Filesystem {
public:
    ArduinoSdFilesystem(UltraBoard&, SdPowerDomain& power, unsigned) : power_(power) {}
    bool lock(std::uint32_t) override {
        if (fake::sd_block.load()) return false;
        assert(!fake::fs_spi_locked); fake::fs_spi_locked = true; return true;
    }
    void unlock() override { fake::fs_spi_locked = false; }
    bool mount() override {
        if (!fake::sd_present.load()) return false;
        assert(!mounted_ && fake::fs_spi_locked);
        mounted_ = true; ++fake::sd_mounts; return power_.acquire(0);
    }
    bool present() override { return mounted_ && fake::sd_present.load(); }
    sessions::OpenResult open_unique(const char*, const char*) override {
        if (fake::sd_existing_names.load()) {
            --fake::sd_existing_names; return sessions::OpenResult::exists;
        }
        fake::sd_journal.clear();
        return present() ? sessions::OpenResult::opened : sessions::OpenResult::error;
    }
    std::size_t write(sessions::FileKind kind, const std::uint8_t* p, std::size_t n) override {
        if (!present() || fake::sd_write_fail.load()) return 0;
        if (kind == sessions::FileKind::journal) fake::sd_journal.insert(fake::sd_journal.end(), p, p + n);
        return n;
    }
    bool seal() override { ++fake::sd_seals; abort_close(); return true; }
    void abort_close() override {
        if (fake::field_handles.load()) std::fprintf(stderr, "premature-unmount work=%u seals=%u\n",
            fake::field_test_id.load(), fake::sd_seals.load());
        assert(fake::field_handles.load() == 0);
        assert(fake::canonical_handles.load() == 0);
        mounted_ = false; power_.release(0);
    }
    bool resources_held() const { return mounted_ || power_.powered(); }
private:
    SdPowerDomain& power_;
    bool mounted_ = false;
};
}
