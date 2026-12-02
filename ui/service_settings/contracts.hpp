// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include "provisioning/credentials.hpp"
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string_view>

namespace service_settings {
inline void secure_clear(void* data, std::size_t size) {
    auto* p = static_cast<volatile unsigned char*>(data);
    while (size--) *p++ = 0;
}
template<std::size_t N> struct Text {
    std::array<char, N> bytes{};
    Text() = default;
    Text(std::string_view text) { assign(text); }
    void assign(std::string_view text) {
        const auto n = text.size() < N ? text.size() : N - 1;
        bytes.fill(0);
        if (n) std::memcpy(bytes.data(), text.data(), n);
    }
    const char* c_str() const { return bytes.data(); }
};
// Use the actual provisioning DTO, not a parallel binary or field-order contract.
using CredentialDto = provisioning::Credentials;
// Deliberately trivially copyable for fixed/RTOS queues. Every owning queue or
// consumer MUST clear its copy; the UI wipes its own submission temporary.
struct SecretPayload {
    CredentialDto credentials;
    std::array<char, 129> passphrase{};
    void clear() {
        credentials.clear();
        secure_clear(passphrase.data(), passphrase.size());
    }
};
using Provider = provisioning::Provider;
enum class Group : std::uint8_t { WiGLE, Wardrift, WDGWars, Network };
enum class Storage : std::uint8_t { RamOnly, EncryptedVault };
enum class Vault : std::uint8_t { NotCreated, Locked, Unlocked };
enum class Page : std::uint8_t { Menu, Services, Network, Runs, RunDetail, Edit, Passphrase, ConfirmDelete, ConfirmUpload };
enum class Result : std::uint8_t { Idle, Pending, SavedRam, SavedEncrypted, Deleted, WrongPassphrase, Failed, Locked, StoreUnverified };
enum class UploadState : std::uint8_t { Idle, Queued, Connecting, Uploading, Accepted, Duplicate, Rejected, Failed, Cancelled, Ambiguous };
struct GroupStatus {
    bool configured = false;
    bool persisted = false;
    bool usable = false;
    bool known = true;
};
struct ProviderStatus {
    UploadState state = UploadState::Idle;
    std::uint8_t percent = 0;
};
inline constexpr std::size_t max_runs = 8;
struct Run {
    std::uint64_t id = 0;
    Text<48> title;
    bool completed = false;
    bool privacy_eligible = false;
    bool privacy_checked = false;
    bool check_pending = false;
    std::array<ProviderStatus, 3> providers{};
};
// Status ONLY: never put credentials, passphrases, raw HTTP responses or tokens here.
struct Model {
    std::array<GroupStatus, 4> groups{};
    Vault vault = Vault::NotCreated;
    bool encrypted_storage_available = false;
    bool secrets_entry_allowed = true;
    bool wigle_donate = false;
    Result result = Result::Idle;
    bool logging_active = false;
    std::array<Run, max_runs> runs{};
    std::size_t run_count = 0;
    std::uint16_t runs_page = 0;
    std::uint16_t runs_pages = 1;
    Text<96> notice;
};
enum class Kind {
    BackSettings, Home, Navigate, EditSave, DeleteCredential, CreateVault, UnlockVault, LockVault,
    SelectRun, RequestRunsPage, SealActiveLog, UploadConfirmed, CancelUpload
};
struct Command {
    Kind kind = Kind::Home;
    Page page = Page::Menu;
    Group group = Group::WiGLE;
    Storage storage = Storage::RamOnly;
    std::uint64_t run_id = 0;
    std::uint16_t runs_page = 0;
    std::uint8_t provider_mask = 0; // bits0 WiGLE,1 Wardrift,2 WDGWars
    // Nonempty ONLY for EditSave/CreateVault/UnlockVault, never status/navigation.
    // EditSave is a SPARSE group edit: merge only group-selected fields into the
    // parent DTO; zero fields for other groups do NOT request their deletion.
    SecretPayload secret;
};
struct Actions {
    // Copy into a bounded queue; process/clear secret promptly after consumption.
    // The callback may delete the view. Context outlives the view.
    void (*enqueue)(void*, const Command&) = nullptr;
    void* context = nullptr;
};
}
