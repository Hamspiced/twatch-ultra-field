// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include "wardrive/app.hpp"
#include <array>
#include <atomic>
#include <cstdint>
#include <mutex>

namespace watch {
enum class Page { Home, Launcher, Wardrive, Spectrum, Timepieces, Observations, ManualTime, Services };
enum class SpectrumMode { Off, LoRaSurvey, EspSdr };
enum class CommandType {
    Home, Launcher, OpenWardrive, OpenSpectrum, StartWardrive, StopWardrive,
    BackgroundOn, BackgroundOff, StartLoRaSurvey, StartEspSdr, StopSpectrum, OpenTimepieces,
    OpenObservations, OpenManualTime, OpenServices
};
struct Command { CommandType type; };
enum class GnssOwner : unsigned { TimeSync = 0, Wardrive = 1, User = 2 };

class SpectrumPort {
public:
    virtual ~SpectrumPort() = default;
    virtual bool start(SpectrumMode mode) = 0;
    virtual void stop() = 0;
    virtual void tick(std::uint64_t now_ms) = 0;
    virtual void maintain() {}
    virtual bool released() const { return true; }
    virtual bool healthy() const { return true; }
};
struct RuntimeSnapshot {
    Page page = Page::Home;
    SpectrumMode spectrum = SpectrumMode::Off;
    bool alarm = false;
    bool critical_battery = false;
    bool gnss_requested = false;
    std::uint64_t rejected_commands = 0;
    wardrive::Dashboard wardrive;
    bool spectrum_stopping = false;
    bool spectrum_fault = false;
};

class Runtime {
public:
    explicit Runtime(wardrive::WardriveApp& app, SpectrumPort* spectrum = nullptr)
        : app_(app), spectrum_port_(spectrum) {}
    ~Runtime();
    Runtime(const Runtime&) = delete;
    Runtime& operator=(const Runtime&) = delete;
    bool post(Command command);
    // Safety latches bypass the normal queue and cannot be lost on queue overflow.
    void set_alarm(bool active) { alarm_.store(active); }
    void set_critical_battery(bool active) { critical_.store(active); }
    void set_collection_admission(bool ready) { collection_admission_.store(ready); }
    void request_gnss(GnssOwner owner, bool requested);
    void tick(std::uint64_t now_ms);
    RuntimeSnapshot snapshot() const;
private:
    void execute(Command command);
    void reconcile();
    bool blocked() const { return alarm_.load() || critical_.load(); }
    wardrive::WardriveApp& app_;
    SpectrumPort* spectrum_port_;
    Page page_ = Page::Home;
    SpectrumMode spectrum_ = SpectrumMode::Off;
    SpectrumMode wanted_spectrum_ = SpectrumMode::Off;
    bool spectrum_stopping_ = false;
    std::array<Command, 32> commands_{};
    std::size_t head_ = 0, count_ = 0;
    mutable std::mutex queue_mutex_;
    std::atomic<bool> alarm_{false}, critical_{false};
    std::atomic<bool> collection_admission_{true};
    std::atomic<unsigned> gnss_owners_{0};
    std::atomic<std::uint64_t> rejected_{0};
};
}
