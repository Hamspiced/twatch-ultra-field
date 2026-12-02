// SPDX-License-Identifier: GPL-3.0-only
#include "runtime.hpp"
#include <cstdlib>
#include <iostream>

namespace {
void check(bool value, int line) {
    if (!value) {
        std::cerr << "Collection admission failed at line " << line << '\n';
        std::exit(1);
    }
}
#define CHECK(value) check((value), __LINE__)
struct Source final : wardrive::ScanSource {
    unsigned starts = 0, polls = 0;
    wardrive::SourceInfo info() const override {
        return {0, wardrive::SourceKind::Replay, "Admission fixture", true};
    }
    bool start() override { ++starts; return true; }
    void stop() override {}
    std::optional<wardrive::Observation> poll(std::uint64_t) override {
        ++polls;
        return {};
    }
};
}
int main() {
    Source source;
    wardrive::WardriveApp app(8);
    CHECK(app.add_source(source));
    watch::Runtime runtime(app);
    runtime.set_collection_admission(false);
    CHECK(runtime.post({watch::CommandType::OpenObservations}));
    CHECK(runtime.post({watch::CommandType::StartWardrive}));
    runtime.tick(1);
    CHECK(source.starts == 0 && source.polls == 0);
    runtime.set_collection_admission(true);
    CHECK(runtime.post({watch::CommandType::StartWardrive}));
    runtime.tick(2);
    CHECK(source.starts == 1 && app.dashboard().state == wardrive::AppState::Running);
    for (bool battery : {true, false}) {
        if (battery) runtime.set_critical_battery(true);
        else runtime.set_alarm(true);
        runtime.tick(battery ? 3 : 20);
        CHECK(app.dashboard().state == wardrive::AppState::Paused);
        const auto starts = source.starts, polls = source.polls;
        runtime.set_collection_admission(false);
        runtime.set_critical_battery(false);
        runtime.set_alarm(false);
        for (std::uint64_t now = battery ? 4 : 21; now < (battery ? 10u : 27u); ++now)
            runtime.tick(now);
        CHECK(app.dashboard().state == wardrive::AppState::Paused);
        CHECK(source.starts == starts && source.polls == polls);
        runtime.set_collection_admission(true);
        runtime.tick(battery ? 11 : 28);
        CHECK(source.starts == starts + 1 && source.polls > polls);
    }
    CHECK(runtime.post({watch::CommandType::Home}));
    runtime.tick(30);
    const auto starts = source.starts;
    CHECK(runtime.post({watch::CommandType::StartWardrive}));
    runtime.tick(31);
    CHECK(app.dashboard().state == wardrive::AppState::Idle && source.starts == starts);
    std::cout << "Initial start, critical/alarm recovery, field page and Home admission passed\n";
}
