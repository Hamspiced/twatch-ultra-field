// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include "watch_time.hpp"
#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string_view>

namespace manual_time {
using Utc = std::int64_t;
using Mono = std::uint64_t;
enum class Source : std::uint8_t { Unset, RtcHoldover, Gps, Manual };
enum class Fold : std::uint8_t { Unspecified, Earlier, Later };
enum class Basis : std::uint8_t { Local, Utc };
enum class Error {
    None, InvalidDate, InvalidTime, InvalidZone, Gap, FoldChoiceRequired, OutOfRange,
    Environment, RtcWrite, RtcRead, RtcMismatch, SdkWrite, SdkRead, SdkMismatch,
    Timeout, ClockReset, Cancelled, QueueFull, Storage
};
struct Civil {
    unsigned year = 2026, month = 1, day = 1, hour = 0, minute = 0, second = 0;
};
struct Request {
    Civil civil;
    std::array<char, 64> timezone{{'U','T','C','0','\0'}};
    Fold fold = Fold::Unspecified;
    Basis basis = Basis::Local;
};
struct Resolution {
    Error error = Error::None;
    std::array<Utc, 2> candidates{};
    std::size_t count = 0;
    std::optional<Utc> selected;
};
bool valid_civil(Civil civil);
Error parse_form(std::string_view date, std::string_view time, std::string_view zone,
                 Fold fold, Basis basis, Request& output);
// Serialized coordinator task only: libc uses process-global TZ. These calls
// temporarily configure a validated bounded POSIX rule and restore prior TZ.
// No other task may call TZ/setenv/tzset/mktime/localtime concurrently.
Resolution resolve(const Request& request);
Error local_civil(Utc utc, std::string_view zone, Civil& output);
const char* error_text(Error error);
const char* source_text(Source source);

enum class ActionKind { None, WriteRtc, ReadRtc, WriteSdk, ReadSdk };
struct Action {
    ActionKind kind = ActionKind::None;
    std::uint64_t token = 0; // Execute each token once; echo it in Reply.
    Utc utc = 0;
    Mono reference_ms = 0; // Extrapolate write target via write_value() at execution.
};
std::optional<Utc> write_value(Action action, Mono now);
struct Reply {
    std::uint64_t token = 0;
    bool ok = false;
    std::optional<Utc> readback;
};
struct AcceptedManual {
    Utc utc = 0;
    Mono at_ms = 0;
    std::uint64_t transaction = 0;
};
struct CommitSnapshot {
    Action pending;
    Error error = Error::None;
    bool rtc_touched = false, sdk_touched = false;
    bool complete = false;
    // Partial hardware changes must not retain an old "GPS synchronized" label.
    bool invalidate_context = false;
};
// One coordinator-owned instance; no I/O. RTC write -> RTC readback -> SDK write
// -> SDK readback, all within 10s. Readbacks allow 1s quantization tolerance.
// A successful take_success() must be applied once to Service and persisted;
// storage failure remains visible as Manual/unsaved, not GPS success.
class Commit {
public:
    bool begin(Utc utc, Mono now);
    bool reply(Reply result, Mono now);
    void tick(Mono now);
    void cancel();
    CommitSnapshot snapshot() const { return snapshot_; }
    std::optional<AcceptedManual> take_success();
private:
    void next(ActionKind kind, Utc utc = 0, Mono at = 0);
    void fail(Error error);
    CommitSnapshot snapshot_;
    Utc requested_utc_ = 0, verified_rtc_ = 0;
    Mono began_ = 0, previous_ = 0, rtc_at_ = 0;
    std::uint64_t next_token_ = 1, transaction_ = 0;
    std::optional<AcceptedManual> success_;
};

struct Metadata {
    Source source = Source::RtcHoldover;
    bool has_manual_anchor = false;
    Utc manual_anchor_utc = 0;
};
bool valid_metadata(const Metadata& metadata);
struct GpsProposal {
    std::uint64_t token = 0;
    Utc utc = 0;
    Mono at_ms = 0;
};
struct SyncInput {
    Mono now_ms = 0;
    std::optional<Utc> rtc_utc;
    std::optional<watch_time::GnssSample> gnss;
    bool low_battery = false, acquisition_allowed = true, sync_now = false;
};
struct SyncOutput {
    Source source = Source::Unset;
    std::optional<Utc> utc;
    watch_time::State state = watch_time::State::Idle;
    bool gnss_power_requested = false;
    bool routine_held = false;
    Mono routine_hold_remaining_ms = 0;
    std::optional<GpsProposal> gps_proposal;
    // Persist metadata() and gps_state() on true; GPS state changes ONLY after
    // gps_applied() verifies the caller's checked hardware-commit result.
    bool persistence_dirty = false;
    Error error = Error::None;
};
class Service {
public:
    Service(watch_time::Config config = {}, watch_time::PersistedState gps = {},
            Metadata metadata = {});
    bool manual_applied(AcceptedManual accepted);
    void set_manual_busy(bool busy); // Before issuing manual RTC write; ignores GNSS proposals/SyncNow.
    bool set_interval_hours(unsigned hours);
    void invalidate_source(); // Use after CommitSnapshot::invalidate_context.
    SyncOutput update(const SyncInput& input);
    bool gps_applied(std::uint64_t proposal_token, Utc verified_utc, Mono now);
    void gps_failed(std::uint64_t proposal_token);
    const Metadata& metadata() const { return metadata_; }
    const watch_time::PersistedState& gps_state() const { return gps_; }
private:
    void failed_proposal();
    watch_time::Config config_;
    watch_time::PersistedState gps_;
    Metadata metadata_;
    watch_time::Policy policy_;
    std::optional<GpsProposal> pending_;
    Mono hold_remaining_ = 0, retry_remaining_ = 0, previous_ = 0, manual_age_ = 0;
    bool initialized_ = false, dirty_ = false, manual_due_armed_ = false, retry_armed_ = false;
    bool explicit_override_ = false;
    bool manual_busy_ = false;
    std::uint64_t next_proposal_ = 1;
};
} // namespace manual_time
