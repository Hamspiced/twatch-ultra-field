// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include "sd_sessions/session.hpp"

namespace field::arduino {
class UltraBoard;
// Sole owner of ALDO1 for ALL SD users. Calls are serialized in a board worker;
// all other consumers must register active/pending ownership here as well.
class SdPowerDomain {
public:
    explicit SdPowerDomain(UltraBoard& board) : board_(board) {}
    bool acquire(unsigned owner);
    void release(unsigned owner);
    void pending(unsigned owner, bool requested);
    void idle_tick();
    unsigned owners() const { return active_; }
    unsigned pending_owners() const { return pending_; }
    bool powered() const { return powered_; } // Worker task only.
private:
    UltraBoard& board_;
    unsigned active_{0}, pending_{0};
    bool powered_{false};
};
class ArduinoSdFilesystem final : public sessions::Filesystem {
public:
    ArduinoSdFilesystem(UltraBoard&, SdPowerDomain&, unsigned power_owner);
    ArduinoSdFilesystem(const ArduinoSdFilesystem&) = delete;
    ArduinoSdFilesystem& operator=(const ArduinoSdFilesystem&) = delete;
    bool lock(std::uint32_t timeout_ms) override;
    void unlock() override;
    bool mount() override;
    bool present() override;
    sessions::OpenResult open_unique(const char* journal, const char* csv) override;
    std::size_t write(sessions::FileKind, const std::uint8_t*, std::size_t) override;
    bool seal() override;
    void abort_close() override;
    bool resources_held() const {
        return mounted_ || power_owned_ || journal_ >= 0 || csv_ >= 0;
    } // Worker task only.
private:
    UltraBoard& board_;
    SdPowerDomain& power_;
    unsigned owner_;
    int journal_{-1}, csv_{-1};
    bool locked_{false}, mounted_{false}, power_owned_{false};
    bool close_files();
};
} // namespace field::arduino
