// SPDX-License-Identifier: GPL-3.0-only
#include "field_runtime.hpp"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <limits>

namespace field::arduino {
namespace {
std::uint64_t get(const std::uint8_t* p,unsigned n){std::uint64_t v=0;for(unsigned i=0;i<n;++i)v|=std::uint64_t(p[i])<<(i*8);return v;}
void put(std::uint8_t* p,std::uint64_t v,unsigned n){for(unsigned i=0;i<n;++i)p[i]=static_cast<std::uint8_t>(v>>(i*8));}
std::uint32_t crc(const std::uint8_t* p,std::size_t n){
    std::uint32_t v=~0u;
    for(std::size_t i=0;i<n;++i){if(i>=20&&i<24)continue;v^=p[i];for(unsigned b=0;b<8;++b)v=(v>>1)^(0xedb88320u&(0u-(v&1)));}
    return ~v;
}
}
void FieldVolumeIdentity::observe(bool present){
    if(observed_&&present_&&!present){if(epoch_!=UINT64_MAX)++epoch_;value_=0;}
    observed_=true;present_=present;if(!present)value_=0;
}
bool FieldVolumeIdentity::accept(const std::uint8_t* first,const std::uint8_t* boot,std::uint32_t start,
    std::uint64_t sectors,std::uint32_t bytes){
    value_=0;
    if(!observed_||!present_||!first||!boot||!sectors||bytes!=512||
       first[510]!=0x55||first[511]!=0xaa||boot[510]!=0x55||boot[511]!=0xaa||
       get(boot+11,2)!=512||!boot[13]||(boot[13]&(boot[13]-1))||!get(boot+14,2)||start>=sectors)return false;
    const bool fat16=std::memcmp(boot+54,"FAT",3)==0,fat32=std::memcmp(boot+82,"FAT",3)==0;
    if(!fat16&&!fat32)return false;
    std::uint64_t hash=14695981039346656037ull;
    auto add=[&](std::uint8_t b){hash=(hash^b)*1099511628211ull;};
    for(unsigned i=0;i<512;++i){add(first[i]);add(boot[i]);}
    for(unsigned i=0;i<8;++i){add(static_cast<std::uint8_t>(sectors>>(i*8)));add(static_cast<std::uint8_t>(epoch_>>(i*8)));}
    for(unsigned i=0;i<4;++i)add(static_cast<std::uint8_t>(start>>(i*8)));
    value_=hash?hash:1;return true;
}
bool field_policy_encode(const wardrive::PrivacyPolicy& policy,std::uint64_t sequence,std::uint8_t* out,
    std::size_t capacity,std::size_t& size){
    size=0;if(!out||capacity<24||!sequence||policy.zone_count()>32||policy.blocked_count()>256)return false;
    std::size_t n=24;
    for(std::size_t i=0;i<policy.zone_count();++i){if(capacity-n<24)return false;n+=24;}
    for(std::size_t i=0;i<policy.blocked_count();++i){
        const auto key=policy.blocked_key(i);if(key.empty()||key.size()>64||capacity-n<key.size()+1)return false;n+=key.size()+1;
    }
    if(n>18000)return false;
    std::fill_n(out,n,0);std::memcpy(out,"FPR1",4);out[4]=1;
    put(out+6,policy.zone_count(),2);put(out+8,policy.blocked_count(),2);put(out+10,n,2);put(out+12,sequence,8);
    std::size_t at=24;
    for(std::size_t i=0;i<policy.zone_count();++i){
        const auto& zone=*policy.zone(i);const double values[]{zone.latitude,zone.longitude,zone.radius_m};
        for(double value:values){std::uint64_t bits;std::memcpy(&bits,&value,8);put(out+at,bits,8);at+=8;}
    }
    for(std::size_t i=0;i<policy.blocked_count();++i){
        const auto key=policy.blocked_key(i);out[at++]=static_cast<std::uint8_t>(key.size());
        std::memcpy(out+at,key.data(),key.size());at+=key.size();
    }
    put(out+20,crc(out,n),4);size=n;return true;
}
bool field_policy_decode(const std::uint8_t* in,std::size_t n,wardrive::PrivacyPolicy& policy,
    std::uint64_t& sequence,wardrive::MemoryResource memory){
    if(!in||n<24||n>18000||std::memcmp(in,"FPR1",4)||in[4]!=1||in[5]||
       get(in+10,2)!=n||get(in+6,2)>32||get(in+8,2)>256||!get(in+12,8)||get(in+20,4)!=crc(in,n))return false;
    try{
        wardrive::PrivacyPolicy candidate(memory);std::size_t at=24;
        for(unsigned i=0;i<get(in+6,2);++i){
            if(n-at<24)return false;
            double values[3];
            for(auto& value:values){const auto bits=get(in+at,8);std::memcpy(&value,&bits,8);at+=8;}
            if(!candidate.add_zone({values[0],values[1],values[2]}))return false;
        }
        for(unsigned i=0;i<get(in+8,2);++i){
            if(at==n)return false;
            const auto bytes=in[at++];
            if(!bytes||bytes>64||bytes>n-at||std::memchr(in+at,0,bytes))return false;
            if(!candidate.block(std::string(reinterpret_cast<const char*>(in+at),bytes)))return false;
            at+=bytes;
        }
        if(at!=n||!policy.replace(candidate))return false;
        sequence=get(in+12,8);return true;
    }catch(...){return false;}
}
}

#if defined(ARDUINO_ARCH_ESP32)
#include "ultra_board.hpp"
#include "sd_session_worker.hpp"
#include "field_worker_files.hpp"
#include "field_ui/workspace.hpp"
#include "field_ui/settings_store.hpp"
#include "provisioning/credentials.hpp"
#include <SD.h>
#include <esp_random.h>
#include <esp_heap_caps.h>
#include <esp_memory_utils.h>
#include <esp_timer.h>
#include <mbedtls/sha256.h>
#include <cerrno>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#ifndef O_NOFOLLOW
#define O_NOFOLLOW 0
#endif
namespace field::arduino {
namespace {
void* psram(void*,std::size_t n){
    auto* p=heap_caps_malloc(n,MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT);
    if(p&&!esp_ptr_external_ram(p)){heap_caps_free(p);return nullptr;}return p;
}
void release(void*,void* p,std::size_t)noexcept{heap_caps_free(p);}
wardrive::MemoryResource memory(){return {psram,release,nullptr};}
storage::ByteAllocator allocator(){return {psram,release,nullptr};}
StorageIoConfig config(){StorageIoConfig c;c.journal_allocator=allocator();return c;}
unsigned lease_bits(FieldIoLease l){return (l.owner_acknowledged?1u:0u)|(l.credential_lease?2u:0u)|(l.utc_trusted?4u:0u);}
struct Unlock {SemaphoreHandle_t value;~Unlock(){if(value)xSemaphoreGive(value);}};
}
struct FieldRuntime::Work {
    struct Settings final:field_ui::SettingsIo {
        FieldRuntime& runtime;
        explicit Settings(FieldRuntime& owner):runtime(owner){}
        field_ui::SettingsRead read(unsigned,field_ui::SettingsBytes&)override;
        bool write(unsigned,const field_ui::SettingsBytes&)override;
    };
    struct Event {bool settings=false;field_ui::Action command;field_ui::PublicSettings value;};
    struct Files final:field_ui::WorkerFiles {
        FieldRuntime& runtime;FieldWorkerFiles& raw;SDFileIndexIo& index;
        Files(FieldRuntime& owner,FieldWorkerFiles& r,SDFileIndexIo& i):runtime(owner),raw(r),index(i){}
        bool initialize()override{return raw.initialize();}
        std::uint64_t media_generation()const override{return raw.media_generation();}
        bool open_csv(storage::FileId id)override{return raw.open_csv(id);}
        storage::ReadResult read_csv(std::uint8_t* p,std::size_t n)override{return raw.read_csv(p,n);}
        bool close_csv()override{return raw.close_csv();}
        bool begin_export(std::uint64_t id,sessions::FrozenFile& out)override{return raw.begin_export(id,out);}
        bool write_export(const std::uint8_t* p,std::size_t n)override{return raw.write_export(p,n);}
        bool seal_export()override{return raw.seal_export();}
        bool commit_export(const upload_flow::Run& r)override{return raw.commit_export(r);}
        void abort_export()override{raw.abort_export();}
        bool close(bool cancelled)override{
            const bool a=index.close(),b=raw.close(cancelled),c=runtime.clear_policy_temporary();return a&&b&&c;
        }
    };
    FieldVolumeIdentity identity;
    wardrive::PrivacyPolicy policy{memory()};
    FieldStorageIo io;
    storage::PersistentStore store;
    storage::FileActions actions;
    FieldWorkerFiles raw;
    SDFileIndexIo index;
    std::array<wardrive::classify::LookupEntry,16> lookup_slots{};
    wardrive::classify::SdLookup lookup;
    wardrive::classify::Lookup callbacks;
    std::array<std::uint16_t,2*65536> tile_cache{};
    std::array<std::uint16_t,410*330> image{};
    field_map::TileJob<2> tiles;
    field_map::Scene scene;
    Files files;
    std::array<field_ui::Action,8> commands{};
    field_ui::WorkerOwner owner;
    field_ui::OwnerSnapshot snapshot;
    FieldApplication application;
    Settings settings_io;
    field_ui::SettingsStore settings_store;
    std::uint64_t settings_volume=0;
    bool settings_restored=false,settings_ready=false;
    std::array<Event,8> events{};
    field_map::Geo fix;
    services::Query network_query;
    upload::Config network_config;
    FieldNetworkCredentials network_credentials;
    services::Workspace network_workspace;
    services::ServerPageCache service_pages;
    FieldIoLease network_lease;
    services::PageAccess request_access;
    services::Result network_result;
    std::uint64_t result_serial=0,delivered_serial=0;
    std::optional<wardrive::PrivacySnapshot> staged;
    std::uint64_t policy_volume=0,policy_sequence=0,persisted_revision=0;
    std::array<std::uint8_t,18000> policy_bytes{};
    std::array<char,96> policy_temporary{};
    std::uint64_t policy_temporary_volume=0;
    bool policy_temporary_owned=false;
    std::optional<wardrive::Observation> pending_record;
    std::uint64_t pending_run=0;
    FieldRecordDrain record_drain;
    FieldRuntimeError preparation_error=FieldRuntimeError::None;
    bool record_restart_close=false,initial_stage=false;
    Work(FieldRuntime& r,const wardrive::PrivacyPolicy& initial)
        :io({&r,in_sd,spi_take,spi_give,card,mounted,volume,yield_sd},config()),
         store(io,{65536,{},allocator()}),actions(io,store),raw(io,policy,esp_random()),
         index({&r,mounted,card,spi_take,spi_give}),lookup(index,lookup_slots.data(),lookup_slots.size()),
         callbacks(lookup.callbacks()),tiles(tile_cache.data(),tile_cache.size(),{tile,&r},image.data(),image.size()),
         scene(tiles,"Offline SD raster tiles - locally supplied"),
         files(r,raw,index),
         owner(store,policy,actions,files,scene,commands.data(),r.owner_control_,
             {&r,guard_take,guard_give,in_sd},memory(),allocator(),
             {&r,publish_policy,settings,command,milliseconds,identify,location},
             {&r,service_submit,service_poll,service_cancel}),
         application(owner,snapshot,r.sd_port()),settings_io(r),settings_store(settings_io){
        if(!policy.replace(initial))throw std::bad_alloc();
    }
};
field_ui::SettingsRead FieldRuntime::Work::Settings::read(unsigned slot,field_ui::SettingsBytes& out){
    if(slot>1||!in_sd(&runtime)||!spi_take(&runtime,5))return field_ui::SettingsRead::Error;
    if(!card(&runtime)||!mounted(&runtime)){spi_give(&runtime);yield_sd(&runtime);return field_ui::SettingsRead::Error;}
    const char* path=slot?"/sd/field/settings-b.bin":"/sd/field/settings-a.bin";
    const int fd=::open(path,O_RDONLY|O_NOFOLLOW);const int error=errno;
    field_ui::SettingsRead result=field_ui::SettingsRead::Error;
    if(fd<0&&error==ENOENT)result=field_ui::SettingsRead::Missing;
    if(fd>=0){
        struct stat st{};
        if(::fstat(fd,&st)==0&&S_ISREG(st.st_mode)){
            if(st.st_size!=static_cast<off_t>(out.size()))result=field_ui::SettingsRead::Corrupt;
            else if(::read(fd,out.data(),out.size())==static_cast<ssize_t>(out.size()))result=field_ui::SettingsRead::Ok;
        }
        if(::close(fd)!=0)result=field_ui::SettingsRead::Error;
    }
    if(!card(&runtime))result=field_ui::SettingsRead::Error;
    spi_give(&runtime);yield_sd(&runtime);return result;
}
bool FieldRuntime::Work::Settings::write(unsigned slot,const field_ui::SettingsBytes& bytes){
    if(slot>1||!in_sd(&runtime)||!spi_take(&runtime,5))return false;
    const char* path=slot?"/sd/field/settings-b.bin":"/sd/field/settings-a.bin";
    bool ok=card(&runtime)&&mounted(&runtime);int fd=-1;
    if(ok)fd=::open(path,O_WRONLY|O_CREAT|O_NOFOLLOW,0600);
    ok=ok&&fd>=0;
    if(ok){
        struct stat st{};
        ok=::fstat(fd,&st)==0&&S_ISREG(st.st_mode)&&st.st_nlink<=1&&::ftruncate(fd,0)==0&&
            ::write(fd,bytes.data(),bytes.size())==static_cast<ssize_t>(bytes.size())&&::fsync(fd)==0;
    }
    if(fd>=0&&::close(fd)!=0)ok=false;
    spi_give(&runtime);yield_sd(&runtime);return ok;
}
bool FieldRuntime::prepare_settings(){
    const auto volume=logical_volume_.load();
    if(!volume)return false;
    if(work_->settings_restored&&work_->settings_volume==volume)return true;
    field_ui::PublicSettings value;bool durable=false;
    work_->settings_ready=work_->settings_store.load(value,durable);
    if(!work_->owner.restore_settings(value,work_->settings_ready&&durable))return false;
    work_->settings_volume=volume;work_->settings_restored=true;return true;
}
FieldRuntime::FieldRuntime(UltraBoard& board,SdSessionWorker& sd):board_(board),sd_(sd){}
bool FieldRuntime::guard_take(void* p,unsigned timeout){
    auto& r=*static_cast<FieldRuntime*>(p);return timeout==0&&r.owner_mutex_&&xSemaphoreTake(r.owner_mutex_,0)==pdTRUE;
}
void FieldRuntime::guard_give(void* p){xSemaphoreGive(static_cast<FieldRuntime*>(p)->owner_mutex_);}
bool FieldRuntime::in_sd(void* p){
    auto& r=*static_cast<FieldRuntime*>(p);
    return r.sd_scope_.load()&&r.sd_task_.load()==xTaskGetCurrentTaskHandle()&&!xPortInIsrContext();
}
bool FieldRuntime::enter_sd(){
    if(xPortInIsrContext()||xTaskGetCurrentTaskHandle()==application_task_)return false;
    sd_task_.store(xTaskGetCurrentTaskHandle());sd_scope_.store(true);return true;
}
void FieldRuntime::leave_sd(){sd_scope_.store(false);}
bool FieldRuntime::spi_take(void* p,std::uint32_t timeout){
    return in_sd(p)&&timeout&&timeout<=100&&instance.lockSPI(pdMS_TO_TICKS(timeout));
}
void FieldRuntime::spi_give(void*){instance.unlockSPI();}
bool FieldRuntime::card(void* p){
    auto& r=*static_cast<FieldRuntime*>(p);if(!in_sd(p)||!r.work_)return false;
    const bool present=instance.io.digitalRead(EXPANDS_SD_DET)==LOW;
    r.work_->identity.observe(present);
    if(!present){r.logical_volume_.store(0);r.verified_assets_.store(0);}
    r.presence_epoch_.store(r.work_->identity.epoch());return present;
}
bool FieldRuntime::mounted(void* p){return in_sd(p)&&SD.mountpoint()!=nullptr;}
std::uint64_t FieldRuntime::volume(void* p){return static_cast<FieldRuntime*>(p)->logical_volume_.load();}
void FieldRuntime::yield_sd(void*){vTaskDelay(1);}
std::uint64_t FieldRuntime::milliseconds(void*){return static_cast<std::uint64_t>(esp_timer_get_time())/1000;}
bool FieldRuntime::probe_volume(){
    if(!work_||!in_sd(this)||!spi_take(this,5))return false;
    std::array<std::uint8_t,512> first{},boot{};
    const bool available=card(this)&&mounted(this);
    bool ok=available&&SD.sectorSize()==512;
    std::uint32_t start=0;std::uint64_t sectors=0;
    if(ok)ok=SD.readRAW(first.data(),0);
    if(ok){
        const bool vbr=get(first.data()+11,2)==512&&
            (std::memcmp(first.data()+54,"FAT",3)==0||std::memcmp(first.data()+82,"FAT",3)==0);
        if(vbr)boot=first;
        else{
            bool found=false;
            for(unsigned i=0;i<4&&!found;++i){
                const auto* part=first.data()+446+i*16;const auto type=part[4];
                if(type==0x06||type==0x0b||type==0x0c||type==0x0e){start=get(part+8,4);found=start!=0;}
            }
            ok=found&&SD.readRAW(boot.data(),start);
        }
        sectors=SD.numSectors();
    }
    if(ok)ok=work_->identity.accept(first.data(),boot.data(),start,sectors,512);
    spi_give(this);yield_sd(this);
    if(ok){
        const auto next=work_->identity.value();
        if(logical_volume_.exchange(next)!=next){work_->lookup.reset();verified_assets_.store(0);}
    }else{
        logical_volume_.store(0);verified_assets_.store(0);
        work_->preparation_error=available?FieldRuntimeError::VolumeInvalid:FieldRuntimeError::Unavailable;
    }
    return ok;
}
FieldRuntime::Preparation FieldRuntime::prepare_storage(){
    if(xSemaphoreTake(owner_mutex_,0)!=pdTRUE)return Preparation::Pending;
    Unlock lock{owner_mutex_};work_->preparation_error=FieldRuntimeError::None;
    try{
        if(probe_volume()&&load_policy()){
            if(work_->initial_stage)return Preparation::Ready;
            wardrive::PrivacySnapshot snapshot(work_->policy);
            if(publish_policy(this,snapshot)){work_->initial_stage=true;return Preparation::Ready;}
        }
    }catch(...){work_->preparation_error=FieldRuntimeError::Allocation;}
    if(work_->preparation_error==FieldRuntimeError::None)return Preparation::Pending;
    last_error_.store(work_->preparation_error);return Preparation::Error;
}
bool FieldRuntime::begin(const wardrive::PrivacyPolicy& policy,FieldRuntimeHooks hooks){
    if(initialized_)return true;
    if(xPortInIsrContext()||!esp_ptr_internal(this)||!board_.ready())return false;
    application_task_=xTaskGetCurrentTaskHandle();hooks_=hooks;
    owner_mutex_=xSemaphoreCreateMutexStatic(&owner_mutex_storage_);
    network_mutex_=xSemaphoreCreateMutexStatic(&network_mutex_storage_);
    root_mutex_=xSemaphoreCreateMutexStatic(&root_mutex_storage_);
    policy_mutex_=xSemaphoreCreateMutexStatic(&policy_mutex_storage_);
    if(!owner_mutex_||!network_mutex_||!root_mutex_||!policy_mutex_)return false;
    void* raw=psram(nullptr,sizeof(Work));if(!raw)return false;
    try{work_=new(raw)Work(*this,policy);}catch(...){heap_caps_free(raw);return false;}
    policy_pending_.store(true);
    auto pin=work_->owner.snapshot(work_->snapshot);
    if(!pin){
        work_->~Work();heap_caps_free(work_);work_=nullptr;return false;
    }
    field_ui::Action action;action.kind=field_ui::Kind::Refresh;action.route=work_->snapshot.model.navigation.route();
    action.generation=work_->snapshot.model.navigation.generation();action.privacy_revision=work_->snapshot.policy->revision();
    pin={};initialized_.store(true);work_->application.post(action);return true;
}
FieldWorkPort FieldRuntime::sd_port(){
    FieldWorkPort port;port.context=this;
    port.submit=[](void* p,const FieldWorkRequest& request){
        auto& r=*static_cast<FieldRuntime*>(p);r.sd_request_=&request;
        SdWorkRequest native;native.id=request.id;native.context=&r;
        native.step=[](void* p,unsigned budget){
            auto& r=*static_cast<FieldRuntime*>(p);if(!r.enter_sd())return WorkStep::Error;
            field_ui::WorkResult result=field_ui::WorkResult::Error;
            try{
                const auto prepared=r.prepare_storage();
                if(prepared==Preparation::Pending)result=field_ui::WorkResult::Pending;
                else if(prepared==Preparation::Ready){
                    if(r.prepare_settings())result=r.sd_request_->step(r.sd_request_->context,budget);
                    else result=field_ui::WorkResult::Pending;
                    if(r.work_->preparation_error!=FieldRuntimeError::None){
                        r.last_error_.store(r.work_->preparation_error);result=field_ui::WorkResult::Error;
                    }
                    else if(result==field_ui::WorkResult::Error)r.last_error_.store(FieldRuntimeError::OwnerFailure);
                }
            }catch(...){}
            r.leave_sd();
            return result==field_ui::WorkResult::Done?WorkStep::Done:result==field_ui::WorkResult::Error?WorkStep::Error:WorkStep::Pending;
        };
        native.close=[](void* p,bool cancelled){
            auto& r=*static_cast<FieldRuntime*>(p);if(!r.enter_sd())return false;
            card(&r);const bool done=r.sd_request_->close(r.sd_request_->context,cancelled);r.leave_sd();return done;
        };
        r.field_id_.store(request.id);
        const bool submitted=r.sd_.submit_work(native);
        if(!submitted)r.field_id_.store(0);
        return submitted;
    };
    port.cancel=[](void* p,std::uint32_t id){static_cast<FieldRuntime*>(p)->sd_.cancel_work(id);};
    port.snapshot=[](void* p,FieldWorkAck& out){
        SdWorkSnapshot s;if(!static_cast<FieldRuntime*>(p)->sd_.work_snapshot(s))return false;
        auto& r=*static_cast<FieldRuntime*>(p);
        if(s.id==r.field_id_.load()&&s.closed)r.field_id_.store(0);
        out={s.id,s.worker_generation,s.media_generation,s.closed};return true;
    };
    return port;
}
bool FieldRuntime::retry(){
    if(!initialized_||held_.load()||xTaskGetCurrentTaskHandle()!=application_task_||
       !work_->application.closed()||!work_->application.resume())return false;
    field_ui::Action action;action.kind=field_ui::Kind::Refresh;
    action.route=work_->snapshot.model.navigation.route();
    action.generation=work_->snapshot.model.navigation.generation();
    action.privacy_revision=work_->owner.privacy_revision();
    last_error_.store(FieldRuntimeError::None);
    return work_->application.post(action);
}
bool FieldRuntime::post(const field_ui::Action& action){
    if(!initialized_||held_.load()||xTaskGetCurrentTaskHandle()!=application_task_)return false;
    if(action.kind==field_ui::Kind::Cancel||action.kind==field_ui::Kind::Home){cancel(false);return true;}
    return work_->application.post(action);
}
void FieldRuntime::cancel(bool retiring){
    if(!initialized_||xTaskGetCurrentTaskHandle()!=application_task_)return;
    network_cancel_.store(network_generation_.load());
    page_cache_revoke_.store(true);
    network_finalized_.store(false);
    if(retiring&&(record_pending_.load()||logger_draining())){retire_after_records_.store(true);return;}
    if(record_pending_.load()){cancel_after_record_.store(true);return;}
    work_->application.cancel(retiring);
}
bool FieldRuntime::hold(bool hold){
    if(!initialized_||xTaskGetCurrentTaskHandle()!=application_task_)return false;
    held_.store(hold);network_task_.hold_dormant(hold);
    if(hold){
        if(record_pending_.load()||logger_draining()){
            network_cancel_.store(network_generation_.load());return false;
        }
        cancel(true);
    }
    else if(!work_->application.resume())return false;
    return !hold||closed();
}
bool FieldRuntime::closed()const{
    return initialized_&&work_->application.closed()&&network_done_.load()&&network_reaped_.load()&&
        network_finalized_.load()&&!page_cache_revoke_.load()&&!record_pending_.load();
}
void FieldRuntime::poll(){
    if(!initialized_||xTaskGetCurrentTaskHandle()!=application_task_)return;
    root_poll();network_poll();
    if(cancel_after_record_.load()&&!record_pending_.load()){
        work_->application.cancel(false);cancel_after_record_.store(false);
    }
    if(retire_after_records_.load()&&!record_pending_.load()&&!logger_draining()){
        work_->application.cancel(true);retire_after_records_.store(false);
    }
    work_->application.poll();
    if(held_.load()&&!owner_control_.retire.load())hold(true);
}
field_ui::WorkerOwner::Pin FieldRuntime::snapshot(){
    if(!initialized_||policy_pending_.load())return {};
    auto pin=work_->application.snapshot();
    if(policy_pending_.load())return {};
    return pin;
}
const field_ui::OwnerSnapshot* FieldRuntime::cached()const{return initialized_?&work_->snapshot:nullptr;}
void FieldRuntime::context(field_ui::Context& context,bool pinned)const{
    if(!initialized_){context.privacy_ready=false;context.can_map=context.can_import=context.can_export=context.can_services=false;return;}
    work_->application.context(context,pinned);context.can_map=context.can_import=context.can_export=true;
    context.can_services=hooks_.authorize_service!=nullptr;context.can_private_backup=false;
    if(policy_pending_.load())context.privacy_ready=false;
}
FieldRuntimeView FieldRuntime::view()const{
    FieldRuntimeView out;out.initialized=initialized_;out.held=held_.load();out.logical_volume=logical_volume_.load();
    out.network_closed=network_done_.load()&&network_reaped_.load()&&network_finalized_.load()&&
        !page_cache_revoke_.load();out.network=network_task_.lifecycle();
    out.policy_pending=policy_pending_.load()||owner_control_.policy_pending.load();
    out.last_error=last_error_.load();out.last_record_result=last_record_result_.load();
    if(initialized_){out.field_closed=work_->application.closed();out.field_operation=work_->application.operation_id();out.privacy_revision=work_->owner.privacy_revision();}
    return out;
}
bool FieldRuntime::tile(void* p,field_map::Tile id,std::uint16_t* pixels,std::size_t count){
    auto& r=*static_cast<FieldRuntime*>(p);
    if(!in_sd(p)||!pixels||count!=65536||id.z>20||id.x>=(1u<<id.z)||id.y>=(1u<<id.z))return false;
    char path[96];const int n=std::snprintf(path,sizeof(path),"/sd/maps/%u/%lu/%lu.rgb565",
        static_cast<unsigned>(id.z),static_cast<unsigned long>(id.x),static_cast<unsigned long>(id.y));
    if(n<=0||n>=static_cast<int>(sizeof(path)))return false;
    auto* bytes=reinterpret_cast<std::uint8_t*>(pixels);
    for(std::size_t at=0;at<131072;at+=512){
        if(r.held_.load()||r.owner_control_.cancel.load()||!spi_take(p,5))return false;
        bool ok=card(p)&&mounted(p);int fd=-1;struct stat st{};
        if(ok){fd=::open(path,O_RDONLY|O_NOFOLLOW);ok=fd>=0;}
        if(ok)ok=::fstat(fd,&st)==0&&S_ISREG(st.st_mode)&&st.st_nlink<=1&&st.st_size==131072&&
            ::lseek(fd,at,SEEK_SET)==static_cast<off_t>(at)&&::read(fd,bytes+at,512)==512;
        if(fd>=0&&::close(fd)!=0)ok=false;
        spi_give(p);yield_sd(p);if(!ok)return false;
    }
    return true;
}
bool FieldRuntime::command(void* p,const field_ui::Action& action){
    auto& r=*static_cast<FieldRuntime*>(p);
    if(!in_sd(p)||!r.hooks_.command||xSemaphoreTake(r.root_mutex_,0)!=pdTRUE)return false;
    Unlock lock{r.root_mutex_};if(r.root_count_==8)return false;
    auto& event=r.work_->events[(r.root_head_+r.root_count_)%8];event={};event.command=action;++r.root_count_;return true;
}
bool FieldRuntime::settings(void* p,const field_ui::PublicSettings& settings){
    auto& r=*static_cast<FieldRuntime*>(p);
    if(!in_sd(p)||!field_ui::valid(settings)||!r.logical_volume_.load()||
       r.work_->settings_volume!=r.logical_volume_.load())return false;
    if(!r.work_->settings_ready){
        field_ui::PublicSettings ignored;bool durable=false;
        r.work_->settings_ready=r.work_->settings_store.load(ignored,durable);
    }
    if(!r.work_->settings_ready||!r.work_->settings_store.save(settings))return false;
    if(r.hooks_.settings&&xSemaphoreTake(r.root_mutex_,0)==pdTRUE){
        Unlock lock{r.root_mutex_};
        if(r.root_count_<8){
            auto& event=r.work_->events[(r.root_head_+r.root_count_)%8];event={};
            event.settings=true;event.value=settings;++r.root_count_;
        }
    }
    return true;
}
bool FieldRuntime::location(void* p,field_map::Geo& fix){
    auto& r=*static_cast<FieldRuntime*>(p);if(!in_sd(p)||xSemaphoreTake(r.root_mutex_,0)!=pdTRUE)return false;
    fix=r.work_->fix;xSemaphoreGive(r.root_mutex_);return field_map::valid(fix);
}
void FieldRuntime::root_poll(){
    if(hooks_.location){
        field_map::Geo fix;const bool valid=hooks_.location(hooks_.context,fix);
        if(xSemaphoreTake(root_mutex_,0)==pdTRUE){work_->fix=valid?fix:field_map::Geo{};xSemaphoreGive(root_mutex_);}
    }
    if(hooks_.identification_verified&&logical_volume_.load()&&hooks_.identification_verified(hooks_.context,logical_volume_.load()))
        verified_assets_.store(logical_volume_.load());
    if(xSemaphoreTake(root_mutex_,0)!=pdTRUE)return;
    if(held_.load()){
        for(auto& event:work_->events)event={};
        root_head_=root_count_=0;xSemaphoreGive(root_mutex_);return;
    }
    if(!root_count_){xSemaphoreGive(root_mutex_);return;}
    const auto event=work_->events[root_head_];xSemaphoreGive(root_mutex_);
    const bool accepted=event.settings?(hooks_.settings&&hooks_.settings(hooks_.context,event.value)):
        (hooks_.command&&hooks_.command(hooks_.context,event.command));
    if(accepted&&xSemaphoreTake(root_mutex_,0)==pdTRUE){work_->events[root_head_]={};root_head_=(root_head_+1)%8;--root_count_;xSemaphoreGive(root_mutex_);}
}
bool FieldRuntime::service_submit(void* p,const services::Query& query){
    auto& r=*static_cast<FieldRuntime*>(p);
    if(!in_sd(p)||r.held_.load()||!r.hooks_.authorize_service||xSemaphoreTake(r.network_mutex_,0)!=pdTRUE)return false;
    Unlock lock{r.network_mutex_};
    if(r.page_cache_revoke_.load()||!field_service_closed(r.network_pending_.load(),r.network_done_.load(),r.network_reaped_.load(),
                             r.network_finalized_.load()))return false;
    r.network_finalized_.store(false);
    r.work_->network_query=query;services::reset_result(r.work_->network_result);r.work_->network_result.generation=query.generation;
    r.work_->network_result.operation=query.operation;r.work_->network_result.provider=services::provider(query.operation);
    r.work_->network_result.status=services::Status::Pending;++r.work_->result_serial;
    r.network_generation_.store(query.generation);r.network_cancel_.store(0);r.network_done_.store(false);
    r.network_pending_.store(true);return true;
}
bool FieldRuntime::service_poll(void* p,services::Result& result,bool& changed,bool& closed){
    auto& r=*static_cast<FieldRuntime*>(p);if(!in_sd(p)||xSemaphoreTake(r.network_mutex_,0)!=pdTRUE)return false;
    Unlock lock{r.network_mutex_};changed=r.work_->delivered_serial!=r.work_->result_serial;
    closed=!r.page_cache_revoke_.load()&&field_service_closed(r.network_pending_.load(),r.network_done_.load(),r.network_reaped_.load(),
                                r.network_finalized_.load());
    if(changed&&r.work_->network_result.status==services::Status::Success){
        const auto delivery=field_page_delivery(closed,
            r.network_cancel_.load()==r.network_generation_.load()||r.page_cache_revoke_.load()||r.held_.load(),
            r.network_generation_.load(),r.work_->network_lease,r.work_->request_access);
        if(delivery==FieldPageDelivery::Wait){changed=false;return true;}
        if(delivery==FieldPageDelivery::Revoked){
            services::reset_result(r.work_->network_result);
            r.work_->network_result.generation=r.network_generation_.load();
            r.work_->network_result.operation=r.work_->network_query.operation;
            r.work_->network_result.provider=services::provider(r.work_->network_query.operation);
            r.work_->network_result.status=services::Status::Cancelled;
            r.page_cache_revoke_.store(true);
            r.network_finalized_.store(false);
        }
    }
    if(changed){result=r.work_->network_result;r.work_->delivered_serial=r.work_->result_serial;}
    return true;
}
void FieldRuntime::service_cancel(void* p,std::uint64_t generation){
    auto& r=*static_cast<FieldRuntime*>(p);
    if(generation==r.network_generation_.load()&&!r.network_done_.load()){
        r.network_cancel_.store(generation);r.page_cache_revoke_.store(true);
        r.network_finalized_.store(false);
    }
}
FieldIoLease FieldRuntime::network_lease(){
    if(xSemaphoreTake(network_mutex_,portMAX_DELAY)!=pdTRUE)return {};
    const auto current=work_->network_lease;xSemaphoreGive(network_mutex_);return current;
}
void FieldRuntime::network_poll(){
    network_task_.poll_reap();
    if(network_done_.load()&&!network_task_.exists())network_reaped_.store(true);
    if(network_generation_.load()){
        const auto current=hooks_.service_lease?hooks_.service_lease(hooks_.context,network_generation_.load()):FieldIoLease{};
        if(xSemaphoreTake(network_mutex_,0)==pdTRUE){
            work_->network_lease=current.generation==network_generation_.load()?current:FieldIoLease{};
            xSemaphoreGive(network_mutex_);
        }
    }
    if(network_release_pending_&&network_done_.load()&&network_reaped_.load()){
        if(hooks_.service_released)hooks_.service_released(hooks_.context,network_generation_.load());
        network_release_pending_=false;
    }
    if(network_task_.exists())return;
    if(page_cache_revoke_.load()&&network_reaped_.load()&&xSemaphoreTake(network_mutex_,0)==pdTRUE){
        if(page_cache_revoke_.exchange(false)){
            network_cancel_.store(network_generation_.load());work_->service_pages.invalidate();
        }
        xSemaphoreGive(network_mutex_);
    }
    if(xSemaphoreTake(network_mutex_,0)==pdTRUE){
        if(!network_pending_.load()&&network_done_.load()&&network_reaped_.load()&&!network_release_pending_&&
           !page_cache_revoke_.load())network_finalized_.store(true);
        xSemaphoreGive(network_mutex_);
    }
    if(!network_pending_.load()||xSemaphoreTake(network_mutex_,0)!=pdTRUE)return;
    Unlock lock{network_mutex_};network_release_pending_=true;
    auto finish=[&](services::Status status){
        work_->service_pages.invalidate();
        work_->network_result.status=status;++work_->result_serial;
        provisioning::secure_zero(&work_->network_config,sizeof(work_->network_config));
        provisioning::secure_zero(&work_->network_credentials,sizeof(work_->network_credentials));
        network_pending_.store(false);network_done_.store(true);network_reaped_.store(true);
    };
    if(held_.load()||network_cancel_.load()==network_generation_.load()){finish(services::Status::Cancelled);return;}
    if(work_->network_query.operation==services::Operation::wardrift_statistics){finish(services::Status::Unsupported);return;}
    provisioning::secure_zero(&work_->network_config,sizeof(work_->network_config));
    provisioning::secure_zero(&work_->network_credentials,sizeof(work_->network_credentials));
    FieldIoLease grant;
    const auto authorized=hooks_.authorize_service?hooks_.authorize_service(hooks_.context,work_->network_query,
        work_->network_config,work_->network_credentials,grant):FieldGrant::Denied;
    if(authorized!=FieldGrant::Ready){
        provisioning::secure_zero(&work_->network_config,sizeof(work_->network_config));
        provisioning::secure_zero(&work_->network_credentials,sizeof(work_->network_credentials));
        if(authorized==FieldGrant::Denied)finish(services::Status::Denied);
        return;
    }
    if(grant.generation!=network_generation_.load()||lease_bits(grant)!=7||
       !grant.page_access.credential_epoch||!grant.page_access.privacy_revision){
        finish(services::Status::Denied);return;
    }
    work_->network_lease=grant;work_->request_access=grant.page_access;
    network_reaped_.store(false);network_pending_.store(false);
    if(!network_task_.start(network_entry,"field-network",24576,this,1))finish(services::Status::NetworkError);
}
void FieldRuntime::network_entry(void* p){
    auto& r=*static_cast<FieldRuntime*>(p);const auto worker_generation=r.network_task_.lifecycle().generation;
    try{
        r.network_io_.emplace();
        {
            FieldServicesIo runner(r.work_->network_config,r.work_->network_workspace,*r.network_io_,milliseconds,&r,
                                   &r.work_->service_pages);
            const auto generation=r.network_generation_.load();
            const auto initial=r.network_lease();
            const bool started=runner.begin(r.work_->network_query,r.work_->network_credentials,initial);
            (void)started; // Rejected begin() also owns a terminal metadata result.
            do{
                if(r.page_cache_revoke_.exchange(false))r.network_cancel_.store(generation);
                if(r.network_cancel_.load()==generation||r.held_.load())runner.cancel(generation);
                runner.poll(r.network_lease());
                if(xSemaphoreTake(r.network_mutex_,portMAX_DELAY)==pdTRUE){
                    if(r.page_cache_revoke_.exchange(false)){
                        r.network_cancel_.store(generation);runner.cancel(generation);
                        r.work_->service_pages.invalidate();
                    }
                    const auto& current=r.work_->network_lease;
                    const bool valid=current.generation==generation&&lease_bits(current)==7&&
                        current.page_access.credential_epoch==initial.page_access.credential_epoch&&
                        current.page_access.privacy_revision==initial.page_access.privacy_revision&&
                        r.network_cancel_.load()!=generation&&!r.held_.load()&&!r.page_cache_revoke_.load();
                    r.work_->network_result=runner.result();
                    if(r.work_->network_result.status==services::Status::Success&&!valid){
                        services::reset_result(r.work_->network_result);
                        r.work_->network_result.generation=generation;
                        r.work_->network_result.operation=r.work_->network_query.operation;
                        r.work_->network_result.provider=services::provider(r.work_->network_query.operation);
                        r.work_->network_result.status=services::Status::Cancelled;
                        r.work_->service_pages.invalidate();
                    }
                    ++r.work_->result_serial;xSemaphoreGive(r.network_mutex_);
                }
                r.network_task_.ready(true);
                if(runner.quiescent())break;
                vTaskDelay(pdMS_TO_TICKS(5));
            }while(true);
        }
        r.network_io_.reset();
    }catch(...){
        // Never park a live backend/DNS callback. The firmware-lifetime backend
        // remains valid while stop_sta retries to acknowledge DNS quiescence.
        if(r.network_io_){while(!r.network_io_->stop_sta())vTaskDelay(pdMS_TO_TICKS(10));r.network_io_.reset();}
        if(xSemaphoreTake(r.network_mutex_,portMAX_DELAY)==pdTRUE){
            r.work_->service_pages.invalidate();
            r.work_->network_result.status=services::Status::NetworkError;++r.work_->result_serial;xSemaphoreGive(r.network_mutex_);
        }
    }
    provisioning::secure_zero(&r.work_->network_config,sizeof(r.work_->network_config));
    provisioning::secure_zero(&r.work_->network_credentials,sizeof(r.work_->network_credentials));
    provisioning::secure_zero(&r.work_->network_workspace,sizeof(r.work_->network_workspace));
    r.network_done_.store(true);r.network_task_.request_retire();r.network_task_.park(worker_generation);
}
std::optional<wardrive::PrivacySnapshot> FieldRuntime::pending_privacy(){
    if(!initialized_||xTaskGetCurrentTaskHandle()!=application_task_||xSemaphoreTake(policy_mutex_,0)!=pdTRUE)return {};
    Unlock lock{policy_mutex_};try{if(work_->staged)return std::optional<wardrive::PrivacySnapshot>(*work_->staged);}catch(...){}return {};
}
bool FieldRuntime::acknowledge_privacy(std::uint64_t revision,bool applied){
    if(!initialized_||xTaskGetCurrentTaskHandle()!=application_task_||xSemaphoreTake(policy_mutex_,0)!=pdTRUE)return false;
    Unlock lock{policy_mutex_};if(!work_->staged||work_->staged->revision()!=revision||!applied)return false;
    policy_ack_.store(revision);return true;
}
bool FieldRuntime::publish_policy(void* p,const wardrive::PrivacySnapshot& snapshot){
    auto& r=*static_cast<FieldRuntime*>(p);if(!in_sd(p))return false;
    if(r.work_->persisted_revision==snapshot.revision()&&r.policy_ack_.load()==snapshot.revision()){
        r.policy_pending_.store(false);return true;
    }
    r.policy_pending_.store(true);
    r.page_cache_revoke_.store(true);
    r.network_finalized_.store(false);
    if(r.work_->persisted_revision!=snapshot.revision()){
        if(!r.save_policy(snapshot.policy()))return false;
        r.work_->persisted_revision=snapshot.revision();
    }
    if(xSemaphoreTake(r.policy_mutex_,0)!=pdTRUE)return false;
    Unlock lock{r.policy_mutex_};
    if(!r.work_->staged||r.work_->staged->revision()!=snapshot.revision()){
        r.work_->staged.reset();r.work_->staged.emplace(snapshot);r.policy_ack_.store(0);
    }
    if(r.policy_ack_.load()!=snapshot.revision())return false;
    r.work_->staged.reset();r.policy_pending_.store(false);return true;
}
bool FieldRuntime::load_policy(){
    const auto identity=logical_volume_.load();
    if(work_->policy_volume==identity)return true;
    if(!work_->io.initialize()){
        if(work_->io.error()!=StorageIoError::lease_timeout)work_->preparation_error=FieldRuntimeError::PolicyIo;
        return false;
    }
    std::uint64_t best=0;bool any_exists=false;
    for(const char* path:{"/sd/field/policy-a.bin","/sd/field/policy-b.bin"}){
        std::size_t total=0;bool exists=false,good=true;
        for(;;){
            if(!spi_take(this,5))return false;
            int fd=::open(path,O_RDONLY|O_NOFOLLOW);struct stat st{};ssize_t got=-1;
            if(fd<0){good=errno==ENOENT;spi_give(this);yield_sd(this);break;}
            exists=true;any_exists=true;
            if(::fstat(fd,&st)==0&&S_ISREG(st.st_mode)&&st.st_size>=24&&st.st_size<=18000&&
               ::lseek(fd,total,SEEK_SET)==static_cast<off_t>(total))
                got=::read(fd,work_->policy_bytes.data()+total,std::min<std::size_t>(512,18000-total));
            if(::close(fd)!=0)got=-1;
            spi_give(this);yield_sd(this);
            if(got<0){good=false;break;}total+=got;
            if(total==static_cast<std::size_t>(st.st_size))break;
            if(!got||total>=18000){good=false;break;}
        }
        if(!good){work_->preparation_error=FieldRuntimeError::PolicyIo;return false;}
        if(exists){
            wardrive::PrivacyPolicy candidate(memory());std::uint64_t sequence=0;
            if(!field_policy_decode(work_->policy_bytes.data(),total,candidate,sequence,memory()))continue;
            if(sequence>best){
                if(!work_->policy.replace(candidate)){work_->preparation_error=FieldRuntimeError::PolicyCorrupt;return false;}
                best=sequence;
            }
        }
    }
    if(any_exists&&!best){work_->preparation_error=FieldRuntimeError::PolicyCorrupt;return false;}
    work_->policy_sequence=best;work_->persisted_revision=best?work_->policy.revision():0;
    policy_ack_.store(0);
    work_->policy_volume=identity;work_->initial_stage=false;return true;
}
bool FieldRuntime::save_policy(const wardrive::PrivacyPolicy& policy){
    if(!in_sd(this)||work_->policy_sequence==UINT64_MAX){work_->preparation_error=FieldRuntimeError::PolicyIo;return false;}
    if(!clear_policy_temporary())return false;
    const auto sequence=work_->policy_sequence+1;std::size_t bytes=0;
    if(!field_policy_encode(policy,sequence,work_->policy_bytes.data(),work_->policy_bytes.size(),bytes)){
        work_->preparation_error=FieldRuntimeError::PolicyCorrupt;return false;
    }
    auto* temporary=work_->policy_temporary.data();
    std::snprintf(temporary,work_->policy_temporary.size(),"/sd/field/policy-%08lx.part",static_cast<unsigned long>(esp_random()));
    bool owned=false;
    for(std::size_t at=0;at<bytes;){
        if(!spi_take(this,5))return false;
        const int flags=O_WRONLY|O_NOFOLLOW|(at?0:O_CREAT|O_EXCL);
        const int fd=::open(temporary,flags,0600);bool ok=fd>=0;
        const bool collision=!at&&fd<0&&errno==EEXIST;
        if(ok){
            owned=true;work_->policy_temporary_owned=true;work_->policy_temporary_volume=logical_volume_.load();
            const auto n=std::min<std::size_t>(512,bytes-at);
            ok=::lseek(fd,at,SEEK_SET)==static_cast<off_t>(at)&&::write(fd,work_->policy_bytes.data()+at,n)==static_cast<ssize_t>(n);
            if(ok)at+=n;
            if(at==bytes&&::fsync(fd)!=0)ok=false;
            if(::close(fd)!=0)ok=false;
        }
        spi_give(this);yield_sd(this);
        if(!ok){if(!collision)work_->preparation_error=FieldRuntimeError::PolicyIo;return false;}
    }
    if(!owned||!spi_take(this,5))return false;
    const char* destination=(sequence&1)?"/sd/field/policy-a.bin":"/sd/field/policy-b.bin";
    bool ok=card(this)&&mounted(this);
    if(ok&&::unlink(destination)!=0&&errno!=ENOENT)ok=false;
    if(ok)ok=::rename(temporary,destination)==0;
    spi_give(this);yield_sd(this);
    if(ok){work_->policy_sequence=sequence;work_->policy_temporary_owned=false;work_->policy_temporary.fill(0);}
    else work_->preparation_error=FieldRuntimeError::PolicyIo;
    return ok;
}
bool FieldRuntime::clear_policy_temporary(){
    if(!in_sd(this))return false;
    if(!work_->policy_temporary_owned)return true;
    // Replacement invalidates ownership; never unlink a name on another volume.
    if(work_->policy_temporary_volume!=logical_volume_.load()){
        work_->policy_temporary_owned=false;work_->policy_temporary.fill(0);return true;
    }
    if(!spi_take(this,5))return false;
    bool ok=false;
    if(!card(this))ok=true;
    else if(mounted(this)){
        ok=::unlink(work_->policy_temporary.data())==0||errno==ENOENT;
        if(!ok)work_->preparation_error=FieldRuntimeError::PolicyIo;
    }
    spi_give(this);yield_sd(this);
    if(ok){work_->policy_temporary_owned=false;work_->policy_temporary.fill(0);}
    return ok;
}
const wardrive::classify::Lookup* FieldRuntime::identify(void* p,const wardrive::Observation& observation){
    auto& r=*static_cast<FieldRuntime*>(p);if(!in_sd(p)||r.held_.load())return nullptr;
    const auto identity=r.logical_volume_.load();
    if(r.verified_assets_.load()!=identity){
        constexpr const char* names[]{"oui.fdb","company.fdb","service.fdb"};
        constexpr std::uint64_t sizes[]{7701328,767440,124816};
        constexpr const char* hashes[]{"af96c85a89d75596b12617fc171231c8290e855c043b4338f618cc407b43e0b3",
            "274b996243b51170c83c728684e00c5fca7a256b874b56b60375c24bce3e030e",
            "112ab3201596bb8b886259ce54742d4a6d3227472420eb21a4f446fd7411e7a8"};
        for(unsigned file=0;file<3;++file){
            mbedtls_sha256_context digest;mbedtls_sha256_init(&digest);mbedtls_sha256_starts(&digest,0);
            bool good=true;std::array<std::uint8_t,512> bytes{};
            for(std::uint64_t at=0;at<sizes[file];){
                if(r.held_.load()||r.owner_control_.cancel.load()||!spi_take(p,5)){good=false;break;}
                char path[96];std::snprintf(path,sizeof(path),"/sd/identification/%s",names[file]);
                int fd=::open(path,O_RDONLY|O_NOFOLLOW);struct stat st{};const auto n=std::min<std::uint64_t>(512,sizes[file]-at);
                good=fd>=0&&card(p)&&::fstat(fd,&st)==0&&S_ISREG(st.st_mode)&&static_cast<std::uint64_t>(st.st_size)==sizes[file]&&
                    ::lseek(fd,at,SEEK_SET)==static_cast<off_t>(at)&&::read(fd,bytes.data(),n)==static_cast<ssize_t>(n);
                if(fd>=0&&::close(fd)!=0)good=false;
                spi_give(p);yield_sd(p);
                if(!good)break;
                if(mbedtls_sha256_update(&digest,bytes.data(),n)!=0){good=false;break;}at+=n;
            }
            std::array<std::uint8_t,32> sum{};char hex[65]{};
            if(good)good=mbedtls_sha256_finish(&digest,sum.data())==0;
            mbedtls_sha256_free(&digest);
            for(unsigned i=0;i<32;++i)std::snprintf(hex+i*2,3,"%02x",sum[i]);
            if(!good||std::strcmp(hex,hashes[file]))return nullptr;
        }
        r.verified_assets_.store(identity);
    }
    if(!r.work_->index.open())return nullptr;
    const bool primed=r.work_->lookup.prime_observation(observation);
    const bool closed=r.work_->index.close();
    return primed&&closed?&r.work_->callbacks:nullptr;
}
WorkStep FieldRuntime::record(std::uint64_t run,const wardrive::Observation& observation){
    if(!initialized_||!enter_sd())return WorkStep::Error;
    if(cancel_after_record_.load()&&!record_pending_.load()){leave_sd();return WorkStep::Pending;}
    WorkStep result=WorkStep::Pending;
    try{
        if(!record_pending_.load()){
            work_->record_drain.reset();work_->record_restart_close=false;
            work_->pending_run=run;record_pending_.store(true);
            work_->pending_record=observation;
        }
        if(work_->pending_record){
            const auto& saved=*work_->pending_record;
            if(run!=work_->pending_run||saved.key!=observation.key||saved.type!=observation.type||saved.observed_ms!=observation.observed_ms)
                fail_record(FieldRuntimeError::RecordMismatch);
        }
        result=advance_record();
    }catch(...){fail_record(FieldRuntimeError::Allocation);result=finish_record();}
    leave_sd();return result;
}
void FieldRuntime::fail_record(FieldRuntimeError error){
    work_->record_drain.fail();last_error_.store(error);
}
WorkStep FieldRuntime::advance_record(){
    if(work_->record_drain.finishing())return finish_record();
    if(work_->record_restart_close){
        if(work_->owner.close(true))work_->record_restart_close=false;
        return WorkStep::Pending;
    }
    const auto prepared=prepare_storage();
    if(prepared==Preparation::Pending)return WorkStep::Pending;
    if(prepared==Preparation::Error){fail_record(work_->preparation_error);return finish_record();}
    const auto step=work_->owner.step(8);
    if(step==field_ui::WorkResult::Error||work_->preparation_error!=FieldRuntimeError::None){
        if(work_->preparation_error==FieldRuntimeError::None&&work_->io.error()==StorageIoError::lease_timeout){
            // No canonical append has run: safely close/recover and retry.
            work_->record_restart_close=true;return WorkStep::Pending;
        }
        fail_record(work_->preparation_error!=FieldRuntimeError::None?
            work_->preparation_error:FieldRuntimeError::OwnerFailure);
    }else if(work_->pending_record){
        const auto appended=work_->owner.record(work_->pending_run,*work_->pending_record);
        last_record_result_.store(appended);work_->record_drain.observe(appended);
        if(appended==storage::PersistentResult::needs_recovery)work_->record_restart_close=true;
        if(work_->record_drain.failed()){
            // An append I/O error may follow a partial durable write. Never
            // repeat it, even when its final failed operation was a lease.
            last_error_.store(FieldRuntimeError::CanonicalStorage);
        }
    }else fail_record(FieldRuntimeError::Allocation);
    return finish_record();
}
WorkStep FieldRuntime::finish_record(){
    if(!work_->record_drain.finishing())return WorkStep::Pending;
    const bool failed=work_->record_drain.failed();
    if(failed){
        const auto field=field_id_.load();if(field)sd_.cancel_work(field);
        work_->owner.request_cancel(false);
    }
    if(field_work_active())return WorkStep::Pending;
    const bool closed=work_->owner.close(failed);
    const auto completion=work_->record_drain.completion(closed);
    if(completion==FieldRecordCompletion::Pending)return WorkStep::Pending;
    work_->pending_record.reset();work_->record_drain.reset();work_->record_restart_close=false;
    record_pending_.store(false);
    return completion==FieldRecordCompletion::Error?WorkStep::Error:WorkStep::Done;
}
bool FieldRuntime::field_work_active()const{
    const auto id=field_id_.load();SdWorkSnapshot snapshot;
    return id&&sd_.work_snapshot(snapshot)&&snapshot.id==id&&!snapshot.closed;
}
bool FieldRuntime::logger_draining()const{
    SdWorkerSnapshot state;
    return sd_.snapshot(state)&&(state.queued||state.command_pending||state.canonical_pending||
        state.session.state==sessions::State::opening||state.session.state==sessions::State::recording||
        state.session.state==sessions::State::draining);
}
bool FieldRuntime::record_close(){
    if(!initialized_)return true;
    if(!enter_sd())return false;
    if(record_pending_.load()){
        WorkStep result=WorkStep::Pending;
        try{result=advance_record();}
        catch(...){fail_record(FieldRuntimeError::Allocation);result=finish_record();}
        leave_sd();return result!=WorkStep::Pending;
    }
    const bool done=field_work_active()||work_->owner.close(held_.load());
    leave_sd();return done;
}
}
#endif
