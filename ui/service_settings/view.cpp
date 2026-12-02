// SPDX-License-Identifier: GPL-3.0-only
#include "view.hpp"
#include <algorithm>
#include <cstdio>

namespace service_settings {
namespace {
constexpr const char* providers[] = {"WiGLE", "Wardrift", "WDGWars"};
constexpr const char* groups[] = {"WiGLE", "Wardrift", "WDGWars", "Home Wi-Fi"};
struct CommandWiper {
    Command& command;
    ~CommandWiper() { command.secret.clear(); }
};
std::size_t index(Group group) { return static_cast<std::size_t>(group); }
bool busy(UploadState state) {
    return state == UploadState::Queued || state == UploadState::Connecting || state == UploadState::Uploading;
}
const char* upload_text(UploadState state) {
    switch (state) {
        case UploadState::Idle: return "not uploaded";
        case UploadState::Queued: return "queued";
        case UploadState::Connecting: return "connecting";
        case UploadState::Uploading: return "uploading";
        case UploadState::Accepted: return "accepted";
        case UploadState::Duplicate: return "duplicate";
        case UploadState::Rejected: return "rejected";
        case UploadState::Failed: return "failed";
        case UploadState::Cancelled: return "cancelled";
        case UploadState::Ambiguous: return "delivery unknown";
    }
    return "unknown";
}
const char* result_text(Result result) {
    switch (result) {
        case Result::Idle: return "Credentials are never shown here.";
        case Result::Pending: return "Request pending. Not yet saved.";
        case Result::SavedRam: return "Using RAM only. Lost on restart.";
        case Result::SavedEncrypted: return "Saved to authenticated-encrypted vault.";
        case Result::Deleted: return "Credential deleted.";
        case Result::WrongPassphrase: return "Unlock failed. Check passphrase.";
        case Result::Failed: return "Request failed. Check status before retrying.";
        case Result::Locked: return "Unlock the encrypted vault first.";
        case Result::StoreUnverified: return "Save uncertain; vault locked. Unlock to verify.";
    }
    return "Status unavailable.";
}
void place(lv_obj_t* object, int x, int y, int w, int h) {
    lv_obj_set_align(object, LV_ALIGN_TOP_LEFT);
    lv_obj_set_pos(object, x, y);
    lv_obj_set_size(object, w, h);
    lv_obj_set_style_pad_all(object, 0, 0);
    lv_obj_set_style_border_width(object, 0, 0);
    lv_obj_set_style_text_color(object, lv_color_hex(0xe5edf7), 0);
    lv_obj_remove_flag(object, LV_OBJ_FLAG_SCROLLABLE);
}
lv_obj_t* panel(lv_obj_t* parent, int x, int y, int w, int h) {
    auto* object = lv_obj_create(parent);
    place(object, x, y, w, h);
    lv_obj_set_style_radius(object, 0, 0);
    lv_obj_set_style_bg_color(object, lv_color_hex(0x080d16), 0);
    return object;
}
lv_obj_t* label(lv_obj_t* parent, const char* text, int y, int h, int x = 16, int w = 378) {
    auto* object = lv_label_create(parent);
    place(object, x, y, w, h);
    lv_label_set_long_mode(object, LV_LABEL_LONG_DOT);
    lv_label_set_text(object, text);
    return object;
}
lv_obj_t* button(lv_obj_t* parent, const char* text, int y, int x = 16, int w = 378) {
    auto* object = lv_button_create(parent);
    place(object, x, y, w, 48);
    lv_obj_set_style_bg_color(object, lv_color_hex(0x183343), 0);
    lv_obj_set_style_bg_color(object, lv_color_hex(0x171e26), LV_STATE_DISABLED);
    lv_obj_set_style_shadow_width(object, 0, 0);
    auto* text_object = label(object, text, 0, 20, 0, w - 8);
    lv_obj_set_style_text_align(text_object, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_center(text_object);
    return object;
}
void caption(lv_obj_t* object, const char* text) { lv_label_set_text(lv_obj_get_child(object, 0), text); }
void hide(lv_obj_t* object, bool hidden) {
    if (hidden) lv_obj_add_flag(object, LV_OBJ_FLAG_HIDDEN);
    else lv_obj_remove_flag(object, LV_OBJ_FLAG_HIDDEN);
}
void enable(lv_obj_t* object, bool enabled) {
    if (enabled) lv_obj_remove_state(object, LV_STATE_DISABLED);
    else lv_obj_add_state(object, LV_STATE_DISABLED);
}
bool valid_utf8(const char* text, std::size_t size) {
    for (std::size_t i = 0; i < size;) {
        const auto c = static_cast<unsigned char>(text[i]);
        if (c >= 32 && c <= 126) { ++i; continue; }
        const std::size_t width = c >= 0xc2 && c <= 0xdf ? 2 : c >= 0xe0 && c <= 0xef ? 3 :
                                  c >= 0xf0 && c <= 0xf4 ? 4 : 0;
        if (!width || size - i < width) return false;
        for (std::size_t j = 1; j < width; ++j)
            if ((static_cast<unsigned char>(text[i + j]) & 0xc0) != 0x80) return false;
        const auto second = static_cast<unsigned char>(text[i + 1]);
        if ((c == 0xe0 && second < 0xa0) || (c == 0xed && second >= 0xa0) ||
            (c == 0xf0 && second < 0x90) || (c == 0xf4 && second >= 0x90)) return false;
        i += width;
    }
    return true;
}
}

std::size_t View::Input::characters() const {
    std::size_t result = 0;
    for (std::size_t i = 0; i < length; ++i)
        if ((static_cast<unsigned char>(bytes[i]) & 0xc0) != 0x80) ++result;
    return result;
}
std::size_t View::Input::offset(std::size_t character) const {
    std::size_t count = 0;
    for (std::size_t i = 0; i < length; ++i)
        if ((static_cast<unsigned char>(bytes[i]) & 0xc0) != 0x80 && count++ == character) return i;
    return length;
}
bool View::Input::insert(std::size_t character, const char* text) {
    std::size_t n = 0;
    while (n < bytes.size() && text[n]) ++n;
    if (!n || n == bytes.size() || length + n >= capacity || !valid_utf8(text, n)) return false;
    const auto position = offset(character);
    std::memmove(bytes.data() + position + n, bytes.data() + position, length - position + 1);
    std::memcpy(bytes.data() + position, text, n);
    length += n;
    return true;
}
void View::Input::erase_before(std::size_t character) {
    if (!character) return;
    const auto start = offset(character - 1), end = offset(character), old_length = length;
    std::memmove(bytes.data() + start, bytes.data() + end, length - end + 1);
    length -= end - start;
    secure_clear(bytes.data() + length + 1, old_length - length);
}

View::View(lv_obj_t* parent, Actions actions) : actions_(actions) {
    root_ = panel(parent, 0, 0, 410, 502);
    lv_obj_add_event_cb(root_, event, LV_EVENT_DELETE, this);
    auto put = [this](Element id, lv_obj_t* object, bool clickable = false) {
        elements_[static_cast<std::size_t>(id)] = object;
        if (clickable) lv_obj_add_event_cb(object, event, LV_EVENT_CLICKED, this);
        return object;
    };
    put(Element::Header, label(root_, "Services and uploads", 8, 24));
    for (auto& page : pages_) page = panel(root_, 0, 40, 410, 402);
    auto page = [this](Page p) { return pages_[static_cast<std::size_t>(p)]; };
    put(Element::OpenServices, button(page(Page::Menu), "Services / encrypted vault", 44), true);
    put(Element::OpenNetwork, button(page(Page::Menu), "Home Wi-Fi network", 122), true);
    put(Element::OpenRuns, button(page(Page::Menu), "Runs / uploads", 200), true);
    put(Element::Wigle, button(page(Page::Services), "", 8), true);
    put(Element::Wardrift, button(page(Page::Services), "", 68), true);
    put(Element::Wdgwars, button(page(Page::Services), "", 128), true);
    put(Element::VaultAction, button(page(Page::Services), "", 194), true);
    put(Element::ServiceStatus, label(page(Page::Services), "", 264, 112));
    put(Element::NetworkStatus, label(page(Page::Network), "", 14, 58));
    put(Element::NetworkEdit, button(page(Page::Network), "Edit / replace home Wi-Fi", 100), true);
    put(Element::NetworkVault, button(page(Page::Network), "Services / vault controls", 176), true);
    label(page(Page::Network), "SSID and password stay masked.\nSaving never starts an upload.", 254, 76);
    put(Element::RunsNotice, label(page(Page::Runs), "", 4, 36));
    put(Element::SealLog, button(page(Page::Runs), "Stop / seal active logging", 42), true);
    auto* list = panel(page(Page::Runs), 16, 98, 378, 240);
    lv_obj_add_flag(list, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_scroll_dir(list, LV_DIR_VER);
    for (std::size_t i = 0; i < max_runs; ++i) {
        runs_[i] = button(list, "", static_cast<int>(i) * 60, 0, 366);
        lv_obj_add_event_cb(runs_[i], event, LV_EVENT_CLICKED, this);
    }
    put(Element::RunsPrevious, button(page(Page::Runs), "Previous", 348, 16, 108), true);
    put(Element::RunsNext, button(page(Page::Runs), "Next", 348, 286, 108), true);
    put(Element::RunsPage, label(page(Page::Runs), "", 360, 24, 136, 140));
    put(Element::RunTitle, label(page(Page::RunDetail), "", 4, 28));
    put(Element::Eligibility, label(page(Page::RunDetail), "", 36, 42));
    for (std::size_t i = 0; i < 3; ++i) {
        auto* check = provider_checks_[i] = lv_checkbox_create(page(Page::RunDetail));
        place(check, 16, 86 + static_cast<int>(i) * 58, 276, 48);
        lv_checkbox_set_text(check, providers[i]);
        lv_obj_add_event_cb(check, event, LV_EVENT_VALUE_CHANGED, this);
        provider_cancels_[i] = button(page(Page::RunDetail), "Stop all", 86 + static_cast<int>(i) * 58, 302, 92);
        lv_obj_add_event_cb(provider_cancels_[i], event, LV_EVENT_CLICKED, this);
    }
    put(Element::BeginUpload, button(page(Page::RunDetail), "Review upload destinations", 266), true);
    put(Element::RunResult, label(page(Page::RunDetail), "Choose destination(s). Upload requires confirmation.", 328, 64));
    put(Element::DeleteNotice, label(page(Page::ConfirmDelete), "", 24, 120));
    put(Element::DeleteConfirm, button(page(Page::ConfirmDelete), "Confirm delete", 174), true);
    put(Element::UploadNotice, label(page(Page::ConfirmUpload), "", 24, 148));
    put(Element::UploadConfirm, button(page(Page::ConfirmUpload), "Confirm upload", 194), true);
    editor_ = panel(root_, 0, 40, 410, 402);
    put(Element::Field1Name, label(editor_, "", 4, 22));
    put(Element::Field2Name, label(editor_, "", 80, 22));
    for (std::size_t i = 0; i < 2; ++i) {
        auto* input = put(i ? Element::Field2 : Element::Field1, lv_textarea_create(editor_));
        place(input, 16, i ? 106 : 30, 378, 44);
        lv_obj_set_style_bg_color(input, lv_color_hex(0x162231), 0);
        lv_textarea_set_one_line(input, true);
        lv_obj_set_height(input, 44);
        lv_obj_set_style_pad_top(input, 12, 0);
        lv_obj_set_style_pad_bottom(input, 12, 0);
        lv_textarea_set_password_show_time(input, 0);
        lv_textarea_set_password_bullet(input, "*");
        lv_textarea_set_password_mode(input, true);
        lv_textarea_set_text_selection(input, false);
        lv_obj_set_style_text_color(lv_textarea_get_label(input), lv_color_hex(0xe5edf7), LV_PART_MAIN);
        lv_obj_set_style_bg_color(input, lv_color_hex(0x37eccb), LV_PART_CURSOR);
        lv_textarea_set_max_length(input, 256);
        lv_obj_add_event_cb(input, event, LV_EVENT_INSERT, this);
        lv_obj_add_event_cb(input, event, LV_EVENT_FOCUSED, this);
        lv_obj_add_event_cb(input, event, LV_EVENT_CLICKED, this);
    }
    put(Element::StorageChoice, button(editor_, "", 164), true);
    put(Element::Option, button(editor_, "", 218), true);
    put(Element::Save, button(editor_, "Save / use credentials", 274), true);
    put(Element::Delete, button(editor_, "Delete credential", 328), true);
    put(Element::EditStatus, label(editor_, "", 380, 22));
    put(Element::Back, button(root_, "Back", 450, 16, 184), true);
    put(Element::Home, button(root_, "Home", 450, 212, 182), true);
    auto* keyboard = put(Element::Keyboard, lv_keyboard_create(root_));
    place(keyboard, 0, 250, 410, 194);
    lv_obj_set_style_bg_color(keyboard, lv_color_hex(0x080d16), LV_PART_MAIN);
    lv_obj_set_style_bg_color(keyboard, lv_color_hex(0x183343), LV_PART_ITEMS);
    lv_obj_set_style_text_color(keyboard, lv_color_hex(0xe5edf7), LV_PART_ITEMS);
    lv_obj_set_style_bg_color(keyboard, lv_color_hex(0x2a5368), LV_PART_ITEMS | LV_STATE_PRESSED);
    lv_obj_add_event_cb(keyboard, event, LV_EVENT_READY, this);
    lv_obj_add_event_cb(keyboard, event, LV_EVENT_CANCEL, this);
    lv_obj_update_layout(root_);
    render();
    switch_page(Page::Menu);
}
View::~View() {
    wipe_inputs();
    if (root_) lv_obj_delete(root_);
}
lv_obj_t* View::element(Element id) const {
    const auto i = static_cast<std::size_t>(id);
    return root_ && i < elements_.size() ? elements_[i] : nullptr;
}
lv_obj_t* View::run_button(std::size_t i) const { return root_ && i < max_runs ? runs_[i] : nullptr; }
lv_obj_t* View::provider_checkbox(Provider p) const {
    const auto i = static_cast<std::size_t>(p);
    return root_ && i < 3 ? provider_checks_[i] : nullptr;
}
lv_obj_t* View::provider_cancel(Provider p) const {
    const auto i = static_cast<std::size_t>(p);
    return root_ && i < 3 ? provider_cancels_[i] : nullptr;
}
bool View::input_empty() const { return inputs_[0].length == 0 && inputs_[1].length == 0; }
void View::wipe_inputs() {
    for (auto& input : inputs_) input.clear();
    secure_clear(mask_.data(), mask_.size());
    if (!root_) return;
    clearing_ = true;
    refreshing_ = true;
    lv_textarea_set_text(element(Element::Field1), "");
    lv_textarea_set_text(element(Element::Field2), "");
    refreshing_ = false;
    hide(element(Element::Keyboard), true);
    clearing_ = false;
}
void View::show(Page page) {
    if (!root_ || static_cast<std::size_t>(page) > static_cast<std::size_t>(Page::RunDetail)) return;
    wipe_inputs();
    switch_page(page);
}
void View::leave() {
    wipe_inputs();
    if (root_) switch_page(Page::Menu);
}
void View::switch_page(Page page) {
    page_ = page;
    for (std::size_t i = 0; i < pages_.size(); ++i) hide(pages_[i], i != static_cast<std::size_t>(page));
    hide(editor_, page != Page::Edit && page != Page::Passphrase);
    hide(element(Element::Keyboard), true);
    caption(element(Element::Back), page == Page::Edit || page == Page::Passphrase ||
            page == Page::ConfirmDelete || page == Page::ConfirmUpload ? "Cancel" : "Back");
    const char* title = page == Page::Services ? "Services / encrypted vault" :
        page == Page::Network ? "Home Wi-Fi network" : page == Page::Runs ? "Runs / uploads" :
        page == Page::RunDetail ? "Selected run / providers" : page == Page::Edit ? "Replace credentials" :
        page == Page::Passphrase ? (create_vault_ ? "Create encrypted vault" : "Unlock encrypted vault") :
        page == Page::ConfirmDelete ? "Confirm credential deletion" :
        page == Page::ConfirmUpload ? "Confirm selected upload" : "Services and uploads";
    lv_label_set_text(element(Element::Header), title);
}
void View::update(const Model& model) {
    const bool relocked = (model_.vault == Vault::Unlocked && model.vault != Vault::Unlocked) ||
                          (model_.secrets_entry_allowed && !model.secrets_entry_allowed);
    const auto old_runs_page = model_.runs_page;
    model_ = model;
    model_.run_count = std::min(model_.run_count, max_runs);
    model_.runs_pages = std::max<std::uint16_t>(1, model_.runs_pages);
    model_.runs_page = std::min<std::uint16_t>(model_.runs_page, model_.runs_pages - 1);
    for (auto& run : model_.runs) run.title.bytes.back() = '\0';
    if (root_) {
        if (relocked && (page_ == Page::Edit || page_ == Page::Passphrase)) {
            wipe_inputs();
            switch_page(Page::Services);
        }
        render();
        if (old_runs_page != model_.runs_page)
            lv_obj_scroll_to_y(lv_obj_get_parent(runs_[0]), 0, LV_ANIM_OFF);
    }
}
void View::error(const char* text) { lv_label_set_text(element(Element::EditStatus), text); }
void View::start_edit(Group group) {
    if (!model_.secrets_entry_allowed) return;
    wipe_inputs();
    group_ = group;
    return_page_ = group == Group::Network ? Page::Network : Page::Services;
    storage_ = model_.encrypted_storage_available ? Storage::EncryptedVault : Storage::RamOnly;
    option_ = group == Group::WiGLE && model_.wigle_donate;
    inputs_[0].capacity = group == Group::Network ? 33 : group == Group::WiGLE ? 129 : 257;
    inputs_[1].capacity = group == Group::Network ? 65 : 129;
    error("");
    switch_page(Page::Edit);
    render_editor();
}
void View::start_passphrase() {
    if (!model_.secrets_entry_allowed) return;
    wipe_inputs();
    create_vault_ = model_.vault == Vault::NotCreated;
    inputs_[0].capacity = inputs_[1].capacity = 129;
    return_page_ = Page::Services;
    error("");
    switch_page(Page::Passphrase);
    render_editor();
}
void View::render_editor() {
    const bool passphrase = page_ == Page::Passphrase;
    const bool two = passphrase ? create_vault_ : group_ == Group::WiGLE || group_ == Group::Network;
    lv_label_set_text(element(Element::Field1Name), passphrase ? "Vault passphrase (masked)" :
        group_ == Group::WiGLE ? "WiGLE API name (masked)" : group_ == Group::Wardrift ?
        "Wardrift API key (masked)" : group_ == Group::WDGWars ? "WDGWars API key (masked)" : "Home Wi-Fi SSID (masked)");
    lv_label_set_text(element(Element::Field2Name), passphrase ? "Repeat passphrase (masked)" :
        group_ == Group::WiGLE ? "WiGLE API token (masked)" : "Wi-Fi password / 64-hex PSK (masked)");
    hide(element(Element::Field2Name), !two); hide(element(Element::Field2), !two);
    hide(element(Element::StorageChoice), passphrase);
    hide(element(Element::Option), passphrase || (group_ != Group::WiGLE && group_ != Group::Network));
    hide(element(Element::Delete), passphrase);
    caption(element(Element::StorageChoice), storage_ == Storage::RamOnly ?
            "Use RAM only (tap to change)" : "Save in encrypted vault (tap)");
    caption(element(Element::Option), group_ == Group::WiGLE ?
            (option_ ? "WiGLE donate: On" : "WiGLE donate: Off") :
            (option_ ? "Open Wi-Fi: Yes (no password)" : "Open Wi-Fi: No"));
    caption(element(Element::Save), passphrase ? (create_vault_ ? "Create vault" : "Unlock vault") : "Save / use credentials");
    caption(element(Element::Delete), storage_ == Storage::RamOnly ? "Delete RAM credential" : "Delete saved credential");
}
const Run* View::selected_run() const {
    if (!run_selected_) return nullptr;
    for (std::size_t i = 0; i < model_.run_count; ++i) if (model_.runs[i].id == run_id_) return &model_.runs[i];
    return nullptr;
}
bool View::upload_eligible() const {
    const auto* run = selected_run();
    if (!run || !run->completed || !run->privacy_checked || run->check_pending ||
        !run->privacy_eligible || model_.logging_active ||
        !model_.groups[index(Group::Network)].usable || !provider_mask_) return false;
    for (std::size_t i = 0; i < 3; ++i) if ((provider_mask_ & (1u << i)) &&
        (!model_.groups[i].usable || busy(run->providers[i].state))) return false;
    return true;
}
void View::render() {
    char text[240];
    for (std::size_t i = 0; i < 3; ++i) {
        const auto state = model_.groups[i];
        std::snprintf(text, sizeof(text), "%s: %s%s", providers[i],
                      !state.known ? "locked / unknown" : state.configured ? "configured" : "not configured",
                      !state.known ? "" : state.configured && !state.usable ?
                      " / locked" : state.persisted ? " / saved" : " / RAM");
        caption(element(i == 0 ? Element::Wigle : i == 1 ? Element::Wardrift : Element::Wdgwars), text);
        enable(element(i == 0 ? Element::Wigle : i == 1 ? Element::Wardrift : Element::Wdgwars),
               model_.secrets_entry_allowed);
    }
    caption(element(Element::VaultAction), model_.vault == Vault::Unlocked ? "Lock encrypted vault" :
            model_.vault == Vault::Locked ? "Unlock encrypted vault" : "Create encrypted vault");
    enable(element(Element::VaultAction), model_.secrets_entry_allowed &&
           (model_.encrypted_storage_available || model_.vault == Vault::Unlocked));
    std::snprintf(text, sizeof(text), "%s\n%s", !model_.secrets_entry_allowed ?
        "Key entry disabled: private flash layout required." : !model_.encrypted_storage_available ?
        "Encrypted storage unavailable. RAM use only." : model_.vault == Vault::Locked ? "Vault locked. Watch remains usable." :
        model_.vault == Vault::Unlocked ? "Vault unlocked in RAM." : "No vault. RAM-only use is available.",
        result_text(model_.result));
    lv_label_set_text(element(Element::ServiceStatus), text);
    const auto network = model_.groups[index(Group::Network)];
    std::snprintf(text, sizeof(text), "Home Wi-Fi: %s%s\n%s",
                  !network.known ? "locked / unknown" : network.configured ? "configured" : "not configured",
                  network.configured && !network.usable ? " / locked" : "", result_text(model_.result));
    lv_label_set_text(element(Element::NetworkStatus), text);
    enable(element(Element::NetworkEdit), model_.secrets_entry_allowed);
    enable(element(Element::Save), model_.secrets_entry_allowed);
    lv_label_set_text(element(Element::RunsNotice), model_.logging_active ?
        "Active log: stop/seal before upload." : model_.run_count ? "Select a completed run." : "No completed runs on this page.");
    if (model_.notice.c_str()[0]) lv_label_set_text(element(Element::RunsNotice), model_.notice.c_str());
    hide(element(Element::SealLog), !model_.logging_active);
    for (std::size_t i = 0; i < max_runs; ++i) {
        hide(runs_[i], i >= model_.run_count);
        if (i >= model_.run_count) continue;
        caption(runs_[i], model_.runs[i].title.c_str());
        enable(runs_[i], model_.runs[i].completed);
    }
    enable(element(Element::RunsPrevious), model_.runs_page > 0);
    enable(element(Element::RunsNext), model_.runs_page + 1 < model_.runs_pages);
    std::snprintf(text, sizeof(text), "Page %u / %u", model_.runs_page + 1, model_.runs_pages);
    lv_label_set_text(element(Element::RunsPage), text);
    const auto* run = selected_run();
    lv_label_set_text(element(Element::RunTitle), run ? run->title.c_str() : "Selected run unavailable");
    lv_label_set_text(element(Element::Eligibility), !run ? "Select a run again." :
        !run->completed ? "Active/unsealed run cannot upload." : run->check_pending && model_.logging_active ?
        "Waiting: stop/seal active logging first." : run->check_pending ?
        "Checking archive and privacy eligibility..." : !run->privacy_checked ?
        "Select run to verify archive and privacy." : !run->privacy_eligible ?
        "Privacy policy excludes this run." : model_.logging_active ? "Stop/seal active logging before upload." :
        !model_.groups[index(Group::Network)].usable ? "Configure/unlock home Wi-Fi first." : "Completed run / privacy eligible.");
    for (std::size_t i = 0; i < 3; ++i) {
        const auto progress = run ? run->providers[i] : ProviderStatus{};
        const bool usable = run && run->completed && run->privacy_checked && !run->check_pending &&
            run->privacy_eligible && model_.groups[i].usable && !busy(progress.state);
        if (!usable) provider_mask_ &= static_cast<std::uint8_t>(~(1u << i));
        std::snprintf(text, sizeof(text), "%s: %s %u%%", providers[i],
            progress.state != UploadState::Idle ? upload_text(progress.state) :
            !model_.groups[i].usable ? (model_.groups[i].configured ? "locked" : "unconfigured") : upload_text(progress.state),
            std::min<unsigned>(progress.percent, 100));
        lv_checkbox_set_text(provider_checks_[i], text);
        enable(provider_checks_[i], usable);
        if (provider_mask_ & (1u << i)) lv_obj_add_state(provider_checks_[i], LV_STATE_CHECKED);
        else lv_obj_remove_state(provider_checks_[i], LV_STATE_CHECKED);
        enable(provider_cancels_[i], run && busy(progress.state));
    }
    enable(element(Element::BeginUpload), upload_eligible());
    enable(element(Element::UploadConfirm), upload_eligible());
    lv_label_set_text(element(Element::RunResult), model_.notice.c_str()[0] ?
        model_.notice.c_str() : "Choose destination(s). Upload requires confirmation.");
    enable(element(Element::DeleteConfirm), storage_ == Storage::RamOnly ||
           (model_.encrypted_storage_available && model_.vault == Vault::Unlocked));
    if (page_ == Page::Edit || page_ == Page::Passphrase) render_editor();
}
void View::refresh_mask(std::size_t input, std::size_t cursor) {
    mask_.fill(0);
    std::fill_n(mask_.begin(), inputs_[input].characters(), '*');
    refreshing_ = true;
    auto* field = element(input ? Element::Field2 : Element::Field1);
    // This text is masks only. Bypass LVGL's per-character input path while
    // replacing it, then restore the bound before handling the next key.
    lv_textarea_set_max_length(field, 0);
    lv_textarea_set_text(field, mask_.data());
    lv_textarea_set_max_length(field, 256);
    lv_textarea_set_cursor_pos(field, static_cast<int32_t>(cursor));
    refreshing_ = false;
}
void View::capture(std::size_t input, lv_event_t* e) {
    if (refreshing_ || clearing_) return;
    auto* field = lv_event_get_target_obj(e);
    if (!model_.secrets_entry_allowed) {
        lv_textarea_set_insert_replace(field, "");
        return;
    }
    if (page_ != Page::Edit && page_ != Page::Passphrase) {
        lv_textarea_set_insert_replace(field, "");
        return;
    }
    const auto* text = static_cast<const char*>(lv_event_get_param(e));
    auto cursor = std::min<std::size_t>(lv_textarea_get_cursor_pos(field), inputs_[input].characters());
    if (static_cast<unsigned char>(text[0]) == LV_KEY_DEL && text[1] == '\0') {
        inputs_[input].erase_before(cursor);
        inputs_[input].rejected = false;
        if (cursor) --cursor;
    } else {
        const auto before = inputs_[input].characters();
        inputs_[input].rejected = !inputs_[input].insert(cursor, text);
        if (inputs_[input].rejected) error("Input too long or invalid.");
        else cursor += inputs_[input].characters() - before;
    }
    refresh_mask(input, cursor);
    // Set AFTER nested masked insertion: LVGL's replacement pointer is global.
    lv_textarea_set_insert_replace(field, "");
}
bool View::prepare_submission(Command& command) {
    if (inputs_[0].rejected || inputs_[1].rejected) {
        error("Correct rejected input before saving.");
        return false;
    }
    if (page_ == Page::Passphrase) {
        if (!inputs_[0].length || (create_vault_ && (inputs_[0].length < 8 ||
            inputs_[0].length != inputs_[1].length ||
            std::memcmp(inputs_[0].bytes.data(), inputs_[1].bytes.data(), inputs_[0].length) != 0))) {
            error(create_vault_ ? "Use matching passphrases, 8+ bytes." : "Enter the passphrase.");
            return false;
        }
        command.kind = create_vault_ ? Kind::CreateVault : Kind::UnlockVault;
        std::memcpy(command.secret.passphrase.data(), inputs_[0].bytes.data(), inputs_[0].length);
        return true;
    }
    if (!inputs_[0].length || (group_ == Group::WiGLE && !inputs_[1].length)) {
        error("Required field is empty."); return false;
    }
    if (storage_ == Storage::EncryptedVault && (!model_.encrypted_storage_available || model_.vault != Vault::Unlocked)) {
        error("Unlock encrypted storage first."); return false;
    }
    if (group_ == Group::Network) {
        const auto length = inputs_[1].length;
        bool hex = length == 64;
        for (std::size_t i = 0; i < length && hex; ++i) {
            const auto c = inputs_[1].bytes[i];
            hex = (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F');
        }
        if ((option_ && length) || (!option_ && !((length >= 8 && length <= 63) || hex))) {
            error("Use 8-63 bytes, 64 hex, or Open."); return false;
        }
    }
    command.kind = Kind::EditSave;
    command.group = group_;
    command.storage = storage_;
    auto& credentials = command.secret.credentials;
    if (group_ == Group::WiGLE) {
        std::memcpy(credentials.wigle_name.data(), inputs_[0].bytes.data(), inputs_[0].length);
        std::memcpy(credentials.wigle_token.data(), inputs_[1].bytes.data(), inputs_[1].length);
        credentials.wigle_donate = option_;
    } else if (group_ == Group::Wardrift)
        std::memcpy(credentials.wardrift_key.data(), inputs_[0].bytes.data(), inputs_[0].length);
    else if (group_ == Group::WDGWars)
        std::memcpy(credentials.wdgwars_key.data(), inputs_[0].bytes.data(), inputs_[0].length);
    else {
        std::memcpy(credentials.wifi_ssid.data(), inputs_[0].bytes.data(), inputs_[0].length);
        std::memcpy(credentials.wifi_password.data(), inputs_[1].bytes.data(), inputs_[1].length);
    }
    if (!provisioning::valid(credentials)) {
        command.secret.clear();
        error("Invalid service credential format.");
        return false;
    }
    return true;
}
void View::event(lv_event_t* e) {
    auto* self = static_cast<View*>(lv_event_get_user_data(e));
    auto* target = lv_event_get_target_obj(e);
    const auto code = lv_event_get_code(e);
    if (code == LV_EVENT_DELETE && target == self->root_) {
        self->wipe_inputs();
        self->root_ = nullptr; self->elements_.fill(nullptr); self->pages_.fill(nullptr);
        self->runs_.fill(nullptr); self->provider_checks_.fill(nullptr); self->provider_cancels_.fill(nullptr);
        return;
    }
    if (!self->root_) return;
    for (std::size_t i = 0; i < 2; ++i) if (target == self->element(i ? Element::Field2 : Element::Field1)) {
        if (code == LV_EVENT_INSERT) { self->capture(i, e); return; }
        if ((code == LV_EVENT_FOCUSED || code == LV_EVENT_CLICKED) && lv_obj_is_visible(target)) {
            lv_keyboard_set_textarea(self->element(Element::Keyboard), target);
            hide(self->element(Element::Keyboard), false);
            return;
        }
    }
    if (!lv_obj_is_visible(target) || lv_obj_has_state(target, LV_STATE_DISABLED)) return;
    if (target == self->element(Element::Keyboard) && code == LV_EVENT_READY) {
        hide(target, true); return; // Explicit Save/Create/Unlock remains required.
    }
    if (target == self->element(Element::Keyboard) && code == LV_EVENT_CANCEL) {
        self->wipe_inputs(); self->switch_page(self->return_page_); return;
    }
    for (std::size_t i = 0; i < 3; ++i) if (target == self->provider_checks_[i] && code == LV_EVENT_VALUE_CHANGED) {
        if (lv_obj_has_state(target, LV_STATE_CHECKED)) self->provider_mask_ |= static_cast<std::uint8_t>(1u << i);
        else self->provider_mask_ &= static_cast<std::uint8_t>(~(1u << i));
        self->render(); return;
    }
    if (code != LV_EVENT_CLICKED) return;
    Command command;
    CommandWiper wipe{command};
    if (target == self->element(Element::Home)) {
        self->wipe_inputs(); command.kind = Kind::Home;
    } else if (target == self->element(Element::Back)) {
        if (self->page_ == Page::Edit || self->page_ == Page::Passphrase || self->page_ == Page::ConfirmDelete) {
            self->wipe_inputs(); self->switch_page(self->return_page_); return;
        }
        if (self->page_ == Page::ConfirmUpload) { self->switch_page(Page::RunDetail); return; }
        if (self->page_ == Page::RunDetail) { self->switch_page(Page::Runs); return; }
        self->wipe_inputs(); command.kind = Kind::BackSettings;
    } else if (target == self->element(Element::OpenServices) || target == self->element(Element::NetworkVault) ||
               target == self->element(Element::OpenNetwork) || target == self->element(Element::OpenRuns)) {
        const auto destination = target == self->element(Element::OpenNetwork) ? Page::Network :
                                 target == self->element(Element::OpenRuns) ? Page::Runs : Page::Services;
        self->show(destination); command.kind = Kind::Navigate; command.page = destination;
    } else if (target == self->element(Element::Wigle) || target == self->element(Element::Wardrift) ||
               target == self->element(Element::Wdgwars) || target == self->element(Element::NetworkEdit)) {
        self->start_edit(target == self->element(Element::Wigle) ? Group::WiGLE :
            target == self->element(Element::Wardrift) ? Group::Wardrift :
            target == self->element(Element::Wdgwars) ? Group::WDGWars : Group::Network);
        return;
    } else if (target == self->element(Element::VaultAction)) {
        if (self->model_.vault != Vault::Unlocked) { self->start_passphrase(); return; }
        self->wipe_inputs(); command.kind = Kind::LockVault;
    } else if (target == self->element(Element::StorageChoice)) {
        if (self->storage_ == Storage::EncryptedVault) self->storage_ = Storage::RamOnly;
        else if (self->model_.encrypted_storage_available && self->model_.vault == Vault::Unlocked)
            self->storage_ = Storage::EncryptedVault;
        else self->error("Create/unlock vault for encrypted save.");
        self->render_editor(); return;
    } else if (target == self->element(Element::Option)) {
        self->option_ = !self->option_; self->render_editor(); return;
    } else if (target == self->element(Element::Save)) {
        if (!self->prepare_submission(command)) return;
        self->wipe_inputs(); self->switch_page(self->return_page_);
    } else if (target == self->element(Element::Delete)) {
        char text[160];
        std::snprintf(text, sizeof(text), "Delete %s credentials from %s?\nThis does not upload or erase runs.",
                      groups[index(self->group_)], self->storage_ == Storage::RamOnly ? "RAM" : "encrypted vault");
        self->wipe_inputs();
        lv_label_set_text(self->element(Element::DeleteNotice), text);
        self->switch_page(Page::ConfirmDelete); return;
    } else if (target == self->element(Element::DeleteConfirm)) {
        command.kind = Kind::DeleteCredential; command.group = self->group_; command.storage = self->storage_;
        self->switch_page(self->return_page_);
    } else if (target == self->element(Element::SealLog)) command.kind = Kind::SealActiveLog;
    else if (target == self->element(Element::RunsPrevious) || target == self->element(Element::RunsNext)) {
        if ((target == self->element(Element::RunsPrevious) && !self->model_.runs_page) ||
            (target == self->element(Element::RunsNext) && self->model_.runs_page + 1 >= self->model_.runs_pages)) return;
        command.kind = Kind::RequestRunsPage;
        command.runs_page = static_cast<std::uint16_t>(self->model_.runs_page +
            (target == self->element(Element::RunsPrevious) ? -1 : 1));
    } else if (target == self->element(Element::BeginUpload)) {
        if (!self->upload_eligible()) return;
        char text[224];
        const auto* run = self->selected_run();
        std::snprintf(text, sizeof(text), "Upload completed run:\n%s\nDestinations:%s%s%s\nNetwork use requires confirmation.",
            run->title.c_str(), self->provider_mask_ & 1 ? " WiGLE" : "",
            self->provider_mask_ & 2 ? " Wardrift" : "", self->provider_mask_ & 4 ? " WDGWars" : "");
        lv_label_set_text(self->element(Element::UploadNotice), text);
        self->switch_page(Page::ConfirmUpload); return;
    } else if (target == self->element(Element::UploadConfirm)) {
        if (!self->upload_eligible()) return;
        command.kind = Kind::UploadConfirmed; command.run_id = self->run_id_; command.provider_mask = self->provider_mask_;
        self->switch_page(Page::RunDetail);
    } else {
        bool found = false;
        for (std::size_t i = 0; i < self->model_.run_count; ++i) if (target == self->runs_[i] && self->model_.runs[i].completed) {
            self->run_id_ = self->model_.runs[i].id; self->run_selected_ = true; self->provider_mask_ = 0;
            self->render(); self->switch_page(Page::RunDetail);
            command.kind = Kind::SelectRun; command.run_id = self->run_id_; found = true; break;
        }
        for (std::size_t i = 0; i < 3; ++i) if (target == self->provider_cancels_[i]) {
            const auto* run = self->selected_run();
            if (!run || !busy(run->providers[i].state)) return;
            command.kind = Kind::CancelUpload; command.run_id = run->id;
            command.provider_mask = static_cast<std::uint8_t>(1u << i); found = true; break;
        }
        if (!found) return;
    }
    const auto callback = self->actions_;
    if (callback.enqueue) callback.enqueue(callback.context, command);
}
}
