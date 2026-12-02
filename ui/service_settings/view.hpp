// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include "contracts.hpp"
#include <lvgl.h>

namespace service_settings {
enum class Element : std::size_t {
    Header, OpenServices, OpenNetwork, OpenRuns, Wigle, Wardrift, Wdgwars, VaultAction,
    ServiceStatus, NetworkStatus, NetworkEdit, NetworkVault, RunsNotice, SealLog,
    RunsPrevious, RunsNext, RunsPage, RunTitle, Eligibility, BeginUpload, RunResult,
    Field1Name, Field2Name, Field1, Field2, StorageChoice, Option, Save, Delete,
    EditStatus, DeleteNotice, DeleteConfirm, UploadNotice, UploadConfirm, Keyboard,
    Back, Home, Count
};
class View {
public:
    explicit View(lv_obj_t* parent, Actions actions = {});
    ~View();
    View(const View&) = delete;
    View& operator=(const View&) = delete;
    View(View&&) = delete;
    View& operator=(View&&) = delete;
    void update(const Model& model);
    // Integration hooks: parent Settings buttons call show(Services/Network/Runs).
    // Leaving any entry page discards and wipes pending input.
    void show(Page page);
    // Parent calls before hiding/preempting this view or entering sleep.
    void leave();
    Page page() const { return page_; }
    lv_obj_t* root() const { return root_; }
    // Field handles are keyboard targets, NOT plaintext storage. Never prefill
    // via lv_textarea_set_text; only user add_char/add_text insertion is supported.
    lv_obj_t* element(Element id) const;
    lv_obj_t* run_button(std::size_t index) const;
    lv_obj_t* provider_checkbox(Provider provider) const;
    lv_obj_t* provider_cancel(Provider provider) const;
    bool input_empty() const;
private:
    struct Input {
        std::array<char, 257> bytes{};
        std::size_t length = 0;
        std::size_t capacity = 257;
        bool rejected = false;
        void clear() { secure_clear(bytes.data(), bytes.size()); length = 0; rejected = false; }
        std::size_t characters() const;
        std::size_t offset(std::size_t character) const;
        bool insert(std::size_t character, const char* text);
        void erase_before(std::size_t character);
    };
    static void event(lv_event_t* event);
    void render();
    void render_editor();
    void start_edit(Group group);
    void start_passphrase();
    void wipe_inputs();
    void refresh_mask(std::size_t input, std::size_t cursor);
    void capture(std::size_t input, lv_event_t* event);
    void switch_page(Page page);
    void error(const char* message);
    const Run* selected_run() const;
    bool upload_eligible() const;
    bool prepare_submission(Command& command);
    lv_obj_t* root_ = nullptr;
    std::array<lv_obj_t*, 9> pages_{};
    std::array<lv_obj_t*, static_cast<std::size_t>(Element::Count)> elements_{};
    std::array<lv_obj_t*, max_runs> runs_{};
    std::array<lv_obj_t*, 3> provider_checks_{};
    std::array<lv_obj_t*, 3> provider_cancels_{};
    lv_obj_t* editor_ = nullptr; // Shared fixed editor, parented to root.
    std::array<Input, 2> inputs_{};
    std::array<char, 257> mask_{};
    bool refreshing_ = false;
    bool clearing_ = false;
    bool create_vault_ = false;
    bool option_ = false;
    Model model_;
    Actions actions_;
    Page page_ = Page::Menu;
    Page return_page_ = Page::Services;
    Group group_ = Group::WiGLE;
    Storage storage_ = Storage::RamOnly;
    std::uint64_t run_id_ = 0;
    bool run_selected_ = false;
    std::uint8_t provider_mask_ = 0;
};
}
