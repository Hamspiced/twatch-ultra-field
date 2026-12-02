// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include "field_ui/controller.hpp"
#include "field_map/scene.hpp"
#include "upload_flow/exporter.hpp"
#include <atomic>
#include <type_traits>

namespace field_ui {
enum class WorkResult {Pending,Done,Error};
struct OwnerControl {
    // Allocate this small control block in internal RAM on target.
    std::uint8_t head=0,count=0;
    std::atomic<unsigned> queued{0};
    std::atomic<bool> cancel{false},retire{false},policy_pending{false},retired{false},closed{true},closing{false};
    std::atomic<std::uint64_t> privacy_revision{0};
};
struct OwnerGuard {
    void* context=nullptr;
    bool(*try_lock)(void*,unsigned timeout_ms)=nullptr;
    void(*unlock)(void*)=nullptr;
    bool(*in_worker)(void*)=nullptr;
};
// Actual SD/VFS adapter. IDs are resolved only in fixed managed namespaces.
// Every method is worker-only and must use finite per-I/O SPI guards; no method
// mounts/unmounts, creates a task, accepts an observation-derived path or
// retains a caller's temporary buffer. close() is the lifetime ACK.
class WorkerFiles {
public:
    virtual ~WorkerFiles()=default;
    virtual bool initialize()=0;
    virtual std::uint64_t media_generation() const=0;
    virtual bool open_csv(field::storage::FileId)=0;
    virtual field::storage::ReadResult read_csv(std::uint8_t*,std::size_t)=0;
    virtual bool close_csv()=0;
    virtual bool begin_export(std::uint64_t,field::sessions::FrozenFile&)=0;
    virtual bool write_export(const std::uint8_t*,std::size_t)=0;
    virtual bool seal_export()=0;
    // Recheck frozen length+CRC, then commit into the fixed public namespace.
    virtual bool commit_export(const field::upload_flow::Run&)=0;
    virtual void abort_export()=0;
    virtual bool close(bool cancelled)=0;
};
struct ServiceOwner {
    void* context=nullptr;
    bool(*submit)(void*,const field::services::Query&)=nullptr;
    // Copy the actual FieldServicesIo result on change. closed must mean its
    // external owning worker acknowledged quiescence, including pending DNS.
    bool(*poll)(void*,field::services::Result&,bool& changed,bool& closed)=nullptr;
    void(*cancel)(void*,std::uint64_t generation)=nullptr;
};
struct OwnerHooks {
    void* context=nullptr;
    // Persist/publish one immutable policy to retention/logging/import/export.
    // False means pending: no matching UI snapshot is exposed until true.
    bool(*publish_privacy)(void*,const wardrive::PrivacySnapshot&)=nullptr;
    bool(*persist_settings)(void*,const PublicSettings&)=nullptr;
    bool(*command)(void*,const Action&)=nullptr;
    std::uint64_t(*monotonic_ms)(void*)=nullptr;
    // Worker-only: prime bounded SD index caches, then return their actual
    // no-I/O Lookup view. Cache/IO handles remain covered by WorkerFiles.close.
    const wardrive::classify::Lookup*(*prime_lookup)(void*,const wardrive::Observation&)=nullptr;
    // Read a copied, source-valid fix only; this does not request GNSS power or
    // change the existing manual-time/24-48h acquisition policy.
    bool(*current_location)(void*,field_map::Geo&)=nullptr;
};
struct OwnerSnapshot {
    Model model;
    std::optional<wardrive::PrivacySnapshot> policy;
    field_map::Frame map;
    std::array<char,128> map_status{},map_attribution{};
    bool valid=false,map_valid=false;
    std::optional<wardrive::classify::Result> identification;
    std::array<char,65> identification_key{};
    wardrive::SignalType identification_type=wardrive::SignalType::Wifi;
    void clear();
};
// No task or RTOS object is created here. Existing SD worker calls step/close.
// Queue payloads, owner, store/scene/buffers and GUI snapshot belong in PSRAM;
// OwnerControl and the injected mutex belong in internal RAM.
class WorkerOwner {
public:
    static constexpr std::size_t queue_capacity=8;
    static_assert(std::is_trivially_copyable<Action>::value);
    class Pin {
    public:
        Pin()=default;~Pin();
        Pin(const Pin&)=delete;Pin& operator=(const Pin&)=delete;
        Pin(Pin&&)noexcept;Pin& operator=(Pin&&)noexcept;
        explicit operator bool()const{return owner_!=nullptr;}
    private:
        friend class WorkerOwner;
        explicit Pin(WorkerOwner* owner):owner_(owner){}
        WorkerOwner* owner_=nullptr;
    };
    WorkerOwner(field::storage::PersistentStore&,wardrive::PrivacyPolicy&,field::storage::FileActions&,
                WorkerFiles&,field_map::Scene&,Action* eight_psram_slots,OwnerControl&,OwnerGuard,
                wardrive::MemoryResource={},field::storage::ByteAllocator={},OwnerHooks={},ServiceOwner={});
    bool post(const Action&); // bounded copy only; try-lock(0), no I/O
    bool resume(); // only after matching worker closed ACK / SDR release
    bool restore_settings(const PublicSettings&,bool durable);
    void request_cancel(bool retiring=false); // non-droppable; SDK bridge wakes work
    WorkResult step(unsigned budget);
    bool close(bool cancelled); // worker-only; false retains ALL referenced lifetimes
    Pin snapshot(OwnerSnapshot&); // C++ copies, mutex held until View.update copied map
    bool clear_snapshot(OwnerSnapshot&); // try-lock(0); never invalidate a live Pin
    // Worker ingestion hook: Pending means retain/retry, never silently drop.
    field::storage::PersistentResult record(std::uint64_t,const wardrive::Observation&);
    bool wants_work()const;
    std::uint64_t privacy_revision()const{return control_.privacy_revision.load();}
    bool policy_pending()const{return control_.policy_pending.load();}
private:
    class ExportIo final:public field::upload_flow::ExportIo {
    public:
        ExportIo(WorkerFiles& files,field::storage::PersistentStore& store):files_(files),store_(store){}
        bool begin_export(std::uint64_t,field::sessions::FrozenFile&)override;
        field::upload::Read journal_read(std::uint8_t*,std::size_t)override;
        bool csv_write(const std::uint8_t*,std::size_t)override;
        bool finish_export()override;
        void abort_export()override;
    private:
        WorkerFiles& files_;field::storage::PersistentStore& store_;
        std::optional<field::storage::RunJournalReader> reader_;
    };
    enum class Phase{Idle,Recover,Catalogue,MapTiles,MapRows,Import,Export,Service};
    static bool command(void*,const Action&,const field::storage::Query&);
    static void cancel(void*,std::uint64_t);
    static bool service(void*,const field::services::Query&);
    static bool import_csv(void*,field::storage::FileId,const field::storage::CsvImportOptions&,std::uint64_t,std::uint64_t);
    static field::storage::ReadResult read_csv(void*,std::uint8_t*,std::size_t);
    bool execute_external(const Action&,const field::storage::Query&);
    bool lock();void unlock();
    void cancel_operations();
    bool publish_policy();
    bool pending()const;
    field::storage::PersistentStore& store_;
    wardrive::PrivacyPolicy& privacy_;
    field::storage::FileActions& file_actions_;
    WorkerFiles& files_;
    field_map::Scene& scene_;
    Action* slots_;
    OwnerControl& control_;
    OwnerGuard guard_;
    OwnerHooks hooks_;
    ServiceOwner service_;
    wardrive::MemoryResource memory_;
    Controller controller_;
    ExportIo export_io_;
    std::optional<field::upload_flow::Exporter> exporter_;
    field::storage::ByteAllocator bytes_;
    std::optional<field::storage::CsvObservationImport> importer_;
    field::storage::Query map_query_;
    field::storage::Page map_page_;
    field::services::Result service_result_;
    field::upload_flow::Run exported_;
    std::optional<wardrive::PrivacySnapshot> policy_publication_;
    Phase phase_=Phase::Idle;
    std::uint64_t generation_=0,policy_generation_=0,media_=0,confirmation_=0;
    bool initialized_=false,failed_=false,service_closed_=true;
    bool import_closing_=false,export_owned_=false;
    bool recovering_=false,needs_close_=false;
    std::optional<Action> deferred_;
    field::storage::Query deferred_query_;
    std::uint64_t service_generation_=0;
    struct ImportRequest {
        field::storage::FileId file;
        field::storage::CsvImportOptions options;
        std::uint64_t generation=0,privacy_revision=0;
    };
    std::optional<ImportRequest> deferred_import_;
    std::optional<field::services::Query> deferred_service_;
    std::optional<Action> catalogue_action_;
    field::storage::FilePage catalogue_page_;
    std::uint64_t catalogue_cursor_=0,catalogue_target_=0;
    bool catalogue_closed_=true;
    std::optional<wardrive::classify::Result> identification_;
    std::array<char,65> identification_key_{};
    wardrive::SignalType identification_type_=wardrive::SignalType::Wifi;
    std::uint64_t identified_at_=0;
};
}
