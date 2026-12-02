// SPDX-License-Identifier: GPL-3.0-only
#include "wardrive/app.hpp"
#include <iostream>

class ReplaySource final : public wardrive::ScanSource {
public:
    wardrive::SourceInfo info() const override {
        return {0, wardrive::SourceKind::Replay, "Synthetic replay (not live RF)", true};
    }
    bool start() override { running_ = true; delivered_ = false; return true; }
    void stop() override { running_ = false; }
    std::optional<wardrive::Observation> poll(std::uint64_t now) override {
        if (!running_ || delivered_) return {};
        delivered_ = true;
        wardrive::Observation o;
        o.key = "00:11:22:33:44:55";
        o.name = "Synthetic demo";
        o.auth = "[WPA2_PSK]";
        o.channel = 6;
        o.frequency_mhz = 2437;
        o.rssi = -53;
        o.observed_ms = now;
        o.utc_seconds = 1767225600;
        return o;
    }
private:
    bool running_ = false;
    bool delivered_ = false;
};
int main() {
    ReplaySource source;
    wardrive::WardriveApp app;
    app.add_source(source);
    app.enter();
    std::cout << "Wardrive watch app: synthetic replay only; no radio hardware\n";
    if (!app.start()) return 1;
    app.tick(1000);
    std::cout << "Unique networks: " << app.dashboard().unique << '\n';
    const auto result = app.export_session([](std::string_view chunk) {
        std::cout << chunk;
        return static_cast<bool>(std::cout);
    });
    app.leave();
    std::cout << "Returned home; scanning stopped: "
              << (app.dashboard().state == wardrive::AppState::Idle) << '\n';
    return result.ok ? 0 : 1;
}
