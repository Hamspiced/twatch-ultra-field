// SPDX-License-Identifier: GPL-3.0-only
#include "view.hpp"
#include <cstdlib>
#include <iostream>
#include <memory>
#include <string>

using namespace service_settings;
// Do not emit expressions or values: failures must not expose an input.
#define CHECK(x) do { if (!(x)) { std::cerr << "UI check failed at line " << __LINE__ << "\n"; std::exit(1); } } while (false)
namespace {
struct Queue {
    std::array<Command, 64> commands{};
    std::size_t size = 0;
    ~Queue() { for (auto& command : commands) command.secret.clear(); }
    static void enqueue(void* context, const Command& command) {
        auto& q = *static_cast<Queue*>(context);
        CHECK(q.size < q.commands.size());
        q.commands[q.size++] = command;
    }
    const Command& last() const { CHECK(size); return commands[size - 1]; }
};
void click(View& view, Element id) { lv_obj_send_event(view.element(id), LV_EVENT_CLICKED, nullptr); }
void type(View& view, Element id, const char* dummy) { lv_textarea_add_text(view.element(id), dummy); }
void masked(View& view, Element id, std::size_t count) {
    auto* field = view.element(id);
    CHECK(lv_textarea_get_password_mode(field));
    CHECK(lv_textarea_get_password_show_time(field) == 0);
    const auto* backing = lv_textarea_get_text(field);
    const auto* visible = lv_label_get_text(lv_textarea_get_label(field));
    CHECK(std::strlen(backing) == count && std::strlen(visible) == count);
    for (std::size_t i = 0; i < count; ++i) CHECK(backing[i] == '*' && visible[i] == '*');
}
void capacity_flow(lv_obj_t* screen) {
    Queue q;
    View view(screen, {Queue::enqueue, &q});
    view.show(Page::Services); click(view, Element::Wigle);
    type(view, Element::Field1, std::string(128, 'a').c_str());
    type(view, Element::Field2, std::string(128, 'b').c_str());
    click(view, Element::Save);
    CHECK(std::strlen(q.last().secret.credentials.wigle_name.data()) == 128);
    CHECK(std::strlen(q.last().secret.credentials.wigle_token.data()) == 128);
    click(view, Element::Wdgwars);
    type(view, Element::Field1, std::string(256, 'z').c_str());
    click(view, Element::Save);
    CHECK(std::strlen(q.last().secret.credentials.wdgwars_key.data()) == 256);
    view.show(Page::Network); click(view, Element::NetworkEdit);
    type(view, Element::Field1, std::string(32, 's').c_str());
    type(view, Element::Field2, std::string(8, 'p').c_str());
    click(view, Element::Save);
    CHECK(std::strlen(q.last().secret.credentials.wifi_ssid.data()) == 32);
    Model model; model.encrypted_storage_available = true;
    view.update(model); view.show(Page::Services); click(view, Element::VaultAction);
    type(view, Element::Field1, std::string(128, 'p').c_str());
    type(view, Element::Field2, std::string(128, 'p').c_str());
    click(view, Element::Save);
    CHECK(q.last().kind == Kind::CreateVault && std::strlen(q.last().secret.passphrase.data()) == 128);
    CHECK(view.input_empty());
}
void no_plaintext(lv_obj_t* object, const char* dummy) {
    if (lv_obj_check_type(object, &lv_label_class))
        CHECK(std::strstr(lv_label_get_text(object), dummy) == nullptr);
    for (std::uint32_t i = 0; i < lv_obj_get_child_count(object); ++i)
        no_plaintext(lv_obj_get_child(object, static_cast<int32_t>(i)), dummy);
}
void key(View& view, const char* caption) {
    auto* keyboard = view.element(Element::Keyboard);
    const auto* map = lv_keyboard_get_map_array(keyboard);
    std::uint32_t id = 0;
    for (std::size_t i = 0; map[i][0]; ++i) {
        if (std::strcmp(map[i], "\n") == 0) continue;
        if (std::strcmp(map[i], caption) == 0) {
            lv_buttonmatrix_set_selected_button(keyboard, id);
            lv_obj_send_event(keyboard, LV_EVENT_VALUE_CHANGED, nullptr);
            return;
        }
        ++id;
    }
    CHECK(false);
}
bool no_secret(const Command& c) {
    const auto& v = c.secret.credentials;
    return !v.wigle_name[0] && !v.wigle_token[0] && !v.wardrift_key[0] &&
           !v.wdgwars_key[0] && !v.wifi_ssid[0] && !v.wifi_password[0] && !c.secret.passphrase[0];
}
std::size_t widget_count(lv_obj_t* object) {
    std::size_t result = 1;
    for (std::uint32_t i = 0; i < lv_obj_get_child_count(object); ++i)
        result += widget_count(lv_obj_get_child(object, static_cast<int32_t>(i)));
    return result;
}
void layout(lv_obj_t* root, lv_obj_t* object) {
    if (!lv_obj_is_visible(object)) return;
    lv_area_t a, b;
    lv_obj_get_coords(root, &a); lv_obj_get_coords(object, &b);
    CHECK(b.x1 >= a.x1 && b.y1 >= a.y1 && b.x2 <= a.x2 && b.y2 <= a.y2);
    if (lv_obj_check_type(object, &lv_textarea_class)) return;
    for (std::uint32_t i = 0; i < lv_obj_get_child_count(object); ++i)
        layout(root, lv_obj_get_child(object, static_cast<int32_t>(i)));
}
void editor_flow(lv_obj_t* screen) {
    Queue q;
    View view(screen, {Queue::enqueue, &q});
    const auto widgets = widget_count(view.root());
    click(view, Element::OpenServices);
    CHECK(view.page() == Page::Services && q.last().kind == Kind::Navigate && no_secret(q.last()));
    click(view, Element::Wigle);
    CHECK(view.page() == Page::Edit && view.input_empty());
    type(view, Element::Field1, "dummy-name-marker");
    type(view, Element::Field2, "dummy-token-marker");
    lv_obj_update_layout(view.root()); layout(view.root(), view.root());
    CHECK(lv_obj_get_height(view.element(Element::Field1)) >= 44);
    CHECK(lv_obj_get_height(view.element(Element::Field2)) >= 44);
    masked(view, Element::Field1, 17);
    masked(view, Element::Field2, 18);
    no_plaintext(view.root(), "dummy-name-marker");
    no_plaintext(view.root(), "dummy-token-marker");
    Model model;
    view.update(model);
    CHECK(!view.input_empty()); // Status refresh does not erase an in-progress edit.
    click(view, Element::Save);
    CHECK(q.last().kind == Kind::EditSave && q.last().group == Group::WiGLE);
    CHECK(q.last().storage == Storage::RamOnly && view.input_empty());
    CHECK(std::strcmp(q.last().secret.credentials.wigle_name.data(), "dummy-name-marker") == 0);
    CHECK(std::strcmp(q.last().secret.credentials.wigle_token.data(), "dummy-token-marker") == 0);
    masked(view, Element::Field1, 0); masked(view, Element::Field2, 0);
    click(view, Element::Wardrift);
    type(view, Element::Field1, std::string(256, 'x').c_str());
    type(view, Element::Field1, "x"); // One extra byte rejected, never truncated silently.
    masked(view, Element::Field1, 256);
    const auto full_size = q.size;
    click(view, Element::Save);
    CHECK(q.size == full_size);
    lv_textarea_delete_char(view.element(Element::Field1));
    type(view, Element::Field1, "x");
    click(view, Element::Save);
    CHECK(std::strlen(q.last().secret.credentials.wardrift_key.data()) == 256);
    click(view, Element::Wdgwars);
    type(view, Element::Field1, "dummy-cancel-marker");
    const auto before = q.size;
    click(view, Element::Back);
    CHECK(q.size == before && view.input_empty() && view.page() == Page::Services);
    click(view, Element::Wdgwars);
    type(view, Element::Field1, "\xc3\xa9");
    masked(view, Element::Field1, 1);
    lv_textarea_delete_char(view.element(Element::Field1));
    CHECK(view.input_empty());
    type(view, Element::Field1, "abc");
    lv_textarea_set_cursor_pos(view.element(Element::Field1), 1);
    type(view, Element::Field1, "x");
    click(view, Element::Save);
    CHECK(std::strcmp(q.last().secret.credentials.wdgwars_key.data(), "axbc") == 0);
    click(view, Element::Wigle);
    type(view, Element::Field1, "dummy-discard-marker");
    view.show(Page::Network);
    CHECK(view.input_empty());
    click(view, Element::NetworkEdit);
    type(view, Element::Field1, "dummy-ssid");
    type(view, Element::Field2, "short");
    const auto old_size = q.size;
    click(view, Element::Save); CHECK(q.size == old_size && view.page() == Page::Edit);
    click(view, Element::Back); click(view, Element::NetworkEdit);
    type(view, Element::Field1, "dummy-ssid");
    type(view, Element::Field2, std::string(64, 'a').c_str());
    click(view, Element::Save);
    CHECK(q.last().group == Group::Network && std::strlen(q.last().secret.credentials.wifi_password.data()) == 64);
    click(view, Element::NetworkEdit);
    type(view, Element::Field1, "dummy-open");
    click(view, Element::Option);
    click(view, Element::Save);
    CHECK(q.last().kind == Kind::EditSave && q.last().secret.credentials.wifi_password[0] == 0);
    model.encrypted_storage_available = true; model.vault = Vault::Unlocked;
    view.update(model); view.show(Page::Services);
    click(view, Element::Wigle);
    type(view, Element::Field1, "dummy-name"); type(view, Element::Field2, "dummy-token");
    click(view, Element::Option); click(view, Element::Save);
    CHECK(q.last().storage == Storage::EncryptedVault && q.last().secret.credentials.wigle_donate);
    click(view, Element::Wigle);
    type(view, Element::Field1, "dummy-delete");
    click(view, Element::Delete);
    CHECK(view.page() == Page::ConfirmDelete && view.input_empty());
    lv_obj_update_layout(view.root()); layout(view.root(), view.root());
    click(view, Element::DeleteConfirm);
    CHECK(q.last().kind == Kind::DeleteCredential && no_secret(q.last()));
    click(view, Element::Wigle);
    type(view, Element::Field1, "dummy-relock");
    model.vault = Vault::Locked; view.update(model);
    CHECK(view.input_empty() && view.page() == Page::Services); // no RAM downgrade submission
    CHECK(widget_count(view.root()) == widgets);
    view.show(Page::Network); lv_obj_update_layout(view.root()); layout(view.root(), view.root());
    CHECK(!view.run_button(max_runs) && !view.element(Element::Count));
}
void vault_flow(lv_obj_t* screen) {
    Queue q;
    View view(screen, {Queue::enqueue, &q});
    Model model; model.encrypted_storage_available = true;
    view.update(model); view.show(Page::Services);
    click(view, Element::VaultAction);
    CHECK(view.page() == Page::Passphrase);
    click(view, Element::Field1);
    for (int i = 0; i < 8; ++i) key(view, "a");
    masked(view, Element::Field1, 8);
    lv_obj_update_layout(view.root()); layout(view.root(), view.root());
    key(view, LV_SYMBOL_OK); // Done hides keyboard; not an implicit create/save.
    CHECK(q.size == 0);
    type(view, Element::Field2, "bbbbbbbb");
    click(view, Element::Save); CHECK(q.size == 0);
    click(view, Element::Back); click(view, Element::VaultAction);
    type(view, Element::Field1, "dummy-vault-pass"); type(view, Element::Field2, "dummy-vault-pass");
    no_plaintext(view.root(), "dummy-vault-pass");
    click(view, Element::Save);
    CHECK(q.last().kind == Kind::CreateVault && view.input_empty());
    model.vault = Vault::Locked; model.result = Result::WrongPassphrase;
    view.update(model); click(view, Element::VaultAction);
    type(view, Element::Field1, "dummy-unlock-pass");
    click(view, Element::Save);
    CHECK(q.last().kind == Kind::UnlockVault && view.input_empty());
    model.vault = Vault::Unlocked; view.update(model);
    click(view, Element::VaultAction);
    CHECK(q.last().kind == Kind::LockVault && no_secret(q.last()));
    model.vault = Vault::Locked; view.update(model);
    click(view, Element::Wardrift); type(view, Element::Field1, "dummy-explicit-ram");
    const auto before = q.size;
    click(view, Element::Save); CHECK(q.size == before);
    click(view, Element::StorageChoice); click(view, Element::Save);
    CHECK(q.last().kind == Kind::EditSave && q.last().storage == Storage::RamOnly);
    click(view, Element::Wardrift); type(view, Element::Field1, "dummy-pageleave");
    view.leave(); CHECK(view.input_empty() && view.page() == Page::Menu);
}
void choose(View& view, Provider provider) {
    auto* check = view.provider_checkbox(provider);
    lv_obj_add_state(check, LV_STATE_CHECKED);
    lv_obj_send_event(check, LV_EVENT_VALUE_CHANGED, nullptr);
}
void upload_flow(lv_obj_t* screen) {
    Queue q;
    View view(screen, {Queue::enqueue, &q});
    Model model;
    for (auto& group : model.groups) group = {true, false, true};
    model.run_count = 2;
    model.runs[0] = {42, Text<48>{"Dummy completed run"}, true, true, true, false, {}};
    model.runs[1] = {43, Text<48>{"Dummy ineligible run"}, true, false, true, false, {}};
    model.logging_active = true;
    model.runs_pages = 2;
    view.update(model); view.show(Page::Runs);
    click(view, Element::SealLog); CHECK(q.last().kind == Kind::SealActiveLog && no_secret(q.last()));
    click(view, Element::RunsNext); CHECK(q.last().kind == Kind::RequestRunsPage && q.last().runs_page == 1);
    lv_obj_send_event(view.run_button(0), LV_EVENT_CLICKED, nullptr);
    CHECK(view.page() == Page::RunDetail && q.last().kind == Kind::SelectRun && q.last().run_id == 42);
    model.runs[0].privacy_checked = false;
    view.update(model);
    choose(view, Provider::WiGLE);
    auto precheck_size = q.size;
    click(view, Element::BeginUpload);
    CHECK(q.size == precheck_size && view.page() == Page::RunDetail);
    CHECK(lv_obj_has_state(view.element(Element::BeginUpload), LV_STATE_DISABLED));
    model.runs[0].privacy_checked = true;
    model.runs[0].check_pending = true;
    view.update(model);
    CHECK(std::strstr(lv_label_get_text(view.element(Element::Eligibility)), "Waiting:") != nullptr);
    choose(view, Provider::WiGLE);
    click(view, Element::BeginUpload);
    CHECK(q.size == precheck_size && view.page() == Page::RunDetail);
    CHECK(lv_obj_has_state(view.element(Element::BeginUpload), LV_STATE_DISABLED));
    model.logging_active = false;
    view.update(model);
    CHECK(std::strstr(lv_label_get_text(view.element(Element::Eligibility)), "Checking") != nullptr);
    model.logging_active = true;
    model.runs[0].check_pending = false;
    view.update(model);
    choose(view, Provider::WiGLE); choose(view, Provider::Wardrift);
    auto before = q.size;
    click(view, Element::BeginUpload); CHECK(q.size == before && view.page() == Page::RunDetail);
    model.logging_active = false; view.update(model);
    click(view, Element::BeginUpload); CHECK(view.page() == Page::ConfirmUpload && q.size == before);
    lv_obj_update_layout(view.root()); layout(view.root(), view.root());
    click(view, Element::Back); CHECK(view.page() == Page::RunDetail && q.size == before);
    click(view, Element::BeginUpload); click(view, Element::UploadConfirm);
    CHECK(q.last().kind == Kind::UploadConfirmed && q.last().run_id == 42 && q.last().provider_mask == 3);
    CHECK(no_secret(q.last()));
    model.runs[0].providers[0] = {UploadState::Uploading, 52};
    model.runs[0].providers[1] = {UploadState::Rejected, 0};
    model.runs[0].providers[2] = {UploadState::Duplicate, 100};
    view.update(model);
    CHECK(std::strstr(lv_checkbox_get_text(view.provider_checkbox(Provider::WiGLE)), "52%") != nullptr);
    CHECK(std::strstr(lv_checkbox_get_text(view.provider_checkbox(Provider::Wardrift)), "rejected") != nullptr);
    CHECK(std::strstr(lv_checkbox_get_text(view.provider_checkbox(Provider::WDGWars)), "duplicate") != nullptr);
    lv_obj_send_event(view.provider_cancel(Provider::WiGLE), LV_EVENT_CLICKED, nullptr);
    CHECK(q.last().kind == Kind::CancelUpload && q.last().provider_mask == 1 && no_secret(q.last()));
    click(view, Element::Back);
    lv_obj_send_event(view.run_button(1), LV_EVENT_CLICKED, nullptr);
    choose(view, Provider::WiGLE); before = q.size; click(view, Element::BeginUpload);
    CHECK(q.size == before && lv_obj_has_state(view.element(Element::BeginUpload), LV_STATE_DISABLED));
    for (auto page : {Page::Menu, Page::Services, Page::Network, Page::Runs, Page::RunDetail}) {
        view.show(page); lv_obj_update_layout(view.root()); layout(view.root(), view.root());
    }
    click(view, Element::Back); // Detail -> Runs first.
    click(view, Element::Back); CHECK(q.last().kind == Kind::BackSettings && no_secret(q.last()));
    click(view, Element::Home); CHECK(q.last().kind == Kind::Home && no_secret(q.last()));
}
void lifetime(lv_obj_t* screen) {
    {
        auto* parent = lv_obj_create(screen);
        View view(parent);
        view.show(Page::Services); click(view, Element::Wardrift);
        type(view, Element::Field1, "dummy-root-delete");
        lv_obj_delete(parent);
        CHECK(!view.root() && view.input_empty());
        view.update({}); view.leave();
    }
    for (bool save : {false, true}) {
        std::unique_ptr<View> view;
        view = std::make_unique<View>(screen, Actions{[](void* context, const Command&) {
            static_cast<std::unique_ptr<View>*>(context)->reset();
        }, &view});
        if (save) {
            view->show(Page::Services); click(*view, Element::Wardrift);
            type(*view, Element::Field1, "dummy-callback-delete");
            click(*view, Element::Save);
        } else click(*view, Element::Home);
        CHECK(!view);
    }
}
}
int main() {
    lv_init();
    auto* display = lv_display_create(410, 502);
    CHECK(display);
    auto* screen = lv_screen_active();
    editor_flow(screen);
    vault_flow(screen);
    capacity_flow(screen);
    upload_flow(screen);
    lifetime(screen);
    CHECK(lv_obj_get_child_count(screen) == 0);
    lv_display_delete(display); lv_deinit();
    std::cout << "Services/network/vault/run-confirmation flows, masking, clearing and lifetime passed; View="
              << sizeof(View) << " Command=" << sizeof(Command) << " bytes excluding widgets\n";
}
