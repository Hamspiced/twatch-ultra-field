// SPDX-License-Identifier: GPL-3.0-only
#include "credential_session/session.hpp"
#include "openssl_crypto.hpp"
#include <algorithm>
#include <cstdlib>
#include <iostream>
#include <string>

// Values/expressions must never enter test failure output.
#define CHECK(x) do { if (!(x)) { std::cerr << "Session check failed at line " << __LINE__ << "\n"; std::exit(1); } } while (false)
using namespace credential_session;
namespace {
constexpr std::string_view phrase = "dummy-test-passphrase";
struct Crypto final : OpenSslCrypto {
    unsigned derives = 0, randoms = 0;
    bool fail_random = false, fail_derive = false;
    bool random(std::uint8_t* output, std::size_t size) override {
        ++randoms; return !fail_random && OpenSslCrypto::random(output, size);
    }
    bool derive(std::string_view value, const std::uint8_t* salt, std::size_t size,
                std::uint32_t iterations, provisioning::Key& key) override {
        ++derives;
        return !fail_derive && OpenSslCrypto::derive(value, salt, size, iterations, key);
    }
};
struct Store final : BlobStore {
    enum class Fault { None, WriteReject, WriteRejectCommitted, ReadError, ReadMismatch, ReadMissing };
    VaultBlob disk{};
    bool present = false, next_read = false, load_error = false;
    unsigned reads = 0, writes = 0;
    Fault fault = Fault::None;
    ReadStatus load(VaultBlob& output) override {
        ++reads; output.fill(0);
        if (load_error) return ReadStatus::Error;
        if (next_read) {
            next_read = false;
            if (fault == Fault::ReadError) return ReadStatus::Error;
            if (fault == Fault::ReadMissing) return ReadStatus::Missing;
            if (fault == Fault::ReadMismatch) { output = disk; output[100] ^= 1; return ReadStatus::Ok; }
        }
        if (!present) return ReadStatus::Missing;
        output = disk;
        return ReadStatus::Ok;
    }
    bool store(const VaultBlob& input) override {
        ++writes;
        if (fault == Fault::WriteReject) return false;
        disk = input; present = true; next_read = true;
        return fault != Fault::WriteRejectCommitted;
    }
};
Credentials group(Group group, std::string_view value) {
    Credentials c;
    switch (group) {
        case Group::WiGLE:
            CHECK(provisioning::set(c.wigle_name, "dummy-api-name"));
            CHECK(provisioning::set(c.wigle_token, value));
            c.wigle_donate = true; break;
        case Group::Wardrift: CHECK(provisioning::set(c.wardrift_key, value)); break;
        case Group::WDGWars: CHECK(provisioning::set(c.wdgwars_key, value)); break;
        case Group::Network:
            CHECK(provisioning::set(c.wifi_ssid, value));
            CHECK(provisioning::set(c.wifi_password, "dummy-password")); break;
    }
    return c;
}
bool empty(const Credentials& c) {
    return provisioning::text(c.wifi_ssid).empty() && provisioning::text(c.wifi_password).empty() &&
        provisioning::text(c.wigle_name).empty() && provisioning::text(c.wigle_token).empty() &&
        provisioning::text(c.wardrift_key).empty() && provisioning::text(c.wdgwars_key).empty() && !c.wigle_donate;
}
void disk_credentials(Store& store, Crypto& crypto, Credentials& output) {
    CHECK(provisioning::unlock(store.disk, phrase, crypto, output) == provisioning::VaultStatus::Ok);
}
void baseline_and_overlays() {
    Crypto crypto; Store store; Session session(crypto, store);
    Credentials output;
    CHECK(!session.copy_for_upload(output));
    CHECK(session.load() == Result::LoadedEmpty);
    auto ram = group(Group::Wardrift, "dummy-ram-key");
    CHECK(session.edit(Group::Wardrift, Storage::RamOnly, ram) == Result::SavedRam);
    CHECK(crypto.derives == 0 && store.writes == 0 && session.copy_for_upload(output));
    CHECK(session.create(phrase) == Result::Created); // Existing RAM is NOT persisted.
    CHECK(session.snapshot().groups[1].ram_only && !session.snapshot().groups[1].persisted);
    Credentials disk;
    disk_credentials(store, crypto, disk); CHECK(empty(disk)); disk.clear();
    auto wigle = group(Group::WiGLE, "dummy-persistent-token");
    CHECK(provisioning::set(wigle.wardrift_key, "dummy-unrelated-payload"));
    const auto derives_before_save = crypto.derives;
    CHECK(session.edit(Group::WiGLE, Storage::EncryptedVault, wigle) == Result::SavedEncrypted);
    CHECK(session.snapshot().wigle_donate);
    CHECK(crypto.derives == derives_before_save); // Existing unlocked key, fresh nonce only.
    CHECK(session.copy_for_upload(output));
    CHECK(provisioning::text(output.wardrift_key) == "dummy-ram-key");
    auto temporary_wigle = group(Group::WiGLE, "dummy-ram-token");
    CHECK(session.edit(Group::WiGLE, Storage::RamOnly, temporary_wigle) == Result::SavedRam);
    auto wdgwars = group(Group::WDGWars, "dummy-persistent-wars");
    const auto prior_nonce = store.disk;
    CHECK(session.edit(Group::WDGWars, Storage::EncryptedVault, wdgwars) == Result::SavedEncrypted);
    CHECK(!std::equal(prior_nonce.begin() + 32, prior_nonce.begin() + 44, store.disk.begin() + 32));
    disk_credentials(store, crypto, disk);
    CHECK(provisioning::text(disk.wigle_token) == "dummy-persistent-token");
    CHECK(provisioning::text(disk.wardrift_key).empty());
    CHECK(provisioning::text(disk.wdgwars_key) == "dummy-persistent-wars");
    CHECK(session.copy_for_upload(output) && provisioning::text(output.wigle_token) == "dummy-ram-token");
    disk.clear();
    CHECK(session.lock() == Result::Locked);
    CHECK(!session.snapshot().wigle_donate);
    {
        Session rebooted(crypto, store);
        CHECK(rebooted.load() == Result::LoadedLocked);
        CHECK(!rebooted.snapshot().persisted_known && !rebooted.snapshot().unlocked);
        CHECK(!rebooted.copy_for_upload(output) && empty(output));
    }
    CHECK(!session.copy_for_upload(output) && empty(output));
    CHECK(!session.snapshot().unlocked && session.snapshot().groups[0].persisted);
    CHECK(session.edit(Group::WiGLE, Storage::EncryptedVault, wigle) == Result::NotUnlocked);
    auto wifi = group(Group::Network, "dummy-ram-network");
    CHECK(session.edit(Group::Network, Storage::RamOnly, wifi) == Result::SavedRam);
    CHECK(session.unlock(phrase) == Result::Unlocked);
    CHECK(session.snapshot().wigle_donate);
    CHECK(session.copy_for_upload(output) && provisioning::text(output.wifi_ssid) == "dummy-ram-network");
    crypto.fail_derive = true;
    CHECK(session.unlock(phrase) == Result::CryptoUnavailable);
    CHECK(!session.copy_for_upload(output) && empty(output));
    crypto.fail_derive = false;
    CHECK(session.edit(Group::Network, Storage::RamOnly, wifi) == Result::SavedRam);
    CHECK(session.unlock(phrase) == Result::Unlocked);
    CHECK(session.snapshot().groups[3].ram_only && !session.snapshot().groups[3].persisted);
    CHECK(session.edit(Group::Wardrift, Storage::EncryptedVault, ram) == Result::SavedEncrypted);
    disk_credentials(store, crypto, disk);
    CHECK(provisioning::text(disk.wifi_ssid).empty()); // Unrelated RAM network never leaked.
    CHECK(provisioning::text(disk.wardrift_key) == "dummy-ram-key");
    disk.clear();
    CHECK(session.erase(Group::WiGLE, Storage::RamOnly) == Result::DeletedRam);
    CHECK(session.unlock(phrase) == Result::Unlocked);
    CHECK(session.copy_for_upload(output) && provisioning::text(output.wigle_token).empty()); // RAM deletion overlay
    CHECK(session.erase(Group::WDGWars, Storage::EncryptedVault) == Result::DeletedEncrypted);
    disk_credentials(store, crypto, disk);
    CHECK(provisioning::text(disk.wdgwars_key).empty());
    CHECK(!provisioning::text(disk.wigle_token).empty());
    disk.clear();
    CHECK(session.unlock("dummy-wrong-passphrase") == Result::AuthenticationFailed);
    CHECK(!session.copy_for_upload(output) && empty(output) && !session.snapshot().unlocked);
    for (const auto& metadata : session.snapshot().groups) CHECK(!metadata.usable && !metadata.ram_only);
    ram.clear(); wigle.clear(); temporary_wigle.clear(); wdgwars.clear(); wifi.clear(); output.clear();
}
void failures() {
    Crypto crypto; Store store; Session session(crypto, store);
    CHECK(session.create(phrase) == Result::NotLoaded);
    CHECK(session.load() == Result::LoadedEmpty);
    CHECK(session.create("short") == Result::InvalidPassphrase);
    CHECK(session.create(phrase) == Result::Created);
    CHECK(session.create(phrase) == Result::AlreadyExists);
    auto credentials = group(Group::WiGLE, "dummy-token");
    CHECK(session.edit(static_cast<Group>(255), Storage::RamOnly, credentials) == Result::InvalidCommand);
    CHECK(session.edit(Group::WiGLE, static_cast<Storage>(255), credentials) == Result::InvalidCommand);
    Credentials invalid;
    CHECK(provisioning::set(invalid.wigle_name, "dummy-incomplete"));
    CHECK(session.edit(Group::WiGLE, Storage::EncryptedVault, invalid) == Result::InvalidCredentials);
    const auto prior_disk = store.disk;
    crypto.fail_random = true;
    CHECK(session.edit(Group::WiGLE, Storage::EncryptedVault, credentials) == Result::CryptoUnavailable);
    CHECK(store.disk == prior_disk && session.snapshot().unlocked);
    crypto.fail_random = false;
    for (const auto fault : {Store::Fault::WriteReject, Store::Fault::WriteRejectCommitted,
                            Store::Fault::ReadError, Store::Fault::ReadMismatch, Store::Fault::ReadMissing}) {
        store.fault = fault;
        CHECK(session.edit(Group::WiGLE, Storage::EncryptedVault, credentials) == Result::StoreUnverified);
        CHECK(session.snapshot().storage_uncertain && !session.snapshot().unlocked);
        Credentials output = credentials;
        CHECK(!session.copy_for_upload(output) && empty(output));
        CHECK(session.edit(Group::WiGLE, Storage::EncryptedVault, credentials) == Result::NotUnlocked);
        store.fault = Store::Fault::None; store.next_read = false;
        CHECK(session.unlock(phrase) == Result::Unlocked); // Explicit re-read/auth after ambiguous write.
        output.clear();
    }
    store.disk[100] ^= 1;
    CHECK(session.unlock(phrase) == Result::AuthenticationFailed);
    Credentials output = credentials;
    CHECK(!session.copy_for_upload(output) && empty(output));
    store.disk[0] ^= 1;
    const auto derives = crypto.derives;
    CHECK(session.unlock(phrase) == Result::InvalidVault && crypto.derives == derives);
    store.load_error = true;
    CHECK(session.load() == Result::StorageError);
    CHECK(session.edit(Group::WiGLE, Storage::RamOnly, credentials) == Result::SavedRam);
    CHECK(session.copy_for_upload(output)); // Explicit RAM after a storage failure is allowed.
    CHECK(session.create(phrase) == Result::StorageError);
    output.clear(); invalid.clear(); credentials.clear();
    Store create_store; Session create_session(crypto, create_store);
    CHECK(create_session.load() == Result::LoadedEmpty);
    create_store.fault = Store::Fault::WriteRejectCommitted;
    CHECK(create_session.create(phrase) == Result::StoreUnverified);
    create_store.fault = Store::Fault::None; create_store.next_read = false;
    CHECK(create_session.unlock(phrase) == Result::Unlocked);
    CHECK(create_session.copy_for_upload(output) && empty(output)); // The created vault was EMPTY.
    create_session.lock(); output.clear();
}
void mailbox() {
    Mailbox mailbox;
    CHECK(mailbox.zeroed() && !mailbox.pending());
    Command command;
    command.kind = Kind::Unlock; command.request_id = 7;
    CHECK(provisioning::set(command.passphrase, phrase));
    command.fields = group(Group::Wardrift, "dummy-unneeded-field");
    CHECK(mailbox.put(command));
    Command output;
    CHECK(mailbox.take(output) && output.request_id == 7 && empty(output.fields));
    CHECK(provisioning::text(output.passphrase) == phrase);
    CHECK(mailbox.zeroed() && !mailbox.pending());
    output.clear();
    CHECK(!mailbox.take(output) && empty(output.fields) && provisioning::text(output.passphrase).empty());
    CHECK(mailbox.put(command));
    CHECK(!mailbox.put(command));
    command.kind = Kind::Lock; command.request_id = 8;
    CHECK(mailbox.put(command)); // Pending passphrase overwritten and wiped under actor mutex.
    CHECK(mailbox.take(output) && output.kind == Kind::Lock && output.request_id == 8);
    CHECK(empty(output.fields) && provisioning::text(output.passphrase).empty() && mailbox.zeroed());
    command.kind = Kind::Edit;
    command.fields = group(Group::WDGWars, "dummy-mailbox-key");
    CHECK(mailbox.put(command) && mailbox.take(output));
    CHECK(!provisioning::text(output.fields.wdgwars_key).empty() && provisioning::text(output.passphrase).empty());
    CHECK(mailbox.zeroed());
    command.clear(); output.clear();
    static_assert(sizeof(Snapshot) <= 64);
}
}
int main() {
    baseline_and_overlays();
    failures();
    mailbox();
    std::cout << "Real-crypto baseline/RAM isolation, verified-store failures, lock/auth clearing and mailbox hygiene passed\n";
}
