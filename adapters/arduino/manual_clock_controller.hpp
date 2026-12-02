// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include "manual_time.hpp"
#include "state_codec.hpp"
#include "ui/manual_time/view.hpp"

namespace field::arduino {
using FirmwareClockState = manual_time::State;
class ClockIo {
public:
    virtual ~ClockIo() = default;
    virtual std::optional<manual_time::Utc> read_rtc() = 0;
    virtual bool write_rtc(manual_time::Utc) = 0;
    virtual std::optional<manual_time::Utc> read_sdk() = 0;
    virtual bool write_sdk(manual_time::Utc) = 0;
    virtual std::optional<watch_time::GnssSample> gnss_sample() const = 0;
    virtual bool apply_timezone(std::string_view rule) = 0;
    virtual void accept_utc(manual_time::Utc, manual_time::Mono) = 0;
    virtual void invalidate_utc() = 0;
};

// Coordinator/LVGL task only. State and Io outlive this object. tick() does not
// call board.tick(), control GNSS rails, persist bytes, or navigate screens.
// The parent must remove its old RTC/GPS/SDK-writing paths: this is the sole owner.
class ManualClockController {
public:
    explicit ManualClockController(ClockIo& io) : io_(io) {}
    ManualClockController(const ManualClockController&) = delete;
    ManualClockController& operator=(const ManualClockController&) = delete;
    ManualClockController(ManualClockController&&) = delete;
    ManualClockController& operator=(ManualClockController&&) = delete;
    bool begin(FirmwareClockState& state);
    bool submit(const manual_time_ui::Command& command);
    void tick(manual_time::Mono now, bool low_battery);
    manual_time_ui::Model model() const { return model_; }
    std::optional<manual_time::Utc> utc() const;
    manual_time::Source source() const;
    bool gnss_request() const { return sync_.gnss_power_requested; }
    bool busy() const { return purpose_ != Purpose::None; }
    watch_time::State sync_state() const { return sync_.state; }
    const manual_time::Metadata& state_metadata() const { return service_.metadata(); }
    const watch_time::PersistedState& gps_state() const { return service_.gps_state(); }
    bool dirty() const { return dirty_; }
    std::uint64_t revision() const { return revision_; }
    // Synchronous persistence may omit revision. Async writers must pass captured
    // revision; an old success never marks newer settings as persisted.
    void mark_persisted(bool ok);
    void mark_persisted(bool ok, std::uint64_t written_revision);
    bool storage_failed() const { return storage_failed_; }
    bool set_interval_hours(unsigned hours);
    std::uint64_t queue_drops() const { return queue_drops_; }
private:
    enum class Purpose { None, Manual, Gps, RepairSdk };
    enum class Repair { Write, Read };
    struct Anchor { manual_time::Utc utc; manual_time::Mono at; };
    void command(const manual_time_ui::Command&);
    void probe_rtc();
    void advance_commit();
    void advance_repair();
    void finish_commit(manual_time::AcceptedManual);
    void fail_commit(manual_time::Error);
    void trust(manual_time::Utc value);
    void invalidate();
    void collect_state();
    void changed();
    void refresh_model();
    std::optional<manual_time::Utc> raw_utc() const;
    static std::optional<manual_time::Utc> extrapolate(const std::optional<Anchor>&, manual_time::Mono now);
    ClockIo& io_;
    FirmwareClockState* state_ = nullptr;
    manual_time::Service service_;
    manual_time::Commit commit_;
    manual_time::SyncOutput sync_;
    manual_time_ui::Model model_;
    manual_time::Request manual_request_;
    std::optional<Anchor> raw_, trusted_, repair_anchor_;
    std::optional<manual_time::GpsProposal> gps_proposal_;
    std::array<manual_time_ui::Command, 8> commands_{};
    std::size_t head_ = 0, count_ = 0;
    manual_time::Mono now_ = 0, previous_ = 0, last_probe_ = 0, repair_at_ = 0;
    std::optional<manual_time::Utc> last_display_utc_;
    manual_time::Error operation_error_ = manual_time::Error::None;
    manual_time::Error probe_error_ = manual_time::Error::None;
    Purpose purpose_ = Purpose::None;
    Repair repair_phase_ = Repair::Write;
    std::uint64_t revision_ = 0, queue_drops_ = 0;
    bool initialized_ = false, ticked_ = false, probed_ = false, sync_now_ = false;
    bool dirty_ = false, storage_failed_ = false, manual_saved_ = false;
};
} // namespace field::arduino
