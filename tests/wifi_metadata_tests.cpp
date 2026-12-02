// SPDX-License-Identifier: GPL-3.0-only
#include "board_logic.hpp"
#include "session_storage/journal.hpp"
#include <algorithm>
#include <cassert>
#include <cstring>
#include <iostream>
#include <vector>
using namespace field::arduino;
namespace storage = field::storage;
namespace {
constexpr auto wifi_flags = wardrive::WifiStandardKnown | wardrive::ChannelWidthKnown |
    wardrive::CenterFrequencyKnown;
struct PreviousNetwork {
    std::array<std::uint8_t, 6> bssid{};
    std::array<char, 33> ssid{};
    int rssi = -100, channel = 0;
    std::uint8_t auth = 0;
};
static_assert(sizeof(WifiMetadata) == 8);
static_assert(sizeof(Network) <= sizeof(PreviousNetwork) + 12);
static_assert(WifiBackend::capacity == 64);
bool known(const WifiMetadata& metadata, wardrive::MetadataFlag flag) { return metadata.flags & flag; }
void mapper() {
    for (const auto phy : {WifiPhyA,WifiPhyB,WifiPhyG}) {
        const auto metadata = wifi_advertised_metadata(phy, 6, 0, WifiSecondary::Unknown);
        assert(known(metadata, wardrive::WifiStandardKnown) && metadata.wifi_standard == 1);
        assert(!known(metadata, wardrive::ChannelWidthKnown));
    }
    for (const auto& fixture : {std::pair{WifiPhyN,4},std::pair{WifiPhyAc,5},std::pair{WifiPhyAx,6}}) {
        const auto metadata = wifi_advertised_metadata(fixture.first | WifiPhyB, 6, 20, WifiSecondary::None);
        assert(metadata.wifi_standard == fixture.second && known(metadata, wardrive::WifiStandardKnown));
        assert(metadata.channel_width_mhz == 20 && metadata.center_frequency_mhz == 2437);
    }
    assert(wifi_advertised_metadata(WifiPhyN | WifiPhyAc | WifiPhyAx, 6, 0,
                                   WifiSecondary::None).wifi_standard == 6);
    for (const unsigned phy : {0U,static_cast<unsigned>(WifiPhyLr),128U}) {
        const auto metadata = wifi_advertised_metadata(phy, 6, 0, WifiSecondary::None);
        assert(metadata.flags == 0 && metadata.wifi_standard == 0);
    }
    auto metadata = wifi_advertised_metadata(WifiPhyN, 1, 40, WifiSecondary::Above);
    assert(metadata.channel_width_mhz == 40 && metadata.center_frequency_mhz == 2422);
    metadata = wifi_advertised_metadata(WifiPhyN, 13, 40, WifiSecondary::Below);
    assert(metadata.channel_width_mhz == 40 && metadata.center_frequency_mhz == 2462);
    metadata = wifi_advertised_metadata(WifiPhyB, 14, 20, WifiSecondary::None);
    assert(metadata.channel_width_mhz == 20 && metadata.center_frequency_mhz == 2484);
    for (const auto& fixture : {
            std::pair{1,WifiSecondary::Below},std::pair{4,WifiSecondary::Below},
            std::pair{10,WifiSecondary::Above},std::pair{14,WifiSecondary::Below},
            std::pair{6,WifiSecondary::None},std::pair{6,WifiSecondary::Unknown}}) {
        metadata = wifi_advertised_metadata(WifiPhyN, fixture.first, 40, fixture.second);
        assert(!known(metadata, wardrive::ChannelWidthKnown) && !known(metadata, wardrive::CenterFrequencyKnown));
    }
    for (const auto secondary : {WifiSecondary::Above,WifiSecondary::Below,WifiSecondary::Unknown}) {
        metadata = wifi_advertised_metadata(WifiPhyN, 6, 20, secondary);
        assert(!(metadata.flags & (wardrive::ChannelWidthKnown | wardrive::CenterFrequencyKnown)));
    }
    for (const int primary : {-1,0,15,36,149,233}) {
        metadata = wifi_advertised_metadata(WifiPhyN, primary, 20, WifiSecondary::None);
        assert(metadata.wifi_standard == 4 && metadata.center_frequency_mhz == 0);
        assert(!known(metadata, wardrive::ChannelWidthKnown));
    }
    for (const unsigned width : {0U,5U,10U,80U,160U,320U}) {
        metadata = wifi_advertised_metadata(WifiPhyN, 6, width, WifiSecondary::None);
        assert(!known(metadata, wardrive::ChannelWidthKnown) && metadata.channel_width_mhz == 0);
    }
    for (unsigned phy = 0; phy <= 255; ++phy) for (int primary = 0; primary < 40; ++primary)
        for (const unsigned width : {0U,20U,40U,80U,160U})
            for (const auto secondary : {WifiSecondary::Unknown,WifiSecondary::None,WifiSecondary::Above,
                                        WifiSecondary::Below,static_cast<WifiSecondary>(255)}) {
                metadata = wifi_advertised_metadata(phy, primary, width, secondary);
                assert((metadata.flags & ~wifi_flags) == 0);
                assert(metadata.wifi_standard == 0 || metadata.wifi_standard == 1 ||
                       metadata.wifi_standard == 4 || metadata.wifi_standard == 5 || metadata.wifi_standard == 6);
                const bool width_known = known(metadata, wardrive::ChannelWidthKnown);
                assert(width_known == known(metadata, wardrive::CenterFrequencyKnown));
                if (width_known) {
                    assert(metadata.channel_width_mhz == 20 || metadata.channel_width_mhz == 40);
                    assert(primary >= 1 && primary <= 14);
                    assert(metadata.center_frequency_mhz >= 2412 && metadata.center_frequency_mhz <= 2484);
                } else assert(!metadata.channel_width_mhz && !metadata.center_frequency_mhz);
            }
}
struct Wifi final : WifiBackend {
    Network record;
    ScanStatus phase = ScanStatus::Busy;
    unsigned starts = 0;
    bool start() override { ++starts; return true; }
    void stop() override {}
    ScanStatus status() override { return phase; }
    std::size_t collect(Network* out, std::size_t capacity, std::uint64_t& receipt) override {
        assert(capacity == 64);
        out[0] = record;
        receipt = 1000 + (starts - 1) * 5000;
        return 1;
    }
};
struct TestContext final : ContextProvider {
    field::arduino::Context context_at(std::uint64_t) const override {
        field::arduino::Context context;
        context.utc = 1700000000;
        return context;
    }
};
bool write(void* context, const std::uint8_t* bytes, std::size_t size) {
    auto& output = *static_cast<std::vector<std::uint8_t>*>(context);
    output.insert(output.end(), bytes, bytes + size);
    return true;
}
bool receive(void* context, const wardrive::Observation& observation) {
    static_cast<std::vector<wardrive::Observation>*>(context)->push_back(observation);
    return true;
}
void source_and_journal() {
    Wifi backend;
    backend.record.bssid = {0x00,0x11,0x22,0x33,0x44,0x55};
    std::strcpy(backend.record.ssid.data(), "fixture");
    backend.record.rssi = -54; backend.record.channel = 6; backend.record.auth = 3;
    backend.record.metadata = wifi_advertised_metadata(WifiPhyB | WifiPhyG | WifiPhyN, 6, 40, WifiSecondary::Above);
    backend.record.metadata.flags |= wardrive::ViaMonitor | wardrive::DistanceKnown; // No SDK evidence for these fields.
    TestContext context;
    WifiSource source(5, backend, context);
    assert(source.start() && !source.poll(1000));
    backend.phase = ScanStatus::Ready;
    assert(!source.poll(1001));
    auto observation = source.poll(1002);
    assert(observation && observation->observed_ms == 1000 && observation->utc_seconds == 1700000000);
    assert(observation->frequency_mhz == 2437 && observation->metadata.center_frequency_mhz == 2447);
    assert(observation->metadata.channel_width_mhz == 40 && observation->metadata.wifi_standard == 4);
    assert(observation->metadata.flags == (wifi_flags | wardrive::SourceKindKnown));
    assert(observation->metadata.source_kind == wardrive::SourceKind::InternalWifi);
    assert(observation->metadata.connectability == wardrive::Connectability::Unknown);
    assert(observation->metadata.address_kind == wardrive::AddressKind::Unknown);
    assert(!observation->metadata.service_uuid_count && !observation->metadata.manufacturer_size &&
           !observation->metadata.service_size && !observation->metadata.distance_mm);
    assert(wardrive::normalize(*observation, 1002));
    std::vector<std::uint8_t> bytes;
    storage::JournalWriter writer({}, write, &bytes);
    assert(writer.append(*observation) == storage::Result::ok);
    backend.record.metadata.flags = 0;
    backend.record.metadata.wifi_standard = 6;
    backend.record.metadata.channel_width_mhz = 160;
    backend.record.metadata.center_frequency_mhz = 5250; // Unmarked stale fields must not escape.
    assert(!source.poll(6001));
    assert(!source.poll(6002));
    auto unknown = source.poll(6003);
    assert(unknown && unknown->metadata.flags == wardrive::SourceKindKnown);
    assert(!unknown->metadata.wifi_standard && !unknown->metadata.channel_width_mhz &&
           !unknown->metadata.center_frequency_mhz);
    assert(writer.append(*unknown) == storage::Result::ok);
    auto legacy = *observation;
    legacy.metadata = {};
    storage::Limits v1; v1.write_version = 1;
    storage::JournalWriter legacy_writer(v1, write, &bytes);
    assert(legacy_writer.append(legacy) == storage::Result::ok);
    std::vector<wardrive::Observation> restored;
    storage::JournalReader reader({}, receive, &restored);
    for (const auto byte : bytes) assert(reader.feed(&byte, 1) == storage::Result::ok);
    assert(reader.finish() == storage::Result::finished && restored.size() == 3);
    assert(restored[0].metadata.flags == observation->metadata.flags &&
           restored[0].metadata.wifi_standard == 4 && restored[0].metadata.channel_width_mhz == 40 &&
           restored[0].metadata.center_frequency_mhz == 2447 && restored[0].observed_ms == 1000);
    assert(restored[1].metadata.flags == wardrive::SourceKindKnown && !restored[1].metadata.wifi_standard &&
           !restored[1].metadata.channel_width_mhz && !restored[1].metadata.center_frequency_mhz);
    assert(restored[2].metadata.flags == 0 && !restored[2].metadata.wifi_standard &&
           !restored[2].metadata.channel_width_mhz && !restored[2].metadata.center_frequency_mhz);
    source.stop();
}
}
int main() {
    mapper(); source_and_journal();
    std::cout << "WifiMetadata=" << sizeof(WifiMetadata) << " Network=" << sizeof(Network)
              << " PreviousNetwork=" << sizeof(PreviousNetwork)
              << " Fixed64Delta=" << (sizeof(Network) - sizeof(PreviousNetwork)) * WifiBackend::capacity << '\n';
}
