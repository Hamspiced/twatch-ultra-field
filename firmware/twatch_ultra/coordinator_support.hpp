// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include "core/credential_session/session.hpp"
#include "core/upload_flow/flow.hpp"
#include "ui/service_settings/contracts.hpp"
#include <array>
#include <variant>

namespace corrective::detail {
template<class Variant, std::size_t N, void (*Wipe)(Variant&)> class ClearingQueue {
    static_assert(N > 0);
public:
    ~ClearingQueue() { clear(); }
    bool full() const { return count_ == N; }
    std::size_t size() const { return count_; }
    template<class T> bool push(const T& value) {
        if (full()) return false;
        auto& slot = slots_[(head_ + count_) % N];
        Wipe(slot);
        slot.template emplace<T>(value);
        ++count_;
        return true;
    }
    bool pop(Variant& output) {
        if (!count_) return false;
        Wipe(output);
        output = slots_[head_];
        Wipe(slots_[head_]);
        slots_[head_].template emplace<0>();
        head_ = (head_ + 1) % N;
        --count_;
        return true;
    }
    void clear() {
        for (auto& slot : slots_) { Wipe(slot); slot.template emplace<0>(); }
        head_ = count_ = 0;
    }
private:
    std::array<Variant,N> slots_{};
    std::size_t head_ = 0, count_ = 0;
};
class UploadEpisode {
public:
    bool begin(std::uint32_t operation_id) {
        expected_id_ = operation_id;
        seen_ = matched_active_ = false;
        return operation_id != 0;
    }
    bool matches(const field::upload_flow::View& view) const {
        return expected_id_ != 0 && view.operation_id == expected_id_;
    }
    void observe(const field::upload_flow::View& view) {
        if (!matches(view)) return;
        seen_ = true;
        matched_active_ = !view.resources_released && active_state(view.state);
    }
    bool seen() const { return seen_; }
    bool may_ack(bool physically_idle) const {
        return expected_id_ != 0 && seen_ && matched_active_ && physically_idle;
    }
    bool complete(const field::upload_flow::View& view, bool pause_requested) const {
        // Cancellation can finish before the first worker publication. The
        // matching request ID, not a prior busy snapshot, is freshness proof.
        return matches(view) && terminal_state(view.state) &&
            view.resources_released && !pause_requested;
    }
    void clear() { expected_id_ = 0; seen_ = matched_active_ = false; }
private:
    static bool terminal_state(field::upload_flow::State state) {
        using S = field::upload_flow::State;
        return state == S::done || state == S::failed || state == S::cancelled;
    }
    static bool active_state(field::upload_flow::State state) {
        using S = field::upload_flow::State;
        switch (state) {
        case S::quiescing: case S::sealing: case S::acquiring: case S::listing:
        case S::preparing: case S::connecting: case S::resolving: case S::uploading:
        case S::releasing: return true;
        default: return false;
        }
    }
    std::uint32_t expected_id_ = 0;
    bool seen_ = false, matched_active_ = false;
};
inline service_settings::Result vault_result(credential_session::Result value) {
    namespace cs = credential_session;
    namespace ss = service_settings;
    switch (value) {
    case cs::Result::Created: case cs::Result::SavedEncrypted: return ss::Result::SavedEncrypted;
    case cs::Result::SavedRam: return ss::Result::SavedRam;
    case cs::Result::DeletedRam: case cs::Result::DeletedEncrypted: return ss::Result::Deleted;
    case cs::Result::AuthenticationFailed: return ss::Result::WrongPassphrase;
    case cs::Result::Locked: case cs::Result::NotUnlocked: return ss::Result::Locked;
    case cs::Result::StoreUnverified: return ss::Result::StoreUnverified;
    case cs::Result::NotLoaded: case cs::Result::LoadedEmpty: case cs::Result::LoadedLocked:
    case cs::Result::Unlocked: return ss::Result::Idle;
    default: return ss::Result::Failed;
    }
}
inline service_settings::UploadState receipt_state(field::upload_flow::ReceiptState value,
                                                    const field::upload::Outcome* outcome = nullptr) {
    namespace uf = field::upload_flow;
    namespace ss = service_settings;
    if ((outcome && outcome->delivery_ambiguous) || value == uf::ReceiptState::ambiguous ||
        value == uf::ReceiptState::started) return ss::UploadState::Ambiguous;
    switch (value) {
    case uf::ReceiptState::accepted: return ss::UploadState::Accepted;
    case uf::ReceiptState::duplicate: return ss::UploadState::Duplicate;
    case uf::ReceiptState::cancelled: return ss::UploadState::Cancelled;
    case uf::ReceiptState::failed:
        return outcome && outcome->failure == field::upload::Failure::rejected
            ? ss::UploadState::Rejected : ss::UploadState::Failed;
    default: return ss::UploadState::Ambiguous;
    }
}
inline bool active_upload_state(service_settings::UploadState value) {
    using S = service_settings::UploadState;
    return value == S::Queued || value == S::Connecting || value == S::Uploading;
}
} // namespace corrective::detail
