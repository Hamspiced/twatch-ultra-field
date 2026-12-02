// SPDX-License-Identifier: GPL-3.0-only
#include "upload_arduino.hpp"
#include <LilyGoLib.h>
#include <WiFi.h>
#include <algorithm>
#include <cerrno>
#include <cstring>
#include <cstdio>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#include <esp_timer.h>

namespace field::arduino {
bool ArduinoTlsChannel::connect(const char* host, const char* ca, std::uint32_t timeout) {
    close();
    if (!host || !ca || !*ca || timeout == 0 || timeout > 10000 || WiFi.status() != WL_CONNECTED) return false;
    const std::array<std::uint8_t, 4>* address = nullptr;
    if (std::strcmp(host, "api.wigle.net") == 0) address = &addresses_.wigle;
    else if (std::strcmp(host, "wdgwars.pl") == 0) address = &addresses_.wdgwars;
    if (!address || std::all_of(address->begin(), address->end(), [](std::uint8_t n) { return n == 0; })) return false;
    client_.setCACert(ca);
    client_.setConnectionTimeout(timeout);
    client_.setHandshakeTimeout((timeout + 999) / 1000);
    // This overload sets SNI/hostname verification but performs no DNS lookup.
    const IPAddress ip((*address)[0], (*address)[1], (*address)[2], (*address)[3]);
    if (!client_.connect(ip, 443, host, ca, nullptr, nullptr)) { close(); return false; }
    return true;
}
std::size_t ArduinoTlsChannel::write(const std::uint8_t* bytes, std::size_t size) {
    if (WiFi.status() != WL_CONNECTED || !client_.connected() || size > 512) return 0;
    return client_.write(bytes, size);
}
upload::Read ArduinoTlsChannel::read(std::uint8_t* bytes, std::size_t size) {
    const int available = client_.available();
    if (available > 0) {
        const int count = client_.read(bytes, std::min(size, static_cast<std::size_t>(available)));
        return count > 0 ? upload::Read{static_cast<std::size_t>(count), upload::IoState::data} :
                           upload::Read{0, upload::IoState::error};
    }
    return {0, client_.connected() ? upload::IoState::pending : upload::IoState::eof};
}
void ArduinoTlsChannel::close() { client_.stop(); }
namespace {
bool spi_lock() { return instance.lockSPI(pdMS_TO_TICKS(5)); }
bool card_present() { return instance.io.digitalRead(EXPANDS_SD_DET) == LOW; }
}
bool MountedSdReader::open(const sessions::FrozenFile& file) {
    if (fd_ >= 0 || file.path.front() != '/' || file.path.back() != '\0' || !spi_lock()) return false;
    char path[64];
    const int length = std::snprintf(path, sizeof(path), "/sd%s", file.path.data());
    bool ok = length > 0 && length < static_cast<int>(sizeof(path)) && card_present();
    if (ok) {
        int flags = O_RDONLY;
#ifdef O_NOFOLLOW
        flags |= O_NOFOLLOW;
#endif
        fd_ = ::open(path, flags);
        struct stat st{};
        ok = fd_ >= 0 && fstat(fd_, &st) == 0 && S_ISREG(st.st_mode) &&
             st.st_size >= 0 && static_cast<std::uint64_t>(st.st_size) == file.bytes;
        if (!ok && fd_ >= 0) { ::close(fd_); fd_ = -1; }
    }
    instance.unlockSPI();
    return ok;
}
upload::Read MountedSdReader::read(std::uint8_t* bytes, std::size_t size) {
    if (fd_ < 0 || size > 512) return {0, upload::IoState::error};
    if (!spi_lock()) return {0, upload::IoState::pending};
    const auto count = card_present() ? ::read(fd_, bytes, size) : -1;
    instance.unlockSPI();
    return count < 0 ? upload::Read{0, upload::IoState::error} :
        upload::Read{static_cast<std::size_t>(count), count == 0 ? upload::IoState::eof : upload::IoState::data};
}
bool MountedSdReader::rewind() {
    if (fd_ < 0 || !spi_lock()) return false;
    const bool ok = card_present() && ::lseek(fd_, 0, SEEK_SET) == 0;
    instance.unlockSPI(); return ok;
}
void MountedSdReader::close() {
    // close() on an unbuffered read-only descriptor touches no file contents.
    // No lock acquisition loop: the owning worker keeps exclusive SD ownership.
    if (fd_ >= 0) { ::close(fd_); fd_ = -1; }
}
std::uint64_t upload_monotonic_ms(void*) {
    return static_cast<std::uint64_t>(esp_timer_get_time()) / 1000;
}
UploadWorker::UploadWorker(upload::Transport& transport, sessions::UploadQueue& queue)
    : transport_(transport), queue_(queue) {}
bool UploadWorker::start() {
    if (running_.load() || task_ != nullptr) return false;
    mailbox_ = xQueueCreateStatic(4, sizeof(Command), commands_.data(), &queue_buffer_);
    if (!mailbox_) return false;
    stopping_.store(false); running_.store(true);
    task_ = xTaskCreateStaticPinnedToCore(entry, "session-upload", sizeof(stack_), this, 1,
                                        stack_.data(), &task_buffer_, 1);
    if (!task_) { running_.store(false); return false; }
    return true;
}
bool UploadWorker::set_gates(upload::Gates gates) {
    if (!running_.load()) return false;
    Command command; command.kind = Kind::gates; command.gates = gates;
    if (gates.enabled) quiescent_.store(false);
    return xQueueSend(mailbox_, &command, 0) == pdTRUE;
}
UploadWorker::View UploadWorker::snapshot() const {
    portENTER_CRITICAL(&view_mutex_);
    const auto value = view_;
    portEXIT_CRITICAL(&view_mutex_);
    return value;
}
bool UploadWorker::enqueue(const sessions::Snapshot& session, bool approved) {
    if (!running_.load()) return false;
    Command command; command.kind = Kind::enqueue; command.session = session; command.approved = approved;
    return xQueueSend(mailbox_, &command, 0) == pdTRUE;
}
bool UploadWorker::cancel(std::uint64_t id) {
    if (!running_.load()) return false;
    Command command; command.kind = Kind::cancel; command.id = id;
    return xQueueSend(mailbox_, &command, 0) == pdTRUE;
}
void UploadWorker::entry(void* pointer) {
    auto& self = *static_cast<UploadWorker*>(pointer);
    while (!self.stopping_.load()) {
        Command command;
        for (unsigned n = 0; n < 4 && xQueueReceive(self.mailbox_, &command, 0) == pdTRUE; ++n) {
            if (command.kind == Kind::gates) {
                self.transport_.gates(command.gates); self.queue_.set_enabled(command.gates.enabled);
                self.quiescent_.store(!command.gates.enabled);
            } else if (command.kind == Kind::cancel) self.queue_.cancel(command.id);
            else {
                std::uint64_t id = 0;
                if (self.queue_.enqueue(command.session, command.approved, id)) self.last_id_.store(id);
            }
        }
        self.queue_.tick(upload_monotonic_ms(nullptr));
        portENTER_CRITICAL(&self.view_mutex_);
        self.view_ = {self.transport_.frozen_file(), self.transport_.outcome()};
        portEXIT_CRITICAL(&self.view_mutex_);
        vTaskDelay(pdMS_TO_TICKS(2) ? pdMS_TO_TICKS(2) : 1);
    }
    self.queue_.set_enabled(false); self.transport_.cancel();
    self.quiescent_.store(true);
    portENTER_CRITICAL(&self.view_mutex_);
    self.view_ = {self.transport_.frozen_file(), self.transport_.outcome()};
    portEXIT_CRITICAL(&self.view_mutex_);
    self.running_.store(false);
    vTaskDelete(nullptr);
}
} // namespace field::arduino
