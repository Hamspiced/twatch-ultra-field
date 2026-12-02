// SPDX-License-Identifier: GPL-3.0-only
#include "framework/navigation.hpp"
#include "wardrive_app/dispatch.hpp"
#include "field_ui/routes.hpp"
#include <cstdlib>
#include <iostream>
#include <vector>
#define CHECK(x)do{if(!(x)){std::cerr<<__LINE__<<": "#x"\n";std::exit(1);}}while(false)
using namespace ui_framework;
struct Source final:wardrive::ScanSource{
    bool active=false;
    wardrive::SourceInfo info()const override{return {0,wardrive::SourceKind::Replay,"FIXTURE",true};}
    bool start()override{active=true;return true;}
    void stop()override{active=false;}
    std::optional<wardrive::Observation> poll(std::uint64_t)override{return {};}
};
struct Spectrum final:watch::SpectrumPort{
    watch::SpectrumMode mode=watch::SpectrumMode::Off;
    bool start(watch::SpectrumMode value)override{mode=value;return true;}
    void stop()override{mode=watch::SpectrumMode::Off;}
    void tick(std::uint64_t)override{}
};
struct Owner {
    Source source;wardrive::WardriveApp app;Spectrum spectrum;watch::Runtime runtime;
    unsigned selected=99,accepted=0;bool reject=false;
    Owner():runtime(app,&spectrum){CHECK(app.add_source(source));}
    static bool command(void* context,watch::CommandType command){
        auto& self=*static_cast<Owner*>(context);if(self.reject)return false;
        ++self.accepted;return self.runtime.post({command});
    }
    static bool select(void* context,unsigned id){auto& self=*static_cast<Owner*>(context);self.selected=id;return !self.reject;}
    static bool esp(void* context,spectrum_view::Action action){
        CHECK(action==spectrum_view::Action::StartEsp);return command(context,watch::CommandType::StartEspSdr);
    }
};
int main(){
    using R=field_ui::Route;
    Navigator<R,3> navigation(R::Dashboard);
    CHECK(navigation.open(R::Gnss)&&navigation.depth()==1);
    const auto scope=navigation.generation();CHECK(!navigation.adopt(R::Detail,scope-1));
    CHECK(navigation.adopt(R::Satellites,scope)&&navigation.generation()==scope);
    CHECK(navigation.open(R::Sources)&&navigation.open(R::Themes)&&navigation.depth()==3);
    CHECK(navigation.back()&&navigation.route()==R::Sources);
    CHECK(navigation.home()&&navigation.route()==R::Dashboard&&!navigation.back());
    Navigator<R> exhausted(R::Dashboard,UINT64_MAX);
    CHECK(!exhausted.open(R::Gnss)&&!exhausted.home()&&exhausted.route()==R::Dashboard);
    std::vector<LifecycleEvent> events;
    Lifecycle life({&events,[](void* context,ApplicationId,LifecycleEvent event){
        static_cast<std::vector<LifecycleEvent>*>(context)->push_back(event);
    }});
    life.transition(ApplicationId::Wardrive);life.transition(ApplicationId::Wardrive);
    life.suspend();life.suspend();life.resume();life.transition(ApplicationId::Spectrum);
    CHECK(events==std::vector<LifecycleEvent>({LifecycleEvent::Enter,LifecycleEvent::Suspend,
        LifecycleEvent::Resume,LifecycleEvent::Leave,LifecycleEvent::Enter}));
    Owner owner;wardrive_ui::Ports ports{&owner,Owner::command,Owner::select,Owner::esp};
    Conditions state;using I=wardrive_ui::Intent;
    auto submit=[&](I intent){return wardrive_ui::dispatch(ports,intent,state);};
    CHECK(owner.runtime.post({watch::CommandType::OpenWardrive}));owner.runtime.tick(1);
    state.battery_critical=true;CHECK(submit(I::Start).reason==Reason::BatteryCritical&&!owner.accepted);
    state.battery_critical=false;state.watch_alert=true;CHECK(submit(I::Start).reason==Reason::WatchAlert);
    state.watch_alert=false;CHECK(submit(I::Start).reason==Reason::PrivacyPending);
    state.privacy_ready=true;CHECK(submit(I::Start).reason==Reason::StorageUnavailable);
    state.storage_ready=true;CHECK(submit(I::Start));owner.runtime.tick(2);CHECK(owner.source.active);
    state.battery_critical=true;CHECK(submit(I::Stop));owner.runtime.tick(3);CHECK(!owner.source.active);
    CHECK(submit(I::BackgroundOff));owner.runtime.tick(4);CHECK(!owner.app.dashboard().background_enabled);
    CHECK(wardrive_ui::dispatch(ports,I::SelectSource,Conditions{},7,true));CHECK(owner.selected==7);
    state.battery_critical=false;state.radio_held=true;CHECK(submit(I::StartEsp).reason==Reason::RadioHeld);
    state.radio_held=false;
    CHECK(wardrive_ui::dispatch(ports,I::StartEsp,state,0,true,false).reason==Reason::BuildUnavailable);
    CHECK(owner.runtime.post({watch::CommandType::OpenSpectrum}));owner.runtime.tick(5);
    CHECK(submit(I::StartEsp));owner.runtime.tick(6);CHECK(owner.spectrum.mode==watch::SpectrumMode::EspSdr);
    CHECK(submit(I::StopSpectrum));owner.runtime.tick(7);CHECK(owner.spectrum.mode==watch::SpectrumMode::Off);
    owner.reject=true;CHECK(submit(I::Start).reason==Reason::Rejected);
    std::cout<<"Typed bounded navigation/lifecycle and production capability dispatch through real Runtime passed\n";
}
