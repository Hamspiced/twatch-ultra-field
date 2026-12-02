// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include "provisioning/vault.hpp"
#include <type_traits>

namespace credential_session {
using provisioning::Credentials;
using provisioning::Crypto;
using provisioning::VaultBlob;
enum class Group : std::uint8_t { WiGLE, Wardrift, WDGWars, Network };
enum class Storage : std::uint8_t { RamOnly, EncryptedVault };
enum class Kind : std::uint8_t { Create, Unlock, Lock, Edit, Erase };
enum class ReadStatus : std::uint8_t { Missing, Ok, Error };
class BlobStore {
public:
    virtual ~BlobStore() = default;
    virtual ReadStatus load(VaultBlob&) = 0;
    virtual bool store(const VaultBlob&) = 0;
};
enum class Result : std::uint8_t {
    NotLoaded, LoadedEmpty, LoadedLocked, Created, Unlocked, Locked,
    SavedRam, SavedEncrypted, DeletedRam, DeletedEncrypted, InvalidCommand,
    InvalidCredentials, InvalidPassphrase, AuthenticationFailed, InvalidVault,
    CryptoUnavailable, StorageError, StoreUnverified, NoVault, AlreadyExists, NotUnlocked
};
struct GroupMetadata {
    bool configured = false;
    bool persisted = false;
    bool usable = false;
    bool ram_only = false;
};
struct Snapshot {
    bool initialized = false;
    bool has_vault = false;
    bool unlocked = false;
    bool persisted_known = false; // Boot-locked blob cannot reveal per-group presence.
    bool storage_uncertain = false;
    bool wigle_donate = false;
    std::array<GroupMetadata, 4> groups{};
    Result result = Result::NotLoaded;
};
struct Command {
    Kind kind = Kind::Lock;
    Group group = Group::WiGLE;
    Storage storage = Storage::RamOnly;
    std::uint32_t request_id = 0;
    Credentials fields;
    std::array<char, 129> passphrase{};
    void clear() noexcept { provisioning::secure_zero(this, sizeof(*this)); }
};
static_assert(std::is_trivially_copyable<Command>::value);
static_assert(std::is_trivially_copyable<Snapshot>::value);

// Single-threaded. Arduino actor serializes access; no passphrase is retained.
class Session {
public:
    Session(Crypto& crypto, BlobStore& store) : crypto_(crypto), store_(store) {}
    ~Session();
    Session(const Session&) = delete;
    Session& operator=(const Session&) = delete;
    Result load();
    Result execute(const Command&);
    // Seals EMPTY baseline, keeps existing explicit RAM overlays in runtime only.
    Result create(std::string_view passphrase);
    // Successful unlock preserves explicit RAM overlays; failed unlock wipes all
    // credentials/key. It always re-reads disk instead of trusting a stale cache.
    Result unlock(std::string_view passphrase);
    Result lock();
    // Encrypted edits start from the persisted baseline, NEVER the full runtime.
    // Unverified storage fails closed: wipes credentials/key and marks uncertainty.
    Result edit(Group group, Storage storage, const Credentials& sparse);
    Result erase(Group group, Storage storage);
    Snapshot snapshot() const;
    // Clears output on failure. Caller owns/wipes successful credential copies.
    // Locked sessions expose only groups explicitly configured for RAM-only use.
    bool copy_for_upload(Credentials& output) const;
private:
    static bool configured(const Credentials&, Group);
    static void merge(Credentials& target, Group, const Credentials& sparse);
    static void clear_group(Credentials&, Group);
    void wipe(bool forget_metadata);
    bool verified_store(const VaultBlob&);
    Result storage_failure();
    Result change(Group, Storage, const Credentials&, bool erase);
    Result finish(Result value) { result_ = value; return value; }
    void update_persisted_metadata();
    Crypto& crypto_;
    BlobStore& store_;
    Credentials runtime_;
    Credentials baseline_;
    provisioning::UnlockedKey key_;
    std::array<bool, 4> persisted_{};
    std::uint8_t ram_mask_ = 0;
    bool initialized_ = false, has_vault_ = false, persisted_known_ = false, uncertain_ = false;
    Result result_ = Result::NotLoaded;
};

// Exactly one private slot, not an RTOS queue. Caller holds its own mutex across
// put/take. take copies then zeroes the ENTIRE slot before releasing that mutex.
// Lock may replace/wipe a pending command; other commands never overwrite it.
class Mailbox {
public:
    Mailbox() { clear(); }
    ~Mailbox() { clear(); }
    bool put(const Command&);
    bool take(Command& output);
    bool pending() const { return pending_; }
    bool zeroed() const; // Boolean invariant only, never returns slot contents.
    void clear();
private:
    Command slot_{};
    bool pending_ = false;
};
}
