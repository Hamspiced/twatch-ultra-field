// SPDX-License-Identifier: GPL-3.0-only
#include "flow.hpp"
#include <algorithm>
#include <cstring>

namespace field::upload_flow {
namespace {
template<std::size_t N> std::string_view text(const std::array<char, N>& s) {
    if (s.back() != 0) return {};
    return s.data();
}
}
void PreparedRuns::remember(const Run& run) {
    if (!run.privacy_checked || !run.privacy_revision || !run.eligible_rows || !run.file.bytes) return;
    for (std::size_t i = 0; i < count_; ++i) {
        if (runs_[i].id == run.id) { runs_[i] = run; return; }
    }
    if (count_ < runs_.size()) runs_[count_++] = run;
    else { runs_[next_] = run; next_ = (next_ + 1) % runs_.size(); }
}
bool PreparedRuns::unchanged(const Run& run) const {
    for (std::size_t i = 0; i < count_; ++i) {
        if (runs_[i].id == run.id)
            return runs_[i].file.bytes == run.file.bytes && runs_[i].file.crc32 == run.file.crc32 &&
                   runs_[i].eligible_rows == run.eligible_rows && runs_[i].skipped_rows == run.skipped_rows &&
                   runs_[i].privacy_revision == run.privacy_revision;
    }
    return true;
}
namespace {
bool header_text(std::string_view s) {
    if (s.empty()) return false;
    for (unsigned char c : s) if (c < 33 || c > 126) return false;
    return true;
}
}
bool PreparedRuns::unchanged(const Run& run, std::uint64_t revision) const {
    return revision != 0 && run.privacy_checked && run.privacy_revision == revision && unchanged(run);
}
bool catalogue_matches(std::uint64_t id, std::uint64_t before, const Selection* selected) {
    if (!selected) return before == 0 || id < before;
    if (selected->count > max_selected) return false;
    for (std::size_t i = 0; i < selected->count; ++i)
        if (selected->run_ids[i] == id) return true;
    return false;
}
void catalogue_insert(std::array<Run, max_runs>& runs, std::size_t& count, Run run) {
    if (count > runs.size()) return;
    for (std::size_t i = 0; i < count; ++i) if (runs[i].id == run.id) return;
    if (count < runs.size()) runs[count++] = run;
    else {
        auto oldest = std::min_element(runs.begin(), runs.end(), [](const Run& a, const Run& b) { return a.id < b.id; });
        if (run.id > oldest->id) *oldest = run;
    }
    std::sort(runs.begin(), runs.begin() + count, [](const Run& a, const Run& b) { return a.id > b.id; });
}
namespace {
bool terminal(State s) { return s == State::idle || s == State::done || s == State::failed || s == State::cancelled; }
void wipe(Credentials& c) {
    volatile auto* p = reinterpret_cast<volatile std::uint8_t*>(&c);
    for (std::size_t i = 0; i < sizeof(c); ++i) p[i] = 0;
}
}
upload::Provider transport_provider(Provider p) {
    return p == Provider::wigle ? upload::Provider::wigle :
           p == Provider::wardrift ? upload::Provider::wardrift : upload::Provider::wdgwars;
}
bool valid_credentials(const Credentials& c, unsigned mask) {
    const auto ssid = text(c.wifi_ssid), password = text(c.wifi_password);
    if (ssid.empty() || c.wifi_password.back() != 0 || mask == 0 || mask > 7) return false;
    if (!password.empty() && password.size() < 8) return false;
    if (password.size() == 64) {
        for (char ch : password) if (!((ch >= '0' && ch <= '9') || (ch >= 'a' && ch <= 'f') || (ch >= 'A' && ch <= 'F'))) return false;
    }
    if ((mask & 1) && (!header_text(text(c.wigle_name)) || !header_text(text(c.wigle_token)) ||
                      text(c.wigle_name).find(':') != std::string_view::npos)) return false;
    if ((mask & 2) && !header_text(text(c.wardrift_key))) return false;
    if ((mask & 4) && !header_text(text(c.wdgwars_key))) return false;
    return true;
}
bool Coordinator::begin_common(bool list_only) {
    if (!terminal(view_.state) || !view_.resources_released) return false;
    view_ = {}; view_.resources_released = false;
    prepared_ = {};
    list_only_ = list_only; prepare_only_ = false; cancel_ = false; close_requested_ = quiesce_requested_ = false;
    network_started_ = resolve_started_ = attempt_started_ = false; had_failure_ = false;
    clock_started_ = false; phase_started_ = 0;
    view_.state = State::quiescing;
    return true;
}
bool Coordinator::request_list(std::uint64_t before) {
    if (!begin_common(true)) return false;
    view_.catalogue_before = before; return true;
}
bool Coordinator::request_prepare(std::uint64_t id) {
    if (!begin_common(false)) return false;
    selection_ = {}; selection_.run_ids[0] = id; selection_.count = 1;
    prepare_only_ = true; view_.privacy_check_only = true;
    wipe(credentials_);
    return true;
}
bool Coordinator::start(Selection s, const Credentials& c) {
    if (!s.explicitly_confirmed || s.count == 0 || s.count > max_selected || !valid_credentials(c, s.provider_mask)) return false;
    for (std::size_t i = 0; i < s.count; ++i)
        for (std::size_t j = 0; j < i; ++j) if (s.run_ids[i] == s.run_ids[j]) return false;
    if (!begin_common(false)) return false;
    selection_ = s; credentials_ = c;
    return true;
}
void Coordinator::transition(State state) { view_.state = state; phase_started_ = now_; }
void Coordinator::fail(Error error) {
    view_.error = error; had_failure_ = true;
    if (attempt_started_) {
        platform_.attempt_cancel(); attempt_started_ = false;
        auto outcome = platform_.attempt_tick();
        if (error == Error::timeout) outcome.failure = upload::Failure::timeout;
        record_outcome(outcome, outcome.delivery_ambiguous ? ReceiptState::ambiguous : ReceiptState::failed);
    }
    transition(State::releasing);
}
void Coordinator::provider_failed(Error error, upload::Failure failure) {
    view_.error = error; had_failure_ = true;
    upload::Outcome outcome;
    outcome.result = sessions::UploadPoll::fatal_error; outcome.failure = failure;
    record_outcome(outcome, ReceiptState::failed);
    if (view_.state != State::releasing) next_provider();
}
void Coordinator::record_outcome(upload::Outcome outcome, ReceiptState state) {
    Receipt r;
    r.run_id = prepared_.id; r.at_ms = now_; r.file_crc32 = prepared_.file.crc32;
    r.provider = provider_; r.state = state; r.outcome = outcome;
    r.durable = platform_.receipt_append(r);
    if (view_.receipt_count < view_.receipts.size()) view_.receipts[view_.receipt_count++] = r;
    if (!r.durable) { fail(Error::receipt); return; }
}
void Coordinator::next_provider() {
    auto p = static_cast<unsigned>(provider_) + 1;
    while (p < provider_count && !(selection_.provider_mask & (1U << p))) ++p;
    resolve_started_ = attempt_started_ = false;
    if (p < provider_count) { provider_ = static_cast<Provider>(p); transition(State::resolving); }
    else if (++view_.selected_index < selection_.count) transition(State::preparing);
    else transition(State::releasing);
}
void Coordinator::tick(std::uint64_t now) {
    if (terminal(view_.state)) return;
    now_ = now;
    if (!clock_started_) { clock_started_ = true; last_ = phase_started_ = now; }
    if (now < last_) { fail(Error::timeout); }
    last_ = now;
    if (cancel_ && view_.state != State::releasing) {
        if (attempt_started_) {
            platform_.attempt_cancel(); attempt_started_ = false;
            auto outcome = platform_.attempt_tick(); outcome.failure = upload::Failure::cancelled;
            outcome.result = sessions::UploadPoll::fatal_error;
            record_outcome(outcome, outcome.delivery_ambiguous ? ReceiptState::ambiguous : ReceiptState::cancelled);
        }
        view_.error = Error::cancelled; transition(State::releasing);
    }
    if (view_.state != State::releasing && now >= phase_started_ && now - phase_started_ > 180000) fail(Error::timeout);
    switch (view_.state) {
    case State::quiescing:
        if (!quiesce_requested_) { platform_.request_tools_quiesce(); quiesce_requested_ = true; }
        if (platform_.tools_idle()) transition(State::sealing);
        break;
    case State::sealing: {
        if (!close_requested_) close_requested_ = platform_.close_logging();
        if (!close_requested_) break;
        const auto step = platform_.logging_closed();
        if (step == Step::error) fail(Error::storage);
        else if (step == Step::ready) transition(State::acquiring);
        break;
    }
    case State::acquiring: {
        const auto step = platform_.acquire_storage();
        if (step == Step::error) fail(Error::storage);
        else if (step == Step::ready) {
            platform_.catalogue_begin(view_.catalogue_before, list_only_ ? nullptr : &selection_);
            transition(State::listing);
        }
        break;
    }
    case State::listing: {
        const auto step = platform_.catalogue_tick(view_.runs, view_.run_count);
        if (step == Step::error) fail(Error::catalogue);
        else if (step == Step::ready) {
            if (view_.run_count == max_runs) {
                view_.next_before = view_.runs[0].id;
                for (std::size_t i = 1; i < view_.run_count; ++i)
                    view_.next_before = std::min(view_.next_before, view_.runs[i].id);
            }
            if (list_only_) transition(State::releasing);
            else {
                bool valid = true;
                for (std::size_t i = 0; i < selection_.count; ++i) {
                    bool found = false;
                    for (std::size_t j = 0; j < view_.run_count; ++j) {
                        if (view_.runs[j].id == selection_.run_ids[i]) {
                            found = true;
                            if (view_.runs[j].receipts_corrupt) { fail(Error::receipt); return; }
                        }
                    }
                    valid &= found;
                }
                if (!valid) fail(Error::selection); else transition(State::preparing);
            }
        }
        break;
    }
    case State::preparing: {
        const auto step = platform_.prepare_run(selection_.run_ids[view_.selected_index], prepared_);
        if (step == Step::error) {
            for (std::size_t i = 0; i < view_.run_count; ++i) {
                auto& run = view_.runs[i];
                if (run.id != prepared_.id) continue;
                run.eligible_rows = prepared_.eligible_rows; run.skipped_rows = prepared_.skipped_rows;
                run.privacy_checked = false;
            }
            fail(Error::export_empty_or_invalid);
        }
        else if (step == Step::ready) {
            for (std::size_t i = 0; i < view_.run_count; ++i) {
                auto& run = view_.runs[i];
                if (run.id != prepared_.id) continue;
                run.eligible_rows = prepared_.eligible_rows; run.skipped_rows = prepared_.skipped_rows;
                run.privacy_checked = prepared_.privacy_checked;
                run.privacy_revision = prepared_.privacy_revision;
                run.file = prepared_.file;
            }
            if (!prepared_.privacy_checked || !prepared_.eligible_rows || prepared_.id != selection_.run_ids[view_.selected_index])
                fail(Error::export_empty_or_invalid);
            else if (!prepared_.privacy_revision || prepared_.privacy_revision != platform_.privacy_revision())
                fail(Error::privacy_changed);
            else if (prepare_only_) transition(State::releasing);
            else if (!network_started_) transition(State::connecting);
            else {
                unsigned p = 0; while (!(selection_.provider_mask & (1U << p))) ++p;
                provider_ = static_cast<Provider>(p); transition(State::resolving);
            }
        }
        break;
    }
    case State::connecting:
        if (!prepared_.privacy_revision || prepared_.privacy_revision != platform_.privacy_revision()) {
            fail(Error::privacy_changed); break;
        }
        if (!network_started_) {
            network_started_ = platform_.network_begin(credentials_);
            if (!network_started_) { fail(Error::network); break; }
        }
        switch (platform_.network_tick()) {
        case Step::error: fail(Error::network); break;
        case Step::ready: {
            if (prepared_.privacy_revision != platform_.privacy_revision()) {
                fail(Error::privacy_changed); break;
            }
            unsigned p = 0; while (!(selection_.provider_mask & (1U << p))) ++p;
            provider_ = static_cast<Provider>(p); transition(State::resolving); break;
        }
        default: break;
        }
        break;
    case State::resolving:
        if (!prepared_.privacy_revision || prepared_.privacy_revision != platform_.privacy_revision()) {
            fail(Error::privacy_changed); break;
        }
        view_.provider = provider_;
        if (!resolve_started_) {
            resolve_started_ = platform_.resolve_begin(provider_);
            if (!resolve_started_) { provider_failed(Error::dns, upload::Failure::tls_or_connect); break; }
        }
        switch (platform_.resolve_tick()) {
        case Step::error: provider_failed(Error::dns, upload::Failure::tls_or_connect); break;
        case Step::ready: {
            Receipt started; started.run_id = prepared_.id; started.provider = provider_;
            started.at_ms = now; started.file_crc32 = prepared_.file.crc32;
            if (!platform_.receipt_append(started)) { fail(Error::receipt); break; }
            if (!prepared_.privacy_revision || prepared_.privacy_revision != platform_.privacy_revision()) {
                fail(Error::privacy_changed); break;
            }
            if (!platform_.attempt_begin(provider_, credentials_, prepared_)) {
                provider_failed(Error::transport, upload::Failure::configuration); break;
            }
            attempt_started_ = true; transition(State::uploading); break;
        }
        default: break;
        }
        break;
    case State::uploading: {
        if (!prepared_.privacy_revision || prepared_.privacy_revision != platform_.privacy_revision()) {
            fail(Error::privacy_changed); break;
        }
        const auto outcome = platform_.attempt_tick();
        if (outcome.result == sessions::UploadPoll::pending) break;
        attempt_started_ = false;
        const auto state = outcome.result == sessions::UploadPoll::success ?
            (outcome.duplicate ? ReceiptState::duplicate : ReceiptState::accepted) :
            (outcome.delivery_ambiguous ? ReceiptState::ambiguous : ReceiptState::failed);
        record_outcome(outcome, state);
        if (view_.state == State::releasing) break;
        had_failure_ |= outcome.result != sessions::UploadPoll::success;
        if (outcome.result != sessions::UploadPoll::success && view_.error == Error::none)
            view_.error = Error::transport;
        next_provider();
        break;
    }
    case State::releasing:
        if (platform_.release_resources() == Step::ready) {
            view_.temporary_cleanup_failed = platform_.cleanup_warning();
            if (view_.temporary_cleanup_failed) {
                had_failure_ = true;
                if (view_.error == Error::none) view_.error = Error::storage;
            }
            view_.resources_released = true;
            platform_.tools_restore(cancel_);
            wipe(credentials_);
            transition(cancel_ ? State::cancelled : had_failure_ ? State::failed : State::done);
        }
        break;
    default: break;
    }
}
} // namespace field::upload_flow
