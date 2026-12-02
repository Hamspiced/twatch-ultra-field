// SPDX-License-Identifier: GPL-3.0-only
#include "wardrive/app.hpp"
#include <algorithm>

namespace wardrive {
bool WardriveApp::add_source(ScanSource& source) {
    if (state_ != AppState::Idle || sources_.size() >= 8 || source.info().id >= 64)
        return false;
    for (const auto* s : sources_) if (s->info().id == source.info().id) return false;
    sources_.push_back(&source);
    return true;
}
bool WardriveApp::select_source(ScanSource& source) {
    stop();
    sources_.clear();
    return add_source(source);
}
void WardriveApp::stop_sources() {
    for (auto* source : sources_) source->stop();
}
bool WardriveApp::start() {
    if (state_ == AppState::Running) return true;
    if (state_ == AppState::Paused) return false;
    if (!visible_ || sources_.empty()) return false;
    for (auto* source : sources_) {
        if (!source->info().available || !source->start()) {
            stop_sources();
            state_ = AppState::Error;
            status_ = "Selected source unavailable";
            return false;
        }
    }
    state_ = AppState::Running;
    status_ = "Scanning";
    return true;
}
void WardriveApp::stop() {
    stop_sources();
    state_ = AppState::Idle;
    status_ = "Stopped";
}
void WardriveApp::leave() {
    visible_ = false;
    if (!background_) stop();
}
void WardriveApp::set_background(bool enabled) {
    background_ = enabled;
    if (!enabled && !visible_) stop();
}
void WardriveApp::suspend() {
    if (state_ != AppState::Running) return;
    stop_sources();
    state_ = AppState::Paused;
    status_ = "Paused by watch resource manager";
}
bool WardriveApp::resume() {
    if (state_ != AppState::Paused || (!visible_ && !background_)) return false;
    state_ = AppState::Idle;
    // A hidden background session may resume only if it was already running.
    const bool was_visible = visible_;
    visible_ = true;
    const bool ok = start();
    visible_ = was_visible;
    return ok;
}
void WardriveApp::set_privacy(PrivacyPolicy policy) {
    if (!privacy_.replace(policy)) return;
    store_.clear();
    status_ = state_ == AppState::Running ? "Scanning; privacy history cleared" :
                                         "Privacy updated; history cleared";
}
void WardriveApp::tick(std::uint64_t now) {
    if (now < last_tick_) return;
    last_tick_ = now;
    if (state_ != AppState::Running) return;
    for (auto* source : sources_) {
        for (unsigned budget = 0; budget < 16; ++budget) {
            auto o = source->poll(now);
            if (!o) break;
            o->source_id = source->info().id;
            if (!normalize(*o, now)) { ++dropped_; continue; }
            const auto result = store_.ingest(*o, now, privacy_);
            if (result != IngestResult::Filtered && result != IngestResult::Invalid &&
                observation_sink_) observation_sink_(*o);
            if (result == IngestResult::Filtered) ++filtered_;
            else if (result == IngestResult::Full) ++cache_omissions_;
            else if (result != IngestResult::Inserted && result != IngestResult::Updated)
                ++dropped_;
        }
    }
}
Dashboard WardriveApp::dashboard() const {
    Dashboard d{state_, visible_, background_, store_.contacts().size(),
                0, 0, filtered_, dropped_, status_};
    d.cache_omissions = cache_omissions_;
    for (const auto& c : store_.contacts()) {
        if (c.latest.type == SignalType::Wifi) ++d.wifi;
        if (c.latest.type == SignalType::Ble) ++d.ble;
    }
    return d;
}
ExportResult WardriveApp::export_session(const WriteChunk& write, ExportMode mode) const {
    return export_csv(store_, privacy_, write, mode);
}
}
