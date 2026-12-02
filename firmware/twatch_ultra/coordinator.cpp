// SPDX-License-Identifier: GPL-3.0-only
#include "coordinator.hpp"
#include <ultra_board.hpp>
#include <ultra_clock_io.hpp>
#include <esp_ble_backend.hpp>
#include <sd_session_worker.hpp>
#include <vault_actor.hpp>
#include <complete_upload_actor.hpp>
#include <allocation_telemetry.hpp>
#include <field_runtime.hpp>
#include "ui/field_ui/workspace.hpp"
#include "coordinator_support.hpp"
#include "core/watch_control/battery.hpp"
#include "core/classify/classify.hpp"
#include "core/sdr_runtime/router.hpp"
#include "ui/watch_application/watch_application.hpp"
#include "ui/spectrum_view/history_frame.hpp"
#include "ui/spectrum_view/sdr_history_frame.hpp"
#if defined(TWATCH_EXPERIMENTAL_ESP_SDR) && TWATCH_EXPERIMENTAL_ESP_SDR
#include <sdr_radio_lease.hpp>
#endif
#include <Preferences.h>
#include <WiFi.h>
#include <esp_partition.h>
#include <esp_heap_caps.h>
#include <esp_memory_utils.h>
#include <algorithm>
#include <array>
#include <atomic>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <memory>
#include <optional>
#include <variant>
#include <type_traits>

namespace corrective {
using namespace field::arduino;
namespace uf = field::upload_flow;
namespace ss = service_settings;
namespace cs = credential_session;

// RTOS queue, mutex and task control storage remains in internal static BSS.
static UltraBoard board;
static const wardrive::PrivacyPolicy privacy_policy;
static VaultCrypto vault_crypto;
static VaultActor vault_actor(vault_crypto);
static SdSessionWorker sd_worker(board);
static FieldRuntime field_runtime(board, sd_worker);
static CompleteUploadActor uploads(board, sd_worker, privacy_policy);
static EspWifiBackend wifi_backend;
static WifiSource wifi_source(0,wifi_backend,board);
static EspBleBackend ble_backend;
static PassiveBleSource ble_source(1,ble_backend,board);
static PigletSource piglet_source(2,ble_backend,board);
static Sx1262Io radio_io(board);
#if defined(TWATCH_CONFIRMED_LORA_915)
static constexpr auto fitted_radio = FittedRadio::Sx1262_915;
#elif defined(TWATCH_CONFIRMED_LORA_868)
static constexpr auto fitted_radio = FittedRadio::Sx1262_868;
#else
static constexpr auto fitted_radio = FittedRadio::Unconfirmed;
#endif
static SurveyRadio survey_radio(radio_io,fitted_radio);
static std::atomic<bool> external_idle{true};
#if defined(TWATCH_EXPERIMENTAL_ESP_SDR) && TWATCH_EXPERIMENTAL_ESP_SDR
static ArduinoSdrLease sdr_lease(ble_backend,external_idle);
static field::sdr::S3Snapshot sdr_receiver(sdr_lease);
static ArduinoSnapshotIo sdr_io(sdr_receiver);
#endif
class SpectrumProxy final : public watch::SpectrumPort {
public:
    watch::SpectrumPort* target = nullptr;
    bool start(watch::SpectrumMode mode) override { return target && target->start(mode); }
    void stop() override { if (target) target->stop(); }
    void tick(std::uint64_t now) override { if (target) target->tick(now); }
    void maintain() override { if (target) target->maintain(); }
    bool released() const override { return !target || target->released(); }
    bool healthy() const override { return !target || target->healthy(); }
};
static SpectrumProxy spectrum_proxy;
static std::optional<wardrive::WardriveApp> app;
static std::optional<watch::Runtime> runtime;
static field::gnss::Parser* gnss_parser = nullptr;
static field::gnss::Snapshot* gnss_snapshot = nullptr;
static void* application_allocate(void*, std::size_t bytes) {
    void* memory = heap_caps_malloc(bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (memory && !esp_ptr_external_ram(memory)) {
        heap_caps_free(memory);
        return nullptr;
    }
    return memory;
}
static void application_deallocate(void*, void* memory, std::size_t) noexcept {
    heap_caps_free(memory);
}
static wardrive::MemoryResource application_memory() {
    return {application_allocate, application_deallocate, nullptr};
}
static timepieces::Timezone alarm_zone;
static UltraBoardClockIo clock_io(board,alarm_zone);
static ManualClockController clock_control(clock_io);
static FirmwareClockState clock_state;
static Preferences preferences;
static bool preferences_ready = false, state_recovered = false;
static bool vault_started = false, uploads_started = false, sd_started = false;
static bool secrets_entry_allowed = false, ble_started = false;
static void trace_allocation(AllocationCheckpoint checkpoint) {
    const auto sample = sample_allocation(checkpoint);
    Serial.printf("memory-checkpoint id=%u internal=%lu largest=%lu minimum=%lu dma=%lu psram=%lu stack-free=%lu\n",
        static_cast<unsigned>(checkpoint), static_cast<unsigned long>(sample.internal.free_bytes),
        static_cast<unsigned long>(sample.internal.largest_bytes),
        static_cast<unsigned long>(sample.internal.minimum_free_bytes),
        static_cast<unsigned long>(sample.dma.free_bytes),
        static_cast<unsigned long>(sample.psram.free_bytes),
        static_cast<unsigned long>(sample.current_stack_free_bytes));
}

template<class T> struct Wipe {
    T& value;
    ~Wipe() { provisioning::secure_zero(&value,sizeof(value)); }
};
using detail::vault_result;
using detail::receipt_state;
using detail::active_upload_state;
static void load_state() {
    preferences_ready = preferences.begin("field-watch",false);
    if (!preferences_ready) return;
    manual_time::Encoded bytes{};
    const auto size = preferences.getBytesLength("state2");
    if (size == bytes.size() && preferences.getBytes("state2",bytes.data(),bytes.size()) == bytes.size()) {
        FirmwareClockState candidate;
        if (manual_time::decode(bytes.data(),bytes.size(),candidate).code == manual_time::CodecStatus::Ok) {
            clock_state = candidate;
            return;
        }
    }
    state_recovered = size != 0;
    watch_state::Encoded legacy{};
    if (preferences.getBytesLength("state") == legacy.size() &&
        preferences.getBytes("state",legacy.data(),legacy.size()) == legacy.size()) {
        FirmwareClockState candidate;
        if (manual_time::decode(legacy.data(),legacy.size(),candidate).code == manual_time::CodecStatus::Ok) {
            if (state_recovered) candidate.manual = {manual_time::Source::RtcHoldover,false,0};
            clock_state = candidate;
        }
    }
}

class Firmware {
public:
    Firmware()
        : lora_(survey_radio,survey_radio.band()),
#if defined(TWATCH_EXPERIMENTAL_ESP_SDR) && TWATCH_EXPERIMENTAL_ESP_SDR
          router_(lora_,&sdr_io,&sdr_lease,{sdr_clock_us,nullptr}) {
#else
          router_(lora_,nullptr,nullptr,{}) {
#endif
        spectrum_proxy.target = &router_;
        app->set_privacy(privacy_policy); // One immutable policy, shared with export analysis.
        app->add_source(wifi_source);
        app->set_observation_sink([this](const wardrive::Observation& observation) {
            if (!sd_worker.record(observation)) ++unlogged_;
            if (observation.location && observation.location->captured_ms != last_route_fix_) {
                route_[route_head_] = {observation.location->latitude,observation.location->longitude,true};
                route_head_ = (route_head_ + 1) % route_.size();
                route_count_ = std::min(route_count_ + 1,route_.size());
                last_route_fix_ = observation.location->captured_ms;
            }
        });
        pieces_.configure_alarm(clock_state.watch.alarm);
        pieces_.restore_alarm_memory(clock_state.watch.alarm_memory);
        watch_ui::Actions actions;
        actions.runtime = [this](auto c) { enqueue(c); };
        actions.try_runtime = [this](auto c) { return enqueue(c); };
        actions.try_source = [this](unsigned c) { return enqueue(c); };
        actions.try_spectrum = [this](auto c) { return enqueue(c); };
        actions.timepiece = [this](const auto& c) { enqueue(c); };
        actions.source = [this](unsigned c) { enqueue(c); };
        actions.spectrum_option = [this](auto c) { enqueue(c); };
        actions.browser = [this](const auto& c) { enqueue(c); };
        actions.manual = [this](const auto& c) {
            if (sleeping_ || suppress_touch_ || private_preempted_) return false;
            return clock_control.submit(c);
        };
        actions.service = [this](const auto& c) { enqueue(c); };
        actions.field = [this](const field_ui::Action& action) {
            if(private_preempted_||sdr_memory_held_)return false;
            return enqueue(action);
        };
        trace_allocation(AllocationCheckpoint::BeforeUi);
        ui_ = watch_ui::make_view<watch_ui::Application>(lv_screen_active(),std::move(actions));
        trace_allocation(AllocationCheckpoint::AfterUi);
        board.before_display_sleep([](void* self) { static_cast<Firmware*>(self)->prepare_sleep(); },this);
        board.display_settings(clock_state.watch.settings.brightness_percent,
            clock_state.watch.settings.display_timeout_seconds,0);
        page_before_.fill(0);
        page_known_.fill(false);
        page_known_[0] = true;
        services_.secrets_entry_allowed = secrets_entry_allowed;
    }
    void tick(std::uint64_t now) {
        now_ = now;
        vault_actor.poll_reap();
        uploads.poll_reap();
        sd_worker.poll_reap();
        if (field_started_) {
            field_runtime.poll();
            reconcile_field_policy();
            if (field_resume_pending_ && field_runtime.closed() && field_runtime.hold(false))
                field_resume_pending_ = false;
        }
        board.tick(now); // Pre-sleep callback wipes input BEFORE display power-down.
        const auto buttons = board.take_buttons();
        if (buttons & DisplayWake) {
            clear_queue();
            scan_pending_ = false;
            sdr_pending_ = false;
            ui_->resume();
            sleeping_ = false;
            suppress_touch_ = true;
            runtime->post({watch::CommandType::Home});
            force_render_ = true;
        }
        if (suppress_touch_) {
            std::int16_t x = 0, y = 0;
            const bool held = instance.getPoint(&x,&y,1) > 0;
            for (auto* input = lv_indev_get_next(nullptr); input; input = lv_indev_get_next(input)) {
                if (lv_indev_get_type(input) != LV_INDEV_TYPE_POINTER) continue;
                if (!held) lv_indev_reset(input,nullptr);
                lv_indev_enable(input,!held);
            }
            suppress_touch_ = held;
        }
        if (buttons & BootLong) {
            manual_time_ui::Command command;
            command.kind = manual_time_ui::Kind::SyncGpsNow;
            clock_control.submit(command);
        } else if (buttons & BootClick) enqueue(watch::CommandType::OpenTimepieces);
        if (buttons & (PowerClick | PowerLong)) enqueue(watch::CommandType::Home);
        if (now >= next_battery_) {
            battery_.observe(board.battery_percent()); // Unknown telemetry never clears critical.
            next_battery_ = now + 1000;
        }
        if(now>=next_power_diagnostics_){
            board.power_diagnostics(now,power_diagnostics_);
            trace_power_diagnostics();
            next_power_diagnostics_=now+5000;
        }
        clock_control.tick(now,battery_.critical());
        update_timepieces();
        const bool alert = pieces_.snapshot().ringing || countdown_alert_;
        const bool preempt = alert || battery_.critical();
        if (preempt && !private_preempted_) {
            clear_queue();
            ui_->clear_private_inputs();
            uploads.cancel();
            if (field_started_) field_runtime.cancel(false);
            sdr_pending_ = false;
            force_render_ = true;
        }
        private_preempted_ = preempt;
        runtime->set_alarm(alert);
        runtime->set_critical_battery(battery_.critical());
        for (unsigned budget = 0; budget < 8; ++budget) {
            UiCommand command;
            if (!commands_.pop(command)) break; // Owning slot wiped BEFORE return.
            CommandWiper wipe{command};
            std::visit([this](const auto& value) { execute(value); },command);
        }
        refresh_actors();
        const bool pause = uploads.pause_requested() || job_ != Job::None;
        if (pause) {
            scan_pending_ = false;
            runtime->post({watch::CommandType::StopWardrive});
            runtime->post({watch::CommandType::StopSpectrum});
            router_.stop(); // Cancellation intent before clearing an existing SDR lease.
        }
        external_idle.store(!pause && !field_network_generation_ && upload_view_.resources_released);
        const bool logger_ready = sd_worker.snapshot(storage_) && storage_.initialized &&
            storage_.responsive && !storage_.worker_fault &&
            storage_.session.state == field::sessions::State::recording;
        runtime->set_collection_admission(logger_ready && field_started_ &&
            applied_policy_revision_ && !field_runtime.view().policy_pending && !rf_blocked());
        router_.maintain(); // Drain asynchronous release even away from Spectrum.
        runtime->tick(now);
        router_.maintain();
        reconcile_sdr_memory();
        const auto snap = runtime->snapshot();
        if (!field_started_ && !private_preempted_ && !sdr_memory_held_ && !sdr_pending_ &&
            (snap.page == watch::Page::Wardrive || snap.page == watch::Page::Observations))
            ensure_field();
        if (scan_pending_ && field_started_ && !field_runtime.view().policy_pending &&
            applied_policy_revision_ && !rf_blocked() &&
            storage_.session.state == field::sessions::State::recording &&
            (snap.page == watch::Page::Wardrive || snap.page == watch::Page::Observations)) {
            runtime->post({watch::CommandType::StartWardrive});
            scan_pending_ = false;
        }
        if (pause) {
            const bool wifi_idle = WiFi.getMode() == WIFI_MODE_NULL;
            const bool ble_idle = !ble_started ||
                (ble_backend.state(BleMode::Passive) == BleState::Stopped &&
                 ble_backend.state(BleMode::Piglet) == BleState::Stopped);
            const bool tools_idle = snap.wardrive.state == wardrive::AppState::Idle &&
                snap.spectrum == watch::SpectrumMode::Off && !snap.spectrum_stopping &&
                router_.released() && wifi_idle && ble_idle;
            // Only this request's active snapshot can acknowledge actual tool quiescence.
            uploads.acknowledge_tools_idle(episode_.may_ack(tools_idle));
        } else uploads.acknowledge_tools_idle(false);
        if (uploads.take_restore_request()) {
            // Deliberately never restart scanner, logger or SDR after an upload.
            runtime->post({watch::CommandType::StopWardrive});
            runtime->post({watch::CommandType::StopSpectrum});
        }
        reconcile_storage(snap,pause);
        service_pending_work();
        runtime->request_gnss(watch::GnssOwner::TimeSync,clock_control.gnss_request());
        runtime->request_gnss(watch::GnssOwner::Wardrive,
            snap.wardrive.state == wardrive::AppState::Running);
        const auto route = ui_->wardrive_route();
        runtime->request_gnss(watch::GnssOwner::User,
            !sleeping_ && !private_preempted_ && !sdr_memory_held_ &&
            (snap.page == watch::Page::Observations||snap.page==watch::Page::Wardrive) &&
            (route == field_ui::Route::Gnss || route == field_ui::Route::Satellites));
        board.set_gnss_owner(0,runtime->snapshot().gnss_requested);
        if ((settings_dirty_ || clock_control.dirty()) && now >= next_save_) save_state();
        if (force_render_ || now >= next_ui_) {
            render();
            next_ui_ = now + 200;
            force_render_ = false;
        }
    }
private:
    void trace_power_diagnostics(){
        using R=field::power::Register;
        const auto raw=[this](R reg){const auto value=power_diagnostics_.get(reg);return value?int(*value):-1;};
        const auto number=[](const auto& value){return value?int(*value):-1;};
        const auto decoded=field::power::decode(power_diagnostics_);
        Serial.printf("pmu-status valid=%u status=%d state=%d modules=%d adc=%d detector=%d gauge-control=%d soc=%d "
            "raw-battery=%d raw-vbus=%d battery=%d vbus=%d usb=%d present=%d charger=%d gauge=%d prerequisites=%u\n",
            unsigned(power_diagnostics_.valid_mask),raw(R::Status1),raw(R::Status2),raw(R::Modules),raw(R::Adc),
            raw(R::Detection),raw(R::GaugeControl),raw(R::Percent),number(decoded.raw_battery_mv),
            number(decoded.raw_vbus_mv),number(decoded.battery_mv),number(decoded.vbus_mv),number(decoded.usb_good),
            number(decoded.battery_present),number(decoded.charge_enabled),number(decoded.gauge_enabled),
            unsigned(decoded.percent_prerequisites));
        Serial.printf("charger-status pre=%d fast=%d term=%d cv=%d thermal=%d timer=%d ts-control=%d cold=%d hot=%d "
            "ts-adc=%d die-adc=%d direction=%d active=%u\n",
            number(decoded.precharge_ma),number(decoded.fast_charge_ma),number(decoded.termination_ma),
            number(decoded.charge_voltage_mv),raw(R::Thermal),raw(R::Timer),raw(R::TsControl),
            raw(R::ColdThreshold),raw(R::HotThreshold),number(decoded.ts_adc),number(decoded.die_adc),
            number(decoded.current_direction),unsigned(decoded.charging));
    }
    bool ensure_field() {
        if (field_started_) return true;
        FieldRuntimeHooks hooks;
        hooks.context = this;
        hooks.authorize_service = [](void* context, const field::services::Query& query,
                                     field::upload::Config& config, FieldNetworkCredentials& network,
                                     FieldIoLease& lease) {
            return static_cast<Firmware*>(context)->authorize_field_service(query, config, network, lease);
        };
        hooks.service_lease = [](void* context, std::uint64_t generation) {
            return static_cast<Firmware*>(context)->field_service_lease(generation);
        };
        hooks.service_released = [](void* context, std::uint64_t generation) {
            auto& self = *static_cast<Firmware*>(context);
            if (self.field_network_generation_ == generation) self.field_network_generation_ = 0;
        };
        hooks.command = [](void* context, const field_ui::Action& action) {
            return static_cast<Firmware*>(context)->field_command(action);
        };
        hooks.settings = [](void* context, const field_ui::PublicSettings& settings) {
            return static_cast<Firmware*>(context)->persist_field_settings(settings);
        };
        hooks.location = [](void*, field_map::Geo& output) {
            const auto fix = board.context_at(static_cast<std::uint64_t>(esp_timer_get_time()) / 1000).location;
            if (!fix) return false;
            output = {fix->latitude, fix->longitude, true};
            return true;
        };
        field_started_ = field_runtime.begin(privacy_policy, hooks);
        return field_started_;
    }
    FieldIoLease field_service_lease(std::uint64_t generation) const {
        const bool owner = generation && generation == field_network_generation_ &&
            !private_preempted_ && !sdr_memory_held_ && !sdr_pending_ && !upload_busy() &&
            applied_policy_revision_ && field_started_ && !field_runtime.view().policy_pending;
        const auto utc = clock_control.utc();
        return {generation, owner, !lock_pending_ && !credential_pending_ && credential_epoch_ &&
                    secrets_entry_allowed && vault_view_.initialized && !vault_view_.worker_fault,
                utc && watch_time::valid_utc(*utc) && !clock_control.busy(),
                {credential_epoch_, applied_policy_revision_}};
    }
    FieldGrant authorize_field_service(const field::services::Query& query,
                                      field::upload::Config& config,
                                      FieldNetworkCredentials& network, FieldIoLease& lease) {
        if (!query.generation || !secrets_entry_allowed || private_preempted_ ||
            lock_pending_ || credential_pending_ || !credential_epoch_ || !applied_policy_revision_ ||
            !field_started_ || field_runtime.view().policy_pending ||
            sdr_memory_held_ || sdr_pending_ || upload_busy() ||
            app->dashboard().state != wardrive::AppState::Idle || !router_.released() ||
            WiFi.getMode() != WIFI_MODE_NULL)
            return FieldGrant::Denied;
        const auto utc = clock_control.utc();
        if (!utc || !watch_time::valid_utc(*utc) || clock_control.busy()) return FieldGrant::Denied;
        if (ble_started && (ble_backend.state(BleMode::Passive) != BleState::Stopped ||
                            ble_backend.state(BleMode::Piglet) != BleState::Stopped))
            return FieldGrant::Denied;
        provisioning::Credentials temporary;
        Wipe<provisioning::Credentials> wipe{temporary};
        if (!vault_actor.copy_for_upload(temporary)) return FieldGrant::Denied;
        const auto provider = field::services::provider(query.operation);
        const unsigned mask = provider == field::upload::Provider::wigle ? 1u :
                              provider == field::upload::Provider::wdgwars ? 4u : 2u;
        if (!uf::valid_credentials(temporary, mask)) return FieldGrant::Denied;
        config.provider = provider;
        config.sdk_trust_bundle = true;
        config.api_name = temporary.wigle_name;
        config.api_token = temporary.wigle_token;
        config.api_key = provider == field::upload::Provider::wdgwars
            ? temporary.wdgwars_key : temporary.wardrift_key;
        network.ssid = temporary.wifi_ssid;
        network.password = temporary.wifi_password;
        field_network_generation_ = query.generation;
        lease = field_service_lease(query.generation);
        return FieldGrant::Ready;
    }
    bool field_command(const field_ui::Action& action) {
        using K = field_ui::Kind;
        switch (action.kind) {
        case K::Start: return enqueue(watch::CommandType::StartWardrive);
        case K::Stop: return enqueue(watch::CommandType::StopWardrive);
        case K::Home: return enqueue(watch::CommandType::Home);
        case K::SourceSelect: return action.id < 3 && enqueue(static_cast<unsigned>(action.id));
        case K::SourceReconnect:
            if (source_ != 2 || rf_blocked()) return false;
            ble_backend.reconnect();
            return true;
        case K::AnalysisOption:
            return action.id == 0 && enqueue(spectrum_view::Action::ToggleFreeze);
        default: return false;
        }
    }
    bool persist_field_settings(const field_ui::PublicSettings& settings) {
        // Notification only: the SD owner has already persisted and verified it.
        return field_ui::valid(settings);
    }
    void reconcile_field_policy() {
        const auto pending = field_runtime.pending_privacy();
        if (!pending) return;
        const auto revision = pending->revision();
        if (policy_transition_revision_ != revision) {
            policy_transition_revision_ = revision;
            uploads.policy_changed(revision);
            for (auto& run : catalogue_) run.privacy_checked = false;
            if (app->dashboard().state != wardrive::AppState::Idle)
                runtime->post({watch::CommandType::StopWardrive});
        }
        if (!uploads.lifecycle().physically_reaped || upload_busy()) return;
        if (applied_policy_revision_ != revision) {
            if (!uploads.set_policy(*pending)) return;
            try {
                app->set_privacy(pending->policy());
            } catch (...) {
                uploads.policy_changed(revision);
                app->stop();
                services_.notice.assign("Privacy installation failed; collection and uploads remain blocked.");
                return;
            }
            applied_policy_revision_ = revision;
        }
        field_runtime.acknowledge_privacy(revision, true);
    }
    using UiCommand = std::variant<watch::CommandType,timepieces_ui::Command,unsigned,
        spectrum_view::Action,wardrive_browser::Action,manual_time_ui::Command,ss::Command,field_ui::Action>;
    static void wipe_command(UiCommand& command) {
        if (auto* service = std::get_if<ss::Command>(&command)) service->secret.clear();
    }
    struct CommandWiper { UiCommand& value; ~CommandWiper() { wipe_command(value); } };
    enum class Job { None, List, Prepare, Upload };
    template<class T> bool enqueue(const T& value) {
        if constexpr(std::is_same_v<T,watch::CommandType>){
            if(value==watch::CommandType::Home){clear_queue();return commands_.push(value);}
        }
        if constexpr (std::is_same_v<T,ss::Command>) {
            const bool secret = value.kind == ss::Kind::EditSave ||
                value.kind == ss::Kind::CreateVault || value.kind == ss::Kind::UnlockVault;
            if (secret && (!secrets_entry_allowed || lock_pending_ || private_preempted_)) {
                ++ui_drops_; services_.result = ss::Result::Failed; return false;
            }
        }
        if (sleeping_ || suppress_touch_ || commands_.full()) {
            ++ui_drops_;
            services_.result = ss::Result::Failed;
            return false;
        }
        return commands_.push(value);
    }
    void clear_queue() {
        commands_.clear();
    }
    void prepare_sleep() {
        sleeping_ = true;
        clear_queue();
        scan_pending_ = false;
        sdr_pending_ = false;
        if (field_started_) field_runtime.cancel(false);
        runtime->post({watch::CommandType::Home});
        if (ui_) ui_->prepare_sleep();
    }
    bool upload_busy() const {
        return job_ != Job::None || uploads.pause_requested() || !upload_view_.resources_released;
    }
    bool rf_blocked() const {
        return private_preempted_ || upload_busy() || lock_pending_ || field_network_generation_ ||
            sdr_pending_ || sdr_memory_held_ || field_resume_pending_;
    }
    const char* rf_block_reason() const {
        if(battery_.critical())return "Capture blocked: low battery; wait for charging recovery";
        if(private_preempted_)return "Capture blocked: dismiss the watch alarm or timer alert";
        if(upload_busy())return "Capture blocked: upload/storage operation active";
        if(lock_pending_)return "Capture blocked: vault lock waiting for cleanup";
        if(field_network_generation_)return "Capture blocked: provider query owns the radio";
        if(sdr_pending_||sdr_memory_held_)return "ESP-SDR is preparing or releasing resources";
        if(field_resume_pending_)return "Capture blocked: waiting for SD tools to resume";
        return nullptr;
    }
    void request_sdr() {
        if (!router_.sdr_available()) {spectrum_notice_="ESP-SDR is not compiled in this image";force_render_=true;return;}
        if (const auto* reason=rf_block_reason()) {spectrum_notice_=reason;force_render_=true;return;}
        spectrum_notice_="";
        sdr_pending_ = sdr_memory_held_ = true;
        scan_pending_ = false;
        if (field_started_) field_runtime.hold(true);
        runtime->post({watch::CommandType::StopWardrive});
        runtime->post({watch::CommandType::StopSpectrum});
        router_.stop();
        vault_actor.hold_dormant(true);
        uploads.hold_dormant(true);
        sd_worker.request_close();
        force_render_ = true;
    }
    void reconcile_sdr_memory() {
        const auto snapshot = runtime->snapshot();
        if (sdr_pending_ && (private_preempted_ || lock_pending_)) sdr_pending_ = false;
        if (sdr_pending_ && !sd_dormancy_held_ &&
            (!field_started_ || field_runtime.closed())) {
            sd_worker.hold_dormant(true);
            sd_dormancy_held_ = true;
        }
        if (sdr_pending_ && snapshot.wardrive.state == wardrive::AppState::Idle &&
            router_.released() && !snapshot.spectrum_stopping &&
            vault_actor.lifecycle().physically_reaped &&
            uploads.lifecycle().physically_reaped && sd_worker.lifecycle().physically_reaped) {
            if (field_started_ && !field_runtime.closed()) return;
            trace_allocation(AllocationCheckpoint::BeforeSdr);
            sdr_pending_ = false;
            runtime->post({watch::CommandType::StartEspSdr});
            sdr_launch_queued_ = true;
        } else if (sdr_launch_queued_) {
            sdr_launch_queued_ = false;
        } else if (sdr_memory_held_ && !sdr_pending_ &&
                   snapshot.spectrum != watch::SpectrumMode::EspSdr && router_.released()) {
            vault_actor.hold_dormant(false);
            uploads.hold_dormant(false);
            sd_worker.hold_dormant(false);
            sd_dormancy_held_ = false;
            sdr_memory_held_ = false;
            if (field_started_) field_resume_pending_ = !field_runtime.hold(false);
            trace_allocation(AllocationCheckpoint::AfterSdrStop);
        }
    }
    bool logger_idle() const {
        return sd_started && sd_worker.snapshot(storage_) && storage_.initialized &&
            storage_.responsive && !storage_.worker_fault && !storage_.resources_held &&
            !storage_.command_pending && storage_.queued == 0 &&
            storage_.session.state != field::sessions::State::recording &&
            storage_.session.state != field::sessions::State::opening &&
            storage_.session.state != field::sessions::State::draining;
    }
    bool session_idle() const {
        const auto state = app->dashboard().state;
        return state != wardrive::AppState::Running && state != wardrive::AppState::Paused && logger_idle();
    }
    void update_timepieces() {
        const auto utc = clock_control.utc();
        const auto before = pieces_.snapshot();
        if (!utc) { occurrence_ = {}; next_alarm_ = 0; }
        else if (now_ >= next_alarm_ || before.alarm_revision != occurrence_revision_ ||
                 (last_alarm_utc_ && (*utc < *last_alarm_utc_ || *utc > *last_alarm_utc_ + 2))) {
            alarm_zone.resolve_for_utc(*utc,before.alarm.hour,before.alarm.minute,
                before.alarm_revision,occurrence_);
            occurrence_revision_ = before.alarm_revision;
            last_alarm_utc_ = utc;
            next_alarm_ = now_ + 1000;
        }
        const auto events = pieces_.tick(now_,utc,occurrence_);
        if (events.countdown_finished) countdown_alert_ = true;
        const auto memory = pieces_.alarm_memory();
        if (memory.consumed != clock_state.watch.alarm_memory.consumed ||
            memory.day_id != clock_state.watch.alarm_memory.day_id) {
            clock_state.watch.alarm_memory = memory;
            settings_dirty_ = true;
            save_state();
        }
        const bool ringing = pieces_.snapshot().ringing || countdown_alert_;
        if (ringing) {
            if (!alert_started_) alert_started_ = now_ ? now_ : 1;
            if (now_ >= next_haptic_) { board.activity(now_); board.haptic(); next_haptic_ = now_ + 1500; }
            if (now_ >= alert_started_ && now_ - alert_started_ >= 300000) {
                pieces_.dismiss_alarm(); countdown_alert_ = false;
            }
        } else alert_started_ = 0;
    }
    void save_state() {
        next_save_ = now_ + 5000;
        const auto revision = clock_control.revision();
        manual_time::Encoded encoded{}, readback{};
        bool ok = preferences_ready && manual_time::encode(clock_state,encoded) == manual_time::CodecStatus::Ok;
        if (ok) ok = preferences.putBytes("state2",encoded.data(),encoded.size()) == encoded.size() &&
            preferences.getBytesLength("state2") == readback.size() &&
            preferences.getBytes("state2",readback.data(),readback.size()) == readback.size() &&
            readback == encoded;
        clock_control.mark_persisted(ok,revision);
        if (ok) { settings_dirty_ = false; state_recovered = false; }
    }
    void execute(watch::CommandType command) {
        using C = watch::CommandType;
        if (command == C::StartEspSdr) { request_sdr(); return; }
        if (command == C::StopSpectrum)
            spectrum_notice_=sdr_pending_?"ESP-SDR preparation cancelled":"Stopping capture safely";
        if (command == C::StartLoRaSurvey) {
            if(const auto* reason=rf_block_reason()){spectrum_notice_=reason;force_render_=true;return;}
            spectrum_notice_="";
        }
        if (!sdr_memory_held_ && !sdr_pending_ &&
            (command == C::OpenWardrive || command == C::OpenObservations)) ensure_field();
        if (command == C::StartWardrive) {
            if (!rf_blocked() && ensure_field()) scan_pending_ = true;
            return;
        }
        if (command == C::StopWardrive || command == C::Home || command == C::Launcher ||
            command == C::OpenServices || command == C::OpenTimepieces ||
            command == C::OpenManualTime || command == C::OpenSpectrum)
            scan_pending_ = false;
        if (command == C::Home && field_started_) field_runtime.cancel(false);
        if (command == C::StopSpectrum || command == C::Home || command == C::Launcher ||
            command == C::OpenServices || command == C::OpenTimepieces ||
            command == C::OpenManualTime || command == C::OpenWardrive ||
            command == C::OpenObservations)
            sdr_pending_ = false;
        if (rf_blocked() && (command == C::StartWardrive || command == C::StartLoRaSurvey ||
                           command == C::StartEspSdr || command == C::BackgroundOn)) return;
        if (command == C::StartEspSdr && !router_.sdr_available()) return;
        runtime->post({command});
    }
    void execute(const field_ui::Action& action){
        bool accepted=false;
        if(!private_preempted_&&!sdr_memory_held_){
            if(action.kind==field_ui::Kind::SourceReconnect||action.kind==field_ui::Kind::AnalysisOption)
                accepted=action.ui_scope==ui_->wardrive_scope()&&action.route==ui_->wardrive_route()&&
                    field_command(action);
            else if(action.kind==field_ui::Kind::RetryOwner)
                accepted=field_started_?field_runtime.retry():ensure_field();
            else accepted=ensure_field()&&field_runtime.post(action);
        }
        if(!accepted){rejected_ui_scope_=action.ui_scope;rejected_ui_command_=action.ui_command;}
    }
    void execute(const manual_time_ui::Command& command) {
        if (private_preempted_) return;
        clock_control.submit(command);
        if (command.kind == manual_time_ui::Kind::Cancel)
            runtime->post({watch::CommandType::OpenTimepieces});
    }
    void execute(unsigned selected) {
        if (selected > 2 || rf_blocked() || !router_.released()) return;
        sd_worker.request_close();
        if (selected && !ble_started) ble_started = ble_backend.begin();
        wardrive::ScanSource* sources[] = {&wifi_source,&ble_source,&piglet_source};
        app->select_source(*sources[selected]);
        source_ = selected;
    }
    void execute(spectrum_view::Action action) {
        using A = spectrum_view::Action;
        if (action == A::ToggleFreeze) frozen_ = !frozen_;
        if (action == A::ToggleTimeScale) { logarithmic_ = !logarithmic_; frozen_ = false; }
        if (action == A::Stop) {
            spectrum_notice_=sdr_pending_?"ESP-SDR preparation cancelled":"Stopping capture safely";
            sdr_pending_ = false;
            runtime->post({watch::CommandType::StopSpectrum});
            return;
        }
        if (action == A::StartEsp) { request_sdr(); return; }
        if (const auto* reason=rf_block_reason()) {spectrum_notice_=reason;force_render_=true;return;}
        if (!router_.released()) {spectrum_notice_="Stop the active capture before changing settings";return;}
        spectrum_notice_="";
        if (action == A::SelectLoRa) { router_.select(watch::SpectrumMode::LoRaSurvey); frozen_ = false; }
        if (action == A::SelectEsp) { router_.select(watch::SpectrumMode::EspSdr); frozen_ = false; }
        if (action == A::ChannelDown || action == A::ChannelUp) {
            auto settings = router_.settings();
            settings.channel = static_cast<std::uint8_t>(std::clamp<int>(
                settings.channel + (action == A::ChannelUp ? 1 : -1),1,13));
            router_.configure(settings);
            frozen_ = false;
        }
    }
    void execute(const timepieces_ui::Command& command) {
        using K = timepieces_ui::Kind;
        auto alarm = pieces_.snapshot().alarm;
        switch (command.kind) {
        case K::ToggleAlarm: alarm.enabled = !alarm.enabled; pieces_.configure_alarm(alarm); break;
        case K::AdjustAlarmHour: alarm.hour = (alarm.hour + command.delta % 24 + 24) % 24; pieces_.configure_alarm(alarm); break;
        case K::AdjustAlarmMinute: alarm.minute = (alarm.minute + command.delta % 60 + 60) % 60; pieces_.configure_alarm(alarm); break;
        case K::Snooze: pieces_.snooze(); countdown_alert_ = false; break;
        case K::Dismiss: pieces_.dismiss_alarm(); countdown_alert_ = false; break;
        case K::StartCountdown: pieces_.start_countdown(command.value); countdown_alert_ = false; break;
        case K::CancelCountdown: pieces_.cancel_countdown(); countdown_alert_ = false; break;
        case K::ToggleStopwatch:
            if (pieces_.snapshot().stopwatch_running) pieces_.pause_stopwatch(); else pieces_.start_stopwatch();
            break;
        case K::Lap: pieces_.lap(); break;
        case K::ResetStopwatch: pieces_.reset_stopwatch(); break;
        case K::ToggleGpsInterval:
            clock_control.set_interval_hours(clock_state.watch.settings.gps_interval_hours == 24 ? 48 : 24);
            break;
        case K::SetTimezone: {
            const auto end = std::find(command.timezone_rule.begin(),command.timezone_rule.end(),'\0');
            if (end != command.timezone_rule.end()) {
                const std::string_view rule(command.timezone_rule.data(),end - command.timezone_rule.begin());
                if (alarm_zone.configure(rule) == timepieces::TimezoneStatus::Ok) {
                    clock_state.watch.settings.set_timezone_rule(rule); next_alarm_ = 0;
                }
            }
            break;
        }
        case K::AdjustBrightness:
            clock_state.watch.settings.set_brightness(std::clamp<int>(
                clock_state.watch.settings.brightness_percent + command.delta,5,100)); break;
        case K::AdjustDisplayTimeout:
            clock_state.watch.settings.set_display_timeout(std::clamp<int>(
                clock_state.watch.settings.display_timeout_seconds + command.delta,5,300)); break;
        case K::Home: runtime->post({watch::CommandType::Home}); break;
        case K::OpenManualTime: runtime->post({watch::CommandType::OpenManualTime}); break;
        case K::OpenServices: runtime->post({watch::CommandType::OpenServices}); break;
        }
        clock_state.watch.alarm = pieces_.snapshot().alarm;
        board.display_settings(clock_state.watch.settings.brightness_percent,
            clock_state.watch.settings.display_timeout_seconds,now_);
        settings_dirty_ = true;
        next_save_ = now_ + 1000;
    }
    void execute(const wardrive_browser::Action& action) {
        if (action.kind == wardrive_browser::Kind::SelectPage) browser_page_ = action.page;
        if (action.kind == wardrive_browser::Kind::SelectContact) {
            const auto index = std::size_t{action.page} * wardrive_browser::max_rows + action.row;
            const auto& contacts = app->store().contacts();
            if (index < contacts.size() && contacts[index].latest.key == action.key.c_str()) {
                selected_key_ = contacts[index].latest.key; selected_type_ = contacts[index].latest.type;
            }
        }
    }
    std::uint32_t request_id() { if (++vault_request_ == 0) ++vault_request_; return vault_request_; }
    void credentials_changed() {
        if (credential_epoch_ == UINT64_MAX) credential_epoch_ = 0;
        else if (credential_epoch_) ++credential_epoch_;
        if (field_started_) field_runtime.cancel(false);
    }
    void vault_command(const ss::Command& command) {
        const bool secret = command.kind == ss::Kind::EditSave ||
            command.kind == ss::Kind::CreateVault || command.kind == ss::Kind::UnlockVault;
        if ((secret && !secrets_entry_allowed) || lock_pending_ || credential_pending_ || !vault_started ||
            static_cast<unsigned>(command.group) > 3 || static_cast<unsigned>(command.storage) > 1) {
            services_.result = ss::Result::Failed; return;
        }
        cs::Command task;
        Wipe<cs::Command> wipe{task};
        task.request_id = request_id();
        task.group = static_cast<cs::Group>(command.group);
        task.storage = static_cast<cs::Storage>(command.storage);
        switch (command.kind) {
        case ss::Kind::CreateVault: task.kind = cs::Kind::Create; task.passphrase = command.secret.passphrase; break;
        case ss::Kind::UnlockVault: task.kind = cs::Kind::Unlock; task.passphrase = command.secret.passphrase; break;
        case ss::Kind::DeleteCredential: task.kind = cs::Kind::Erase; break;
        case ss::Kind::EditSave:
            task.kind = cs::Kind::Edit;
            switch (command.group) {
            case ss::Group::WiGLE:
                task.fields.wigle_name = command.secret.credentials.wigle_name;
                task.fields.wigle_token = command.secret.credentials.wigle_token;
                task.fields.wigle_donate = command.secret.credentials.wigle_donate;
                break;
            case ss::Group::Wardrift: task.fields.wardrift_key = command.secret.credentials.wardrift_key; break;
            case ss::Group::WDGWars: task.fields.wdgwars_key = command.secret.credentials.wdgwars_key; break;
            case ss::Group::Network:
                task.fields.wifi_ssid = command.secret.credentials.wifi_ssid;
                task.fields.wifi_password = command.secret.credentials.wifi_password; break;
            }
            break;
        default: return;
        }
        if (vault_actor.submit(task)) {
            credential_pending_ = task.request_id;
            credentials_changed();
            services_.result = ss::Result::Pending;
        } else services_.result = ss::Result::Failed;
    }
    std::optional<std::size_t> run_index(std::uint64_t id) const {
        for (std::size_t i = 0; i < catalogue_count_; ++i) if (catalogue_[i].id == id) return i;
        return {};
    }
    void begin_job(Job job, std::uint32_t operation_id) {
        if (!episode_.begin(operation_id)) {
            uploads.cancel();
            services_.notice.assign("Upload worker returned an invalid request identifier.");
            return;
        }
        job_ = job;
        uploads.acknowledge_tools_idle(false);
        router_.stop();
        external_idle.store(false);
        runtime->post({watch::CommandType::StopWardrive});
        runtime->post({watch::CommandType::StopSpectrum});
        force_render_ = true;
    }
    void execute(const ss::Command& command) {
        using K = ss::Kind;
        if (private_preempted_ || sleeping_) return;
        switch (command.kind) {
        case K::EditSave: case K::DeleteCredential: case K::CreateVault: case K::UnlockVault:
            vault_command(command); return;
        case K::LockVault:
            lock_pending_ = true; lock_request_id_ = request_id(); lock_submitted_ = false;
            credentials_changed();
            clear_queue();
            ui_->services().leave();
            if (field_started_) field_runtime.cancel(false);
            uploads.cancel();
            services_.result = ss::Result::Pending;
            services_.notice.assign("Lock requested; waiting for upload cleanup.");
            return;
        case K::Navigate:
            if (command.page == ss::Page::Runs) {
                ensure_field();
                list_pending_ = true; wanted_batch_ = batch_; wanted_local_ = local_page_;
                services_.notice.assign("Refresh pending; active logging is not stopped automatically.");
            }
            return;
        case K::RequestRunsPage: request_runs_page(command.runs_page); return;
        case K::SealActiveLog:
            scan_pending_ = false;
            runtime->post({watch::CommandType::StopWardrive});
            sd_worker.request_close();
            seal_pending_ = true; list_pending_ = true;
            wanted_batch_ = batch_; wanted_local_ = local_page_;
            services_.notice.assign("Stopping and sealing log; waiting for SD acknowledgement.");
            return;
        case K::SelectRun:
            if (!ensure_field()) return;
            if (run_index(command.run_id)) {
                prepare_pending_ = command.run_id;
                list_pending_ = false;
                services_.notice.assign(!session_idle()
                    ? "Check waiting: Back to Runs, then Stop/seal active logging."
                    : "Privacy/archive check queued; no network request.");
            }
            return;
        case K::UploadConfirmed: confirm_upload(command); return;
        case K::CancelUpload:
            if (job_ == Job::Upload && command.run_id == upload_run_) {
                uploads.cancel(); services_.notice.assign("Stopping all upload destinations; waiting for resource cleanup.");
            }
            return;
        case K::Home: runtime->post({watch::CommandType::Home}); return;
        case K::BackSettings: runtime->post({watch::CommandType::OpenTimepieces}); return;
        }
    }
    void request_runs_page(std::uint16_t page) {
        const auto batch = static_cast<std::size_t>(page / 2);
        const auto local = static_cast<unsigned>(page % 2);
        if (batch >= page_before_.size() || upload_busy()) return;
        if (batch == batch_) {
            if (local * ss::max_runs < catalogue_count_) local_page_ = local;
            return;
        }
        if (batch == batch_ + 1 && next_before_) {
            page_before_[batch] = next_before_; page_known_[batch] = true;
        }
        if (!page_known_[batch]) return;
        wanted_batch_ = batch; wanted_local_ = local;
        list_pending_ = true;
        services_.notice.assign("Loading bounded older/newer run page.");
    }
    void confirm_upload(const ss::Command& command) {
        const auto index = run_index(command.run_id);
        if (!secrets_entry_allowed || !index || lock_pending_ || upload_busy() ||
            !session_idle() || private_preempted_ || !uploads_started || !clock_control.utc() ||
            clock_control.busy() || command.provider_mask == 0 || command.provider_mask > 7) {
            services_.notice.assign("Upload not started: verify time, keys, idle logging and selection.");
            return;
        }
        const auto& run = catalogue_[*index];
        if (!run.privacy_checked || !run.eligible_rows || run.receipts_corrupt || prepare_pending_) {
            services_.notice.assign("Select run and finish archive/privacy check before confirming.");
            return;
        }
        provisioning::Credentials temporary;
        Wipe<provisioning::Credentials> wipe{temporary};
        if (!vault_actor.copy_for_upload(temporary)) {
            services_.notice.assign("Unlock/configure credentials, then explicitly confirm again.");
            return;
        }
        uf::Selection selection;
        selection.run_ids[0] = command.run_id; selection.count = 1;
        selection.provider_mask = command.provider_mask; selection.explicitly_confirmed = true;
        std::uint32_t operation_id = 0;
        if (!uploads.upload(selection,temporary,&operation_id)) {
            services_.notice.assign("Upload worker busy/unavailable; nothing was queued.");
            return;
        }
        upload_run_ = command.run_id; upload_mask_ = command.provider_mask;
        for (unsigned p = 0; p < 3; ++p) if (upload_mask_ & (1u << p)) {
            statuses_[*index][p] = {ss::UploadState::Queued,0};
        }
        services_.notice.assign("Explicit upload queued; waiting for exclusive radio/SD ownership.");
        begin_job(Job::Upload,operation_id);
    }
    void refresh_actors() {
        if (vault_actor.snapshot(vault_view_)) {
            const auto& state = vault_view_.session;
            services_.wigle_donate = state.wigle_donate;
            services_.vault = state.has_vault ? (state.unlocked ? ss::Vault::Unlocked : ss::Vault::Locked)
                                              : ss::Vault::NotCreated;
            services_.encrypted_storage_available = secrets_entry_allowed && vault_view_.persistent_available &&
                vault_view_.initialized && !vault_view_.worker_fault;
            for (unsigned i = 0; i < 4; ++i) {
                const auto& group = state.groups[i];
                services_.groups[i] = {group.configured,group.persisted,
                    group.usable && !lock_pending_ && secrets_entry_allowed,
                    state.persisted_known || group.ram_only || group.usable};
            }
            if (vault_view_.completed_request_id != vault_completed_) {
                vault_completed_ = vault_view_.completed_request_id;
                credentials_changed();
                if (vault_completed_ == credential_pending_) credential_pending_ = 0;
                services_.result = vault_result(state.result);
                if (lock_pending_ && lock_submitted_ && vault_completed_ == lock_request_id_) {
                    lock_pending_ = false; lock_submitted_ = false; credential_pending_ = 0;
                }
            }
            if (vault_view_.busy || vault_view_.lock_pending || lock_pending_) services_.result = ss::Result::Pending;
        } else {
            services_.encrypted_storage_available = false;
            for (auto& group : services_.groups) group = {false,false,false,false};
        }
        if (!uploads.snapshot(upload_view_)) return;
        episode_.observe(upload_view_);
        if (!episode_.matches(upload_view_) || job_ == Job::None) return;
        if (job_ == Job::Upload) apply_upload_status();
        if (!episode_.complete(upload_view_,uploads.pause_requested())) return;
        if (job_ == Job::List) {
            if (upload_view_.state == uf::State::done) {
                catalogue_count_ = std::min(upload_view_.run_count,catalogue_.size());
                for (std::size_t i = 0; i < catalogue_count_; ++i) {
                    catalogue_[i] = upload_view_.runs[i];
                    catalogue_[i].privacy_checked = false; // Closed candidate is not a privacy proof.
                    catalogue_[i].eligible_rows = 0;
                    for (unsigned p = 0; p < 3; ++p)
                        statuses_[i][p] = {(catalogue_[i].receipt_mask & (1u << p))
                            ? receipt_state(catalogue_[i].previous_receipts[p]) : ss::UploadState::Idle,0};
                }
                batch_ = wanted_batch_;
                local_page_ = wanted_local_ * ss::max_runs < catalogue_count_ ? wanted_local_ : 0;
                next_before_ = upload_view_.next_before;
                services_.notice.assign(catalogue_count_ ? "Select a run to check archive/privacy before upload." : "No completed runs on this page.");
            } else services_.notice.assign("Run catalogue failed/cancelled; existing page retained.");
        } else if (job_ == Job::Prepare) {
            const auto target = run_index(checking_id_);
            if (target) {
                bool found = false;
                for (std::size_t i = 0; i < std::min(upload_view_.run_count,upload_view_.runs.size()); ++i) {
                    if (upload_view_.runs[i].id != checking_id_) continue;
                    catalogue_[*target] = upload_view_.runs[i];
                    catalogue_[*target].privacy_checked = upload_view_.state == uf::State::done &&
                        upload_view_.runs[i].privacy_checked && upload_view_.runs[i].eligible_rows > 0;
                    found = true; break;
                }
                if (!found) catalogue_[*target].privacy_checked = false;
            }
            services_.notice.assign(upload_view_.state == uf::State::done
                ? "Check complete. Choose destinations and explicitly confirm upload."
                : "Archive/privacy check failed or empty; upload remains disabled.");
            checking_id_ = 0;
        } else {
            services_.notice.assign(upload_view_.error == uf::Error::receipt
                ? "Receipt storage uncertain. Do not blindly retry accepted/unknown delivery."
                : upload_view_.state == uf::State::done ? "Upload finished. Provider results are shown separately."
                : upload_view_.state == uf::State::cancelled ? "Upload cancelled; resources released. No scan auto-resume."
                : "Upload failed/partially failed; inspect each provider result.");
        }
        if (upload_view_.temporary_cleanup_failed)
            services_.notice.assign("Export cleanup incomplete. Keep provider results; inspect SD before retrying.");
        job_ = Job::None; episode_.clear();
        uploads.acknowledge_tools_idle(false);
        force_render_ = true;
    }
    void apply_upload_status() {
        const auto index = run_index(upload_run_);
        if (!index) return;
        for (unsigned p = 0; p < 3; ++p) {
            if (!(upload_mask_ & (1u << p)) || !active_upload_state(statuses_[*index][p].state)) continue;
            if (upload_view_.state == uf::State::connecting || upload_view_.state == uf::State::resolving)
                statuses_[*index][p] = {ss::UploadState::Connecting,0};
            if (upload_view_.state == uf::State::uploading && static_cast<unsigned>(upload_view_.provider) == p)
                statuses_[*index][p] = {ss::UploadState::Uploading,0};
        }
        for (std::size_t i = 0; i < std::min(upload_view_.receipt_count,upload_view_.receipts.size()); ++i) {
            const auto& receipt = upload_view_.receipts[i];
            const auto p = static_cast<unsigned>(receipt.provider);
            if (receipt.run_id != upload_run_ || p >= 3 || !(upload_mask_ & (1u << p))) continue;
            const auto status = receipt_state(receipt.state,&receipt.outcome);
            statuses_[*index][p] = {status,static_cast<std::uint8_t>(
                status == ss::UploadState::Accepted || status == ss::UploadState::Duplicate ? 100 : 0)};
        }
        if (upload_view_.resources_released) {
            for (unsigned p = 0; p < 3; ++p) {
                if (!(upload_mask_ & (1u << p)) || !active_upload_state(statuses_[*index][p].state)) continue;
                statuses_[*index][p] = {upload_view_.state == uf::State::cancelled ? ss::UploadState::Cancelled :
                    upload_view_.state == uf::State::failed ? ss::UploadState::Failed : ss::UploadState::Ambiguous,0};
            }
            if (upload_view_.error == uf::Error::receipt) catalogue_[*index].privacy_checked = false;
        }
    }
    void service_pending_work() {
        if (lock_pending_) {
            if (upload_busy() || (field_started_ && !field_runtime.view().network_closed)) {
                uploads.cancel();
                return;
            }
            if (!lock_submitted_) {
                cs::Command command;
                Wipe<cs::Command> wipe{command};
                command.kind = cs::Kind::Lock; command.request_id = lock_request_id_;
                if (vault_actor.submit(command)) lock_submitted_ = true;
            }
            return;
        }
        if (private_preempted_ || sleeping_ || upload_busy() || !uploads_started ||
            field_network_generation_ ||
            (field_started_ && field_runtime.view().policy_pending)) return;
        if (seal_pending_ && session_idle()) seal_pending_ = false;
        if (!session_idle()) return; // Browsing/selection never implicitly seals a live log.
        std::uint32_t operation_id = 0;
        if (prepare_pending_) {
            if (!run_index(*prepare_pending_)) { prepare_pending_.reset(); return; }
            if (uploads.request_prepare(*prepare_pending_,&operation_id)) {
                checking_id_ = *prepare_pending_; prepare_pending_.reset(); begin_job(Job::Prepare,operation_id);
            }
        } else if (list_pending_) {
            if (uploads.request_runs(page_before_[wanted_batch_],&operation_id)) {
                list_pending_ = false; begin_job(Job::List,operation_id);
            }
        }
    }
    void reconcile_storage(const watch::RuntimeSnapshot& snapshot, bool pause) {
        const bool wanted = !pause && !seal_pending_ && !snapshot.critical_battery &&
            !sdr_memory_held_ &&
            (!field_started_ || !field_runtime.view().policy_pending) &&
            (snapshot.wardrive.state == wardrive::AppState::Running ||
             snapshot.wardrive.state == wardrive::AppState::Paused || scan_pending_);
        if (!wanted) { if (sd_started) sd_worker.request_close(); return; }
        if (!sd_started || !sd_worker.snapshot(storage_) || !storage_.initialized ||
            storage_.worker_fault || !storage_.responsive) return;
        if (storage_.open_failures != last_open_failures_ ||
            (storage_.session.state == field::sessions::State::fault && !sd_fault_seen_))
            next_sd_retry_ = now_ + 30000;
        last_open_failures_ = storage_.open_failures;
        sd_fault_seen_ = storage_.session.state == field::sessions::State::fault;
        if (storage_.command_pending || storage_.resources_held || now_ < next_sd_retry_) return;
        const auto id = (static_cast<std::uint64_t>(clock_control.utc().value_or(0)) << 16) ^ now_;
        if (sd_worker.request_open(id)) next_sd_retry_ = now_ + 100;
    }
    static wardrive_browser::ContactRow contact_row(const wardrive::Contact& contact) {
        wardrive_browser::ContactRow row;
        const auto& observation = contact.latest;
        row.key = observation.key; row.name = observation.name; row.auth = observation.auth;
        row.type = wardrive::type_name(observation.type);
        row.rssi_dbm = observation.rssi; row.channel = observation.channel.value_or(0);
        row.sightings = contact.sightings; row.first_seen_ms = contact.first_seen_ms;
        row.last_seen_ms = observation.observed_ms;
        if (observation.location) row.location = {observation.location->latitude,observation.location->longitude,true};
        char sources[24];
        std::snprintf(sources,sizeof(sources),"%s%s%s",contact.sources & 1 ? "WiFi " : "",
            contact.sources & 2 ? "BLE " : "",contact.sources & 4 ? "Piglet" : "");
        row.source = sources;
        const auto hint = wardrive::classify::identify(observation);
        row.maker = hint.maker.data();
        row.category = wardrive::classify::category_name(hint.category);
        return row;
    }
    void browser_model() {
        const auto& contacts = app->store().contacts();
        browser_.page_count = static_cast<std::uint16_t>(std::max<std::size_t>(1,
            (contacts.size() + wardrive_browser::max_rows - 1) / wardrive_browser::max_rows));
        browser_.page_index = static_cast<std::uint16_t>(std::min<std::size_t>(browser_page_,browser_.page_count - 1));
        browser_.row_count = browser_.channel_count = 0; browser_.selected_valid = false;
        const auto offset = browser_.page_index * wardrive_browser::max_rows;
        for (std::size_t i = 0; i < contacts.size(); ++i) {
            const auto& contact = contacts[i];
            if (i >= offset && i < offset + wardrive_browser::max_rows) browser_.rows[browser_.row_count++] = contact_row(contact);
            if (!selected_key_.empty() && contact.latest.key == selected_key_ && contact.latest.type == selected_type_) {
                browser_.selected = contact_row(contact); browser_.selected_valid = true;
            }
            if (contact.latest.type != wardrive::SignalType::Wifi || contact.latest.wifi_client || !contact.latest.channel) continue;
            char label[20];
            const auto frequency = contact.latest.frequency_mhz.value_or(0);
            std::snprintf(label,sizeof(label),"%s ch %d",frequency >= 5925 ? "6G" :
                frequency >= 4900 ? "5G" : frequency >= 2400 && frequency <= 2500 ? "2G" : "?",*contact.latest.channel);
            std::size_t n = 0;
            while (n < browser_.channel_count && std::strcmp(browser_.channels[n].label.c_str(),label)) ++n;
            if (n == browser_.channel_count && n < browser_.channels.size()) {
                browser_.channels[n].label = label; browser_.channels[n].observed_aps = 0; ++browser_.channel_count;
            }
            if (n < browser_.channel_count) ++browser_.channels[n].observed_aps;
        }
        browser_.route_count = route_count_;
        for (std::size_t i = 0; i < route_count_; ++i)
            browser_.route[i] = route_[(route_head_ + route_.size() - route_count_ + i) % route_.size()];
    }
    void services_model() {
        services_.secrets_entry_allowed = secrets_entry_allowed;
        const auto snapshot = runtime->snapshot();
        services_.logging_active = !logger_idle() || snapshot.wardrive.state == wardrive::AppState::Running ||
            snapshot.wardrive.state == wardrive::AppState::Paused || seal_pending_;
        const auto local_count = (catalogue_count_ + ss::max_runs - 1) / ss::max_runs;
        const bool older = next_before_ && batch_ + 1 < page_before_.size();
        services_.runs_page = static_cast<std::uint16_t>(batch_ * 2 + local_page_);
        services_.runs_pages = static_cast<std::uint16_t>(std::max<std::size_t>(
            services_.runs_page + 1,batch_ * 2 + std::max<std::size_t>(1,local_count) + (older ? 1 : 0)));
        services_.run_count = 0;
        const auto start = local_page_ * ss::max_runs;
        for (std::size_t i = start; i < catalogue_count_ && services_.run_count < services_.runs.size(); ++i) {
            auto& row = services_.runs[services_.run_count++];
            const auto& run = catalogue_[i];
            row = {};
            row.id = run.id; row.completed = true;
            row.privacy_checked = run.privacy_checked;
            row.check_pending = checking_id_ == run.id || (prepare_pending_ && *prepare_pending_ == run.id);
            row.privacy_eligible = run.privacy_checked && run.eligible_rows > 0 && !run.receipts_corrupt;
            char title[48];
            std::snprintf(title,sizeof(title),"Run %016llx",static_cast<unsigned long long>(run.id));
            row.title.assign(title); row.providers = statuses_[i];
        }
    }
    void render() {
        auto snapshot = runtime->snapshot();
#if defined(TWATCH_EXPERIMENTAL_ESP_SDR) && TWATCH_EXPERIMENTAL_ESP_SDR
        if (!logged_sdr_phase_ || *logged_sdr_phase_ != router_.phase()) {
            field::sdr::Status status;
            if (sdr_receiver.status(status)) {
                Serial.printf("sdr-status phase=%u error=%u sdk=%ld frames=%lu internal=%lu largest=%lu stack-free=%lu\n",
                    static_cast<unsigned>(router_.phase()), static_cast<unsigned>(status.error),
                    static_cast<long>(status.sdk_error), static_cast<unsigned long>(status.captured),
                    static_cast<unsigned long>(status.internal_free),
                    static_cast<unsigned long>(status.internal_largest),
                    static_cast<unsigned long>(status.stack_free_bytes));
                logged_sdr_phase_ = router_.phase();
            }
        }
#endif
        watch_shell::ViewModel watch;
        watch.wardrive_available = true; watch.spectrum_available = true;
        char text[160];
        if (const auto utc = clock_control.utc()) {
            const auto epoch = static_cast<std::time_t>(*utc);
            std::tm local{};
            if (::localtime_r(&epoch,&local)) {
                std::strftime(text,sizeof(text),"%H:%M:%S",&local); watch.time = text;
                std::strftime(text,sizeof(text),"%a %b %d %Y",&local); watch.date = text;
            }
        }
        const auto decoded_power=field::power::decode(power_diagnostics_);
        const auto power_labels=field::power::labels(decoded_power);
        watch.battery=power_labels.battery.data();watch.power=power_labels.power.data();
        watch.charging=decoded_power.charging;
        if(board.charging_configuration().code!=field::power::ChargerCode::Ready){
            watch.power="Charge setup failed; charging not confirmed";
            watch.charging=false;
        }
        const auto clock_model = clock_control.model();
        if (clock_model.error != manual_time::Error::None) watch.sync = manual_time::error_text(clock_model.error);
        else if (clock_control.source() == manual_time::Source::Manual) {
            std::snprintf(text,sizeof(text),"Manual / GPS routine %uh",clock_state.watch.settings.gps_interval_hours); watch.sync = text;
        } else if (clock_control.gnss_request()) watch.sync = "GPS time acquiring / manual entry available";
        else {
            std::snprintf(text,sizeof(text),"%s / GPS %uh",manual_time::source_text(clock_control.source()),
                clock_state.watch.settings.gps_interval_hours); watch.sync = text;
        }
        if (state_recovered) watch.sync = "Settings recovered; verify Date & Time";
        sd_worker.snapshot(storage_);
        const char* sources[] = {"Wi-Fi","BLE","Piglet"};
        if (sdr_pending_) watch.activity = "Preparing SDR: draining and reaping inactive workers";
        else if (upload_busy()) watch.activity = "Upload/storage worker active; scanners stopped";
        else if (lock_pending_) watch.activity = "Vault lock pending cleanup";
        else if (snapshot.critical_battery) watch.activity = "Low battery: tools paused";
        else if (snapshot.wardrive.state != wardrive::AppState::Idle) {
            std::snprintf(text,sizeof(text),"%s %zu / SD %llu rows, %llu lost",sources[source_],snapshot.wardrive.unique,
                static_cast<unsigned long long>(storage_.session.written),
                static_cast<unsigned long long>(storage_.session.dropped + storage_.dropped_ingress +
                    storage_.invalid_records + unlogged_)); watch.activity = text;
        } else if (pieces_.snapshot().countdown == timepieces::CountdownState::Running) {
            std::snprintf(text,sizeof(text),"Timer %llu sec",
                static_cast<unsigned long long>(pieces_.snapshot().countdown_remaining_ms / 1000)); watch.activity = text;
        }
        if (!frozen_ && snapshot.page == watch::Page::Spectrum) {
            if (router_.selected() == watch::SpectrumMode::EspSdr)
                spectrum_view::sdr_history_frame(router_,now_,logarithmic_,frame_);
            else spectrum_view::history_frame(lora_,now_,logarithmic_,frame_);
        }
        frame_.frozen = frozen_; frame_.logarithmic_time = logarithmic_;
        frame_.running = snapshot.spectrum != watch::SpectrumMode::Off && !snapshot.spectrum_stopping;
        frame_.selected_source = router_.selected() == watch::SpectrumMode::EspSdr
            ? spectrum_view::SelectedSource::EspSdr : spectrum_view::SelectedSource::LoRa;
        frame_.esp_available = router_.sdr_available();
        frame_.transitioning=sdr_pending_||sdr_launch_queued_||snapshot.spectrum_stopping||
            (sdr_memory_held_&&snapshot.spectrum==watch::SpectrumMode::Off);
        frame_.esp_channel = router_.settings().channel;
        frame_.lora_available = lora_.available();
#if defined(TWATCH_CONFIRMED_LORA_915)
        frame_.lora_band_mhz = 915;
#elif defined(TWATCH_CONFIRMED_LORA_868)
        frame_.lora_band_mhz = 868;
#endif
        if (router_.sdr_available()) {
            std::snprintf(text,sizeof(text),"ESP-SDR phase %u / frames %llu / error %d",
                static_cast<unsigned>(router_.phase()),static_cast<unsigned long long>(router_.metrics().frames),
                router_.metrics().backend_error); frame_.esp_status = text;
        } else frame_.esp_status = "ESP-SDR not compiled in this profile";
        frame_.control_status=sdr_pending_?"Preparing ESP-SDR: draining SD, vault and upload workers":
            frame_.transitioning?"Capture transition: waiting for safe release":
            spectrum_notice_.c_str()[0]?spectrum_notice_.c_str():
            router_.selected()==watch::SpectrumMode::EspSdr?frame_.esp_status.c_str():
            "Start ESP-SDR for 2.4 GHz; LoRa is a separate receiver";
        services_model();
        auto pin = field_started_ ? field_runtime.snapshot() : field_ui::WorkerOwner::Pin{};
        const auto* field = field_started_ ? field_runtime.cached() : nullptr;
        field_ui::Context context;
        context.revision = now_ / 1000;
        context.sessions = &services_;
        context.live = &snapshot.wardrive;
        context.live_contacts = &app->store();
        context.live_privacy=&app->privacy();
        context.retention_ready=applied_policy_revision_!=0&&
            (!field_started_||!field_runtime.view().policy_pending);
        context.conditions.battery_critical=snapshot.critical_battery;
        context.conditions.watch_alert=snapshot.alarm;
        context.conditions.radio_held=upload_busy()||lock_pending_||field_network_generation_||
            sdr_pending_||sdr_memory_held_||field_resume_pending_;
        context.conditions.privacy_ready=context.retention_ready;
        context.logging_status=storage_.session.state==field::sessions::State::recording?"SD logging active":
            storage_.initialized?"SD logger idle":"SD logger unavailable";
        context.rejected_ui_scope=rejected_ui_scope_;context.rejected_ui_command=rejected_ui_command_;
        const std::array<wardrive::SourceInfo, 3> source_info{
            wifi_source.info(), ble_source.info(), piglet_source.info()};
        context.sources = source_info.data();
        context.source_count = source_info.size();
        context.selected_source = source_;
        context.can_reconnect = source_ == 2 && !rf_blocked();
        context.spectrum = &frame_;
        context.owner_status = !field_started_ ? "Field tools could not start; PSRAM or storage owner unavailable." :
            "Preparing SD storage and the current privacy policy.";
        if(field_started_){
            const auto view=field_runtime.view();
            context.can_retry_owner=view.field_closed&&view.network_closed&&!view.held;
            switch(view.last_error){
            case FieldRuntimeError::Unavailable:context.owner_status="SD card unavailable. Insert a readable FAT card, then retry.";break;
            case FieldRuntimeError::VolumeInvalid:context.owner_status="SD volume is unsupported or unreadable; tools need a valid FAT volume.";break;
            case FieldRuntimeError::PolicyIo:context.owner_status="Privacy policy SD I/O failed. Original files are preserved; retry storage.";break;
            case FieldRuntimeError::PolicyCorrupt:context.owner_status="Stored privacy policy is corrupt; collection stays blocked. Source files are preserved.";break;
            case FieldRuntimeError::Allocation:context.owner_status="Field tools ran out of PSRAM; return Home and retry.";break;
            case FieldRuntimeError::OwnerFailure:case FieldRuntimeError::CanonicalStorage:
            case FieldRuntimeError::RecordMismatch:context.owner_status="Field storage owner failed; no success is implied. Retry after cleanup.";break;
            default:break;
            }
        }else context.can_retry_owner=true;
        if (gnss_snapshot && board.gnss_diagnostics_at(now_, *gnss_snapshot))
            context.receiver = gnss_snapshot;
        context.can_history = field && field->valid && applied_policy_revision_ != 0;
        context.receiver_status = board.latest_fix() ? "Receiver has a validated RMC position" :
            clock_control.gnss_request() ? "Receiver acquiring; no valid position yet" : "Receiver has no current position";
        if (field_started_) {
            field_runtime.context(context, bool(pin));
            if(field_runtime.view().last_error!=FieldRuntimeError::None)context.privacy_ready=false;
        }
        context.owner_ready=context.privacy_ready&&field&&field->valid&&field->policy;
        context.owner_closed=field_started_&&field_runtime.view().field_closed&&field_runtime.view().network_closed;
        context.media_generation=field_started_?field_runtime.view().logical_volume:0;
        context.conditions.storage_ready=field_started_&&field_runtime.view().logical_volume!=0&&
            field_runtime.view().last_error==FieldRuntimeError::None;
        if (!field || !field->valid || !field->policy) {
            ui_->update(snapshot,watch,{pieces_.snapshot(),clock_state.watch.settings},frame_,
                nullptr,&clock_model,&services_,nullptr,nullptr,&context);
            return;
        }
        ui_->update(snapshot,watch,{pieces_.snapshot(),clock_state.watch.settings},frame_,
            nullptr,&clock_model,&services_,&field->model,&field->policy->policy(),&context);
    }
    watch::LoRaSpectrum lora_;
    watch::SpectrumRouter router_;
    watch_ui::ViewPtr<watch_ui::Application> ui_;
    timepieces::Engine pieces_;
    timepieces::DailyOccurrence occurrence_;
    watch::BatteryGuard battery_;
    field::power::Snapshot power_diagnostics_;
    std::uint64_t next_power_diagnostics_=0;
    spectrum_view::Frame frame_;
    spectrum_view::Text<128> spectrum_notice_;
    wardrive_browser::Model browser_;
    ss::Model services_;
    VaultActorSnapshot vault_view_;
    uf::View upload_view_;
    mutable SdWorkerSnapshot storage_;
    std::array<uf::Run,uf::max_runs> catalogue_{};
    std::array<std::array<ss::ProviderStatus,3>,uf::max_runs> statuses_{};
    std::array<std::uint64_t,8> page_before_{};
    std::array<bool,8> page_known_{};
    detail::ClearingQueue<UiCommand,8,wipe_command> commands_;
    detail::UploadEpisode episode_;
    std::array<wardrive_browser::Point,wardrive_browser::max_points> route_{};
    std::optional<std::uint64_t> prepare_pending_;
    std::optional<std::int64_t> last_alarm_utc_;
    std::optional<watch::RouterPhase> logged_sdr_phase_;
    std::string selected_key_;
    wardrive::SignalType selected_type_ = wardrive::SignalType::Wifi;
    std::size_t catalogue_count_ = 0, batch_ = 0, wanted_batch_ = 0;
    std::size_t route_head_ = 0, route_count_ = 0;
    unsigned source_ = 0, local_page_ = 0, wanted_local_ = 0, browser_page_ = 0, ui_drops_ = 0;
    std::uint32_t occurrence_revision_ = 0, vault_request_ = 0, vault_completed_ = 0, lock_request_id_ = 0;
    std::uint64_t now_ = 0, next_battery_ = 0, next_alarm_ = 0, next_ui_ = 0, next_save_ = 0;
    std::uint64_t next_haptic_ = 0, alert_started_ = 0, next_sd_retry_ = 0, last_open_failures_ = 0;
    std::uint64_t unlogged_ = 0, last_route_fix_ = 0, next_before_ = 0, checking_id_ = 0, upload_run_ = 0;
    unsigned upload_mask_ = 0;
    Job job_ = Job::None;
    bool lock_pending_ = false, lock_submitted_ = false;
    bool sleeping_ = false, suppress_touch_ = false, private_preempted_ = false, countdown_alert_ = false;
    bool settings_dirty_ = false, sd_fault_seen_ = false, seal_pending_ = false, list_pending_ = false;
    bool frozen_ = false, logarithmic_ = true, force_render_ = true;
    bool sdr_pending_ = false, sdr_memory_held_ = false, sdr_launch_queued_ = false;
    bool field_started_ = false, scan_pending_ = false;
    bool field_resume_pending_ = false, sd_dormancy_held_ = false;
    std::uint64_t applied_policy_revision_ = 0, policy_transition_revision_ = 0;
    std::uint64_t field_network_generation_ = 0;
    std::uint64_t credential_epoch_ = 1;
    std::uint32_t credential_pending_ = 0;
    std::uint64_t rejected_ui_scope_=0,rejected_ui_command_=0;
};
static std::unique_ptr<Firmware> firmware;

void setup() {
    const bool seeded = vault_crypto.begin_before_radios(); // First setup operation, before RF/ADC/display.
    Serial.begin(115200);
    secrets_entry_allowed = esp_partition_find_first(ESP_PARTITION_TYPE_DATA,
        ESP_PARTITION_SUBTYPE_DATA_COREDUMP,nullptr) == nullptr;
    trace_allocation(AllocationCheckpoint::BeforeBoard);
    if (!board.begin()) return;
    trace_allocation(AllocationCheckpoint::AfterBoard);
    const auto charging=board.charging_configuration();
    Serial.printf("charger-config code=%u disabled-verified=%u\n",
        unsigned(charging.code),unsigned(charging.disabled_verified));
    void* parser_memory = application_allocate(nullptr, sizeof(field::gnss::Parser));
    void* snapshot_memory = application_allocate(nullptr, sizeof(field::gnss::Snapshot));
    if (parser_memory && snapshot_memory) {
        gnss_parser = new(parser_memory) field::gnss::Parser();
        gnss_snapshot = new(snapshot_memory) field::gnss::Snapshot();
        board.bind_gnss_diagnostics(gnss_parser,
            static_cast<std::uint64_t>(esp_timer_get_time()) / 1000);
    } else {
        heap_caps_free(parser_memory);
        heap_caps_free(snapshot_memory);
        Serial.println("watch-diagnostics-error psram-unavailable");
    }
    try {
        app.emplace(64, application_memory());
        runtime.emplace(*app, &spectrum_proxy);
    } catch (...) {
        Serial.println("watch-init-error application-memory");
        return;
    }
    load_state();
    if (!clock_control.begin(clock_state)) return;
    vault_started = vault_actor.begin(seeded);
    if (!sd_worker.set_record_observer(&field_runtime,
            [](void* context, std::uint64_t run, const wardrive::Observation& observation) {
                return static_cast<FieldRuntime*>(context)->record(run, observation);
            }, [](void* context) {
                return static_cast<FieldRuntime*>(context)->record_close();
            })) {
        Serial.println("watch-init-error canonical-observer");
        return;
    }
    sd_started = sd_worker.begin();
    uploads_started = sd_started && uploads.begin();
    try { firmware = std::make_unique<Firmware>(); }
    catch (...) { runtime->post({watch::CommandType::Home}); }
    Serial.printf("watch-ready app=%u private-layout=%u vault-task=%u sd-task=%u upload-task=%u radio=%u internal=%lu largest=%lu\n",
        static_cast<unsigned>(firmware != nullptr), static_cast<unsigned>(secrets_entry_allowed),
        static_cast<unsigned>(vault_started), static_cast<unsigned>(sd_started),
        static_cast<unsigned>(uploads_started), static_cast<unsigned>(fitted_radio),
        static_cast<unsigned long>(heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT)),
        static_cast<unsigned long>(heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT)));
}
void loop() {
    if (!firmware) { delay(20); return; }
    firmware->tick(static_cast<std::uint64_t>(esp_timer_get_time()) / 1000);
    lv_timer_handler();
    delay(2);
}
} // namespace corrective
