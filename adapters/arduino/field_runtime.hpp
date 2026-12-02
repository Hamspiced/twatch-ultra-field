// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include "field_application.hpp"
#include "field_services_io.hpp"
#include <array>
#include <atomic>
#include <optional>

namespace field::arduino {
// Logical-volume identity, not physical-card authentication. Boot/partition
// bytes and capacity are stable across ordinary mount/dormancy; an observed
// absence advances the epoch even if the same/cloned volume is reinserted.
class FieldVolumeIdentity {
public:
    void observe(bool present);
    bool accept(const std::uint8_t* sector0,const std::uint8_t* boot,std::uint32_t first_sector,
                std::uint64_t sectors,std::uint32_t sector_bytes);
    std::uint64_t value()const{return value_;}
    std::uint64_t epoch()const{return epoch_;}
private:
    std::uint64_t epoch_=1,value_=0;
    bool observed_=false,present_=false;
};
bool field_policy_encode(const wardrive::PrivacyPolicy&,std::uint64_t sequence,
                         std::uint8_t*,std::size_t capacity,std::size_t& size);
bool field_policy_decode(const std::uint8_t*,std::size_t,wardrive::PrivacyPolicy&,
                         std::uint64_t& sequence,wardrive::MemoryResource={});
enum class FieldGrant : std::uint8_t {Pending,Ready,Denied};
enum class FieldRuntimeError : std::uint8_t {
    None,Unavailable,VolumeInvalid,PolicyIo,PolicyCorrupt,OwnerFailure,CanonicalStorage,Allocation,RecordMismatch
};
enum class FieldRecordCompletion : std::uint8_t {Pending,Done,Error};
// No append may repeat after either canonical acceptance or a terminal failure.
// Completion remains Pending until the owner acknowledges handle cleanup.
class FieldRecordDrain {
public:
    bool append_needed()const{return !committed_&&!failed_;}
    bool finishing()const{return committed_||failed_;}
    bool failed()const{return failed_;}
    void fail(){failed_=true;}
    void observe(storage::PersistentResult result){
        if(!append_needed())return;
        if(result==storage::PersistentResult::ok||result==storage::PersistentResult::filtered)committed_=true;
        else if(result!=storage::PersistentResult::pending&&result!=storage::PersistentResult::needs_recovery)failed_=true;
    }
    FieldRecordCompletion completion(bool handles_closed)const{
        return !handles_closed||!finishing()?FieldRecordCompletion::Pending:
            failed_?FieldRecordCompletion::Error:FieldRecordCompletion::Done;
    }
    void reset(){committed_=failed_=false;}
private:
    bool committed_=false,failed_=false;
};
struct FieldRuntimeHooks {
    void* context=nullptr;
    // ROOT/application task only. Grant must explicitly attest radio ownership,
    // trusted UTC and a credential lease. Config/credential copies are PSRAM
    // transport-owned until network quiescence, then securely erased.
    FieldGrant(*authorize_service)(void*,const services::Query&,upload::Config&,
                                  FieldNetworkCredentials&,FieldIoLease&)=nullptr;
    FieldIoLease(*service_lease)(void*,std::uint64_t generation)=nullptr;
    void(*service_released)(void*,std::uint64_t generation)=nullptr;
    bool(*command)(void*,const field_ui::Action&)=nullptr;
    bool(*settings)(void*,const field_ui::PublicSettings&)=nullptr;
    bool(*location)(void*,field_map::Geo&)=nullptr;
    // Optional prior pinned SHA256 attestation for this logical volume.
    // Otherwise the SD worker verifies the pinned assets before using them.
    bool(*identification_verified)(void*,std::uint64_t logical_volume)=nullptr;
};
inline bool field_service_closed(bool pending,bool done,bool reaped,bool finalized){
    return !pending&&done&&reaped&&finalized;
}
enum class FieldPageDelivery {Wait,Ready,Revoked};
inline FieldPageDelivery field_page_delivery(bool closed,bool revoked,std::uint64_t generation,
                                             FieldIoLease current,services::PageAccess requested){
    if(!closed)return FieldPageDelivery::Wait;
    return !revoked&&generation&&current.generation==generation&&current.credential_lease&&current.utc_trusted&&
        requested.credential_epoch&&requested.privacy_revision&&
        current.page_access.credential_epoch==requested.credential_epoch&&
        current.page_access.privacy_revision==requested.privacy_revision
        ?FieldPageDelivery::Ready:FieldPageDelivery::Revoked;
}

#if defined(ARDUINO_ARCH_ESP32)
}
#include "internal_worker_task.hpp"
#include <freertos/semphr.h>
namespace field::arduino {
class UltraBoard;
class SdSessionWorker;
enum class WorkStep : std::uint8_t;
struct FieldRuntimeView {
    bool initialized=false,held=false,field_closed=true,network_closed=true,policy_pending=false;
    std::uint64_t logical_volume=0,privacy_revision=0;
    std::uint32_t field_operation=0;
    FieldRuntimeError last_error=FieldRuntimeError::None;
    storage::PersistentResult last_record_result=storage::PersistentResult::ok;
    WorkerLifecycleSnapshot network;
};
// Define ONE firmware-lifetime instance in BSS/internal RAM, not inside a
// PSRAM Firmware object. Only poll() starts/reaps the24KiB network task. SD
// operations use the existing logger work hook and never retain its SPI lock.
class FieldRuntime {
public:
    FieldRuntime(UltraBoard&,SdSessionWorker&);
    bool begin(const wardrive::PrivacyPolicy&,FieldRuntimeHooks={});
    bool post(const field_ui::Action&);
    bool retry();
    void poll();
    field_ui::WorkerOwner::Pin snapshot();
    const field_ui::OwnerSnapshot* cached()const;
    void context(field_ui::Context&,bool pinned)const;
    // SD observer only. Pending retains the SAME row. Done/Error release it
    // only after cleanup ACK; neither accepted nor failed appends are repeated.
    WorkStep record(std::uint64_t run_id,const wardrive::Observation&);
    bool record_close(); // SD observer teardown BEFORE logger unmount
    void cancel(bool retiring=false);
    bool hold(bool);
    bool closed()const;
    FieldRuntimeView view()const;
    // ROOT obtains an immutable copy and applies it to app retention+uploads.
    // Only exact revision acknowledgement permits matching UI publication.
    std::optional<wardrive::PrivacySnapshot> pending_privacy();
    bool acknowledge_privacy(std::uint64_t revision,bool applied);
private:
    struct Work;
    static void network_entry(void*);
    static bool guard_take(void*,unsigned);static void guard_give(void*);
    static bool in_sd(void*);static bool spi_take(void*,std::uint32_t);static void spi_give(void*);
    static bool card(void*);static bool mounted(void*);static std::uint64_t volume(void*);static void yield_sd(void*);
    static bool tile(void*,field_map::Tile,std::uint16_t*,std::size_t);
    static bool publish_policy(void*,const wardrive::PrivacySnapshot&);
    static bool settings(void*,const field_ui::PublicSettings&);
    static bool command(void*,const field_ui::Action&);
    static bool location(void*,field_map::Geo&);
    static const wardrive::classify::Lookup* identify(void*,const wardrive::Observation&);
    static std::uint64_t milliseconds(void*);
    static bool service_submit(void*,const services::Query&);
    static bool service_poll(void*,services::Result&,bool&,bool&);
    static void service_cancel(void*,std::uint64_t);
    FieldWorkPort sd_port();
    bool probe_volume();
    bool load_policy();
    bool prepare_settings();
    bool save_policy(const wardrive::PrivacyPolicy&);
    bool clear_policy_temporary();
    enum class Preparation : std::uint8_t {Pending,Ready,Error};
    Preparation prepare_storage();
    WorkStep advance_record();
    WorkStep finish_record();
    void fail_record(FieldRuntimeError);
    void network_poll();
    FieldIoLease network_lease();
    void root_poll();
    bool enter_sd();void leave_sd();
    bool field_work_active()const;
    bool logger_draining()const;
    UltraBoard& board_;SdSessionWorker& sd_;
    Work* work_=nullptr;
    FieldRuntimeHooks hooks_;
    field_ui::OwnerControl owner_control_;
    StaticSemaphore_t owner_mutex_storage_{},network_mutex_storage_{},root_mutex_storage_{},policy_mutex_storage_{};
    SemaphoreHandle_t owner_mutex_=nullptr,network_mutex_=nullptr,root_mutex_=nullptr,policy_mutex_=nullptr;
    InternalWorkerTask network_task_;
    std::optional<EspFieldNetworkIo> network_io_;
    TaskHandle_t application_task_=nullptr;
    std::atomic<TaskHandle_t> sd_task_{nullptr};
    std::atomic<bool> sd_scope_{false},held_{false},network_pending_{false},network_done_{true},network_reaped_{true};
    std::atomic<bool> network_finalized_{true};
    std::atomic<std::uint64_t> network_cancel_{0},network_generation_{0},logical_volume_{0},presence_epoch_{1};
    std::atomic<bool> page_cache_revoke_{false};
    std::atomic<bool> policy_pending_{false};
    std::atomic<std::uint64_t> policy_ack_{0};
    std::atomic<std::uint64_t> verified_assets_{0};
    std::atomic<std::uint32_t> field_id_{0};
    std::atomic<bool> record_pending_{false};
    std::atomic<FieldRuntimeError> last_error_{FieldRuntimeError::None};
    std::atomic<storage::PersistentResult> last_record_result_{storage::PersistentResult::ok};
    std::atomic<bool> cancel_after_record_{false},retire_after_records_{false};
    std::uint8_t root_head_=0,root_count_=0;
    const FieldWorkRequest* sd_request_=nullptr;
    bool network_release_pending_=false;
    std::atomic<bool> initialized_{false};
};
#endif
}
