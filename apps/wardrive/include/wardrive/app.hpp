// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include "wardrive/csv.hpp"
#include "wardrive/source.hpp"
#include <vector>

namespace wardrive {
enum class AppState { Idle, Running, Paused, Error };
struct Dashboard {
    AppState state = AppState::Idle;
    bool visible = false;
    bool background_enabled = false;
    std::size_t unique = 0;
    std::size_t wifi = 0;
    std::size_t ble = 0;
    std::uint64_t filtered = 0;
    std::uint64_t dropped = 0;
    std::string_view status;
    std::uint64_t cache_omissions = 0;
};
class WardriveApp {
public:
    explicit WardriveApp(std::size_t capacity = 512, MemoryResource memory = {})
        : store_(capacity, memory), privacy_(memory) {}
    WardriveApp(const WardriveApp&) = delete;
    WardriveApp& operator=(const WardriveApp&) = delete;
    ~WardriveApp() { stop(); }
    // Sources outlive this app. The watch resource manager grants access before start.
    bool add_source(ScanSource& source);
    bool select_source(ScanSource& source);
    void set_observation_sink(std::function<void(const Observation&)> sink) {
        observation_sink_ = std::move(sink);
    }
    void enter() { visible_ = true; }
    void leave();
    bool start();
    void stop();
    void suspend();
    bool resume();
    void set_background(bool enabled);
    void set_privacy(PrivacyPolicy policy);
    const PrivacyPolicy& privacy() const noexcept { return privacy_; }
    void tick(std::uint64_t now_ms);
    Dashboard dashboard() const;
    const ObservationStore& store() const { return store_; }
    ExportResult export_session(const WriteChunk& write,
                                ExportMode mode = ExportMode::Local) const;
private:
    void stop_sources();
    ObservationStore store_;
    PrivacyPolicy privacy_;
    std::vector<ScanSource*> sources_;
    AppState state_ = AppState::Idle;
    bool visible_ = false;
    bool background_ = false;
    std::uint64_t filtered_ = 0;
    std::uint64_t dropped_ = 0;
    std::uint64_t cache_omissions_ = 0;
    std::uint64_t last_tick_ = 0;
    std::string_view status_ = "Open app and press Start";
    std::function<void(const Observation&)> observation_sink_;
};
}
