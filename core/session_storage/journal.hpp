// SPDX-License-Identifier: GPL-3.0-only
#pragma once

#include "wardrive/models.hpp"
#include "byte_buffer.hpp"
#include <cstddef>
#include <cstdint>
#include <vector>

namespace field::storage {

enum class Result {
    ok, finished, truncated_tail, corrupt, too_large, invalid_observation,
    io_error, callback_error, invalid_csv, invalid_schema
};

struct Limits {
    std::size_t max_text_bytes{256};
    std::size_t max_payload_bytes{2048};
    unsigned write_version{2};
};

// Return true only after accepting ALL bytes. False permanently faults the writer.
using WriteBytes = bool (*)(void*, const std::uint8_t*, std::size_t);
// Observation is borrowed until the callback returns; apply privacy/normalization
// again if importing into a different collection policy.
using OnObservation = bool (*)(void*, const wardrive::Observation&);

enum class ReadState { data, eof, error };
struct ReadResult {
    std::size_t bytes;
    ReadState state;
};
using ReadBytes = ReadResult (*)(void*, std::uint8_t*, std::size_t);

class JournalWriter {
public:
    JournalWriter(Limits limits, WriteBytes write, void* context, ByteAllocator allocator = {});
    // Input MUST already have passed the caller's privacy/normalization pipeline.
    // Validation failures write nothing. I/O failure is latched; do not retry a
    // partially written stream without caller-controlled truncation/recovery.
    Result append(const wardrive::Observation& observation);
    Result status() const noexcept { return status_; }
    std::uint64_t records() const noexcept { return records_; }
    std::size_t allocated_bytes() const noexcept;
private:
    Limits limits_;
    WriteBytes write_;
    void* context_;
    ByteBuffer frame_;
    Result status_{Result::ok};
    std::uint64_t records_{0};
};

class JournalReader {
public:
    JournalReader(Limits limits, OnObservation callback, void* context, ByteAllocator allocator = {});
    Result feed(const std::uint8_t* bytes, std::size_t count);
    // Never scans past corruption. Records emitted before a corrupt/truncated
    // tail are recoverable; valid_bytes() is their exact prefix length.
    Result finish();
    Result pump(ReadBytes read, void* context);
    void reset() noexcept;
    Result status() const noexcept { return status_; }
    std::uint64_t records() const noexcept { return records_; }
    std::uint64_t valid_bytes() const noexcept { return valid_bytes_; }
    std::size_t allocated_bytes() const noexcept;
private:
    Limits limits_;
    OnObservation callback_;
    void* context_;
    ByteBuffer frame_;
    wardrive::Observation observation_;
    std::size_t used_{0};
    std::size_t expected_{12};
    Result status_{Result::ok};
    std::uint64_t records_{0};
    std::uint64_t valid_bytes_{0};
};

} // namespace field::storage
