// SPDX-License-Identifier: GPL-3.0-only
#include "session.hpp"
#include <algorithm>

namespace credential_session {
namespace {
template<class T> struct Wipe {
    T& value;
    ~Wipe() { provisioning::secure_zero(&value, sizeof(value)); }
};
bool valid_group(Group group) { return static_cast<unsigned>(group) < 4; }
bool valid_storage(Storage storage) { return static_cast<unsigned>(storage) < 2; }
Result crypto_result(provisioning::VaultStatus status) {
    switch (status) {
        case provisioning::VaultStatus::Ok: return Result::Unlocked;
        case provisioning::VaultStatus::InvalidCredentials: return Result::InvalidCredentials;
        case provisioning::VaultStatus::InvalidPassphrase: return Result::InvalidPassphrase;
        case provisioning::VaultStatus::InvalidFormat: return Result::InvalidVault;
        case provisioning::VaultStatus::CryptoUnavailable: return Result::CryptoUnavailable;
        case provisioning::VaultStatus::AuthenticationFailed: return Result::AuthenticationFailed;
    }
    return Result::CryptoUnavailable;
}
}
Session::~Session() { wipe(true); }
bool Session::configured(const Credentials& credentials, Group group) {
    if (group == Group::Network) return provisioning::network_configured(credentials);
    return valid_group(group) && provisioning::configured(credentials, static_cast<provisioning::Provider>(group));
}
void Session::merge(Credentials& target, Group group, const Credentials& sparse) {
    switch (group) {
        case Group::WiGLE:
            provisioning::set(target.wigle_name, provisioning::text(sparse.wigle_name));
            provisioning::set(target.wigle_token, provisioning::text(sparse.wigle_token));
            target.wigle_donate = sparse.wigle_donate;
            break;
        case Group::Wardrift: provisioning::set(target.wardrift_key, provisioning::text(sparse.wardrift_key)); break;
        case Group::WDGWars: provisioning::set(target.wdgwars_key, provisioning::text(sparse.wdgwars_key)); break;
        case Group::Network:
            provisioning::set(target.wifi_ssid, provisioning::text(sparse.wifi_ssid));
            provisioning::set(target.wifi_password, provisioning::text(sparse.wifi_password));
            break;
    }
}
void Session::clear_group(Credentials& target, Group group) {
    Credentials empty;
    merge(target, group, empty);
}
void Session::wipe(bool forget_metadata) {
    runtime_.clear(); baseline_.clear(); key_.clear(); ram_mask_ = 0;
    if (forget_metadata) { persisted_.fill(false); persisted_known_ = false; }
}
void Session::update_persisted_metadata() {
    for (unsigned i = 0; i < 4; ++i) persisted_[i] = configured(baseline_, static_cast<Group>(i));
    persisted_known_ = true;
}
Result Session::load() {
    wipe(true);
    initialized_ = true;
    VaultBlob blob{}; Wipe<VaultBlob> wipe_blob{blob};
    const auto status = store_.load(blob);
    uncertain_ = status == ReadStatus::Error;
    has_vault_ = status != ReadStatus::Missing;
    if (status == ReadStatus::Error) return finish(Result::StorageError);
    if (status == ReadStatus::Missing) {
        persisted_known_ = true;
        return finish(Result::LoadedEmpty);
    }
    return finish(Result::LoadedLocked);
}
bool Session::verified_store(const VaultBlob& candidate) {
    if (!store_.store(candidate)) return false;
    VaultBlob check{}; Wipe<VaultBlob> wipe_check{check};
    return store_.load(check) == ReadStatus::Ok && check == candidate;
}
Result Session::storage_failure() {
    // The write may have committed despite a failed readback: never continue
    // using a stale baseline/key or reclassify the attempted save as RAM-only.
    wipe(true); uncertain_ = true; has_vault_ = true;
    return finish(Result::StoreUnverified);
}
Result Session::create(std::string_view phrase) {
    if (!initialized_) return finish(Result::NotLoaded);
    if (uncertain_) return finish(Result::StorageError);
    if (has_vault_) return finish(Result::AlreadyExists);
    Credentials empty;
    VaultBlob blob{}; Wipe<VaultBlob> wipe_blob{blob};
    provisioning::UnlockedKey key; Wipe<provisioning::UnlockedKey> wipe_key{key};
    const auto status = provisioning::seal(empty, phrase, crypto_, blob, &key);
    if (status != provisioning::VaultStatus::Ok) return finish(crypto_result(status));
    if (!verified_store(blob)) return storage_failure();
    baseline_ = empty;
    key_ = key;
    has_vault_ = true; uncertain_ = false;
    update_persisted_metadata();
    return finish(Result::Created);
}
Result Session::unlock(std::string_view phrase) {
    if (!initialized_) return finish(Result::NotLoaded);
    // Retain explicit RAM overlays only after successful authentication.
    Credentials ram = runtime_; Wipe<Credentials> wipe_ram{ram};
    const auto mask = ram_mask_;
    wipe(false);
    VaultBlob blob{}; Wipe<VaultBlob> wipe_blob{blob};
    const auto read = store_.load(blob);
    if (read == ReadStatus::Missing) {
        has_vault_ = false; uncertain_ = false; persisted_.fill(false); persisted_known_ = true;
        return finish(Result::NoVault);
    }
    has_vault_ = true;
    if (read == ReadStatus::Error) {
        uncertain_ = true; persisted_.fill(false); persisted_known_ = false;
        return finish(Result::StorageError);
    }
    Credentials decoded; Wipe<Credentials> wipe_decoded{decoded};
    provisioning::UnlockedKey key; Wipe<provisioning::UnlockedKey> wipe_key{key};
    const auto status = provisioning::unlock(blob, phrase, crypto_, decoded, &key);
    if (status != provisioning::VaultStatus::Ok) return finish(crypto_result(status));
    baseline_ = decoded; runtime_ = decoded; key_ = key; uncertain_ = false;
    for (unsigned i = 0; i < 4; ++i) if (mask & (1u << i)) merge(runtime_, static_cast<Group>(i), ram);
    ram_mask_ = mask;
    update_persisted_metadata();
    return finish(Result::Unlocked);
}
Result Session::lock() { wipe(false); return finish(Result::Locked); }
Result Session::change(Group group, Storage storage, const Credentials& sparse, bool erase_value) {
    if (!initialized_) return finish(Result::NotLoaded);
    if (!valid_group(group) || !valid_storage(storage)) return finish(Result::InvalidCommand);
    if (!provisioning::valid(sparse)) return finish(Result::InvalidCredentials);
    if (storage == Storage::EncryptedVault && (!key_.valid || uncertain_)) return finish(Result::NotUnlocked);
    Credentials runtime = runtime_; Wipe<Credentials> wipe_runtime{runtime};
    if (erase_value) clear_group(runtime, group); else merge(runtime, group, sparse);
    if (!provisioning::valid(runtime) || (!erase_value && !configured(runtime, group)))
        return finish(Result::InvalidCredentials);
    const auto bit = static_cast<std::uint8_t>(1u << static_cast<unsigned>(group));
    if (storage == Storage::RamOnly) {
        runtime_ = runtime;
        ram_mask_ |= bit;
        return finish(erase_value ? Result::DeletedRam : Result::SavedRam);
    }
    Credentials persistent = baseline_; Wipe<Credentials> wipe_persistent{persistent};
    if (erase_value) clear_group(persistent, group); else merge(persistent, group, sparse);
    VaultBlob blob{}; Wipe<VaultBlob> wipe_blob{blob};
    const auto status = provisioning::reseal(persistent, key_, crypto_, blob);
    if (status != provisioning::VaultStatus::Ok) return finish(crypto_result(status));
    if (!verified_store(blob)) return storage_failure();
    baseline_ = persistent; runtime_ = runtime; ram_mask_ &= static_cast<std::uint8_t>(~bit);
    update_persisted_metadata();
    return finish(erase_value ? Result::DeletedEncrypted : Result::SavedEncrypted);
}
Result Session::edit(Group group, Storage storage, const Credentials& sparse) { return change(group, storage, sparse, false); }
Result Session::erase(Group group, Storage storage) { Credentials empty; return change(group, storage, empty, true); }
Result Session::execute(const Command& command) {
    switch (command.kind) {
        case Kind::Create: return create(provisioning::text(command.passphrase));
        case Kind::Unlock: return unlock(provisioning::text(command.passphrase));
        case Kind::Lock: return lock();
        case Kind::Edit: return edit(command.group, command.storage, command.fields);
        case Kind::Erase: return erase(command.group, command.storage);
    }
    return finish(Result::InvalidCommand);
}
Snapshot Session::snapshot() const {
    Snapshot out;
    out.initialized = initialized_; out.has_vault = has_vault_; out.unlocked = key_.valid;
    out.persisted_known = persisted_known_; out.storage_uncertain = uncertain_; out.result = result_;
    out.wigle_donate = runtime_.wigle_donate;
    for (unsigned i = 0; i < 4; ++i) {
        auto& group = out.groups[i];
        group.usable = configured(runtime_, static_cast<Group>(i));
        group.persisted = persisted_known_ && persisted_[i];
        group.configured = group.usable || group.persisted;
        group.ram_only = group.usable && (ram_mask_ & (1u << i));
    }
    return out;
}
bool Session::copy_for_upload(Credentials& output) const {
    output.clear();
    if (!initialized_ || (!key_.valid && !ram_mask_)) return false;
    if (!provisioning::valid(runtime_)) return false;
    bool any = key_.valid;
    for (unsigned i = 0; i < 4; ++i) any = any || configured(runtime_, static_cast<Group>(i));
    if (!any) return false;
    output = runtime_;
    return true;
}
bool Mailbox::put(const Command& command) {
    if (static_cast<unsigned>(command.kind) > static_cast<unsigned>(Kind::Erase) ||
        (pending_ && command.kind != Kind::Lock)) return false;
    slot_.clear();
    slot_.kind = command.kind; slot_.group = command.group; slot_.storage = command.storage;
    slot_.request_id = command.request_id;
    if (command.kind == Kind::Create || command.kind == Kind::Unlock) slot_.passphrase = command.passphrase;
    else if (command.kind == Kind::Edit) slot_.fields = command.fields;
    pending_ = true;
    return true;
}
bool Mailbox::take(Command& output) {
    output.clear();
    if (!pending_) return false;
    output = slot_;
    slot_.clear(); pending_ = false;
    return true;
}
bool Mailbox::zeroed() const {
    const auto* bytes = reinterpret_cast<const unsigned char*>(&slot_);
    for (std::size_t i = 0; i < sizeof(slot_); ++i) if (bytes[i]) return false;
    return true;
}
void Mailbox::clear() { slot_.clear(); pending_ = false; }
}
