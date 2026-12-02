// SPDX-License-Identifier: GPL-3.0-only
#include "support/field_owner_fixture.hpp"
#include "wardrive_app/application.hpp"
#include "field_ui/font.hpp"
#include <memory>
using namespace field_owner_test;
namespace {
struct Settings {
    unsigned saves=0;
    static bool publish(void*,const wardrive::PrivacySnapshot&){return true;}
    static bool persist(void* p,const PublicSettings&){++static_cast<Settings*>(p)->saves;return false;}
};
lv_obj_t* label(lv_obj_t* root,std::string_view prefix){
    if(lv_obj_check_type(root,&lv_label_class)&&std::string_view(lv_label_get_text(root)).substr(0,prefix.size())==prefix)return root;
    for(unsigned i=0;i<lv_obj_get_child_count(root);++i)
        if(auto* found=label(lv_obj_get_child(root,i),prefix))return found;
    return nullptr;
}
void click(wardrive_ui::Application& app,const char* text){
    auto* caption=label(app.root(),text);CHECK(caption);
    auto* button=lv_obj_get_parent(caption);CHECK(!lv_obj_has_state(button,LV_STATE_DISABLED));
    lv_obj_scroll_to_view(button,LV_ANIM_OFF);lv_obj_update_layout(app.root());
    lv_obj_send_event(button,LV_EVENT_CLICKED,nullptr);
}
}
int main(){
    lv_init();auto* display=lv_display_create(410,502);
    {
        Guard guard;guard.worker=true;Files files(guard);wardrive::PrivacyPolicy privacy;
        PersistentStore store(files,{512,{},{}});
        CHECK(store.begin_recovery()==PersistentResult::pending);
        while(store.recovery_tick(64)==PersistentResult::pending){}
        wardrive::Observation observation;observation.key="00:11:22:33:44:55";
        observation.name="Fixture";observation.rssi=-52;observation.observed_ms=1000;
        CHECK(store.append(1,observation,privacy)==PersistentResult::ok);
        observation.observed_ms=2000;CHECK(store.append(2,observation,privacy)==PersistentResult::ok);
        FileActions file_actions(files,store);
        std::vector<std::uint16_t> cache(2*65536),pixels(410*330);
        field_map::TileJob<2> tiles(cache.data(),cache.size(),{tile,nullptr},pixels.data(),pixels.size());
        field_map::Scene scene(tiles,"FIXTURE");
        std::array<Action,8> slots;OwnerControl control;Settings settings;
        OwnerHooks hooks;hooks.context=&settings;hooks.publish_privacy=Settings::publish;hooks.persist_settings=Settings::persist;
        WorkerOwner owner(store,privacy,file_actions,files,scene,slots.data(),control,guard.hooks(),{},{},hooks);
        OwnerSnapshot snapshot;guard.worker=false;
        std::vector<Action> queue;
        bool accept=true;
        wardrive_ui::State state;
        struct Queue {std::vector<Action>& queue;bool& accept;} root_queue{queue,accept};
        wardrive_ui::Actions actions;
        actions.worker={[](void* p,const Action& action){
            auto& q=*static_cast<Queue*>(p);if(!q.accept)return false;
            q.queue.push_back(action);return true;
        },&root_queue};
        auto app=std::make_unique<wardrive_ui::Application>(lv_screen_active(),state,actions);
        wardrive::ObservationStore live(32);CHECK(live.ingest(observation,2000,privacy)==wardrive::IngestResult::Inserted);
        Context context;context.owner_ready=context.retention_ready=context.can_import=true;
        context.live_contacts=&live;context.live_privacy=&privacy;context.media_generation=files.media;
        auto render=[&]{
            const auto io=files.io;
            auto pin=owner.snapshot(snapshot);CHECK(pin&&snapshot.valid);
            ++context.revision;context.owner_closed=control.closed.load();
            app->update(&snapshot.model,&snapshot.policy->policy(),context);
            CHECK(files.io==io);
            lv_obj_update_layout(app->root());
        };
        auto drain=[&]{
            auto pending=std::move(queue);queue.clear();
            for(const auto& action:pending){
                if(action.kind==Kind::Cancel){
                    owner.request_cancel(false);guard.worker=true;
                    CHECK(owner.step(64)!=WorkResult::Error);
                    unsigned tries=0;while(!owner.close(true))CHECK(++tries<100);
                    guard.worker=false;
                }else{
                    CHECK(owner.post(action));guard.worker=true;
                    unsigned tries=0;WorkResult result;
                    do{result=owner.step(64);CHECK(++tries<1000);}while(result==WorkResult::Pending);
                    CHECK(result==WorkResult::Done);
                    CHECK(owner.close(false));guard.worker=false;
                }
            }
        };
        auto settle=[&]{for(unsigned i=0;i<6;++i){render();drain();}render();CHECK(queue.empty());};
        settle();
        CHECK(app->open(Route::Sessions));settle();
        click(*app,"Run 77 / CSV");settle();
        CHECK(app->route()==Route::SessionDetail&&app->view_model().selected_file);
        click(*app,"Import this managed CSV");settle();
        CHECK(app->route()==Route::Import&&app->view_model().selected_file->id.run_id==77);
        CHECK(app->open(Route::Observations));settle();
        click(*app,"Fixture |");settle();
        CHECK(app->route()==Route::Detail&&app->view_model().selected);
        click(*app,"Signal history");settle();
        CHECK(app->route()==Route::History&&app->view_model().page.count==2);
        CHECK(app->open(Route::Observations));render();drain();
        CHECK(app->open(Route::Gnss));render();
        CHECK(app->route()==Route::Gnss); // Late list result cannot take over.
        CHECK(app->open(Route::LiveObservations));settle();
        click(*app,"Fixture /");settle();
        CHECK(app->route()==Route::LiveDetail);
        click(*app,"Signal history");settle();
        CHECK(app->route()==Route::History&&app->view_model().page.count==2);
        CHECK(app->open(Route::Themes));settle();
        click(*app,"Save public settings to SD");settle();
        CHECK(settings.saves==1&&!state.settings_durable);
        Action stale_save;stale_save.kind=Kind::SavePublicSettings;stale_save.route=Route::Themes;
        stale_save.ui_scope=state.navigation.generation();stale_save.ui_command=state.next_command;
        queue.push_back(stale_save);drain();CHECK(settings.saves==1);render();
        for(unsigned theme=0;theme<theme_names.size();++theme){
            for(unsigned scale:{100,125,150}){
                state.settings.theme=static_cast<Theme>(theme);
                state.settings.text_percent=scale;++state.revision;render();
                CHECK(app->surface());
                auto* home=app->surface()->home();lv_area_t bounds;lv_obj_get_coords(home,&bounds);
                CHECK(lv_obj_get_height(home)>=44&&bounds.x1>=0&&bounds.y1>=0&&bounds.x2<410&&bounds.y2<502);
                CHECK(lv_obj_get_style_text_font(lv_obj_get_child(home,0),LV_PART_MAIN)==public_font(scale));
            }
        }
        const auto scope=state.navigation.generation(),command=state.next_command;
        app->suspend();app.reset();drain();
        app=std::make_unique<wardrive_ui::Application>(lv_screen_active(),state,actions);
        settle();CHECK(state.navigation.generation()>scope&&state.next_command>command);
        CHECK(app->open(Route::LiveObservations));settle();
        auto* search=app->surface()->control(0);
        lv_obj_scroll_to_view(search,LV_ANIM_OFF);lv_obj_send_event(search,LV_EVENT_CLICKED,nullptr);
        CHECK(app->surface()->editing());lv_textarea_set_text(search,"Fixture");
        render();CHECK(app->surface()->control(0)==search&&app->surface()->editing());
        CHECK(privacy.block(observation.key));render();
        CHECK(!label(app->root(),"Fixture /")&&state.live_search[0]==0);
        CHECK(app->open(Route::Sessions));settle();
        const auto media_scope=state.navigation.generation();
        ++files.media;context.media_generation=files.media;render();
        CHECK(state.navigation.generation()>media_scope);
        CHECK(!app->view_model().selected_file);
        drain();settle();
        CHECK(app->open(Route::Statistics));accept=false;render();
        CHECK(queue.empty());accept=true;
        click(*app,"Retry this view / storage");settle();
        CHECK(app->route()==Route::Statistics);
        app->suspend();drain();app.reset();
    }
    lv_display_delete(display);lv_deinit();
    std::cout<<"Unified host: pinned worker dispatch, file selection, stored/live history, stale scopes, lazy recreation, privacy/media invalidation and backpressure passed\n";
}
