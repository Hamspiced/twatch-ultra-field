// SPDX-License-Identifier: GPL-3.0-only
#include "gnss_diagnostics/diagnostics.hpp"
#include <cstdlib>
#include <iostream>
#include <string>
#include <vector>

namespace {
void check(bool value, int line) {
    if (!value) {
        std::cerr << "GNSS receiver diagnostic invariant failed at line " << line << '\n';
        std::exit(1);
    }
}
#define CHECK(value) check((value), __LINE__)
std::string sentence(const std::string& body) {
    unsigned checksum = 0;
    for (unsigned char byte : body) checksum ^= byte;
    constexpr char hex[] = "0123456789ABCDEF";
    return "$" + body + "*" + hex[checksum >> 4] + hex[checksum & 15] + "\r\n";
}
void feed(field::gnss::Parser& parser, const std::string& body, std::uint64_t now) {
    for (char byte : sentence(body)) parser.feed(byte, now);
}
}
int main() {
    field::gnss::Parser parser;
    field::gnss::Snapshot snapshot;
    parser.reset(100, true);
    feed(parser, "GPGSV,2,1,08,01,40,083,41,02,17,273,,03,23,120,00,04,10,300,35", 200);
    parser.snapshot(201, snapshot);
    CHECK(snapshot.powered && snapshot.satellite_count == 4 && !snapshot.complete);
    bool missing = false, explicit_zero = false;
    for (std::size_t i = 0; i < snapshot.satellite_count; ++i) {
        if (snapshot.satellites[i].prn == 2) missing = !snapshot.satellites[i].cn0_dbhz;
        if (snapshot.satellites[i].prn == 3)
            explicit_zero = snapshot.satellites[i].cn0_dbhz && *snapshot.satellites[i].cn0_dbhz == 0;
    }
    CHECK(missing && explicit_zero);
    feed(parser, "GPGSV,2,2,08,05,50,010,45,06,30,020,42,07,20,030,39,08,10,040,35", 220);
    parser.snapshot(221, snapshot);
    CHECK(snapshot.satellite_count == 8 && snapshot.complete && !snapshot.stale);
    CHECK(snapshot.gsv_count == 1 && snapshot.gsv_cycles[0].complete);
    feed(parser, "GNGGA,123519,4807.038,N,01131.000,E,1,08,0.9,545.4,M,46.9,M,,", 230);
    std::vector<std::string> fields{"GNGSA", "A", "3", "04", "05"};
    for (unsigned i = 0; i < 10; ++i) fields.emplace_back();
    fields.insert(fields.end(), {"1.8", "1.0", "1.5", "1"});
    std::string gsa;
    for (const auto& field : fields) {
        if (!gsa.empty()) gsa += ',';
        gsa += field;
    }
    feed(parser, gsa, 240);
    parser.snapshot(241, snapshot);
    CHECK(snapshot.gga.present && snapshot.gga.quality && *snapshot.gga.quality == 1);
    CHECK(snapshot.gga.satellites_used && *snapshot.gga.satellites_used == 8);
    CHECK(snapshot.gga.hdop && *snapshot.gga.hdop > 0.89f && *snapshot.gga.hdop < 0.91f);
    CHECK(snapshot.gsa_count == 1 && snapshot.gsa[0].fix_dimension && *snapshot.gsa[0].fix_dimension == 3);
    CHECK(snapshot.gsa[0].used_prn_count == 2 && snapshot.gsa[0].system_id && *snapshot.gsa[0].system_id == 1);
    auto damaged = sentence("GPGSV,1,1,00");
    damaged[damaged.size() - 4] = damaged[damaged.size() - 4] == '0' ? '1' : '0';
    for (char byte : damaged) parser.feed(byte, 250);
    parser.snapshot(251, snapshot);
    CHECK(snapshot.counters.checksum_errors != 0 && snapshot.satellite_count == 8);
    parser.snapshot(20000, snapshot);
    CHECK(snapshot.stale && snapshot.gga.stale);
    for (std::size_t i = 0; i < snapshot.satellite_count; ++i) CHECK(snapshot.satellites[i].stale);
    parser.reset(21000, false);
    parser.snapshot(21001, snapshot);
    CHECK(!snapshot.powered && !snapshot.has_data && snapshot.satellite_count == 0);
    parser.reset(22000, true);
    unsigned random = 0x31415926;
    for (unsigned i = 0; i < 20000; ++i) {
        random = random * 1664525u + 1013904223u;
        parser.feed(static_cast<char>(random >> 24), 22001 + i);
    }
    parser.snapshot(43000, snapshot);
    CHECK(snapshot.satellite_count <= field::gnss::satellite_capacity);
    CHECK(snapshot.gsv_count <= field::gnss::source_capacity && snapshot.gsa_count <= field::gnss::source_capacity);
    std::cout << "Actual GSV/GGA/GSA fields, missing-vs-zero C/N0, multipart, stale, reset and bounded input passed\n";
}
