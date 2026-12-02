// SPDX-License-Identifier: GPL-3.0-only
#include "upload_queue.hpp"
#include <algorithm>
#include <cstring>
#include <limits>
#include <stdexcept>

namespace field::sessions {
namespace {
std::uint64_t later(std::uint64_t now, std::uint64_t delay) {
    return delay > std::numeric_limits<std::uint64_t>::max() - now ?
        std::numeric_limits<std::uint64_t>::max() : now + delay;
}
bool terminal(UploadState state) {
    return state == UploadState::succeeded || state == UploadState::cancelled ||
           state == UploadState::failed;
}
}
UploadQueue::UploadQueue(UploadTransport& transport, UploadConfig config)
    : transport_(transport), config_(config), active_(config.max_jobs) {
    if (config.max_jobs == 0 || config.max_jobs > 1024 || config.max_attempts == 0 ||
        config.max_attempts > 100 || config.attempt_timeout_ms == 0 || config.retry_ms == 0)
        throw std::invalid_argument("invalid upload bounds");
    jobs_.resize(config.max_jobs);
}
bool UploadQueue::enqueue(const Snapshot& session, bool approved, std::uint64_t& job_id) {
    if (!approved || !session.sealed || session.state != State::sealed || session.csv.bytes == 0 ||
        session.csv.path.front() != '/' || session.csv.path.back() != '\0' || next_id_ == 0)
        return false;
    for (const auto& job : jobs_) {
        if (job.state != UploadState::empty &&
            std::strcmp(job.file.path.data(), session.csv.path.data()) == 0) return false;
    }
    for (auto& job : jobs_) {
        if (job.state != UploadState::empty) continue;
        job = {next_id_++, session.csv, UploadState::queued, 0, 0};
        job_id = job.id;
        return true;
    }
    return false;
}
const UploadJob* UploadQueue::job(std::uint64_t id) const {
    for (const auto& value : jobs_) if (value.id == id && value.state != UploadState::empty) return &value;
    return nullptr;
}
bool UploadQueue::cancel(std::uint64_t id) {
    for (std::size_t i = 0; i < jobs_.size(); ++i) {
        auto& job = jobs_[i];
        if (job.id != id || job.state == UploadState::empty || terminal(job.state)) continue;
        if (i == active_) { transport_.cancel(); active_ = jobs_.size(); }
        job.state = UploadState::cancelled;
        return true;
    }
    return false;
}
void UploadQueue::set_enabled(bool enabled) {
    enabled_ = enabled;
    if (!enabled && active_ < jobs_.size()) cancel(jobs_[active_].id);
}
bool UploadQueue::forget(std::uint64_t id) {
    for (auto& job : jobs_) {
        if (job.id == id && terminal(job.state)) { job = {}; return true; }
    }
    return false;
}
void UploadQueue::fail_attempt(UploadJob& job, std::uint64_t now, bool retryable) {
    job.state = retryable && job.attempts < config_.max_attempts ?
        UploadState::retry_wait : UploadState::failed;
    job.deadline_ms = later(now, config_.retry_ms);
    active_ = jobs_.size();
}
void UploadQueue::tick(std::uint64_t now) {
    if (clock_started_ && now < last_ms_) return;
    clock_started_ = true; last_ms_ = now;
    if (!enabled_) return;
    if (active_ < jobs_.size()) {
        auto& job = jobs_[active_];
        if (now >= job.deadline_ms) {
            transport_.cancel(); fail_attempt(job, now, true); return;
        }
        const auto response = transport_.poll();
        if (response == UploadPoll::success) { job.state = UploadState::succeeded; active_ = jobs_.size(); }
        else if (response != UploadPoll::pending) fail_attempt(job, now, response == UploadPoll::retryable_error);
        return;
    }
    for (std::size_t i = 0; i < jobs_.size(); ++i) {
        auto& job = jobs_[i];
        if (job.state != UploadState::queued &&
            !(job.state == UploadState::retry_wait && now >= job.deadline_ms)) continue;
        ++job.attempts;
        if (!transport_.begin(job.file)) { fail_attempt(job, now, true); return; }
        active_ = i; job.state = UploadState::active;
        job.deadline_ms = later(now, config_.attempt_timeout_ms);
        return;
    }
}
} // namespace field::sessions
