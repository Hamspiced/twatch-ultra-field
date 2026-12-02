// SPDX-License-Identifier: GPL-3.0-only
#include "field_runtime.hpp"
#include <algorithm>
#include <array>
#include <cassert>
#include <cstring>
#include <iostream>
using namespace field::arduino;
namespace {
std::array<std::uint8_t,512> boot(){
    std::array<std::uint8_t,512> out{};out[11]=0;out[12]=2;out[13]=8;out[14]=32;
    std::memcpy(out.data()+82,"FAT32   ",8);out[510]=0x55;out[511]=0xaa;return out;
}
void identities(){
    FieldVolumeIdentity id;auto first=boot(),vbr=boot();
    assert(!id.accept(first.data(),vbr.data(),0,1000000,512));
    id.observe(true);assert(id.accept(first.data(),vbr.data(),0,1000000,512));
    const auto stable=id.value(),epoch=id.epoch();assert(stable);
    for(unsigned mount=0;mount<100;++mount){
        id.observe(true);assert(id.accept(first.data(),vbr.data(),0,1000000,512));
        assert(id.value()==stable&&id.epoch()==epoch);
    }
    id.observe(false);assert(!id.value()&&id.epoch()==epoch+1);id.observe(false);
    assert(id.epoch()==epoch+1);id.observe(true);
    assert(id.accept(first.data(),vbr.data(),0,1000000,512));assert(id.value()!=stable);
    const auto reinserted=id.value();vbr[67]^=1;
    assert(id.accept(first.data(),vbr.data(),0,1000000,512));assert(id.value()!=reinserted);
    const auto changed=id.value();
    assert(id.accept(first.data(),vbr.data(),1,1000000,512));assert(id.value()!=changed);
    assert(!id.accept(first.data(),vbr.data(),1,1000000,4096)&&!id.value());
    assert(!id.accept(nullptr,vbr.data(),1,1000000,512));
    vbr[511]=0;assert(!id.accept(first.data(),vbr.data(),1,1000000,512));
    vbr=boot();vbr[13]=3;assert(!id.accept(first.data(),vbr.data(),1,1000000,512));
    vbr=boot();assert(!id.accept(first.data(),vbr.data(),1000000,1000000,512));
}
void policies(){
    wardrive::PrivacyPolicy source;
    assert(source.add_zone({12.5,-74.25,125.0}));assert(source.block("aa:bb:cc:dd:ee:ff"));
    assert(source.block(std::string(64,'x')));
    std::array<std::uint8_t,18000> bytes{};std::size_t n=0;
    assert(field_policy_encode(source,42,bytes.data(),bytes.size(),n));
    wardrive::PrivacyPolicy decoded;std::uint64_t sequence=0;
    assert(field_policy_decode(bytes.data(),n,decoded,sequence));
    assert(sequence==42&&decoded.zone_count()==1&&decoded.blocked_count()==2);
    assert(decoded.zone(0)->latitude==12.5&&decoded.zone(0)->longitude==-74.25);
    assert(decoded.zone(0)->radius_m==125.0&&decoded.blocked_key(0)==source.blocked_key(0));
    const auto revision=decoded.revision();
    for(std::size_t i=0;i<n;++i){
        bytes[i]^=1;assert(!field_policy_decode(bytes.data(),n,decoded,sequence));bytes[i]^=1;
        assert(decoded.revision()==revision&&sequence==42&&decoded.blocked_count()==2);
    }
    for(std::size_t size=0;size<n;++size)assert(!field_policy_decode(bytes.data(),size,decoded,sequence));
    assert(!field_policy_encode(source,0,bytes.data(),bytes.size(),n));
    assert(!field_policy_encode(source,42,nullptr,bytes.size(),n));
    assert(!field_policy_encode(source,42,bytes.data(),24,n));
    wardrive::PrivacyPolicy empty;
    assert(field_policy_encode(empty,UINT64_MAX,bytes.data(),bytes.size(),n)&&n==24);
    assert(field_policy_decode(bytes.data(),n,decoded,sequence)&&sequence==UINT64_MAX);
    assert(!decoded.zone_count()&&!decoded.blocked_count());
    wardrive::PrivacyPolicy maximum;
    for(unsigned i=0;i<32;++i)assert(maximum.add_zone({double(i),double(i),10.0+i}));
    for(unsigned i=0;i<256;++i)assert(maximum.block("key-"+std::to_string(i)+std::string(48,'a')));
    assert(field_policy_encode(maximum,7,bytes.data(),bytes.size(),n));
    assert(field_policy_decode(bytes.data(),n,decoded,sequence)&&sequence==7);
    assert(decoded.zone_count()==32&&decoded.blocked_count()==256);
    assert(!maximum.add_zone({40,40,10}));
    assert(!maximum.block("overflow-key"));
    assert(!field_policy_encode(maximum,8,bytes.data(),24,n));
}
void record_failures(){
    using R=field::storage::PersistentResult;
    struct Fake {
        FieldRecordDrain drain;
        std::array<R,3> results{R::ok,R::io_error,R::io_error};
        unsigned appends=0;
        FieldRecordCompletion tick(bool ready,bool closed){
            if(ready&&drain.append_needed())drain.observe(results[std::min(appends++,2u)]);
            return drain.completion(closed);
        }
    };
    for(const auto terminal:{R::disk_table_full,R::io_error,R::corrupt,R::invalid,R::stale_revision,
                             R::cancelled,R::confirmation_required,R::ready,R::finished}){
        Fake f;f.results[0]=terminal;
        for(unsigned retry=0;retry<1000;++retry)
            assert(f.tick(true,false)==FieldRecordCompletion::Pending);
        assert(f.appends==1&&f.drain.failed()&&!f.drain.append_needed());
        assert(f.tick(true,true)==FieldRecordCompletion::Error&&f.appends==1);
        f.drain.reset();assert(f.drain.append_needed());
    }
    for(const auto accepted:{R::ok,R::filtered}){
        Fake f;f.results[0]=accepted;
        for(unsigned retry=0;retry<1000;++retry)
            assert(f.tick(true,false)==FieldRecordCompletion::Pending);
        assert(f.appends==1&&!f.drain.failed()&&!f.drain.append_needed());
        assert(f.tick(true,true)==FieldRecordCompletion::Done&&f.appends==1);
    }
    Fake recovering;recovering.results={R::needs_recovery,R::pending,R::ok};
    for(unsigned retry=0;retry<1000;++retry)
        assert(recovering.tick(false,false)==FieldRecordCompletion::Pending);
    assert(recovering.appends==0); // Mutex/lease/privacy waits do not call append.
    assert(recovering.tick(true,false)==FieldRecordCompletion::Pending);
    assert(recovering.tick(true,false)==FieldRecordCompletion::Pending);
    assert(recovering.tick(true,false)==FieldRecordCompletion::Pending);
    assert(recovering.tick(true,true)==FieldRecordCompletion::Done&&recovering.appends==3);
    Fake preparation;preparation.drain.fail(); // Invalid volume/policy/owner initialization.
    for(unsigned retry=0;retry<1000;++retry)
        assert(preparation.tick(true,false)==FieldRecordCompletion::Pending);
    assert(preparation.tick(true,true)==FieldRecordCompletion::Error&&preparation.appends==0);
}
}
int main(){
    identities();policies();record_failures();
    for(unsigned bits=0;bits<16;++bits)
        assert(field_service_closed(bits&1,bits&2,bits&4,bits&8)==(bits==14));
    field::services::PageAccess access{7,11};
    FieldIoLease lease{99,false,true,true,access};
    assert(field_page_delivery(true,false,99,lease,access)==FieldPageDelivery::Ready);
    // Releasing the radio must not invalidate a completed credential-scoped page.
    lease.owner_acknowledged=true;
    assert(field_page_delivery(false,false,99,lease,access)==FieldPageDelivery::Wait);
    assert(field_page_delivery(false,true,99,lease,access)==FieldPageDelivery::Wait);
    assert(field_page_delivery(true,true,99,lease,access)==FieldPageDelivery::Revoked);
    auto changed=lease;changed.page_access.credential_epoch++;
    assert(field_page_delivery(true,false,99,changed,access)==FieldPageDelivery::Revoked);
    changed=lease;changed.page_access.privacy_revision++;
    assert(field_page_delivery(true,false,99,changed,access)==FieldPageDelivery::Revoked);
    changed=lease;changed.credential_lease=false;
    assert(field_page_delivery(true,false,99,changed,access)==FieldPageDelivery::Revoked);
    changed=lease;changed.utc_trusted=false;
    assert(field_page_delivery(true,false,99,changed,access)==FieldPageDelivery::Revoked);
    assert(field_page_delivery(true,false,100,lease,access)==FieldPageDelivery::Revoked);
    assert(field_page_delivery(true,false,99,lease,{})==FieldPageDelivery::Revoked);
    std::cout<<"Runtime volume, policy, record drain and finalized page-delivery gates passed\n";
}
