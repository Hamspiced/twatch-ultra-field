// SPDX-License-Identifier: GPL-3.0-only
#include "firmware/twatch_ultra/coordinator_support.hpp"
#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdlib>
#include <iostream>
#include <variant>

namespace {
unsigned checks = 0;
void check(bool value, int line) {
    ++checks;
    if (!value) {
        std::cerr << "Coordinator helper invariant failed at line " << line << '\n';
        std::exit(1);
    }
}
#define CHECK(...) check(static_cast<bool>((__VA_ARGS__)), __LINE__)
namespace detail = corrective::detail;
namespace ss = service_settings;
namespace cs = credential_session;
namespace uf = field::upload_flow;

struct Trace {
    std::uintptr_t owner_begin = 0, owner_end = 0;
    unsigned copies = 0, owning_wipes = 0, output_wipes = 0;
    unsigned destructor_owning_wipes = 0, destructor_output_wipes = 0;
    std::array<unsigned, 16> owning_ids{};
    bool destructor_phase = false;
    bool inspected_wipes_zero = true;
};
Trace trace;
struct Owned {
    unsigned id = 0;
    std::array<std::uint8_t, 32> bytes{};
    Owned() = default;
    explicit Owned(unsigned marker) : id(marker) {
        for (std::size_t i = 0; i < bytes.size(); ++i)
            bytes[i] = static_cast<std::uint8_t>((marker * 13 + i) % 251 + 1);
    }
    Owned(const Owned& value) noexcept : id(value.id), bytes(value.bytes) { ++trace.copies; }
    Owned& operator=(const Owned& value) noexcept {
        ++trace.copies;
        id = value.id; bytes = value.bytes;
        return *this;
    }
    bool intact(unsigned marker) const {
        if (id != marker) return false;
        for (std::size_t i = 0; i < bytes.size(); ++i)
            if (bytes[i] != static_cast<std::uint8_t>((marker * 13 + i) % 251 + 1)) return false;
        return true;
    }
};
using Value = std::variant<unsigned, Owned>;
void tracked_wipe(Value& value) {
    auto* payload = std::get_if<Owned>(&value);
    if (!payload) return;
    const auto address = reinterpret_cast<std::uintptr_t>(&value);
    const bool owning = address >= trace.owner_begin && address < trace.owner_end;
    if (owning) {
        ++trace.owning_wipes;
        if (payload->id < trace.owning_ids.size()) ++trace.owning_ids[payload->id];
        if (trace.destructor_phase) ++trace.destructor_owning_wipes;
    } else {
        ++trace.output_wipes;
        if (trace.destructor_phase) ++trace.destructor_output_wipes;
    }
    provisioning::secure_zero(payload->bytes.data(), payload->bytes.size());
    payload->id = 0;
    // Inspect booleans only; payload values never enter diagnostics or output.
    trace.inspected_wipes_zero &= payload->id == 0 &&
        std::all_of(payload->bytes.begin(), payload->bytes.end(), [](auto byte) { return byte == 0; });
}
template<std::size_t N> using Queue = detail::ClearingQueue<Value, N, tracked_wipe>;
template<class T> void owning_range(T& owner) {
    trace.owner_begin = reinterpret_cast<std::uintptr_t>(&owner);
    trace.owner_end = trace.owner_begin + sizeof(owner);
}
const Owned& payload(const Value& value) {
    const auto* data = std::get_if<Owned>(&value);
    CHECK(data);
    return *data;
}

void fifo_full_wrap_and_pop_wipe() {
    trace = {};
    Queue<3> queue;
    owning_range(queue);
    const Owned one(1), two(2), three(3), four(4);
    Value output;
    CHECK(queue.size() == 0 && !queue.full());
    CHECK(queue.push(one) && queue.push(two) && queue.push(three));
    CHECK(queue.full() && queue.size() == 3);
    const auto copies = trace.copies, owning = trace.owning_wipes, outside = trace.output_wipes;
    CHECK(!queue.push(four));
    CHECK(trace.copies == copies && trace.owning_wipes == owning && trace.output_wipes == outside);
    CHECK(four.intact(4) && one.intact(1) && two.intact(2) && three.intact(3));
    CHECK(queue.size() == 3 && queue.full());
    CHECK(queue.pop(output) && payload(output).intact(1));
    CHECK(trace.owning_ids[1] == 1 && trace.owning_wipes == owning + 1);
    CHECK(trace.inspected_wipes_zero && one.intact(1));
    CHECK(queue.push(four)); // Tail wraps into the just-erased first slot.
    CHECK(queue.pop(output) && payload(output).intact(2));
    CHECK(trace.output_wipes == outside + 1); // Only the caller's superseded output was cleared.
    CHECK(queue.pop(output) && payload(output).intact(3));
    CHECK(queue.pop(output) && payload(output).intact(4));
    CHECK(queue.size() == 0 && !queue.full());
    for (unsigned id = 1; id <= 4; ++id) CHECK(trace.owning_ids[id] == 1);
    const auto copied_before_empty = trace.copies, wiped_before_empty = trace.owning_wipes;
    CHECK(!queue.pop(output));
    CHECK(payload(output).intact(4) && trace.copies == copied_before_empty &&
          trace.owning_wipes == wiped_before_empty);
    queue.clear();
    queue.clear();
    CHECK(payload(output).intact(4)); // Clearing the queue does not revoke an issued output copy.
    CHECK(one.intact(1) && two.intact(2) && three.intact(3) && four.intact(4));
    tracked_wipe(output);
    CHECK(trace.inspected_wipes_zero);
}
void clear_and_destructor_owning_copies_only() {
    trace = {};
    const Owned five(5), six(6), seven(7);
    Value issued;
    unsigned before_destructor = 0;
    {
        Queue<2> queue;
        owning_range(queue);
        CHECK(queue.push(five) && queue.push(six));
        queue.clear();
        CHECK(queue.size() == 0 && trace.owning_ids[5] == 1 && trace.owning_ids[6] == 1);
        CHECK(five.intact(5) && six.intact(6));
        CHECK(queue.push(five) && queue.push(six));
        CHECK(queue.pop(issued) && payload(issued).intact(5));
        CHECK(queue.push(seven));
        before_destructor = trace.owning_wipes;
        trace.destructor_phase = true;
    }
    trace.destructor_phase = false;
    CHECK(trace.owning_wipes == before_destructor + 2);
    CHECK(trace.destructor_owning_wipes == 2 && trace.destructor_output_wipes == 0);
    CHECK(payload(issued).intact(5)); // Destructor only erases its two remaining owned slots.
    CHECK(five.intact(5) && six.intact(6) && seven.intact(7));
    CHECK(trace.inspected_wipes_zero);
    tracked_wipe(issued);
}
void repeated_wrap() {
    trace = {};
    Queue<1> queue;
    owning_range(queue);
    Value output;
    for (unsigned iteration = 0; iteration < 128; ++iteration) {
        const unsigned marker = 1 + iteration % 15;
        const Owned source(marker);
        CHECK(queue.push(source));
        CHECK(queue.full());
        const auto copies = trace.copies;
        CHECK(!queue.push(source) && trace.copies == copies);
        CHECK(queue.pop(output) && payload(output).intact(marker));
        CHECK(source.intact(marker) && queue.size() == 0);
    }
    CHECK(trace.owning_wipes == 128 && trace.inspected_wipes_zero);
    tracked_wipe(output);
}

using ServiceValue = std::variant<unsigned, ss::Command>;
void service_wipe(ServiceValue& value) {
    if (auto* command = std::get_if<ss::Command>(&value)) command->secret.clear();
}
template<class T> bool has_repeated_marker(const T& object, unsigned char marker) {
    const auto* bytes = reinterpret_cast<const unsigned char*>(&object);
    std::size_t run = 0;
    for (std::size_t i = 0; i < sizeof(object); ++i) {
        run = bytes[i] == marker ? run + 1 : 0;
        if (run >= 24) return true;
    }
    return false;
}
void actual_service_dto_is_erased_from_slot() {
    detail::ClearingQueue<ServiceValue, 1, service_wipe> queue;
    ss::Command source;
    source.kind = ss::Kind::EditSave;
    source.group = ss::Group::Wardrift;
    source.secret.credentials.wardrift_key.fill('x');
    source.secret.credentials.wardrift_key.back() = 0;
    source.secret.passphrase.fill('y'); // Deliberately synthetic marker bytes, not a real key.
    source.secret.passphrase.back() = 0;
    ServiceValue output;
    CHECK(queue.push(source));
    CHECK(has_repeated_marker(queue, 'x') && has_repeated_marker(queue, 'y'));
    CHECK(queue.pop(output));
    CHECK(!has_repeated_marker(queue, 'x') && !has_repeated_marker(queue, 'y'));
    CHECK(has_repeated_marker(source, 'x') && has_repeated_marker(source, 'y'));
    CHECK(has_repeated_marker(output, 'x') && has_repeated_marker(output, 'y'));
    service_wipe(output);
    CHECK(!has_repeated_marker(output, 'x') && !has_repeated_marker(output, 'y'));
    CHECK(queue.push(source));
    queue.clear();
    CHECK(!has_repeated_marker(queue, 'x') && !has_repeated_marker(queue, 'y'));
    CHECK(has_repeated_marker(source, 'x')); // Caller retains responsibility for its source copy.
    source.secret.clear();
    CHECK(!has_repeated_marker(source, 'x') && !has_repeated_marker(source, 'y'));
}
void actor_episode_freshness() {
    detail::UploadEpisode episode;
    uf::View old_done;
    old_done.operation_id = 1;
    old_done.state = uf::State::done;
    old_done.resources_released = true;
    episode.observe(old_done);
    CHECK(!episode.seen() && !episode.may_ack(true) && !episode.complete(old_done, false));
    CHECK(episode.begin(2));
    episode.observe(old_done);
    CHECK(!episode.matches(old_done) && !episode.seen() && !episode.may_ack(true));
    CHECK(!episode.complete(old_done, false)); // Prior terminal result must never finish the new job.
    auto old_active = old_done;
    old_active.state = uf::State::quiescing;
    old_active.resources_released = false;
    episode.observe(old_active);
    CHECK(!episode.seen() && !episode.may_ack(true)); // Wrong generation cannot grant quiescence.
    uf::View fresh;
    fresh.operation_id = 2;
    fresh.state = uf::State::quiescing;
    fresh.resources_released = false;
    episode.observe(fresh);
    CHECK(episode.matches(fresh) && episode.seen());
    CHECK(!episode.may_ack(false) && episode.may_ack(true));
    CHECK(!episode.complete(fresh, false) && !episode.complete(fresh, true));
    CHECK(!episode.complete(old_done, false)); // Sticky seen cannot bless another operation's result.
    fresh.state = uf::State::done;
    CHECK(!episode.complete(fresh, false)); // Terminal enum alone is not release proof.
    episode.observe(fresh);
    CHECK(!episode.may_ack(true)); // A terminal snapshot never grants a new tools-idle ACK.
    fresh.resources_released = true;
    episode.observe(fresh);
    CHECK(!episode.complete(fresh, true)); // Actor pause/cleanup still owns resources.
    CHECK(episode.complete(fresh, false));
    CHECK(episode.begin(3));
    CHECK(!episode.seen() && !episode.may_ack(true) && !episode.complete(fresh, false));
    episode.observe(fresh);
    CHECK(!episode.seen());
    // The first matching publication may already be terminal after early cancel.
    fresh.operation_id = 3;
    fresh.state = uf::State::cancelled;
    CHECK(episode.matches(fresh) && episode.complete(fresh, false));
    CHECK(!episode.complete(fresh, true) && !episode.may_ack(true));
    episode.observe(fresh);
    CHECK(episode.seen() && !episode.may_ack(true) && episode.complete(fresh, false));
    for (const auto terminal : {uf::State::done, uf::State::failed, uf::State::cancelled}) {
        fresh.state = terminal;
        CHECK(episode.complete(fresh, false));
        CHECK(!episode.complete(fresh, true));
    }
    fresh.state = uf::State::idle;
    episode.observe(fresh);
    CHECK(!episode.complete(fresh, false) && !episode.may_ack(true)); // Nonzero idle is not completion.
    CHECK(episode.begin(4));
    fresh.operation_id = 4;
    fresh.resources_released = false;
    fresh.state = uf::State::uploading;
    episode.observe(fresh);
    CHECK(episode.seen() && episode.may_ack(true));
    episode.clear();
    CHECK(!episode.matches(fresh) && !episode.seen() && !episode.may_ack(true) &&
          !episode.complete(old_done, false));
    episode.observe(fresh);
    CHECK(!episode.seen()); // Observations outside an active episode cannot arm it.
    CHECK(!episode.begin(0));
    fresh.operation_id = 0;
    fresh.state = uf::State::quiescing;
    episode.observe(fresh);
    CHECK(!episode.matches(fresh) && !episode.seen() && !episode.may_ack(true));
    fresh.state = uf::State::cancelled;
    fresh.resources_released = true;
    episode.observe(fresh);
    CHECK(!episode.complete(fresh, false) && !episode.seen());
}
void metadata_mappings() {
    using S = ss::UploadState;
    CHECK(detail::vault_result(cs::Result::AuthenticationFailed) == ss::Result::WrongPassphrase);
    CHECK(detail::vault_result(cs::Result::StoreUnverified) == ss::Result::StoreUnverified);
    CHECK(detail::vault_result(cs::Result::StorageError) == ss::Result::Failed);
    CHECK(detail::vault_result(cs::Result::Created) == ss::Result::SavedEncrypted);
    CHECK(detail::vault_result(cs::Result::SavedRam) == ss::Result::SavedRam);
    CHECK(detail::vault_result(cs::Result::SavedEncrypted) == ss::Result::SavedEncrypted);
    CHECK(detail::vault_result(cs::Result::DeletedRam) == ss::Result::Deleted);
    CHECK(detail::vault_result(cs::Result::DeletedEncrypted) == ss::Result::Deleted);
    CHECK(detail::vault_result(cs::Result::Locked) == ss::Result::Locked);
    CHECK(detail::vault_result(cs::Result::NotUnlocked) == ss::Result::Locked);
    CHECK(detail::vault_result(cs::Result::Unlocked) == ss::Result::Idle); // Unlock is not a new save.
    CHECK(detail::receipt_state(uf::ReceiptState::accepted) == S::Accepted);
    CHECK(detail::receipt_state(uf::ReceiptState::duplicate) == S::Duplicate);
    CHECK(detail::receipt_state(uf::ReceiptState::cancelled) == S::Cancelled);
    CHECK(detail::receipt_state(uf::ReceiptState::started) == S::Ambiguous);
    CHECK(detail::receipt_state(uf::ReceiptState::ambiguous) == S::Ambiguous);
    field::upload::Outcome result;
    result.failure = field::upload::Failure::rejected;
    result.http_status = 401;
    CHECK(detail::receipt_state(uf::ReceiptState::failed, &result) == S::Rejected);
    result.failure = field::upload::Failure::configuration;
    result.http_status = 400;
    CHECK(detail::receipt_state(uf::ReceiptState::failed, &result) == S::Failed);
    result.delivery_ambiguous = true;
    for (const auto state : {uf::ReceiptState::accepted, uf::ReceiptState::duplicate,
                            uf::ReceiptState::cancelled, uf::ReceiptState::failed}) {
        CHECK(detail::receipt_state(state, &result) == S::Ambiguous);
    }
    CHECK(detail::active_upload_state(S::Queued));
    CHECK(detail::active_upload_state(S::Connecting));
    CHECK(detail::active_upload_state(S::Uploading));
    for (const auto state : {S::Idle, S::Accepted, S::Duplicate, S::Rejected,
                            S::Failed, S::Cancelled, S::Ambiguous}) CHECK(!detail::active_upload_state(state));
}
} // namespace
int main() {
    fifo_full_wrap_and_pop_wipe();
    clear_and_destructor_owning_copies_only();
    repeated_wrap();
    actual_service_dto_is_erased_from_slot();
    actor_episode_freshness();
    metadata_mappings();
    std::cout << checks << " coordinator helper checks passed; no payload data emitted\n";
}
