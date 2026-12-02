// SPDX-License-Identifier: GPL-3.0-only
#include "journal.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>
#include <stdexcept>

namespace field::storage {
namespace {
constexpr std::size_t header_size = 12;
constexpr std::uint8_t magic[4] = {'W', 'S', 'J', '1'};
static_assert(sizeof(double) == 8 && std::numeric_limits<double>::is_iec559);
static_assert(sizeof(int) == 4 && sizeof(unsigned) == 4);

void validate_limits(Limits l) {
    if (l.max_text_bytes == 0 || l.max_text_bytes > 65535 ||
        l.max_payload_bytes < 84 || l.max_payload_bytes > 1024 * 1024 ||
        (l.write_version != 1 && l.write_version != 2)) {
        throw std::invalid_argument("invalid journal bounds");
    }
}

void put32(std::uint8_t* p, std::uint32_t value) {
    for (unsigned i = 0; i < 4; ++i) p[i] = static_cast<std::uint8_t>(value >> (i * 8));
}
std::uint32_t get32(const std::uint8_t* p) {
    std::uint32_t value = 0;
    for (unsigned i = 0; i < 4; ++i) value |= std::uint32_t(p[i]) << (i * 8);
    return value;
}
std::uint32_t crc32(const std::uint8_t* frame, std::size_t size) {
    std::uint32_t crc = 0xffffffffU;
    for (std::size_t i = 0; i < size; ++i) {
        // CRC covers magic, length and payload; CRC's own four bytes are excluded.
        if (i >= 8 && i < 12) continue;
        crc ^= frame[i];
        for (unsigned bit = 0; bit < 8; ++bit) {
            crc = (crc >> 1) ^ (0xedb88320U & (0U - (crc & 1U)));
        }
    }
    return ~crc;
}
struct Encoder {
    std::uint8_t* p;
    std::size_t capacity;
    std::size_t used{0};
    bool good{true};
    void number(std::uint64_t value, unsigned bytes) {
        if (bytes > capacity - used) { good = false; return; }
        for (unsigned i = 0; i < bytes; ++i) p[used++] = static_cast<std::uint8_t>(value >> (8 * i));
    }
    void real(double value) {
        std::uint64_t bits;
        std::memcpy(&bits, &value, 8);
        number(bits, 8);
    }
    void text(const std::string& value) {
        number(value.size(), 2);
        if (value.size() > capacity - used) { good = false; return; }
        std::memcpy(p + used, value.data(), value.size());
        used += value.size();
    }
};
struct Decoder {
    const std::uint8_t* p;
    std::size_t capacity;
    std::size_t used{0};
    bool good{true};
    std::uint64_t number(unsigned bytes) {
        if (bytes > capacity - used) { good = false; return 0; }
        std::uint64_t value = 0;
        for (unsigned i = 0; i < bytes; ++i) value |= std::uint64_t(p[used++]) << (8 * i);
        return value;
    }
    std::int32_t integer() {
        const auto bits = static_cast<std::uint32_t>(number(4));
        std::int32_t value;
        std::memcpy(&value, &bits, 4);
        return value;
    }
    double real() {
        const auto bits = number(8);
        double value;
        std::memcpy(&value, &bits, 8);
        return value;
    }
    void text(std::string& value, std::size_t bound) {
        const auto size = static_cast<std::size_t>(number(2));
        if (!good || size > bound || size > capacity - used) { good = false; return; }
        value.assign(reinterpret_cast<const char*>(p + used), size);
        used += size;
    }
};

bool valid(const wardrive::Observation& o) {
    if (!wardrive::valid_metadata(o.metadata)) return false;
    if (static_cast<unsigned>(o.type) > static_cast<unsigned>(wardrive::SignalType::Cell)) return false;
    if (!o.location) return true;
    const auto& l = *o.location;
    return std::isfinite(l.latitude) && l.latitude >= -90 && l.latitude <= 90 &&
        std::isfinite(l.longitude) && l.longitude >= -180 && l.longitude <= 180 &&
        (!l.altitude_m || std::isfinite(*l.altitude_m)) &&
        (!l.accuracy_m || (std::isfinite(*l.accuracy_m) && *l.accuracy_m >= 0));
}

bool encode(Encoder& e, const wardrive::Observation& o, unsigned version) {
    e.number(version, 1);
    e.number(static_cast<unsigned>(o.type), 1);
    e.number(o.source_id, 1);
    e.number(o.wifi_client ? 1 : 0, 1);
    const unsigned mask = (o.channel ? 1 : 0) | (o.frequency_mhz ? 2 : 0) |
        (o.manufacturer_id ? 4 : 0) | (o.utc_seconds ? 8 : 0) | (o.location ? 16 : 0);
    e.number(mask, 1);
    e.text(o.key); e.text(o.name); e.text(o.auth);
    e.number(static_cast<std::uint32_t>(o.rssi), 4);
    e.number(static_cast<std::uint32_t>(o.channel.value_or(0)), 4);
    e.number(static_cast<std::uint32_t>(o.frequency_mhz.value_or(0)), 4);
    e.number(o.manufacturer_id.value_or(0), 4);
    e.number(o.observed_ms, 8);
    e.number(static_cast<std::uint64_t>(o.utc_seconds.value_or(0)), 8);
    const auto location = o.location.value_or(wardrive::Location{});
    e.real(location.latitude); e.real(location.longitude);
    e.real(location.altitude_m.value_or(0)); e.real(location.accuracy_m.value_or(0));
    e.number(location.captured_ms, 8);
    e.number((location.altitude_m ? 1 : 0) | (location.accuracy_m ? 2 : 0), 1);
    if (version == 2) {
        const auto& m = o.metadata;
        const auto length = 18 + 16 * m.service_uuid_count + m.manufacturer_size +
            m.service_size + ((m.flags & wardrive::ServiceDataUuidKnown) ? 16 : 0);
        e.number(length, 2);
        e.number(1, 1); // Metadata extension schema.
        e.number(m.flags, 2); e.number(static_cast<unsigned>(m.source_kind), 1);
        e.number(static_cast<unsigned>(m.connectability), 1);
        e.number(static_cast<unsigned>(m.address_kind), 1);
        e.number(m.service_uuid_count, 1); e.number(m.manufacturer_size, 1); e.number(m.service_size, 1);
        e.number(m.wifi_standard, 1); e.number(m.channel_width_mhz, 2);
        e.number(m.center_frequency_mhz, 2); e.number(m.distance_mm, 4);
        for (unsigned i = 0; i < m.service_uuid_count; ++i)
            for (auto byte : m.service_uuids[i]) e.number(byte, 1);
        for (unsigned i = 0; i < m.manufacturer_size; ++i) e.number(m.manufacturer_data[i], 1);
        for (unsigned i = 0; i < m.service_size; ++i) e.number(m.service_data[i], 1);
        if (m.flags & wardrive::ServiceDataUuidKnown)
            for (auto byte : m.service_data_uuid) e.number(byte, 1);
    }
    return e.good;
}

bool decode(Decoder& d, wardrive::Observation& o, Limits limits) {
    const auto version = d.number(1), type = d.number(1), source = d.number(1);
    const auto wifi = d.number(1), mask = d.number(1);
    if ((version != 1 && version != 2) || type > 2 || wifi > 1 || mask > 31) return false;
    o.metadata = {};
    o.type = static_cast<wardrive::SignalType>(type);
    o.source_id = static_cast<std::uint8_t>(source);
    o.wifi_client = wifi != 0;
    d.text(o.key, limits.max_text_bytes);
    d.text(o.name, limits.max_text_bytes);
    d.text(o.auth, limits.max_text_bytes);
    o.rssi = d.integer();
    const int channel = d.integer(), frequency = d.integer();
    const auto manufacturer = static_cast<unsigned>(d.number(4));
    o.observed_ms = d.number(8);
    const auto utc_bits = d.number(8);
    std::int64_t utc;
    std::memcpy(&utc, &utc_bits, 8);
    wardrive::Location location;
    location.latitude = d.real(); location.longitude = d.real();
    const auto altitude = d.real(), accuracy = d.real();
    location.captured_ms = d.number(8);
    const auto location_flags = d.number(1);
    if (!d.good || location_flags > 3 ||
        (!(mask & 16) && location_flags != 0)) return false;
    o.channel = mask & 1 ? std::optional<int>(channel) : std::nullopt;
    o.frequency_mhz = mask & 2 ? std::optional<int>(frequency) : std::nullopt;
    o.manufacturer_id = mask & 4 ? std::optional<unsigned>(manufacturer) : std::nullopt;
    o.utc_seconds = mask & 8 ? std::optional<std::int64_t>(utc) : std::nullopt;
    if (location_flags & 1) location.altitude_m = altitude;
    if (location_flags & 2) location.accuracy_m = accuracy;
    o.location = mask & 16 ? std::optional<wardrive::Location>(location) : std::nullopt;
    if (version == 2) {
        const auto length = d.number(2);
        if (!d.good || length != d.capacity - d.used || length < 18 || d.number(1) != 1) return false;
        auto& m = o.metadata;
        m.flags = static_cast<std::uint16_t>(d.number(2));
        m.source_kind = static_cast<wardrive::SourceKind>(d.number(1));
        m.connectability = static_cast<wardrive::Connectability>(d.number(1));
        m.address_kind = static_cast<wardrive::AddressKind>(d.number(1));
        m.service_uuid_count = static_cast<std::uint8_t>(d.number(1));
        m.manufacturer_size = static_cast<std::uint8_t>(d.number(1));
        m.service_size = static_cast<std::uint8_t>(d.number(1));
        m.wifi_standard = static_cast<std::uint8_t>(d.number(1));
        m.channel_width_mhz = static_cast<std::uint16_t>(d.number(2));
        m.center_frequency_mhz = static_cast<std::uint16_t>(d.number(2));
        m.distance_mm = static_cast<std::uint32_t>(d.number(4));
        if (!wardrive::valid_metadata(m)) return false;
        for (unsigned i = 0; i < m.service_uuid_count; ++i)
            for (auto& byte : m.service_uuids[i]) byte = static_cast<std::uint8_t>(d.number(1));
        for (unsigned i = 0; i < m.manufacturer_size; ++i) m.manufacturer_data[i] = static_cast<std::uint8_t>(d.number(1));
        for (unsigned i = 0; i < m.service_size; ++i) m.service_data[i] = static_cast<std::uint8_t>(d.number(1));
        if (m.flags & wardrive::ServiceDataUuidKnown)
            for (auto& byte : m.service_data_uuid) byte = static_cast<std::uint8_t>(d.number(1));
    }
    return d.good && d.used == d.capacity && valid(o);
}
}

void JournalReader::reset() noexcept {
    used_ = 0; expected_ = header_size; status_ = Result::ok;
    records_ = 0; valid_bytes_ = 0;
}

JournalWriter::JournalWriter(Limits limits, WriteBytes write, void* context, ByteAllocator allocator)
    : limits_(limits), write_(write), context_(context), frame_(allocator) {
    validate_limits(limits);
    if (!write) throw std::invalid_argument("missing write callback");
    frame_.resize(header_size + limits.max_payload_bytes);
}

Result JournalWriter::append(const wardrive::Observation& observation) {
    if (status_ != Result::ok) return status_;
    if (!valid(observation)) return Result::invalid_observation;
    if (limits_.write_version == 1 && wardrive::has_metadata(observation.metadata))
        return Result::invalid_schema;
    if (observation.key.size() > limits_.max_text_bytes ||
        observation.name.size() > limits_.max_text_bytes ||
        observation.auth.size() > limits_.max_text_bytes) return Result::too_large;
    Encoder e{frame_.data() + header_size, limits_.max_payload_bytes};
    if (!encode(e, observation, limits_.write_version)) return Result::too_large;
    std::copy(std::begin(magic), std::end(magic), frame_.begin());
    put32(frame_.data() + 4, static_cast<std::uint32_t>(e.used));
    put32(frame_.data() + 8, crc32(frame_.data(), header_size + e.used));
    if (!write_(context_, frame_.data(), header_size + e.used)) {
        status_ = Result::io_error;
        return status_;
    }
    ++records_;
    return Result::ok;
}

std::size_t JournalWriter::allocated_bytes() const noexcept {
    return sizeof(*this) + frame_.capacity();
}

JournalReader::JournalReader(Limits limits, OnObservation callback, void* context, ByteAllocator allocator)
    : limits_(limits), callback_(callback), context_(context), frame_(allocator) {
    validate_limits(limits);
    if (!callback) throw std::invalid_argument("missing observation callback");
    frame_.resize(header_size + limits.max_payload_bytes);
    observation_.key.reserve(limits.max_text_bytes);
    observation_.name.reserve(limits.max_text_bytes);
    observation_.auth.reserve(limits.max_text_bytes);
}

Result JournalReader::feed(const std::uint8_t* bytes, std::size_t count) {
    if (status_ != Result::ok) return status_;
    if (!bytes && count != 0) return status_ = Result::corrupt;
    while (count != 0) {
        const auto take = std::min(count, expected_ - used_);
        std::memcpy(frame_.data() + used_, bytes, take);
        used_ += take; bytes += take; count -= take;
        if (used_ != expected_) continue;
        if (expected_ == header_size) {
            if (!std::equal(std::begin(magic), std::end(magic), frame_.begin())) {
                return status_ = Result::corrupt;
            }
            const auto payload = get32(frame_.data() + 4);
            if (payload < 84 || payload > limits_.max_payload_bytes) {
                return status_ = Result::corrupt;
            }
            expected_ += payload;
        } else {
            if (get32(frame_.data() + 8) != crc32(frame_.data(), expected_)) {
                return status_ = Result::corrupt;
            }
            Decoder d{frame_.data() + header_size, expected_ - header_size};
            if (!decode(d, observation_, limits_)) return status_ = Result::corrupt;
            if (!callback_(context_, observation_)) return status_ = Result::callback_error;
            ++records_;
            valid_bytes_ += expected_;
            used_ = 0; expected_ = header_size;
        }
    }
    return Result::ok;
}

Result JournalReader::finish() {
    if (status_ != Result::ok) return status_;
    return status_ = used_ == 0 ? Result::finished : Result::truncated_tail;
}

Result JournalReader::pump(ReadBytes read, void* context) {
    if (status_ != Result::ok) return status_;
    if (!read) return status_ = Result::io_error;
    std::uint8_t chunk[256];
    while (status_ == Result::ok) {
        const auto got = read(context, chunk, sizeof(chunk));
        if (got.bytes > sizeof(chunk) || got.state == ReadState::error) {
            return status_ = Result::io_error;
        }
        if (got.bytes != 0 && feed(chunk, got.bytes) != Result::ok) return status_;
        if (got.state == ReadState::eof) return finish();
        if (got.bytes == 0) return status_ = Result::io_error;
    }
    return status_;
}

std::size_t JournalReader::allocated_bytes() const noexcept {
    return sizeof(*this) + frame_.capacity() + observation_.key.capacity() + 1 +
        observation_.name.capacity() + 1 + observation_.auth.capacity() + 1;
}

} // namespace field::storage
