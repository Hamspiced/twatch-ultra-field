// SPDX-License-Identifier: GPL-3.0-only
#include "sd_filesystem.hpp"
#include "ultra_board.hpp"
#include <SD.h>
#include <cerrno>
#include <cstdio>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

namespace field::arduino {
bool SdPowerDomain::acquire(unsigned owner) {
    if (owner >= 32 || !board_.ready()) return false;
    if (!powered_) {
        if (!board_.set_sd_power(true)) return false;
        powered_ = true;
    }
    active_ |= unsigned{1} << owner;
    pending_ &= ~(unsigned{1} << owner);
    return true;
}
void SdPowerDomain::release(unsigned owner) {
    if (owner < 32) active_ &= ~(unsigned{1} << owner);
    idle_tick();
}
void SdPowerDomain::pending(unsigned owner, bool requested) {
    if (owner >= 32) return;
    if (requested) pending_ |= unsigned{1} << owner;
    else pending_ &= ~(unsigned{1} << owner);
}
void SdPowerDomain::idle_tick() {
    if (!powered_ || active_ || pending_ || !board_.ready()) return;
    if (board_.set_sd_power(false)) powered_ = false;
}

ArduinoSdFilesystem::ArduinoSdFilesystem(UltraBoard& board, SdPowerDomain& power, unsigned owner)
    : board_(board), power_(power), owner_(owner) {}
bool ArduinoSdFilesystem::lock(std::uint32_t timeout) {
    if (locked_ || !board_.ready() || timeout == 0 || timeout > 100) return false;
    // A sub-tick timeout is a nonblocking attempt, never portMAX_DELAY.
    locked_ = instance.lockSPI(pdMS_TO_TICKS(timeout));
    return locked_;
}
void ArduinoSdFilesystem::unlock() {
    if (locked_) { locked_ = false; instance.unlockSPI(); }
}
bool ArduinoSdFilesystem::mount() {
    if (!locked_ || mounted_ || owner_ >= 32 || SD.mountpoint() != nullptr) return false;
    if (!power_.acquire(owner_)) return false;
    power_owned_ = true;
    instance.io.pinMode(EXPANDS_SD_DET, INPUT);
    if (instance.io.digitalRead(EXPANDS_SD_DET) != LOW ||
        !SD.begin(SD_CS, SPI, 4000000, "/sd", 4, false)) {
        SD.end(); power_.release(owner_); power_owned_ = false; return false;
    }
    mounted_ = true;
    return present();
}
bool ArduinoSdFilesystem::present() {
    return locked_ && mounted_ && instance.io.digitalRead(EXPANDS_SD_DET) == LOW &&
           SD.cardType() != CARD_NONE;
}
sessions::OpenResult ArduinoSdFilesystem::open_unique(const char* journal, const char* csv) {
    if (!present() || journal_ != -1 || csv_ != -1 || !journal || !csv) return sessions::OpenResult::error;
    char first[64], second[64];
    const int a = std::snprintf(first, sizeof(first), "/sd%s", journal);
    const int b = std::snprintf(second, sizeof(second), "/sd%s", csv);
    if (a <= 0 || b <= 0 || a >= static_cast<int>(sizeof(first)) ||
        b >= static_cast<int>(sizeof(second))) return sessions::OpenResult::error;
    // O_EXCL is essential: never FILE_WRITE ("w"), truncate, rename or remove.
    journal_ = ::open(first, O_WRONLY | O_CREAT | O_EXCL, 0600);
    if (journal_ < 0) return errno == EEXIST ? sessions::OpenResult::exists : sessions::OpenResult::error;
    csv_ = ::open(second, O_WRONLY | O_CREAT | O_EXCL, 0600);
    if (csv_ < 0) {
        const bool exists = errno == EEXIST;
        ::close(journal_); journal_ = -1;
        // An empty orphan may remain; preserving it is safer than deleting data.
        return exists ? sessions::OpenResult::exists : sessions::OpenResult::error;
    }
    return sessions::OpenResult::opened;
}
std::size_t ArduinoSdFilesystem::write(sessions::FileKind kind, const std::uint8_t* bytes, std::size_t count) {
    const int fd = kind == sessions::FileKind::journal ? journal_ : csv_;
    if (!present() || fd < 0 || (!bytes && count)) return 0;
    const auto written = ::write(fd, bytes, count);
    return written < 0 ? 0 : static_cast<std::size_t>(written);
}
bool ArduinoSdFilesystem::close_files() {
    bool ok = true;
    if (journal_ >= 0) { if (::close(journal_) != 0) ok = false; journal_ = -1; }
    if (csv_ >= 0) { if (::close(csv_) != 0) ok = false; csv_ = -1; }
    return ok;
}
bool ArduinoSdFilesystem::seal() {
    if (!present() || journal_ < 0 || csv_ < 0) return false;
    // Explicit syscall status is checked; Arduino File::flush() returns void.
    bool ok = ::fsync(journal_) == 0;
    if (::fsync(csv_) != 0) ok = false;
    if (!present()) ok = false;
    if (!close_files()) ok = false;
    abort_close();
    return ok;
}
void ArduinoSdFilesystem::abort_close() {
    if (!locked_) return;
    close_files();
    if (mounted_) { SD.end(); mounted_ = false; }
    if (power_owned_) { power_.release(owner_); power_owned_ = false; }
}
} // namespace field::arduino
