// SPDX-License-Identifier: GPL-3.0-only
#include "field_ui/navigation.hpp"
#include <cstdlib>
#include <iostream>
#define CHECK(x) do{if(!(x)){std::cerr<<__LINE__<<": "#x"\n";std::exit(1);}}while(false)
int main() {
    field_ui::Navigation nav;
    auto action=[&] {
        field_ui::Action a;a.route=nav.route();a.generation=nav.generation();
        a.privacy_revision=nav.privacy_revision();return a;
    };
    auto old=action();CHECK(nav.accepts(old));
    nav.navigate(field_ui::Route::Observations);CHECK(!nav.accepts(old));
    auto a=action();a.id=7;a.token=42;
    nav.confirmation(7,42);CHECK(nav.consume_confirmation(a));CHECK(!nav.consume_confirmation(a));
    nav.confirmation(7,42);nav.privacy_revision(9);CHECK(!nav.consume_confirmation(a));
    old.kind=field_ui::Kind::Home;CHECK(nav.accepts(old));
    for(int i=0;i<100;++i)nav.navigate(i%2?field_ui::Route::Privacy:field_ui::Route::Sessions);
    for(int i=0;i<100;++i)nav.back();
    CHECK(nav.route()==field_ui::Route::Dashboard);
    a.assign(std::string(1000,'x'));CHECK(std::char_traits<char>::length(a.text.data())==192);
    nav.home();CHECK(nav.token()==0);
    std::cout<<"Bounded navigation, stale route/privacy rejection and single-use confirmation passed\n";
}
