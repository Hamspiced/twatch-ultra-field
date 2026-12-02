// SPDX-License-Identifier: GPL-3.0-only
#include "manual_clock_controller.hpp"
#include <cstdlib>
#include <iostream>
#include <string>
#include <vector>

using namespace field::arduino;
using namespace manual_time;
namespace {
unsigned checks = 0;
void check(bool ok, int line) {
    ++checks;
    if (!ok) { std::cerr << "Check failed at line " << line << '\n'; std::exit(1); }
}
#define CHECK(...) check(static_cast<bool>((__VA_ARGS__)), __LINE__)
constexpr Utc base = 1760000000;
struct Fake final : ClockIo {
    struct Call { char kind; Mono at; Utc utc; };
    Mono now = 0, rtc_at = 0, sdk_at = 0;
    std::optional<Utc> rtc = base, sdk = base;
    bool rtc_write_ok = true, sdk_write_ok = true, zone_ok = true;
    bool rtc_read_ok = true, sdk_read_ok = true;
    Utc rtc_error = 0, sdk_error = 0;
    unsigned invalidations = 0;
    std::vector<Call> calls;
    std::optional<Utc> accepted;
    std::optional<watch_time::GnssSample> sample;
    std::string zone;
    std::optional<Utc> read_rtc() override {
        calls.push_back({'R',now,0});
        return rtc && rtc_read_ok ? std::optional<Utc>(*rtc + static_cast<Utc>((now-rtc_at)/1000) + rtc_error) : std::nullopt;
    }
    bool write_rtc(Utc value) override {
        calls.push_back({'W',now,value});
        if (rtc_write_ok) { rtc = value; rtc_at = now; }
        return rtc_write_ok;
    }
    std::optional<Utc> read_sdk() override {
        calls.push_back({'S',now,0});
        return sdk && sdk_read_ok ? std::optional<Utc>(*sdk + static_cast<Utc>((now-sdk_at)/1000) + sdk_error) : std::nullopt;
    }
    bool write_sdk(Utc value) override {
        calls.push_back({'T',now,value});
        if (sdk_write_ok) { sdk = value; sdk_at = now; }
        return sdk_write_ok;
    }
    std::optional<watch_time::GnssSample> gnss_sample() const override { return sample; }
    bool apply_timezone(std::string_view value) override {
        calls.push_back({'Z',now,0});
        if (zone_ok) zone = value;
        return zone_ok;
    }
    void accept_utc(Utc value, Mono) override { accepted = value; calls.push_back({'A',now,value}); }
    void invalidate_utc() override { accepted.reset(); ++invalidations; calls.push_back({'I',now,0}); }
    unsigned count(char kind) const {
        unsigned value = 0;
        for (const auto& call : calls) if (call.kind == kind) ++value;
        return value;
    }
};
void tick(ManualClockController& clock, Fake& io, Mono now, bool battery = false) {
    io.now = now;
    clock.tick(now,battery);
}
manual_time_ui::Command save(std::string_view date = "2026-01-01",
                            std::string_view time = "12:34:56", const char* zone = "UTC0",
                            Fold fold = Fold::Unspecified, Basis basis = Basis::Utc) {
    manual_time_ui::Command command;
    command.kind = manual_time_ui::Kind::Save;
    CHECK(parse_form(date,time,zone,fold,basis,command.request) == Error::None);
    return command;
}
void boot_trust() {
    Fake io;
    io.sdk.reset();
    FirmwareClockState state;
    ManualClockController clock(io);
    CHECK(clock.begin(state));
    CHECK(!clock.begin(state));
    CHECK(!clock.utc() && !io.accepted);
    tick(clock,io,0);
    CHECK(!clock.utc() && clock.busy() && io.count('T') == 0 && io.count('W') == 0);
    tick(clock,io,1);
    CHECK(io.count('T') == 1 && !clock.utc());
    tick(clock,io,2);
    CHECK(clock.utc() == base && io.accepted == base && !clock.busy());
    CHECK(clock.source() == Source::RtcHoldover);
    CHECK(io.count('R') == 1 && io.count('S') == 2);
    tick(clock,io,999);
    CHECK(io.count('R') == 1);
    tick(clock,io,1000);
    CHECK(io.count('R') == 2);
    io.rtc.reset();
    tick(clock,io,2000);
    CHECK(clock.utc() && clock.source() == Source::RtcHoldover);
    CHECK(clock.model().error == Error::RtcRead);
    Fake untrusted;
    untrusted.rtc.reset();
    ManualClockController no_rtc(untrusted);
    FirmwareClockState unknown;
    CHECK(no_rtc.begin(unknown));
    tick(no_rtc,untrusted,0);
    CHECK(!no_rtc.utc() && !untrusted.accepted && no_rtc.gnss_request());
}
void manual_save_and_restart() {
    Fake io;
    FirmwareClockState state;
    state.watch.clock = {1,true,base - 3*86400};
    state.watch.alarm_memory = {true,20261101};
    state.manual.source = Source::Gps;
    ManualClockController clock(io);
    CHECK(clock.begin(state));
    tick(clock,io,0);
    CHECK(clock.gnss_request());
    const auto command = save("2026-01-01","12:34:56","EST5EDT,M3.2.0/2,M11.1.0/2");
    const auto intended = *resolve(command.request).selected;
    const auto before = io.calls.size();
    CHECK(clock.submit(command) && io.calls.size() == before); // Queue only.
    tick(clock,io,100);
    CHECK(clock.busy() && !clock.gnss_request() && io.calls.back().kind == 'W');
    CHECK(state.manual.source == Source::Gps);
    CHECK(std::string(state.watch.settings.timezone_rule.data()) == "UTC0");
    tick(clock,io,101);
    CHECK(io.calls.back().kind == 'R'); // No premature SDK auto-repair during manual commit.
    CHECK(io.count('T') == 0 && io.count('Z') == 1);
    tick(clock,io,102);
    CHECK(io.calls.back().kind == 'T');
    tick(clock,io,103);
    CHECK(clock.source() == Source::Manual && clock.utc() == intended && io.accepted == intended);
    CHECK(state.manual.source == Source::Manual && state.manual.manual_anchor_utc == intended);
    CHECK(state.watch.clock.last_success_utc == base - 3*86400);
    CHECK(state.watch.alarm_memory.consumed && state.watch.alarm_memory.day_id == 20261101);
    CHECK(std::string(state.watch.settings.timezone_rule.data()) == "EST5EDT,M3.2.0/2,M11.1.0/2");
    CHECK(io.count('Z') == 2 && io.count('W') == 1 && io.count('T') == 1);
    CHECK(clock.dirty() && clock.model().saved && !clock.model().persistent);
    clock.mark_persisted(false);
    CHECK(clock.storage_failed() && clock.model().error == Error::Storage && clock.dirty());
    clock.mark_persisted(true);
    CHECK(!clock.storage_failed() && !clock.dirty() && clock.model().persistent);
    Encoded bytes;
    CHECK(encode(state,bytes) == CodecStatus::Ok);
    FirmwareClockState restored;
    CHECK(decode(bytes.data(),bytes.size(),restored).code == CodecStatus::Ok);
    Fake reboot_io;
    reboot_io.rtc = intended + 23*3600;
    reboot_io.sdk.reset();
    ManualClockController reboot(reboot_io);
    CHECK(reboot.begin(restored));
    tick(reboot,reboot_io,0);
    tick(reboot,reboot_io,1);
    tick(reboot,reboot_io,2);
    CHECK(reboot.source() == Source::Manual && !reboot.gnss_request());
    CHECK(reboot.model().hold_remaining_ms == watch_time::hour_ms - 2);
    const auto old_revision = reboot.revision();
    CHECK(reboot.set_interval_hours(48));
    tick(reboot,reboot_io,3);
    CHECK(reboot.model().hold_remaining_ms == 25*watch_time::hour_ms - 3);
    CHECK(restored.watch.settings.gps_interval_hours == 48);
    reboot.mark_persisted(true,old_revision);
    CHECK(reboot.dirty());
    reboot.mark_persisted(true);
    CHECK(!reboot.dirty());
    CHECK(!reboot.set_interval_hours(36));
}
void conversion_and_failures() {
    for (unsigned failure = 0; failure < 6; ++failure) {
        Fake io;
        FirmwareClockState state;
        ManualClockController clock(io);
        CHECK(clock.begin(state)); tick(clock,io,0);
        CHECK(clock.submit(save()));
        if (failure == 0) io.rtc_write_ok = false;
        tick(clock,io,10);
        if (failure == 1) io.rtc_error = 100;
        if (failure == 2) io.rtc_read_ok = false;
        tick(clock,io,11);
        if (failure == 3) io.sdk_write_ok = false;
        tick(clock,io,12);
        if (failure == 4) io.sdk_error = 100;
        if (failure == 5) io.sdk_read_ok = false;
        tick(clock,io,13);
        CHECK(clock.model().error != Error::None);
        CHECK(clock.source() != Source::Manual && !clock.model().saved);
        CHECK(!state.watch.clock.has_last_success);
    }
    Fake io;
    FirmwareClockState state;
    ManualClockController clock(io);
    CHECK(clock.begin(state)); tick(clock,io,0);
    CHECK(clock.submit(save("2026-03-08","02:30:00","EST5EDT,M3.2.0/2,M11.1.0/2",{},Basis::Local)));
    tick(clock,io,10);
    CHECK(clock.model().error == Error::Gap && io.count('W') == 0);
    CHECK(clock.submit(save("2026-11-01","01:30:00","EST5EDT,M3.2.0/2,M11.1.0/2",{},Basis::Local)));
    tick(clock,io,11);
    CHECK(clock.model().error == Error::FoldChoiceRequired && io.count('W') == 0);
    CHECK(clock.submit(save("2026-11-01","01:30:00","EST5EDT,M3.2.0/2,M11.1.0/2",Fold::Later,Basis::Local)));
    tick(clock,io,12);
    tick(clock,io,13);
    tick(clock,io,14);
    tick(clock,io,15);
    CHECK(clock.source() == Source::Manual);
    CHECK(clock.model().displayed.hour == 1 && clock.model().displayed.minute == 30);
    CHECK(clock.submit(save()));
    tick(clock,io,20);
    CHECK(clock.submit({manual_time_ui::Kind::Cancel,{}}));
    tick(clock,io,21);
    CHECK(clock.model().error == Error::Cancelled && clock.source() != Source::Manual);
    Fake zone_failure;
    FirmwareClockState zone_state;
    ManualClockController zone_clock(zone_failure);
    CHECK(zone_clock.begin(zone_state)); tick(zone_clock,zone_failure,0);
    zone_failure.zone_ok = false;
    CHECK(zone_clock.submit(save("2026-01-01","12:00:00","EST5EDT,M3.2.0/2,M11.1.0/2")));
    for (unsigned n = 10; n <= 13; ++n) tick(zone_clock,zone_failure,n);
    CHECK(zone_clock.source() == Source::Manual && zone_clock.model().error == Error::Environment);
    CHECK(!zone_clock.model().saved && zone_clock.dirty());
    CHECK(std::string(zone_state.watch.settings.timezone_rule.data()) == "UTC0");
}
void gps_checks() {
    Fake io;
    FirmwareClockState state;
    state.manual = {Source::Manual,true,base};
    ManualClockController clock(io);
    CHECK(clock.begin(state)); tick(clock,io,0);
    CHECK(clock.source() == Source::Manual && !clock.gnss_request());
    CHECK(clock.submit({manual_time_ui::Kind::SyncGpsNow,{}}));
    tick(clock,io,10,true);
    CHECK(!clock.gnss_request());
    tick(clock,io,11);
    CHECK(clock.gnss_request());
    io.sample = watch_time::GnssSample{true,base+60,12};
    tick(clock,io,12);
    CHECK(clock.busy() && !clock.gps_state().has_last_success && !clock.gnss_request());
    tick(clock,io,13);
    tick(clock,io,14);
    tick(clock,io,15);
    CHECK(!clock.gps_state().has_last_success);
    tick(clock,io,16);
    CHECK(clock.source() == Source::Gps && clock.gps_state().last_success_utc == base+60);
    CHECK(state.manual.source == Source::Gps && !state.manual.has_manual_anchor);
    CHECK(io.count('Z') == 1); // GPS never changes timezone or becomes a manual source.
    CHECK(io.accepted == base+60);
    clock.mark_persisted(false);
    CHECK(clock.model().error == Error::Storage && clock.storage_failed());
    Fake unavailable;
    FirmwareClockState manual;
    manual.manual = {Source::Manual,true,base};
    ManualClockController indoors(unavailable);
    CHECK(indoors.begin(manual)); tick(indoors,unavailable,0);
    CHECK(indoors.submit({manual_time_ui::Kind::SyncGpsNow,{}}));
    tick(indoors,unavailable,1);
    tick(indoors,unavailable,120001);
    CHECK(indoors.source() == Source::Manual && !indoors.gps_state().has_last_success);
    CHECK(indoors.model().hold_remaining_ms > 23*watch_time::hour_ms);
    Fake jumping;
    FirmwareClockState held;
    held.manual = {Source::Manual,true,base};
    ManualClockController jump(jumping);
    CHECK(jump.begin(held)); tick(jump,jumping,0);
    jumping.rtc = base + 86400;
    tick(jump,jumping,1000);
    CHECK(jump.utc() == base + 1); // New unverified RTC has not escaped into context/UI.
    tick(jump,jumping,1001);
    tick(jump,jumping,1002);
    CHECK(jump.source() == Source::Manual && !jump.gnss_request());
    CHECK(held.manual.manual_anchor_utc == base);
    CHECK(jump.model().hold_remaining_ms == 24*watch_time::hour_ms - 1002);
}
void queue_and_clock_reset() {
    Fake io;
    FirmwareClockState state;
    ManualClockController clock(io);
    CHECK(clock.begin(state)); tick(clock,io,1000);
    for (unsigned i = 0; i < 8; ++i) CHECK(clock.submit({manual_time_ui::Kind::Cancel,{}}));
    CHECK(!clock.submit({manual_time_ui::Kind::Cancel,{}}) && clock.queue_drops() == 1);
    tick(clock,io,999);
    CHECK(clock.model().error == Error::ClockReset);
    CHECK(!state.watch.clock.has_last_success);
}
} // namespace
int main() {
    boot_trust();
    manual_save_and_restart();
    conversion_and_failures();
    gps_checks();
    queue_and_clock_reset();
    std::cout << checks << " operational clock checks passed\n";
}
