// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include "session.hpp"

namespace field::sessions {
enum class UploadPoll { pending, success, retryable_error, fatal_error };
// Implementations run outside the UI task and MUST verify frozen length+CRC
// before sending. TLS peer verification and explicit credentials are mandatory
// for a future network implementation; no live HTTP implementation is provided.
// begin(false), terminal poll results, and cancel MUST release all transport
// resources before returning. Calls are serialized by the owning worker.
class UploadTransport {
public:
    virtual ~UploadTransport() = default;
    virtual bool begin(const FrozenFile&) = 0;
    virtual UploadPoll poll() = 0;
    virtual void cancel() = 0;
};
enum class UploadState { empty, queued, active, retry_wait, succeeded, failed, cancelled };
struct UploadJob {
    std::uint64_t id{0};
    FrozenFile file;
    UploadState state{UploadState::empty};
    unsigned attempts{0};
    std::uint64_t deadline_ms{0};
};
struct UploadConfig {
    std::size_t max_jobs{8};
    unsigned max_attempts{3};
    std::uint64_t retry_ms{5000}, attempt_timeout_ms{30000};
};
class UploadQueue {
public:
    UploadQueue(UploadTransport&, UploadConfig = {});
    bool enqueue(const Snapshot& sealed_session, bool upload_policy_approved, std::uint64_t& job_id);
    bool cancel(std::uint64_t job_id);
    void set_enabled(bool enabled);
    void tick(std::uint64_t monotonic_ms);
    const UploadJob* job(std::uint64_t id) const;
    bool forget(std::uint64_t id);
    bool enabled() const { return enabled_; }
private:
    UploadTransport& transport_;
    UploadConfig config_;
    std::vector<UploadJob> jobs_;
    std::uint64_t next_id_{1}, last_ms_{0};
    std::size_t active_;
    bool enabled_{false}, clock_started_{false};
    void fail_attempt(UploadJob&, std::uint64_t, bool retryable);
};
} // namespace field::sessions
