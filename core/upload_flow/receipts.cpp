// SPDX-License-Identifier: GPL-3.0-only
#include "flow.hpp"
#include <algorithm>

namespace field::upload_flow {
namespace {
std::uint32_t crc(const std::uint8_t* p, std::size_t n) {
    std::uint32_t value = 0xffffffffU;
    for (std::size_t i = 0; i < n; ++i) {
        value ^= p[i];
        for (unsigned b = 0; b < 8; ++b) value = (value >> 1) ^ (0xedb88320U & (0U - (value & 1U)));
    }
    return ~value;
}
void put(std::uint8_t* out, std::uint64_t value, unsigned n) {
    for (unsigned i = 0; i < n; ++i) out[i] = static_cast<std::uint8_t>(value >> (8 * i));
}
std::uint64_t get(const std::uint8_t* p, unsigned n) {
    std::uint64_t out = 0;
    for (unsigned i = 0; i < n; ++i) out |= std::uint64_t(p[i]) << (8 * i);
    return out;
}
}
ReceiptBytes encode_receipt(const Receipt& r) {
    ReceiptBytes b{};
    b[0] = 'U'; b[1] = 'P'; b[2] = 'R'; b[3] = '1';
    b[4] = 1; b[5] = static_cast<std::uint8_t>(r.provider);
    b[6] = static_cast<std::uint8_t>(r.state); b[7] = static_cast<std::uint8_t>(r.outcome.failure);
    put(b.data() + 8, r.run_id, 8); put(b.data() + 16, r.at_ms, 8);
    put(b.data() + 24, r.file_crc32, 4); put(b.data() + 28, r.outcome.http_status, 2);
    b[30] = static_cast<std::uint8_t>(r.outcome.result);
    b[31] = (r.outcome.delivery_ambiguous ? 1 : 0) | (r.outcome.retryable ? 2 : 0) |
            (r.outcome.retry_suppressed ? 4 : 0) | (r.outcome.duplicate ? 8 : 0);
    put(b.data() + 36, crc(b.data(), 36), 4);
    return b;
}
bool decode_receipt(const ReceiptBytes& b, Receipt& r) {
    if (b[0] != 'U' || b[1] != 'P' || b[2] != 'R' || b[3] != '1' || b[4] != 1 ||
        b[5] >= provider_count || b[6] > static_cast<unsigned>(ReceiptState::ambiguous) ||
        b[7] > static_cast<unsigned>(upload::Failure::cancelled) ||
        b[30] > static_cast<unsigned>(sessions::UploadPoll::fatal_error) || b[31] > 15 ||
        get(b.data() + 32, 4) != 0 || get(b.data() + 36, 4) != crc(b.data(), 36)) return false;
    r = {};
    r.run_id = get(b.data() + 8, 8); r.at_ms = get(b.data() + 16, 8);
    r.file_crc32 = static_cast<std::uint32_t>(get(b.data() + 24, 4));
    r.provider = static_cast<Provider>(b[5]); r.state = static_cast<ReceiptState>(b[6]);
    r.outcome.failure = static_cast<upload::Failure>(b[7]);
    r.outcome.http_status = static_cast<unsigned>(get(b.data() + 28, 2));
    r.outcome.result = static_cast<sessions::UploadPoll>(b[30]);
    r.outcome.delivery_ambiguous = b[31] & 1; r.outcome.retryable = b[31] & 2;
    r.outcome.retry_suppressed = b[31] & 4; r.outcome.duplicate = b[31] & 8;
    r.durable = true;
    return true;
}
} // namespace field::upload_flow
