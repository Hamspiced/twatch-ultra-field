// SPDX-License-Identifier: GPL-3.0-only
#include "upload.hpp"
#include <algorithm>
#include <cstring>
#include <stdexcept>

namespace field::upload {
namespace {
std::uint32_t update(std::uint32_t crc, const std::uint8_t* bytes, std::size_t count) {
    for (std::size_t i = 0; i < count; ++i) {
        crc ^= bytes[i];
        for (unsigned bit = 0; bit < 8; ++bit)
            crc = (crc >> 1) ^ (0xedb88320U & (0U - (crc & 1U)));
    }
    return crc;
}
}
Transport::Transport(Config config, FrozenReader& file, TlsChannel& tls, Now now, void* clock)
    : config_(config), file_(file), tls_(tls), now_(now), clock_(clock) {
    auto* copied = reinterpret_cast<volatile std::uint8_t*>(&config);
    for (std::size_t i = 0; i < sizeof(config); ++i) copied[i] = 0;
    if (!now) throw std::invalid_argument("missing monotonic clock");
}
Transport::~Transport() {
    cancel();
    const auto wipe = [](void* data, std::size_t size) {
        auto* p = static_cast<volatile std::uint8_t*>(data);
        for (std::size_t i = 0; i < size; ++i) p[i] = 0;
    };
    wipe(&config_, sizeof(config_));
    wipe(&request_, sizeof(request_));
    wipe(response_.data(), response_.size());
    wipe(chunk_.data(), chunk_.size());
    wipe(window_.data(), window_.size());
}
bool Transport::allowed() const {
    return gates_.enabled && gates_.network_connected && gates_.wifi_exclusive &&
           gates_.sd_exclusive && gates_.system_utc_trusted;
}
void Transport::finish(sessions::UploadPoll result, Failure failure) {
    if (tls_open_) { tls_.close(); tls_open_ = false; }
    if (file_open_) { file_.close(); file_open_ = false; }
    outcome_.result = result; outcome_.failure = failure;
    outcome_.delivery_ambiguous = sent_ && result != sessions::UploadPoll::success &&
        ((result == sessions::UploadPoll::retryable_error &&
          !(failure == Failure::rejected && outcome_.http_status == 429)) || failure == Failure::cancelled ||
         failure == Failure::invalid_response || failure == Failure::response_too_large ||
         failure == Failure::file_changed || failure == Failure::file_io || failure == Failure::ownership);
    outcome_.retryable = result == sessions::UploadPoll::retryable_error;
    outcome_.retry_suppressed = outcome_.retryable && outcome_.delivery_ambiguous && !config_.retry_ambiguous;
    if (outcome_.retry_suppressed) outcome_.result = sessions::UploadPoll::fatal_error;
    phase_ = Phase::done;
}
bool Transport::begin(const sessions::FrozenFile& frozen) {
    if (phase_ != Phase::idle && phase_ != Phase::done) return false;
    outcome_ = {}; frozen_ = frozen; sent_ = false;
    chunk_size_ = offset_ = response_size_ = window_size_ = 0;
    file_bytes_ = 0; crc_ = 0xffffffffU;
    started_ = progress_ = now_(clock_);
    if (!allowed()) { finish(sessions::UploadPoll::fatal_error, Failure::ownership); return true; }
    if (!build_request(config_, frozen, request_)) {
        finish(sessions::UploadPoll::fatal_error, Failure::configuration); return true;
    }
    if (!file_.open(frozen)) {
        file_.close(); finish(sessions::UploadPoll::fatal_error, Failure::file_io); return true;
    }
    file_open_ = true; phase_ = Phase::verify;
    return true;
}
void Transport::cancel() {
    if (phase_ != Phase::idle && phase_ != Phase::done)
        finish(sessions::UploadPoll::fatal_error, Failure::cancelled);
}
bool Transport::send(const std::uint8_t* bytes, std::size_t size) {
    const auto count = std::min<std::size_t>(512, size - offset_);
    sent_ = true; // A failed write may already have sent a prefix.
    const auto written = tls_.write(bytes + offset_, count);
    if (written == 0 || written > count) {
        finish(sessions::UploadPoll::retryable_error, Failure::network_io); return false;
    }
    offset_ += written; progress_ = now_(clock_);
    return offset_ == size;
}
sessions::UploadPoll Transport::poll() {
    if (phase_ == Phase::done) return outcome_.result;
    if (phase_ == Phase::idle) return sessions::UploadPoll::fatal_error;
    const auto now = now_(clock_);
    if (!allowed()) { finish(sessions::UploadPoll::fatal_error, Failure::ownership); return outcome_.result; }
    if (now < progress_ || now < started_ || now - progress_ >= config_.idle_timeout_ms ||
        now - started_ >= config_.total_timeout_ms) {
        finish(sessions::UploadPoll::retryable_error, Failure::timeout); return outcome_.result;
    }
    if (phase_ == Phase::verify) {
        const auto read = file_.read(chunk_.data(), chunk_.size());
        if (read.bytes > chunk_.size() || read.state == IoState::error ||
            (read.state == IoState::data && read.bytes == 0)) {
            finish(sessions::UploadPoll::fatal_error, Failure::file_io); return outcome_.result;
        }
        if (read.bytes > frozen_.bytes - file_bytes_) {
            finish(sessions::UploadPoll::fatal_error, Failure::file_changed); return outcome_.result;
        }
        const auto boundary = std::string_view(request_.boundary.data());
        for (std::size_t i = 0; !boundary.empty() && i < read.bytes; ++i) {
            if (window_size_ == boundary.size()) {
                std::move(window_.begin() + 1, window_.begin() + window_size_, window_.begin());
                --window_size_;
            }
            window_[window_size_++] = static_cast<char>(chunk_[i]);
            if (window_size_ == boundary.size() &&
                std::equal(boundary.begin(), boundary.end(), window_.begin())) {
                finish(sessions::UploadPoll::fatal_error, Failure::boundary_collision); return outcome_.result;
            }
        }
        file_bytes_ += read.bytes; crc_ = update(crc_, chunk_.data(), read.bytes);
        if (read.bytes) progress_ = now;
        if (read.state == IoState::eof) {
            if (file_bytes_ != frozen_.bytes || ~crc_ != frozen_.crc32 || !file_.rewind())
                finish(sessions::UploadPoll::fatal_error, Failure::file_changed);
            else { phase_ = Phase::connect; file_bytes_ = 0; crc_ = 0xffffffffU; }
        }
    } else if (phase_ == Phase::connect) {
        if (!tls_.connect(request_.host, config_.sdk_trust_bundle ? nullptr : config_.ca_pem.data(), config_.call_timeout_ms)) {
            tls_.close(); finish(sessions::UploadPoll::retryable_error, Failure::tls_or_connect);
        } else { tls_open_ = true; phase_ = Phase::headers; offset_ = 0; progress_ = now_(clock_); }
    } else if (phase_ == Phase::headers) {
        if (send(reinterpret_cast<const std::uint8_t*>(request_.headers.data()), request_.header_size)) {
            phase_ = request_.preamble_size ? Phase::preamble : Phase::file;
            offset_ = chunk_size_ = 0;
        }
    } else if (phase_ == Phase::preamble) {
        if (send(reinterpret_cast<const std::uint8_t*>(request_.preamble.data()), request_.preamble_size)) {
            phase_ = Phase::file; offset_ = chunk_size_ = 0;
        }
    } else if (phase_ == Phase::file) {
        if (chunk_size_) {
            if (send(chunk_.data(), chunk_size_)) offset_ = chunk_size_ = 0;
        } else {
            const auto read = file_.read(chunk_.data(), chunk_.size());
            if (read.bytes > chunk_.size() || read.state == IoState::error ||
                (read.state == IoState::data && !read.bytes)) {
                finish(sessions::UploadPoll::fatal_error, Failure::file_io); return outcome_.result;
            }
            if (read.bytes > frozen_.bytes - file_bytes_) {
                finish(sessions::UploadPoll::fatal_error, Failure::file_changed); return outcome_.result;
            }
            file_bytes_ += read.bytes; crc_ = update(crc_, chunk_.data(), read.bytes);
            if (read.bytes) {
                chunk_size_ = read.bytes; progress_ = now;
            } else if (read.state == IoState::eof) {
                if (file_bytes_ != frozen_.bytes || ~crc_ != frozen_.crc32)
                    finish(sessions::UploadPoll::fatal_error, Failure::file_changed);
                else { phase_ = request_.trailer_size ? Phase::trailer : Phase::response; offset_ = 0; }
            }
        }
    } else if (phase_ == Phase::trailer) {
        if (send(reinterpret_cast<const std::uint8_t*>(request_.trailer.data()), request_.trailer_size)) {
            phase_ = Phase::response; offset_ = 0;
        }
    } else if (phase_ == Phase::response) {
        const auto read = tls_.read(chunk_.data(), chunk_.size());
        if (read.bytes > chunk_.size() || read.state == IoState::error) {
            finish(sessions::UploadPoll::retryable_error, Failure::network_io); return outcome_.result;
        }
        if (read.bytes > response_.size() - response_size_) {
            finish(sessions::UploadPoll::fatal_error, Failure::response_too_large); return outcome_.result;
        }
        std::copy_n(chunk_.data(), read.bytes, response_.data() + response_size_); response_size_ += read.bytes;
        if (read.bytes) progress_ = now;
        if (read.state == IoState::eof) {
            outcome_ = parse_response(config_.provider, std::string_view(response_.data(), response_size_));
            finish(outcome_.result, outcome_.failure);
        }
    }
    return outcome_.result;
}
} // namespace field::upload
