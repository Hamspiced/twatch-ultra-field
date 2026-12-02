// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include "wardrive_upload/upload.hpp"
#include "provisioning/credentials.hpp"

namespace field::upload_flow {
constexpr std::size_t max_runs = 16, max_selected = 8, provider_count = 3;
enum class Provider : std::uint8_t { wigle = 0, wardrift = 1, wdgwars = 2 };
upload::Provider transport_provider(Provider);
using Credentials = provisioning::Credentials;
bool valid_credentials(const Credentials&, unsigned provider_mask);
enum class ReceiptState : std::uint8_t { started, accepted, duplicate, failed, cancelled, ambiguous };
struct Run {
    std::uint64_t id{0}, eligible_rows{0}, skipped_rows{0};
    sessions::FrozenFile file;
    bool privacy_checked{false};
    std::uint64_t privacy_revision{0};
    std::array<ReceiptState, provider_count> previous_receipts{};
    std::uint8_t receipt_mask{0};
    bool receipts_corrupt{false};
};
class PreparedRuns {
public:
    void remember(const Run&);
    // Missing entries permit direct trusted callers; a prior precheck must match.
    bool unchanged(const Run&) const;
    bool unchanged(const Run&, std::uint64_t current_privacy_revision) const;
    void invalidate() noexcept { count_ = next_ = 0; }
private:
    std::array<Run, max_runs> runs_{};
    std::size_t count_{0}, next_{0};
};
struct Receipt {
    std::uint64_t run_id{0}, at_ms{0};
    std::uint32_t file_crc32{0};
    Provider provider{Provider::wigle};
    ReceiptState state{ReceiptState::started};
    upload::Outcome outcome{};
    bool durable{false};
};
constexpr std::size_t receipt_bytes = 40;
using ReceiptBytes = std::array<std::uint8_t, receipt_bytes>;
ReceiptBytes encode_receipt(const Receipt&);
bool decode_receipt(const ReceiptBytes&, Receipt&);
enum class Step { pending, ready, error };
struct Selection;
// Worker-only operations. start()/cancel() on Coordinator only mutate RAM.
class Platform {
public:
    virtual ~Platform() = default;
    virtual void request_tools_quiesce() = 0;
    virtual bool tools_idle() = 0;
    virtual bool close_logging() = 0;
    virtual Step logging_closed() = 0;
    virtual Step acquire_storage() = 0;
    virtual void catalogue_begin(std::uint64_t before_id, const Selection* selected) = 0;
    virtual Step catalogue_tick(std::array<Run, max_runs>&, std::size_t&) = 0;
    virtual Step prepare_run(std::uint64_t run_id, Run&) = 0;
    virtual bool network_begin(const Credentials&) = 0;
    virtual Step network_tick() = 0;
    virtual bool resolve_begin(Provider) = 0;
    virtual Step resolve_tick() = 0;
    virtual bool attempt_begin(Provider, const Credentials&, const Run&) = 0;
    virtual upload::Outcome attempt_tick() = 0;
    virtual void attempt_cancel() = 0;
    virtual bool receipt_append(const Receipt&) = 0;
    virtual Step release_resources() = 0;
    virtual bool cleanup_warning() const { return false; }
    // Zero means no published immutable policy and fails closed. The actor
    // returns its current published generation without reading mutable rules.
    virtual std::uint64_t privacy_revision() const { return 0; }
    virtual void tools_restore(bool cancelled) = 0;
};
enum class State {
    idle, quiescing, sealing, acquiring, listing, preparing, connecting,
    resolving, uploading, releasing, done, failed, cancelled
};
enum class Error { none, credentials, selection, quiesce, storage, catalogue, export_empty_or_invalid,
                   network, dns, transport, receipt, timeout, cancelled, privacy_changed };
struct Selection {
    std::array<std::uint64_t, max_selected> run_ids{};
    std::size_t count{0};
    unsigned provider_mask{0};
    bool explicitly_confirmed{false};
};
bool catalogue_matches(std::uint64_t id, std::uint64_t before_id, const Selection* selected);
void catalogue_insert(std::array<Run, max_runs>&, std::size_t&, Run);
struct View {
    State state{State::idle};
    Error error{Error::none};
    std::array<Run, max_runs> runs{};
    std::size_t run_count{0};
    std::array<Receipt, max_selected * provider_count> receipts{};
    std::size_t receipt_count{0}, selected_index{0};
    Provider provider{Provider::wigle};
    bool resources_released{true};
    bool privacy_check_only{false};
    bool temporary_cleanup_failed{false};
    std::uint64_t catalogue_before{0}, next_before{0};
    std::uint32_t operation_id{0}; // Actor-assigned; zero is not an accepted request.
};
class Coordinator {
public:
    explicit Coordinator(Platform& p) : platform_(p) {}
    bool request_list(std::uint64_t before_id = 0);
    bool request_prepare(std::uint64_t run_id);
    bool start(Selection, const Credentials&);
    void cancel() {
        switch (view_.state) {
        case State::idle: case State::releasing: case State::done:
        case State::failed: case State::cancelled:
            return;
        default:
            cancel_ = true;
        }
    }
    void tick(std::uint64_t monotonic_ms);
    const View& view() const { return view_; }
private:
    Platform& platform_;
    View view_{};
    Selection selection_{};
    Credentials credentials_{};
    Run prepared_{};
    Provider provider_{Provider::wigle};
    std::uint64_t phase_started_{0}, now_{0}, last_{0};
    bool list_only_{false}, prepare_only_{false}, cancel_{false}, close_requested_{false}, quiesce_requested_{false};
    bool network_started_{false}, resolve_started_{false}, attempt_started_{false}, clock_started_{false};
    bool had_failure_{false};
    void transition(State);
    void fail(Error);
    void next_provider();
    void record_outcome(upload::Outcome, ReceiptState);
    void provider_failed(Error, upload::Failure);
    bool begin_common(bool list_only);
};
} // namespace field::upload_flow
