// SPDX-License-Identifier: GPL-3.0-only
#include "services.hpp"
#include <algorithm>
#include <cassert>
#include <cstring>
#include <string>
#include <memory>
#include <iostream>
using namespace field;
using namespace field::services;
namespace {
template<std::size_t N> void assign(std::array<char, N>& dst, const char* text) {
    assert(std::strlen(text) < N);
    std::strcpy(dst.data(), text);
}
struct Wire : upload::TlsChannel {
    std::string reply, sent, host;
    std::size_t read_at = 0, write_limit = 7, read_limit = 11;
    unsigned connects = 0, closes = 0;
    bool connect_ok = true, pending = false, error = false, expect_bundle = false;
    bool connect(const char* hostname, const char* ca, std::uint32_t timeout) override {
        assert(timeout > 0 && ((expect_bundle && !ca) || (!expect_bundle && ca && *ca)));
        ++connects;
        host = hostname;
        return connect_ok;
    }
    std::size_t write(const std::uint8_t* data, std::size_t size) override {
        assert(size <= 512);
        const auto count = std::min(write_limit, size);
        sent.append(reinterpret_cast<const char*>(data), count);
        return count;
    }
    upload::Read read(std::uint8_t* data, std::size_t capacity) override {
        assert(capacity <= 512);
        if (pending) return {0, upload::IoState::pending};
        if (error) return {0, upload::IoState::error};
        const auto count = std::min({capacity, reply.size() - read_at, read_limit});
        std::copy_n(reply.data() + read_at, count, reinterpret_cast<char*>(data));
        read_at += count;
        return {count, count ? upload::IoState::data : upload::IoState::eof};
    }
    void close() override { ++closes; }
};
std::string response(std::string body, unsigned status = 200) {
    return "HTTP/1.1 " + std::to_string(status) + " OK\r\nContent-Type: application/json\r\nContent-Length: " +
        std::to_string(body.size()) + "\r\n\r\n" + body;
}
std::uint64_t now(void* p) { return *static_cast<std::uint64_t*>(p); }
Gates enabled(std::uint64_t generation = 1) { return {true,true,true,true,true,true,generation}; }
void pump(Client& client) {
    unsigned budget = 20000;
    while (client.busy() && budget--) client.poll();
    assert(budget);
}
void decode_fixtures() {
    Result result;
    Query q; q.generation = 13;
    q.operation = Operation::wigle_search;
    assert(decode_response(q, R"({"success":true,"results":[{"netid":"00:11:22:33:44:55","ssid":"Caf\u00e9","trilat":0,"trilong":0,"channel":6,"encryption":"WPA2"}],"searchAfter":"a&b=1","totalResults":99})", result));
    assert(result.count == 1 && result.rows[0].latitude == 0 && result.rows[0].channel == 6);
    assert(result.total == 99 && std::string(result.next_cursor.data()) == "a&b=1");
    assert(result.generation == 13 && std::string(result.rows[0].ssid.data()) == "Café");
    assert(!decode_response(q, R"({"success":false,"results":[]})", result));
    assert(!decode_response(q, R"({"success":true,"error":"rejected","results":[]})", result));
    assert(!decode_response(q, R"({"success":true,"success":true,"results":[]})", result));
    q.operation = Operation::wigle_user;
    assert(decode_response(q, R"({"success":true,"user":"fixture","rank":23,"statistics":{"discoveredWiFiGPS":0,"discoveredBtGPS":15}})", result));
    assert(result.count == 1 && result.rows[0].number(Metric::Rank) == 23);
    assert(result.rows[0].number(Metric::WifiGps) == 0);
    assert(!result.rows[0].number(Metric::CellGps));
    q.operation = Operation::wigle_standings;
    assert(decode_response(q, R"({"results":[{"userName":"anonymous","rank":1},{"userName":"A","rank":55}],"totalUsers":100})", result));
    assert(result.count == 2 && result.rows[1].number(Metric::Rank) == 55);
    q.operation = Operation::wigle_groups;
    assert(decode_response(q, R"({"groups":[{"groupId":"test","groupName":"fixture","owner":"A","members":4,"total":50,"discovered":40}]})", result));
    assert(result.rows[0].number(Metric::Members) == 4);
    q.operation = Operation::wigle_members;
    assert(decode_response(q, R"({"group":{"groupName":"fixture"},"users":[{"username":"old","status":"L"},{"username":"A","discovered":5}]})", result));
    assert(result.count == 1 && !result.truncated && std::string(result.rows[0].name.data()) == "A");
    q.operation = Operation::wdgw_me;
    assert(decode_response(q, R"({"ok":true,"username":"fixture","total":12,"wifi":0,"your_rank":{"all_time":"15","week":7,"today":null,"top_n":4},"credits":{"balance":3}})", result));
    assert(result.rows[0].number(Metric::Rank) == 15);
    assert(result.rows[0].number(Metric::RankWeek) == 7);
    assert(!result.rows[0].number(Metric::RankToday));
    assert(!result.rows[0].number(Metric::MonthRank));
    assert(result.rows[0].number(Metric::Credits) == 3);
    q.operation = Operation::wdgw_leaderboard; q.board = Board::Today;
    assert(decode_response(q, R"({"_as_of":"fixture","today":[{"username":"A","total":7,"wifi":5},{"total":2}]})", result));
    assert(result.count == 2 && result.rows[1].name[0] == 0);
    assert(!result.rows[0].number(Metric::Rank)); // No fabricated server rank.
    q.board = Board::Gangs;
    assert(decode_response(q, R"({"gangs":[{"name":"g","member_count":5,"ap_count":9}]})", result));
    assert(result.rows[0].number(Metric::Total) == 9);
    q.board = Board::Cells;
    assert(decode_response(q, R"({"cells":[{"username":"A","cells":12}]})", result));
    assert(result.rows[0].number(Metric::Cells) == 12);
    q.operation = Operation::wigle_groups;
    std::string large = R"({"groups":[)";
    for (unsigned i = 0; i < 12; ++i) large += (i ? "," : "") + std::string(R"({"groupName":"A"})");
    large += "]}";
    assert(!decode_response(q, large, result) && result.status == Status::TooLarge && result.count == 0);
    auto cache = std::make_unique<ServerPageCache>();
    const PageAccess access{1,1};
    assert(decode_response(q, large, result, cache.get(), access));
    assert(result.count == 8 && !result.truncated && result.next_local_page.snapshot_token &&
           result.next_cursor[0] == 0);
    q.local_page = result.next_local_page;
    assert(decode_response(q, {}, result, cache.get(), access) && result.count == 4 &&
           !result.truncated && !result.next_local_page.snapshot_token && !cache->retained());
}
void wire_fixtures() {
    auto storage = std::make_unique<Workspace>();
    auto config = std::make_unique<upload::Config>();
    // Deliberately invalid fixture-only credentials/certificate; never sent to a network.
    assign(config->api_name, "fixture"); assign(config->api_token, "invalid");
    assign(config->api_key, "fixture-invalid"); assign(config->ca_pem, "fixture-not-a-certificate");
    std::uint64_t clock = 0;
    Query query; query.generation = 1;
    query.operation = Operation::wigle_search;
    assign(query.cursor, "a&b=1 /");
    std::array<char, 128> tiny;
    tiny.fill('x');
    std::size_t size = 0;
    assert(!build_request(query, *config, tiny.data(), tiny.size(), size));
    assert(size == 0 && std::all_of(tiny.begin(), tiny.end(), [](char c) { return c == 0; }));
    std::array<char, 2048> request;
    Query path_query = query;
    assign(path_query.group, "group &1");
    path_query.offset = 100;
    for (const auto& fixture : {
            std::pair{Operation::wigle_user, "/api/v2/stats/user"},
            std::pair{Operation::wigle_groups, "/api/v2/stats/group"},
            std::pair{Operation::wigle_members, "/api/v2/group/groupMembers?groupid=group%20%261"},
            std::pair{Operation::wigle_standings, "/api/v2/stats/standings?sort=discovered&pagestart=100&pageend=107"}}) {
        path_query.operation = fixture.first;
        assert(build_request(path_query, *config, request.data(), request.size(), size));
        assert(std::string(request.data()).find(std::string("GET ") + fixture.second + " HTTP/1.1") == 0);
    }
    path_query.page_size = 21;
    assert(!build_request(path_query, *config, request.data(), request.size(), size));
    path_query = query;
    path_query.bounds = Bounds{20,10,-1,1};
    assert(!build_request(path_query, *config, request.data(), request.size(), size));
    path_query = query;
    assign(path_query.cursor, "bad\r\nInjected: value");
    assert(!build_request(path_query, *config, request.data(), request.size(), size));
    Wire wire;
    wire.reply = response(R"({"success":true,"results":[]})");
    Client client(*config, wire, now, &clock, *storage);
    assert(!client.begin(query) && client.result().status == Status::Denied && !wire.connects);
    client.gates(enabled());
    assert(client.begin(query));
    assert(!client.begin(query));
    pump(client);
    assert(client.result().status == Status::Success && wire.host == "api.wigle.net");
    assert(wire.sent.find("searchAfter=a%26b%3D1%20%2F") != std::string::npos);
    assert(wire.sent.find("GET /api/v2/network/search") == 0 && wire.sent.find("Authorization: Basic ") != std::string::npos);
    assert(std::all_of(storage->request.begin(), storage->request.end(), [](char c) { return !c; }));
    assert(std::all_of(storage->response.begin(), storage->response.end(), [](char c) { return !c; }));
    for (unsigned stage = 0; stage < 3; ++stage) {
        wire.read_at = 0; wire.sent.clear();
        assert(client.begin(query));
        for (unsigned i = 0; i < stage; ++i) client.poll();
        client.cancel(99);
        assert(client.busy());
        client.cancel(1);
        assert(!client.busy() && client.result().status == Status::Cancelled);
    }
    wire.read_at = 0; wire.sent.clear();
    assert(client.begin(query));
    auto gates = enabled(2); client.gates(gates);
    assert(client.poll() == Status::Cancelled && wire.sent.empty());
    client.gates(enabled());
    wire.read_at = 0; wire.pending = true; wire.write_limit = 512;
    assert(client.begin(query));
    client.poll(); client.poll(); client.poll(); // Connect, write, pending read.
    auto revoked = enabled(); revoked.credential_lease = false;
    client.gates(revoked);
    assert(client.poll() == Status::Cancelled && client.result().count == 0);
    client.gates(enabled());
    wire.pending = false;
    wire.read_at = 0;
    assert(client.begin(query));
    clock = config->total_timeout_ms;
    assert(client.poll() == Status::Timeout);
    clock = 0;
    for (auto raw : {
            response(R"({"success":true,"results":[]})", 401),
            std::string("HTTP/1.1 200 OK\r\nContent-Type: application/json\r\nContent-Length: 0\r\nContent-Length: 0\r\n\r\n"),
            std::string("HTTP/1.1 200 OK\r\nContent-Type: application/json\r\nContent-Encoding: gzip\r\n\r\n{}"),
            response(R"({"success":true,"results":[],"success":false})")}) {
        wire.reply = raw; wire.read_at = 0;
        assert(client.begin(query)); pump(client);
        assert(client.result().status != Status::Success && client.result().count == 0);
    }
    const std::string body = R"({"success":true,"results":[]})";
    char length[32]; std::snprintf(length, sizeof(length), "%zx", body.size());
    wire.reply = "HTTP/1.1 200 OK\r\nContent-Type: application/json\r\nTransfer-Encoding: chunked\r\n\r\n" +
        std::string(length) + "\r\n" + body + "\r\n0\r\n\r\n";
    wire.read_at = 0;
    assert(client.begin(query)); pump(client);
    assert(client.result().status == Status::Success);
    wire.reply = response(std::string(33000, 'x')); wire.read_at = 0;
    assert(client.begin(query)); pump(client);
    assert(client.result().status == Status::TooLarge);
    config->provider = upload::Provider::wdgwars;
    query.operation = Operation::wdgw_me;
    wire.reply = response(R"({"ok":true,"username":"fixture","wifi":0})"); wire.read_at = 0; wire.sent.clear();
    assert(client.begin(query)); pump(client);
    assert(client.result().status == Status::Success && wire.host == "wdgwars.pl");
    assert(wire.sent.find("GET /api/me HTTP/1.1") == 0);
    assert(wire.sent.find("X-API-Key: fixture-invalid") != std::string::npos);
    query.operation = Operation::wdgw_leaderboard;
    assert(build_request(query, *config, request.data(), request.size(), size));
    assert(std::string(request.data()).find("GET /api/leaderboard HTTP/1.1") == 0);
    query.operation = Operation::wdgw_me;
    config->ca_pem.fill(0);
    const auto before_ca_denial = wire.connects;
    assert(!client.begin(query) && client.result().status == Status::Denied && wire.connects == before_ca_denial);
    config->sdk_trust_bundle = true;
    wire.expect_bundle = true; wire.read_at = 0;
    assert(client.begin(query)); pump(client);
    assert(client.result().status == Status::Success);
    query.operation = Operation::wardrift_statistics;
    const auto connects = wire.connects;
    assert(!client.begin(query) && client.result().status == Status::Unsupported && wire.connects == connects);
    query.operation = Operation::wdgw_me;
    auto denied = enabled(); denied.dns_ready = false; client.gates(denied);
    assert(!client.begin(query) && wire.connects == connects);
}
}
int main() {
    decode_fixtures();
    wire_fixtures();
    std::cout << "Workspace=" << sizeof(Workspace) << " Client=" << sizeof(Client) << " Row=" << sizeof(Row) << '\n';
}
