// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include "field_ui/navigation.hpp"
#include "field_ui/settings.hpp"
#include "session_storage/persistent.hpp"
#include "session_storage/file_actions.hpp"
#include "services/services.hpp"
#include "upload_flow/flow.hpp"
#include <optional>
#include <new>
#include <type_traits>

namespace field_ui {
template<class T>void reset_owned_value(T& value)noexcept{
    static_assert(std::is_nothrow_default_constructible<T>::value);
    static_assert(std::is_nothrow_destructible<T>::value);
    value.~T();::new(static_cast<void*>(&value))T{};
}
struct Model {
    Navigation navigation;
    field::storage::Query query;
    field::storage::Page page;
    field::storage::Statistics statistics;
    std::optional<field::storage::PersistentRow> selected;
    field::storage::DeleteToken deletion;
    field::storage::PersistentResult result=field::storage::PersistentResult::ready;
    PublicSettings settings;
    bool settings_durable=false;
    std::uint64_t selected_run=0, zone_index=UINT64_MAX;
    std::array<char,65> zone_name{};
    std::array<char,40> latitude{},longitude{},radius{};
    std::array<char,193> import_path{},block_key{};
    std::array<char,129> status{};
    bool busy=false,private_export=false;
    std::uint64_t revision=1;
    std::uint64_t ui_scope=0,last_ui_command=0;
    bool last_ui_accepted=false;
    std::uint64_t response_ui_scope=0,response_ui_command=0;
    bool response_ui_accepted=false;
    field::services::Query service_query;
    field::services::Result service_result;
    std::size_t selected_service=0;
    std::array<std::array<char,40>,4> bounds{};
    field::storage::FilePage files;
    std::optional<field::storage::FileEntry> selected_file;
    field::storage::FileDeleteConfirmation file_deletion;
    field::storage::CsvImportOptions import_options;
    bool files_ready=false;
    std::size_t blacklist_page=0;
    std::size_t radar_page=0;
    std::size_t channel_page=0;
    std::size_t satellite_page=0;
    std::uint32_t map_types=7,map_categories=UINT32_MAX;
    std::uint64_t import_generation=0,imported=0,import_filtered=0,import_invalid=0;
    std::optional<field::storage::PersistentResult> import_result;
    std::optional<field::upload_flow::Run> prepared_export;
    std::optional<field::upload_flow::Step> export_step;
};
struct ExternalActions {
    // Worker-only dispatch to the real owning actor. False means unsupported/
    // rejected, never a fabricated success. No credentials cross this boundary.
    bool (*submit)(void*,const Action&,const field::storage::Query&)=nullptr;
    void (*cancel)(void*,std::uint64_t generation)=nullptr;
    bool (*service)(void*,const field::services::Query&)=nullptr;
    bool (*import_csv)(void*,field::storage::FileId,const field::storage::CsvImportOptions&,
                       std::uint64_t generation,std::uint64_t privacy_revision)=nullptr;
    void* context=nullptr;
};
// Serialized owner only. UI callbacks enqueue Actions elsewhere; execute/tick
// may touch disk and MUST run under the parent's SD worker/SPI ownership.
class Controller {
public:
    Controller(field::storage::PersistentStore&,wardrive::PrivacyPolicy&,ExternalActions={},
               field::storage::FileActions* files=nullptr);
    bool execute(const Action&);
    void tick(std::size_t budget=32);
    void refresh();
    void cancel();
    void clear_transient();
    bool restore_settings(const PublicSettings&,bool durable);
    void settings_persisted(bool durable);
    bool drain_required()const{return file_job_;}
    std::uint64_t catalogue_target(const Action&)const;
    const Model& model() const{return model_;}
    const wardrive::PrivacyPolicy& privacy() const{return privacy_;}
    void status(std::string_view);
    bool publish_services(const field::services::Result&);
    bool publish_import(std::uint64_t generation,field::storage::PersistentResult,
                        const field::storage::CsvObservationImport&);
    bool publish_export(std::uint64_t generation,std::uint64_t confirmation_token,
                        field::upload_flow::Step,const field::upload_flow::Run&);
private:
    enum class Job {None,Query,Statistics,Recovery,Detail,History};
    field::storage::PersistentStore& store_;
    wardrive::PrivacyPolicy& privacy_;
    ExternalActions external_;
    Model model_;
    Job job_=Job::None;
    field::storage::FileActions* files_=nullptr;
    std::uint64_t file_cursor_=0;
    std::array<std::uint64_t,16> file_back_{};
    std::size_t file_depth_=0;
    bool file_job_=false;
    bool export_confirmed_=false;
    std::array<char,65> wanted_key_{};
    int wanted_type_=-1;
    std::array<field::storage::Cursor,16> cursors_{};
    std::size_t cursor_depth_=0;
    void navigate(Route);
    bool external(const Action&);
    bool edit(const Action&);
    bool save_zone();
    bool execute_owned(const Action&);
    void privacy_changed();
};
}
