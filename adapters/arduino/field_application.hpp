// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include "field_ui/worker_owner.hpp"

namespace field_ui {struct Context;}
namespace field::arduino {
class SdSessionWorker;
struct FieldWorkRequest {
    std::uint32_t id=0;
    void* context=nullptr;
    field_ui::WorkResult(*step)(void*,unsigned)=nullptr;
    bool(*close)(void*,bool)=nullptr;
};
struct FieldWorkAck {std::uint32_t id=0,worker_generation=0,media_generation=0;bool closed=true;};
struct FieldWorkPort {
    void* context=nullptr;
    // Request remains alive/immutable until its matching closed ACK.
    bool(*submit)(void*,const FieldWorkRequest&)=nullptr;
    void(*cancel)(void*,std::uint32_t)=nullptr;
    bool(*snapshot)(void*,FieldWorkAck&)=nullptr;
};
// Firmware-lifetime bridge. Does not allocate/create a worker, mount SD, acquire
// SPI, touch credentials, or infer that a closed work item means a reaped task.
// Existing ResourceManager must separately require SdSessionWorker reaping.
class FieldApplication {
public:
    FieldApplication(field_ui::WorkerOwner&,field_ui::OwnerSnapshot&,FieldWorkPort);
    bool post(const field_ui::Action&);
    void poll(); // application task; only bounded metadata operations
    void cancel(bool retiring=false);
    bool resume(); // after work close ACK and actual mode/resource release
    bool closed()const;
    std::uint32_t operation_id()const{return active_;}
    field_ui::WorkerOwner::Pin snapshot();
    const field_ui::OwnerSnapshot& cached()const{return cache_;}
    // Call while the returned snapshot Pin is alive for map pixels. On a
    // try-lock miss this supplies cached C++ model but defers map mutation.
    void context(field_ui::Context&,bool pinned)const;
    bool clear_snapshot(){return owner_.clear_snapshot(cache_);}
#if defined(ARDUINO_ARCH_ESP32)
    static FieldWorkPort sd_port(SdSessionWorker&);
#endif
private:
    static field_ui::WorkResult step(void*,unsigned);
    static bool close(void*,bool);
    field_ui::WorkerOwner& owner_;
    field_ui::OwnerSnapshot& cache_;
    FieldWorkPort port_;
    FieldWorkRequest request_;
    std::uint32_t active_=0,sequence_=0;
    bool acknowledged_=true,retiring_=false;
};
}
