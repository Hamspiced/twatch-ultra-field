// SPDX-License-Identifier: GPL-3.0-only
#include "field_ui/workspace.hpp"
#include "field_ui/gnss_presentation.hpp"
#include <cstdio>
#include <new>
#include <utility>

namespace field_ui {
namespace {
template<class T,class... Args>T* create(Args&&... args) {
    auto* p=lv_malloc(sizeof(T));if(!p)throw std::bad_alloc();
    try{return new(p)T(std::forward<Args>(args)...);}catch(...){lv_free(p);throw;}
}
const char* provider_status(field::services::Status status) {
    constexpr const char* names[]{"Idle","Pending","Success","Cancelled","Policy denied","Invalid query",
        "Network error","Timeout","HTTP error","Invalid response","Response too large","Unsupported"};
    const auto i=static_cast<unsigned>(status);return i<12?names[i]:"Unknown";
}
const char* provider_metric(unsigned i) {
    constexpr const char* names[]{"Rank","Monthly rank","Previous rank","Previous monthly rank",
        "Located Wi-Fi","Wi-Fi total","Located Bluetooth","Bluetooth total","Located cells","Cells total",
        "This month","Previous month","Total Wi-Fi locations","Members","Discovered","Total",
        "Aircraft","Mesh","Today","Last 7 days","Reinforcements","Cracked (provider field)",
        "Credits","General discoveries","Rank today","Rank this week","Ranking top-N","Cells"};
    return i<28?names[i]:"Unknown metric";
}
template<class T>void destroy(T*& value) {if(value){value->~T();lv_free(value);value=nullptr;}}
const char* result(field::storage::PersistentResult r) {
    using R=field::storage::PersistentResult;
    switch(r) {
        case R::ok:return "Complete";case R::pending:return "Worker job in progress";
        case R::ready:return "Data ready";case R::finished:return "End of results";
        case R::cancelled:return "Cancelled";case R::stale_revision:return "Stale data; refresh required";
        case R::io_error:return "SD I/O failure";case R::corrupt:return "Corrupt input; source preserved";
        case R::filtered:return "Excluded by privacy policy";case R::disk_table_full:return "Disk index capacity reached";
        case R::needs_recovery:return "Index recovery required";case R::confirmation_required:return "Explicit confirmation required";
        default:return "Invalid request";
    }
}
void metric(Surface& s,const char* name,std::uint64_t value) {
    char text[128];std::snprintf(text,sizeof(text),"%s: %llu",name,static_cast<unsigned long long>(value));s.note(text);
}
}
Workspace::Workspace(lv_obj_t* parent,Actions actions):actions_(actions) {
    root_=lv_obj_create(parent);lv_obj_remove_style_all(root_);lv_obj_set_size(root_,410,502);
    lv_obj_remove_flag(root_,LV_OBJ_FLAG_SCROLLABLE);lv_obj_add_event_cb(root_,root_event,LV_EVENT_DELETE,this);
}
Workspace::~Workspace(){retire();if(root_)lv_obj_delete(root_);}
void Workspace::root_event(lv_event_t* e) {
    static_cast<Workspace*>(lv_event_get_user_data(e))->root_=nullptr;
}
void Workspace::retire() {
    destroy(surface_);destroy(map_);
    if(radar_pixels_){lv_free(radar_pixels_);radar_pixels_=nullptr;}
}
void Workspace::leave(bool cancel_owner){
    Action action;action.kind=Kind::Cancel;action.route=route_;
    action.generation=generation_;action.privacy_revision=privacy_revision_;
    const auto cb=actions_.enqueue;const auto ctx=actions_.context;
    retire();generation_=revision_=context_revision_=privacy_revision_=0;
    if(cancel_owner&&action.generation&&cb)cb(ctx,action);
}
void Workspace::unavailable(const Context& context){
    if(!root_)return;
    if(waiting_&&surface_&&context_revision_==context.revision)return;
    retire();surface_=create<Surface>(root_,actions_);
    surface_->begin(Route::Dashboard,0,0);
    surface_->note("Wardrive tools: radar, map, history, files and GNSS");
    surface_->note(context.owner_status?context.owner_status:
        "Waiting for the storage and privacy owner. The legacy browser is not a substitute for these tools.");
    if(context.can_retry_owner)surface_->button("Retry storage / tools",Kind::RetryOwner);
    surface_->note("Stored observations stay hidden until the current privacy policy is ready. Back returns to scan controls.");
    surface_->finish();waiting_=true;route_=Route::Dashboard;
    generation_=revision_=privacy_revision_=0;context_revision_=context.revision;
}
void Workspace::update(const Model& model,const wardrive::PrivacyPolicy& policy,const Context& context) {
    if(!root_)return;
    if(!context.privacy_ready||model.navigation.privacy_revision()!=policy.revision()) {
        unavailable(context);return;
    }
    if(waiting_){generation_=revision_=context_revision_=privacy_revision_=0;waiting_=false;}
    if(context.defer_map&&model.navigation.route()==Route::Map&&map_&&
       generation_==model.navigation.generation())return;
    const auto generation=model.navigation.generation();
    auto context_revision=context.revision;
    if(model.navigation.route()==Route::Map&&context.map)
        context_revision=(context_revision^context.map->content_revision)*1099511628211ull;
    if((model.navigation.route()==Route::Radar||model.navigation.route()==Route::Channels)&&context.live_contacts) {
        for(const auto& contact:context.live_contacts->contacts()) {
            context_revision=(context_revision^contact.latest.observed_ms)*1099511628211ull;
            context_revision=(context_revision^static_cast<std::uint64_t>(contact.latest.rssi+127))*1099511628211ull;
            context_revision=(context_revision^contact.sightings)*1099511628211ull;
            for(auto c:contact.latest.key)context_revision=(context_revision^static_cast<unsigned char>(c))*1099511628211ull;
        }
    }
    if(model.navigation.route()==Route::Dashboard&&context.live) {
        context_revision=(context_revision^context.live->unique)*1099511628211ull;
        context_revision=(context_revision^context.live->wifi)*1099511628211ull;
        context_revision=(context_revision^context.live->ble)*1099511628211ull;
        context_revision=(context_revision^static_cast<unsigned>(context.live->state))*1099511628211ull;
    }
    if(surface_&&surface_->editing()&&route_==model.navigation.route()&&privacy_revision_==policy.revision()){
        surface_->retag_inputs(generation,policy.revision());generation_=generation;return;
    }
    if(!(surface_&&surface_->needs_reload())&&generation_==generation&&revision_==model.revision&&context_revision_==context_revision&&
       privacy_revision_==policy.revision())return;
    if(model.navigation.route()!=Route::Map)destroy(map_);
    else destroy(surface_);
    if(model.navigation.route()!=Route::Radar&&radar_pixels_){
        destroy(surface_);lv_free(radar_pixels_);radar_pixels_=nullptr;
    }
    render(model,policy,context);
    route_=model.navigation.route();
    generation_=generation;revision_=model.revision;context_revision_=context_revision;privacy_revision_=policy.revision();
}
void Workspace::rows(const Model& m,const wardrive::PrivacyPolicy& policy) {
    auto& s=*surface_;
    if(m.busy){s.note("Reading persistent SD index, not the live contact cache");return;}
    if(!m.page.count)s.note("No observations match this query");
    for(std::size_t i=0;i<std::min(m.page.count,m.page.rows.size());++i) {
        const auto& row=m.page.rows[i];const auto& o=row.latest;char text[192];
        if(!policy.allows(o))continue;
        std::snprintf(text,sizeof(text),"%s | %s | %d dBm",o.name.empty()?o.key.c_str():o.name.c_str(),
            wardrive::type_name(o.type),o.rssi);
        s.button(text,Kind::Select,i);
    }
    s.button("Previous page",Kind::Previous);
    s.button("Next page",Kind::Next,0,!m.page.finished);
}
void Workspace::statistics(const Model& m) {
    auto& s=*surface_;
    if(m.busy||!m.statistics.store_revision||m.statistics.privacy_revision!=m.navigation.privacy_revision()) {
        s.note("Persistent statistics not ready");s.button("Read statistics from SD",Kind::Refresh);return;
    }
    metric(s,"Observations",m.statistics.observations);metric(s,"Unique identifiers",m.statistics.unique);
    constexpr const char* names[]{"Wi-Fi","Bluetooth","Cell"};
    for(std::size_t i=0;i<3;++i) {
        char text[160];std::snprintf(text,sizeof(text),"%s: %llu unique / %llu observations",names[i],
            static_cast<unsigned long long>(m.statistics.per_type[i].unique),
            static_cast<unsigned long long>(m.statistics.per_type[i].observations));s.note(text);
    }
    metric(s,"Run ID (0 = lifetime)",m.statistics.run_id);
    metric(s,"Runs",m.statistics.runs);metric(s,"Best run observations",m.statistics.best_run);
    metric(s,"As-of store revision",m.statistics.store_revision);
    s.button("Refresh persistent totals",Kind::Refresh);
}
void Workspace::detail(const Model& m,const wardrive::PrivacyPolicy& policy,const Context& context) {
    auto& s=*surface_;
    if(!m.selected||!policy.allows(m.selected->latest)){s.note("No current policy-eligible selection");return;}
    const auto& row=*m.selected;const auto& o=row.latest;char text[256];
    s.note(o.key.c_str());s.note(o.name.empty()?"Name unknown":o.name.c_str());
    std::snprintf(text,sizeof(text),"%s / %d dBm / source %u",wardrive::type_name(o.type),o.rssi,o.source_id);s.note(text);
    std::snprintf(text,sizeof(text),"Channel %s / frequency %s",o.channel?std::to_string(*o.channel).c_str():"unknown",
        o.frequency_mhz?std::to_string(*o.frequency_mhz).c_str():"unknown");s.note(text);
    s.note(o.auth.empty()?"Security/auth unknown":o.auth.c_str());
    metric(s,"Sightings",row.sightings);metric(s,"First monotonic ms",row.first_observed_ms);
    metric(s,"Last monotonic ms",o.observed_ms);metric(s,"Last source run",row.run_id);
    if(o.utc_seconds){std::snprintf(text,sizeof(text),"UTC epoch seconds: %lld",static_cast<long long>(*o.utc_seconds));s.note(text);}
    else s.note("UTC was not captured or is unknown");
    if(o.location) {
        std::snprintf(text,sizeof(text),"GNSS %.7f, %.7f",o.location->latitude,o.location->longitude);s.note(text);
        if(o.location->accuracy_m) {
            std::snprintf(text,sizeof(text),"Measured accuracy %.1f %s",*o.location->accuracy_m*(m.settings.metric?1:3.280839895),
                m.settings.metric?"m":"ft");s.note(text);
        }
        if(o.location->altitude_m) {
            std::snprintf(text,sizeof(text),"Measured altitude %.1f %s",*o.location->altitude_m*(m.settings.metric?1:3.280839895),
                m.settings.metric?"m":"ft");s.note(text);
        }
        s.route("Show geographic map",Route::Map);
    }else s.note("No measured location");
    const auto& md=o.metadata;
    constexpr const char* connectability[]{"unknown","not connectable","connectable"};
    constexpr const char* address[]{"unknown","public","random static","random resolvable","random nonresolvable"};
    const auto connect=static_cast<unsigned>(md.connectability),kind=static_cast<unsigned>(md.address_kind);
    std::snprintf(text,sizeof(text),"%s / address %s / evidence flags 0x%04x",
        connect<3?connectability[connect]:"unknown",kind<5?address[kind]:"unknown",md.flags);s.note(text);
    if(o.type==wardrive::SignalType::Ble&&o.manufacturer_id){std::snprintf(text,sizeof(text),"Measured BLE company ID: 0x%04x",*o.manufacturer_id);s.note(text);}
    if(md.flags&wardrive::WifiStandardKnown){std::snprintf(text,sizeof(text),"Advertised Wi-Fi PHY flags: 0x%02x",md.wifi_standard);s.note(text);}
    if(md.flags&wardrive::ChannelWidthKnown){std::snprintf(text,sizeof(text),"Advertised channel width: %u MHz",md.channel_width_mhz);s.note(text);}
    if(md.flags&wardrive::CenterFrequencyKnown){std::snprintf(text,sizeof(text),"Advertised center frequency: %u MHz",md.center_frequency_mhz);s.note(text);}
    if(o.type==wardrive::SignalType::Wifi)
        s.note("Scan-reported capabilities are not a negotiated link mode or measured occupied bandwidth.");
    if(!md.service_uuid_count)s.note("Service UUIDs not captured or unknown");
    for(unsigned i=0;i<std::min<unsigned>(md.service_uuid_count,md.service_uuids.size());++i) {
        char uuid[33];for(unsigned j=0;j<16;++j)std::snprintf(uuid+j*2,3,"%02x",md.service_uuids[i][j]);
        s.note(uuid);
    }
    if(md.manufacturer_size||md.service_size) {
        std::snprintf(text,sizeof(text),"Manufacturer prefix %u B / service prefix %u B; truncation flags preserved",
            md.manufacturer_size,md.service_size);s.note(text);
    }else s.note("Manufacturer/service payload not captured or unknown");
    if(context.identification&&context.identification_key==o.key&&context.identification_type==o.type) {
        const auto& identification=*context.identification;
        s.note(identification.maker[0]?identification.maker.data():"Manufacturer unknown");
        s.note(identification.candidate[0]?identification.candidate.data():"Category unknown");
        constexpr const char* confidence[]{"Unknown","Heuristic association","Corroborated evidence"};
        const auto level=static_cast<unsigned>(identification.confidence);
        s.note(level<3?confidence[level]:"Unknown confidence");
        std::snprintf(text,sizeof(text),"Evidence 0x%08x / rule %s",identification.evidence,identification.rule.data());s.note(text);
        if(identification.ambiguous)s.note("Ambiguous or conflicting evidence");
        if(identification.truncated)s.note("Evidence was truncated at capture or lookup boundary");
        if(identification.vendor_only)s.note("Vendor association only; not device identity or activity proof");
    }else s.note("Detailed classification has not been published for this exact key");
    for(unsigned kind=0;kind<2;++kind) {
        const auto count=std::min<unsigned>(kind?md.service_size:md.manufacturer_size,64);
        const auto& bytes=kind?md.service_data:md.manufacturer_data;
        if(!count)continue;
        s.note(kind?"Captured service-data prefix":"Captured manufacturer-data prefix");
        for(unsigned at=0;at<count;at+=16) {
            char hex[49]{};const auto n=std::min(16u,count-at);
            for(unsigned j=0;j<n;++j)std::snprintf(hex+j*3,4,"%02x ",bytes[at+j]);
            s.note(hex);
        }
    }
    s.route("Signal history",Route::History);
    s.button("Block this identifier",Kind::Block,0,context.can_edit_privacy);
}
void Workspace::radar(const Model& m,const wardrive::PrivacyPolicy& policy,const Context& context) {
    auto& s=*surface_;
    s.note(context.live_contacts?"Live cache RSSI proximity; identifier-derived angle is NOT bearing or distance.":
        "RSSI proximity; identifier-derived angle is NOT bearing or distance. Current persistent page only.");
    if(!radar_pixels_)radar_pixels_=static_cast<std::uint16_t*>(lv_malloc(256*256*2));
    if(radar_pixels_) {
        std::fill_n(radar_pixels_,256*256,0x0841);
        for(int y=0;y<256;++y)for(int x=0;x<256;++x) {
            const auto distance=std::hypot(x-128,y-128);
            if(x==128||y==128||std::abs(distance-40)<0.7||std::abs(distance-80)<0.7||std::abs(distance-120)<0.7)
                radar_pixels_[y*256+x]=0x2104;
        }
        const auto count=context.live_contacts?context.live_contacts->contacts().size():std::min(m.page.count,m.page.rows.size());
        for(std::size_t i=0;i<count;++i) {
            const auto& o=context.live_contacts?context.live_contacts->contacts()[i].latest:m.page.rows[i].latest;
            if(!policy.allows(o))continue;
            std::uint64_t hash=14695981039346656037ull;
            for(auto c:o.key)hash=(hash^static_cast<unsigned char>(c))*1099511628211ull;
            const auto p=field_map::radar(hash,o.rssi,120);
            const auto x=128+static_cast<int>(p.x),y=128+static_cast<int>(p.y);
            for(int dy=-3;dy<=3;++dy)for(int dx=-3;dx<=3;++dx)
                if(x+dx>=0&&x+dx<256&&y+dy>=0&&y+dy<256)radar_pixels_[(y+dy)*256+x+dx]=0x07ff;
        }
        s.canvas(radar_pixels_,256,256);
    }else s.note("Radar unavailable: PSRAM allocation failed");
    if(context.live_contacts) {
        const auto& contacts=context.live_contacts->contacts();
        const auto page=std::min(m.radar_page,contacts.empty()?0:(contacts.size()-1)/8);
        for(std::size_t i=page*8;i<std::min(contacts.size(),(page+1)*8);++i) {
            const auto& o=contacts[i].latest;char label[128];
            if(!policy.allows(o))continue;
            std::snprintf(label,sizeof(label),"%s / %d dBm",o.name.empty()?o.key.c_str():o.name.c_str(),o.rssi);
            Action action;action.kind=Kind::SelectKey;action.assign(o.key);action.value=static_cast<int>(o.type);
            s.command(label,action);
        }
        Action previous;previous.kind=Kind::EditChoice;previous.field=Field::RadarPage;previous.value=page?static_cast<int>(page-1):0;
        s.command("Previous live contacts",previous,page>0);
        Action next=previous;next.value=static_cast<int>(page+1);
        s.command("Next live contacts",next,(page+1)*8<contacts.size());
    }else rows(m,policy);
}
void Workspace::channels(const Model& m,const wardrive::PrivacyPolicy& policy,const Context& context) {
    auto& s=*surface_;s.note("Observed AP counts - not RF energy, airtime or calibrated spectrum.");
    if(!context.live_contacts){s.note("Current native observation cache not published");return;}
    channel_counts_.fill(0);std::size_t buckets=0;unsigned maximum=1;
    for(const auto& contact:context.live_contacts->contacts()) {
        const auto& o=contact.latest;
        if(o.type!=wardrive::SignalType::Wifi||o.wifi_client||!o.channel||!policy.allows(o))continue;
        const auto channel=static_cast<unsigned>(*o.channel);if(!channel||channel>=234)continue;
        unsigned band=0;
        if(o.frequency_mhz) {
            const auto mhz=*o.frequency_mhz;
            if(mhz>=2400&&mhz<2500)band=1;
            else if(mhz>=4900&&mhz<5925)band=2;
            else if(mhz>=5925&&mhz<=7125)band=3;
        }
        auto& count=channel_counts_[band*234+channel];if(!count)++buckets;
        if(count<UINT16_MAX)++count;maximum=std::max<unsigned>(maximum,count);
    }
    if(!buckets){s.note("No source-supported Wi-Fi AP channel measurements");return;}
    const auto page=std::min(m.channel_page,(buckets-1)/8);std::size_t index=0;
    constexpr const char* bands[]{"band unknown","2.4GHz","5GHz","6GHz"};
    for(unsigned band=0;band<4;++band)for(unsigned channel=1;channel<234;++channel) {
        const auto count=channel_counts_[band*234+channel];if(!count)continue;
        if(index>=page*8&&index<(page+1)*8) {
            char text[80];std::snprintf(text,sizeof(text),"%s / channel %u: %u APs",bands[band],channel,count);
            s.bar(text,count,maximum);
        }
        ++index;
    }
    Action previous;previous.kind=Kind::EditChoice;previous.field=Field::ChannelPage;
    previous.value=page?static_cast<int>(page-1):0;s.command("Previous channel page",previous,page>0);
    previous.value=static_cast<int>(page+1);s.command("Next channel page",previous,(page+1)*8<buckets);
}
void Workspace::services(const Model& m,const Context& context) {
    auto& s=*surface_;const auto& q=m.service_query;const auto& response=m.service_result;
    s.choice("Read-only operation",Field::ServiceOperation,
        "WiGLE area search\nWiGLE user statistics\nWiGLE standings\nWiGLE groups\nWiGLE members\nWDGWars account\nWDGWars leaderboard\nWardrift statistics",
        static_cast<unsigned>(q.operation));
    s.choice("Board period/type",Field::Board,"All time\nMonth\nToday\nWeek\nGangs\nCells",static_cast<unsigned>(q.board));
    s.edit("Group/user public ID",Field::Group,q.group.data(),64);
    if(m.navigation.route()==Route::ProviderSearch) {
        s.edit("South latitude",Field::South,m.bounds[0].data(),39);s.edit("North latitude",Field::North,m.bounds[1].data(),39);
        s.edit("West longitude",Field::West,m.bounds[2].data(),39);s.edit("East longitude",Field::East,m.bounds[3].data(),39);
    }
    const bool supported=q.operation!=field::services::Operation::wardrift_statistics;
    s.button("Explicitly fetch from provider",Kind::ServiceQuery,0,context.can_services&&supported);
    if(!supported)s.note("Wardrift statistics are not part of the verified API; no request is sent.");
    if(!context.can_services)s.note("Provider read-only actor is unavailable; no request will be sent.");
    char text[192];std::snprintf(text,sizeof(text),"Service: %s",provider_status(response.status));s.note(text);
    if(response.http_status){std::snprintf(text,sizeof(text),"HTTP %u",response.http_status);s.note(text);}
    if(response.status==field::services::Status::Success) {
        if(q.local_page.snapshot_token)s.note("Retained provider response snapshot; no live HTTP request for this page.");
        if(response.as_of[0])s.note(response.as_of.data());
        if(response.total)metric(s,"Provider total",*response.total);
        for(std::size_t i=0;i<std::min(response.count,response.rows.size());++i) {
            const auto& row=response.rows[i];
            std::snprintf(text,sizeof(text),"%s%s%s",row.name[0]?row.name.data():row.id.data(),
                row.ssid[0]?" / ":"",row.ssid.data());
            s.button(text,Kind::Select,i);
        }
        if(response.truncated)s.note("Some provider fields exceeded representation bounds; missing values are not invented.");
        const bool has_next=response.next_local_page.snapshot_token||response.next_cursor[0]||
            response.next_provider_offset.has_value();
        s.button(response.next_local_page.snapshot_token?"Next retained response rows":"Fetch next provider page",
            Kind::ServiceQuery,1,context.can_services&&has_next);
    }else if(response.status==field::services::Status::Unsupported)
        s.note("The verified provider contract does not support this operation.");
}
void Workspace::render(const Model& m,const wardrive::PrivacyPolicy& policy,const Context& c) {
    const auto route=m.navigation.route();
    if(route==Route::Map) {
        if(!map_)map_=create<field_map::View>(root_,field_map::Actions{map_action,this});
        map_->text_size(m.settings.text_percent);
        field_map::Frame frame;
        const bool matched=c.map&&c.map->generation==m.navigation.generation()&&c.map->privacy_revision==policy.revision();
        if(matched)frame=*c.map;
        else frame.status=c.can_map?"Waiting for current-generation geographic SD tile job":"Geographic SD tile owner unavailable";
        map_types_=frame.type_layers;map_categories_=frame.category_layers;
        map_->update(frame);
        for(auto e:{field_map::Element::ZoomIn,field_map::Element::ZoomOut,field_map::Element::Follow,field_map::Element::Layers,field_map::Element::Canvas}) {
            if(!c.can_map||(e==field_map::Element::Layers&&!matched))lv_obj_add_state(map_->element(e),LV_STATE_DISABLED);
            else lv_obj_remove_state(map_->element(e),LV_STATE_DISABLED);
        }
        return;
    }
    if(!surface_)surface_=create<Surface>(root_,actions_);
    auto& s=*surface_;s.theme(m.settings);s.begin(route,m.navigation.generation(),policy.revision());
    if(m.status[0])s.note(m.status.data());
    if(m.busy||m.result==field::storage::PersistentResult::stale_revision||
       m.result==field::storage::PersistentResult::io_error||m.result==field::storage::PersistentResult::corrupt||
       m.result==field::storage::PersistentResult::needs_recovery||m.result==field::storage::PersistentResult::invalid)
        s.note(result(m.result));
    char text[256];
    switch(route) {
        case Route::Dashboard:
            if(c.live) {
                std::snprintf(text,sizeof(text),"Live cache: %zu Wi-Fi / %zu BLE; state %u",
                    c.live->wifi,c.live->ble,static_cast<unsigned>(c.live->state));s.note(text);
            }
            if(m.statistics.store_revision&&m.statistics.privacy_revision==policy.revision()) {
                std::snprintf(text,sizeof(text),"SD totals: %llu unique / %llu observations",
                    static_cast<unsigned long long>(m.statistics.unique),static_cast<unsigned long long>(m.statistics.observations));s.note(text);
            }else s.note("Persistent totals not loaded");
            s.button("Open scan controls",Kind::Start);
            if(c.live&&c.live->state!=wardrive::AppState::Idle)s.button("Stop scanning",Kind::Stop);
            present_menu(s);break;
        case Route::Statistics:statistics(m);break;
        case Route::Radar:radar(m,policy,c);break;
        case Route::Channels:channels(m,policy,c);break;
        case Route::MapLayers:
            s.note("Layers filter actual geotagged observations. Selecting a category does not enable sensitive classification rules.");
            s.toggle("Wi-Fi",Field::Layer,m.map_types&1,1);
            s.toggle("Bluetooth",Field::Layer,m.map_types&2,2);
            s.toggle("Cell - external source only",Field::Layer,m.map_types&4,4);
            for(unsigned category=0;category<=static_cast<unsigned>(wardrive::classify::Category::Iot);++category) {
                const auto mask=std::uint32_t{1}<<category;
                s.toggle(wardrive::classify::category_name(static_cast<wardrive::classify::Category>(category)),
                    Field::CategoryLayer,m.map_categories&mask,mask);
            }
            s.button("Apply geographic layers",Kind::MapApplyLayers,0,c.can_map&&(m.map_types&7));break;
        case Route::Observations:
            s.edit("Search name or identifier",Field::Search,m.query.text.data(),64);
            s.button("Search persistent observations",Kind::Refresh);
            s.route("Type, run, channel and location filters",Route::Filters);
            rows(m,policy);break;
        case Route::Filters:
            s.note("Whole-store sort and source/maker/category filters are not implemented; this is not a sort of the current eight-row page.");
            s.choice("Signal type",Field::Type,"All\nWi-Fi\nBluetooth\nCell",m.query.type+1);
            std::snprintf(text,sizeof(text),"%llu",static_cast<unsigned long long>(m.query.run_id));s.edit("Run ID: 0 = lifetime",Field::Run,text,20);
            std::snprintf(text,sizeof(text),"%d",m.query.channel);s.edit("Channel: 0 = any",Field::Channel,text,3);
            std::snprintf(text,sizeof(text),"%d",m.query.minimum_rssi);s.edit("Minimum RSSI dBm",Field::MinimumRssi,text,4);
            s.toggle("Located observations only",Field::LocatedOnly,m.query.located_only);
            s.route("Apply filters and return to list",Route::Observations);break;
        case Route::Detail:case Route::LiveDetail:detail(m,policy,c);break;
        case Route::History:
            s.note("Actual chronological journal observations; UTC/monotonic/source provenance is preserved.");
            if(m.busy)s.note("Reading lifetime/run history from SD");
            for(std::size_t i=0;i<std::min(m.page.count,m.page.rows.size());++i) {
                const auto& row=m.page.rows[i];if(!policy.allows(row.latest))continue;
                std::snprintf(text,sizeof(text),"Run %llu / %llu ms / %d dBm / source %u",
                    static_cast<unsigned long long>(row.run_id),static_cast<unsigned long long>(row.latest.observed_ms),
                    row.latest.rssi,row.latest.source_id);s.note(text);
            }
            s.button("Refresh actual history",Kind::Refresh);
            s.button("Previous history page",Kind::Previous,0,m.query.cursor.record_offset>0);
            s.button("Next history page",Kind::Next,0,!m.page.finished&&!m.busy);break;
        case Route::Privacy:
            metric(s,"Privacy revision",policy.revision());s.route("Add exclusion zone",Route::ZoneEdit,UINT64_MAX);
            for(std::size_t i=0;i<std::min<std::size_t>(policy.zone_count(),32);++i) {
                const auto* z=policy.zone(i);if(!z)continue;
                std::snprintf(text,sizeof(text),"Zone %zu: %.5f, %.5f / %.0fm",i+1,z->latitude,z->longitude,z->radius_m);
                s.route(text,Route::ZoneEdit,i);
            }
            s.route("Edit blacklist",Route::Blacklist);break;
        case Route::ZoneEdit:
            s.edit("Latitude",Field::Latitude,m.latitude.data(),39);s.edit("Longitude",Field::Longitude,m.longitude.data(),39);
            s.edit("Radius metres",Field::Radius,m.radius.data(),39);
            s.button("Save revisioned exclusion zone",Kind::SaveZone);
            if(m.zone_index!=UINT64_MAX)s.button("Delete this zone",Kind::DeleteZone,m.zone_index);break;
        case Route::Blacklist:
            s.edit("Identifier to block",Field::BlockKey,m.block_key.data(),63);s.button("Block identifier",Kind::Block);
            for(std::size_t i=m.blacklist_page*8;i<std::min<std::size_t>(policy.blocked_count(),(m.blacklist_page+1)*8);++i) {
                Action action;action.kind=Kind::Unblock;action.assign(policy.blocked_key(i));
                std::snprintf(text,sizeof(text),"Unblock %.*s",static_cast<int>(policy.blocked_key(i).size()),policy.blocked_key(i).data());
                s.command(text,action);
            }
            s.button("Previous blocked page",Kind::Previous,0,m.blacklist_page>0);
            s.button("Next blocked page",Kind::Next,0,(m.blacklist_page+1)*8<policy.blocked_count());
            break;
        case Route::Sessions:
            if(m.files_ready) {
                for(std::size_t i=0;i<std::min(m.files.count,m.files.entries.size());++i) {
                    const auto& file=m.files.entries[i];
                    constexpr const char* kinds[]{"journal","CSV","private backup"};
                    const auto kind=static_cast<unsigned>(file.id.kind);
                    std::snprintf(text,sizeof(text),"Run %llu / %s / %llu B%s",
                        static_cast<unsigned long long>(file.id.run_id),kind<3?kinds[kind]:"unknown",
                        static_cast<unsigned long long>(file.bytes),file.interrupted?" / interrupted":"");
                    s.button(text,Kind::Select,i);
                }
                s.button("Previous session files",Kind::Previous);
                s.button("Next session files",Kind::Next,0,!m.files.finished);
            }else if(c.sessions) {
                s.note(c.sessions->notice.c_str());
                for(std::size_t i=0;i<std::min(c.sessions->run_count,c.sessions->runs.size());++i)
                    s.button(c.sessions->runs[i].title.c_str(),Kind::Select,c.sessions->runs[i].id);
                s.button("Previous sessions",Kind::Previous);s.button("Next sessions",Kind::Next);
            }else s.note("SD session catalogue not published");
            s.route("Import CSV",Route::Import);s.route("Interrupted run recovery",Route::Recovery);break;
        case Route::SessionDetail:
            metric(s,"Selected run",m.selected_run);
            if(m.selected_file) {
                metric(s,"File bytes",m.selected_file->bytes);
                s.note(m.selected_file->interrupted?"Interrupted file; source preserved":"Completed file");
                if(m.selected_file->id.kind==field::storage::ManagedFileKind::csv)
                    s.route("Import this managed CSV",Route::Import);
            }
            s.route("Export selected run",Route::Export);
            s.button("Prepare deletion token",Kind::PrepareDelete,m.selected_run,m.selected_file.has_value());
            if(!m.selected_file)s.note("Physical-file deletion needs the real managed-file catalogue owner.");
            break;
        case Route::Import:
            s.note("Source is a managed file ID; no caller-controlled filesystem path is accepted.");
            s.route("Choose managed CSV",Route::Sessions);
            std::snprintf(text,sizeof(text),"%llu",static_cast<unsigned long long>(m.import_options.run_id));
            s.edit("Destination run ID (nonzero)",Field::ImportRun,text,20);
            s.choice("CSV timestamp interpretation",Field::ImportClock,"Unknown / no UTC\nUTC\nExplicit offset",static_cast<unsigned>(m.import_options.clock));
            std::snprintf(text,sizeof(text),"%d",m.import_options.utc_offset_minutes);
            s.edit("UTC offset minutes",Field::ImportOffset,text,5);
            s.button("Start validated CSV import",Kind::ImportCsv,0,c.can_import&&m.selected_file.has_value());
            if(m.import_result) {
                s.note(result(*m.import_result));metric(s,"Imported rows",m.imported);
                metric(s,"Privacy-filtered rows",m.import_filtered);metric(s,"Invalid rows",m.import_invalid);
                s.button("Cancel import",Kind::Cancel,0,*m.import_result==field::storage::PersistentResult::pending);
            }
            if(!c.can_import)s.note("CSV conversion/import owner is not available; source files remain unchanged.");break;
        case Route::Recovery:
            s.note("Rebuild derived SD indexes from valid journal records. Original journal remains authoritative.");
            s.button("Recover persistent indexes",Kind::Recover,0,!m.busy);s.button("Cancel recovery",Kind::Cancel,0,m.busy);break;
        case Route::Export:
            metric(s,"Selected run",m.selected_run);s.toggle("Private backup (never public upload)",Field::ExportPrivate,m.private_export,0,c.can_private_backup);
            if(!c.can_private_backup)s.note("Private backup owner unavailable. Public CSV is never substituted for a private backup.");
            s.note("Public exports must revalidate the current privacy revision and contain no settings or credentials.");
            s.button("Prepare export with actual owner",Kind::PrepareExport,m.selected_run,c.can_export&&(!m.private_export||c.can_private_backup));
            if(m.export_step) {
                s.note(*m.export_step==field::upload_flow::Step::pending?"Preparing current-policy export":
                    *m.export_step==field::upload_flow::Step::error?"Export preparation failed":"Export prepared; confirmation required");
            }
            if(m.prepared_export) {
                metric(s,"Eligible rows",m.prepared_export->eligible_rows);metric(s,"Withheld rows",m.prepared_export->skipped_rows);
                metric(s,"Frozen CSV bytes",m.prepared_export->file.bytes);
                Action action;action.kind=Kind::ConfirmExport;action.id=m.prepared_export->id;action.token=m.navigation.token();
                s.command("Confirm prepared export",action,c.can_export&&(!m.private_export||c.can_private_backup)&&m.prepared_export->privacy_revision==policy.revision());
            }
            if(!c.can_export)s.note("Export worker unavailable; no working-looking export is offered.");break;
        case Route::Delete: {
            s.note("Delete the selected stored run? This action requires the current one-use backend token.");
            const auto run=m.file_deletion.nonce?m.file_deletion.file.id.run_id:m.deletion.run_id;
            const auto nonce=m.file_deletion.nonce?m.file_deletion.nonce:m.deletion.nonce;
            metric(s,"Run ID",run);
            Action action;action.kind=Kind::ConfirmDelete;action.id=run;action.token=nonce;
            s.command("Confirm deletion",action,nonce!=0&&!m.busy);break;
        }
        case Route::Providers:
            s.route("Provider search",Route::ProviderSearch);s.route("Provider statistics",Route::ProviderStats);
            s.route("Provider leaderboards",Route::Leaderboard);
            s.note("Keys, Wi-Fi credentials and uploads stay in the existing masked service settings; this workspace never receives them.");break;
        case Route::ProviderSearch:case Route::ProviderStats:case Route::Leaderboard:services(m,c);break;
        case Route::ProviderDetail:
            if(m.selected_service<std::min(m.service_result.count,m.service_result.rows.size())) {
                const auto& row=m.service_result.rows[m.selected_service];s.note(row.name.data());s.note(row.id.data());s.note(row.ssid.data());
                s.note(row.owner.data());s.note(row.encryption.data());s.note(row.first_seen.data());s.note(row.last_seen.data());
                if(m.service_result.operation==field::services::Operation::wigle_groups)
                    s.button("View this group's members",Kind::ServiceQuery,2,c.can_services&&row.id[0]);
                for(unsigned i=0;i<static_cast<unsigned>(field::services::Metric::Count);++i) {
                    if(const auto value=row.number(static_cast<field::services::Metric>(i))) {
                        metric(s,provider_metric(i),*value);
                    }
                }
                if(row.latitude&&row.longitude){std::snprintf(text,sizeof(text),"Provider location %.7f, %.7f",*row.latitude,*row.longitude);s.note(text);}
            }else s.note("No provider result selected");break;
        case Route::Gnss:
            if(c.gnss)present_gnss(s,*c.gnss,nullptr);
            present_receiver_measurements(s,c.receiver,c.receiver_status);break;
        case Route::Satellites:
            present_satellite_measurements(s,c.receiver,m.satellite_page);break;
        case Route::Sources:present_sources(s,c.sources,c.source_count,c.selected_source,c.can_reconnect,"Actual source capabilities");break;
        case Route::Analysis:
            s.route("Observed AP channel analyzer",Route::Channels);
            if(c.spectrum)present_analysis(s,*c.spectrum,c.can_peak,c.can_floor,c.can_occupancy);
            else s.note("Spectrum owner has not published measured frame capabilities");break;
        case Route::Themes:
            s.note(m.settings_durable?"Settings restored/verified on SD":"Settings are not verified as durable; changes require an available SD card.");
            s.button("Retry saving public settings",Kind::Refresh,0,!m.settings_durable);
            present_themes(s,m.settings);break;
        default:s.note("Unknown route");break;
    }
    s.finish();
}
bool Workspace::map_action(void* context,const field_map::Action& input) {
    auto* self=static_cast<Workspace*>(context);Action action;
    action.route=Route::Map;action.generation=self->generation_;action.privacy_revision=self->privacy_revision_;
    action.value=input.dx;action.dy=input.dy;action.id=input.key;
    action.token=input.content_revision;
    switch(input.kind) {
        case field_map::Kind::Home:action.kind=Kind::Home;break;
        case field_map::Kind::Back:action.kind=Kind::Back;break;
        case field_map::Kind::Pan:action.kind=Kind::MapPan;break;
        case field_map::Kind::ZoomIn:action.kind=Kind::MapZoomIn;break;
        case field_map::Kind::ZoomOut:action.kind=Kind::MapZoomOut;break;
        case field_map::Kind::Follow:action.kind=Kind::MapFollow;break;
        case field_map::Kind::Layers:action.kind=Kind::MapLayers;action.id=self->map_types_;action.token=self->map_categories_;break;
        case field_map::Kind::Select:action.kind=Kind::MapSelect;break;
    }
    const auto cb=self->actions_.enqueue;const auto data=self->actions_.context;return cb&&cb(data,action);
}
}
