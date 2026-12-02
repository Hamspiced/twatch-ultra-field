// SPDX-License-Identifier: GPL-3.0-only
#include "session_storage/journal.hpp"
#include <cassert>
#include <fstream>
#include <iterator>
#include <vector>

namespace {
struct Capture { unsigned seen = 0; wardrive::Observation observation; };
bool legacy(void* context, const wardrive::Observation& observation) {
    auto& capture = *static_cast<Capture*>(context);
    ++capture.seen; capture.observation = observation;
    assert(observation.type == wardrive::SignalType::Ble);
    assert(observation.source_id == 7);
    assert(observation.key == "aa:bb:cc:dd:ee:ff");
    assert(observation.name == "legacy" && observation.auth.empty());
    assert(observation.rssi == -76 && observation.observed_ms == 1234);
    assert(observation.utc_seconds == 1700000000);
    assert(!observation.channel && !observation.frequency_mhz);
    assert(!observation.location && !observation.manufacturer_id);
    return true;
}
}
int main() {
    std::ifstream input(JOURNAL_V1_FIXTURE, std::ios::binary);
    assert(input);
    const std::vector<std::uint8_t> bytes{
        std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>()};
    assert(bytes.size() == 119);
    Capture capture;
    field::storage::JournalReader reader({}, legacy, &capture);
    for (const auto byte : bytes)
        assert(reader.feed(&byte, 1) == field::storage::Result::ok);
    assert(reader.finish() == field::storage::Result::finished);
    assert(reader.valid_bytes() == bytes.size() && capture.seen == 1);
    assert(!wardrive::has_metadata(capture.observation.metadata));
    std::ifstream v2_input(JOURNAL_V2_FIXTURE, std::ios::binary);
    assert(v2_input);
    const std::vector<std::uint8_t> v2{
        std::istreambuf_iterator<char>(v2_input), std::istreambuf_iterator<char>()};
    assert(v2.size() == 194);
    reader.reset();
    assert(reader.feed(v2.data(), v2.size()) == field::storage::Result::ok);
    auto rich = capture.observation;
    const auto& m = rich.metadata;
    assert(m.service_uuid_count == 2 && m.service_uuids[0][3] == 0x0f);
    assert(m.service_uuids[1][3] == 0x0a && m.service_uuids[0][15] == 0xfb);
    assert(m.flags == (wardrive::SourceKindKnown | wardrive::ManufacturerTruncated | wardrive::ServiceDataUuidKnown));
    assert(m.manufacturer_size == 4 && m.manufacturer_data[3] == 4);
    assert(m.service_size == 3 && m.service_data[2] == 7);
    assert(m.service_data_uuid == m.service_uuids[0]);
    assert(m.connectability == wardrive::Connectability::Yes && m.address_kind == wardrive::AddressKind::RandomResolvable);
    assert(m.source_kind == wardrive::SourceKind::InternalBle);
    // Mixed versions in the SAME stream reset absent legacy metadata.
    assert(reader.feed(bytes.data(), bytes.size()) == field::storage::Result::ok);
    assert(reader.finish() == field::storage::Result::finished && reader.records() == 2);
    assert(!wardrive::has_metadata(capture.observation.metadata));
    std::vector<std::uint8_t> encoded;
    field::storage::JournalWriter writer({}, [](void* context, const std::uint8_t* data, std::size_t count) {
        auto& out = *static_cast<std::vector<std::uint8_t>*>(context);
        out.insert(out.end(), data, data + count); return true;
    }, &encoded);
    assert(writer.append(rich) == field::storage::Result::ok && encoded == v2);
    for (std::size_t cut = 1; cut < v2.size(); ++cut) {
        reader.reset();
        assert(reader.feed(v2.data(), cut) == field::storage::Result::ok);
        assert(reader.finish() == field::storage::Result::truncated_tail && reader.records() == 0);
    }
    for (std::size_t at = 0; at < v2.size(); ++at) {
        auto damaged = v2; damaged[at] ^= 1;
        reader.reset();
        const auto result = reader.feed(damaged.data(), damaged.size());
        assert(result == field::storage::Result::ok || result == field::storage::Result::corrupt);
        assert(reader.records() == 0);
    }
}
