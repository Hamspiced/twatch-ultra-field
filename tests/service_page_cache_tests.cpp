// SPDX-License-Identifier: GPL-3.0-only
#include "services/services.hpp"
#include "field_services_io.hpp"
#include <algorithm>
#include <cassert>
#include <cstring>
#include <iostream>
#include <memory>
#include <set>
#include <string>
using namespace field;
using namespace field::services;
namespace {
constexpr PageAccess access{3,11};
std::uint64_t now(void*) { return 0; }
struct Wire final : upload::TlsChannel {
    std::string reply;
    std::size_t at = 0;
    unsigned connections = 0, writes = 0, reads = 0;
    bool connect(const char*, const char*, std::uint32_t) override { ++connections; return true; }
    std::size_t write(const std::uint8_t*, std::size_t size) override { ++writes; return size; }
    upload::Read read(std::uint8_t* bytes, std::size_t capacity) override {
        ++reads; const auto size = std::min(capacity, reply.size() - at);
        std::copy_n(reply.data() + at, size, reinterpret_cast<char*>(bytes)); at += size;
        return {size,size ? upload::IoState::data : upload::IoState::eof};
    }
    void close() override {}
    void response(const std::string& body) {
        at = 0;
        reply = "HTTP/1.1 200 OK\r\nContent-Type: application/json\r\nContent-Length: " +
            std::to_string(body.size()) + "\r\n\r\n" + body;
    }
};
std::string page(Operation operation, unsigned first, unsigned last, const std::string& cursor = "",
                 unsigned deleted = 0) {
    const char* array = operation == Operation::wigle_search || operation == Operation::wigle_standings ? "results" :
        operation == Operation::wigle_groups ? "groups" : operation == Operation::wigle_members ? "users" : "all_time";
    std::string body = "{\"success\":true,\"totalResults\":28,\"totalUsers\":28,\"" + std::string(array) + "\":[";
    for (unsigned i = first; i < last; ++i) {
        if (i != first) body += ',';
        const auto key = operation == Operation::wigle_search ? "netid" :
            operation == Operation::wigle_groups ? "groupId" :
            operation == Operation::wigle_standings ? "userName" : "username";
        body += "{\"" + std::string(key) + "\":\"fixture" + std::to_string(i) +
            "\",\"rank\":" + std::to_string(1000 + i);
        if (operation == Operation::wigle_members && i < deleted) body += ",\"status\":\"L\"";
        body += "}";
    }
    body += "]";
    if (!cursor.empty()) body += ",\"searchAfter\":\"" + cursor + "\"";
    return body + "}";
}
struct Owner {
    std::unique_ptr<ServerPageCache> cache = std::make_unique<ServerPageCache>();
    std::unique_ptr<upload::Config> config = std::make_unique<upload::Config>();
    Wire wire;
    std::uint64_t generation = 0;
    Owner() {
        config->sdk_trust_bundle = true;
        std::strcpy(config->api_name.data(), "fixture");
        std::strcpy(config->api_token.data(), "fixture-invalid");
        std::strcpy(config->api_key.data(), "fixture-invalid");
    }
    void run(Query& query, Result& result, const std::string& body = "",
             PageAccess stamp = access, bool credential_lease = true, bool retained = true) {
        query.generation = ++generation;
        config->provider = provider(query.operation);
        auto workspace = std::make_unique<Workspace>();
        const auto connections = wire.connections;
        const auto writes = wire.writes;
        const auto reads = wire.reads;
        if (!query.local_page.snapshot_token) wire.response(body);
        {
            Client client(*config, wire, now, nullptr, *workspace, retained ? cache.get() : nullptr);
            const bool local = query.local_page.snapshot_token != 0;
            client.gates({true,!local,!local,!local,!local,credential_lease,query.generation,stamp});
            client.begin(query);
            unsigned budget = 1000;
            while (client.busy() && budget--) client.poll();
            assert(budget);
            result = client.result();
        } // Ordinary transient Client retirement must not destroy retained pages.
        std::fill(reinterpret_cast<unsigned char*>(workspace.get()),
                  reinterpret_cast<unsigned char*>(workspace.get()) + sizeof(Workspace), 0);
        if (query.local_page.snapshot_token)
            assert(wire.connections == connections && wire.writes == writes && wire.reads == reads);
    }
};
void client_stamp_swap() {
    for (bool retained : {false,true}) for (bool credential_change : {false,true}) {
        Owner owner; Query query; query.operation = Operation::wigle_groups; query.generation = 1;
        auto workspace = std::make_unique<Workspace>();
        owner.wire.response(page(query.operation, 0, 20));
        Client client(*owner.config, owner.wire, now, nullptr, *workspace, retained ? owner.cache.get() : nullptr);
        Gates gates{true,true,true,true,true,true,query.generation,access};
        client.gates(gates);
        assert(client.begin(query));
        client.poll(); client.poll(); client.poll(); // Partial old-account response already received.
        assert(client.busy() && owner.wire.reads == 1);
        if (credential_change) ++gates.page_access.credential_epoch;
        else ++gates.page_access.privacy_revision;
        client.gates(gates);
        assert(client.poll() == Status::Cancelled && client.result().count == 0);
        assert(!owner.cache->retained());
        assert(std::all_of(workspace->response.begin(), workspace->response.end(), [](char c) { return c == 0; }));
    }
}
void remember(const Result& result, std::set<std::string>& seen) {
    assert(result.status == Status::Success);
    for (std::size_t i = 0; i < result.count; ++i)
        assert(seen.insert(result.rows[i].id[0] ? result.rows[i].id.data() : result.rows[i].name.data()).second);
}
void search_and_standings() {
    for (const auto operation : {Operation::wigle_search,Operation::wigle_standings}) {
        Owner owner; Query query; query.operation = operation; query.page_size = 20;
        auto result = std::make_unique<Result>();
        std::set<std::string> seen;
        owner.run(query, *result, page(operation, 0, 20, "real-provider-next"));
        assert(result->count == 8 && result->next_local_page.snapshot_token && !result->next_cursor[0] &&
               !result->next_provider_offset && !result->truncated);
        remember(*result, seen);
        query.local_page = result->next_local_page;
        owner.run(query, *result);
        assert(result->count == 8 && result->next_local_page.row_offset == 16 && !result->next_cursor[0]);
        remember(*result, seen);
        query.local_page = result->next_local_page;
        owner.run(query, *result);
        remember(*result, seen);
        assert(result->count == 4 && !result->next_local_page.snapshot_token && !owner.cache->retained());
        if (operation == Operation::wigle_search) assert(std::string(result->next_cursor.data()) == "real-provider-next");
        else assert(result->next_provider_offset == 20 && result->rows[0].number(Metric::Rank) == 1016);
        assert(seen.size() == 20 && owner.wire.connections == 1);
        query.local_page = {};
        if (operation == Operation::wigle_search) query.cursor = result->next_cursor;
        else query.offset = *result->next_provider_offset;
        owner.run(query, *result, page(operation, 20, 28));
        remember(*result, seen);
        assert(seen.size() == 28 && owner.wire.connections == 2);
    }
}
void unpaged_snapshot_drain() {
    for (const auto operation : {Operation::wigle_groups,Operation::wigle_members,Operation::wdgw_leaderboard}) {
        Owner owner; Query query; query.operation = operation;
        std::strcpy(query.group.data(), "fixture");
        auto result = std::make_unique<Result>();
        const bool members = operation == Operation::wigle_members;
        const auto end = members ? 12U : 10U;
        owner.run(query, *result, page(operation, 0, end, "", members ? 2 : 0));
        std::set<std::string> seen; remember(*result, seen);
        assert(!result->next_cursor[0] && !result->next_provider_offset);
        query.local_page = result->next_local_page;
        owner.wire.response(page(operation, 2, end)); // Live endpoint changed; it MUST NOT be fetched.
        owner.run(query, *result);
        remember(*result, seen);
        assert(result->count == 2 && !result->next_local_page.snapshot_token && seen.size() == 10);
        assert(owner.wire.connections == 1);
    }
}
void failure_and_scope() {
    {
        Owner owner; Query query; query.operation = Operation::wigle_search;
        auto result = std::make_unique<Result>();
        owner.run(query, *result, page(query.operation, 0, 10, "next"), access, true, false);
        assert(result->status == Status::TooLarge && result->count == 0 && !result->next_cursor[0]);
        owner.run(query, *result, page(query.operation, 0, 8, std::string(193, 'x')));
        assert(result->status == Status::TooLarge && result->count == 0);
    }
    for (unsigned mutation = 0; mutation < 9; ++mutation) {
        Owner owner; Query query; query.operation = Operation::wigle_groups;
        auto result = std::make_unique<Result>();
        owner.run(query, *result, page(query.operation, 0, 10));
        query.local_page = result->next_local_page;
        PageAccess stamp = access; bool credential = true;
        switch (mutation) {
        case 0: ++stamp.credential_epoch; break;
        case 1: ++stamp.privacy_revision; break;
        case 2: credential = false; break;
        case 3: std::strcpy(query.group.data(), "changed"); break;
        case 4: query.bounds = Bounds{0,1,0,1}; break;
        case 5: query.board = Board::Today; break;
        case 6: ++query.local_page.row_offset; break;
        case 7: owner.cache->invalidate(); break;
        case 8: stamp = {}; break;
        }
        owner.run(query, *result, "", stamp, credential);
        assert(result->status == Status::Denied && result->count == 0 && !owner.cache->retained());
        assert(owner.wire.connections == 1);
    }
    {
        Owner owner; Query query; query.operation = Operation::wigle_groups;
        auto result = std::make_unique<Result>();
        owner.run(query, *result, page(query.operation, 0, 10));
        const auto old_token = result->next_local_page;
        owner.run(query, *result, page(query.operation, 10, 20)); // Fresh query invalidates prior snapshot.
        assert(result->next_local_page.snapshot_token != old_token.snapshot_token);
        query.local_page = old_token;
        owner.run(query, *result);
        assert(result->status == Status::Denied && !owner.cache->retained());
    }
}
struct NoNetwork final : arduino::FieldNetworkIo, upload::TlsChannel {
    unsigned calls = 0;
    bool valid_utc() const override { return false; }
    bool begin_sta(const arduino::FieldNetworkCredentials&) override { ++calls; return false; }
    arduino::FieldIoStep sta_status() const override { return arduino::FieldIoStep::Error; }
    bool begin_dns(const char*) override { ++calls; return false; }
    arduino::FieldDnsState dns_state() const override { return arduino::FieldDnsState::Idle; }
    bool stop_sta() override { ++calls; return true; }
    upload::TlsChannel& tls() override { return *this; }
    bool connect(const char*,const char*,std::uint32_t) override { ++calls; return false; }
    std::size_t write(const std::uint8_t*,std::size_t) override { ++calls; return 0; }
    upload::Read read(std::uint8_t*,std::size_t) override { ++calls; return {0,upload::IoState::error}; }
    void close() override {}
};
void worker_adapter_local_gate() {
    Owner owner; Query query; query.operation = Operation::wigle_groups;
    auto result = std::make_unique<Result>();
    owner.run(query, *result, page(query.operation, 0, 10));
    query.local_page = result->next_local_page;
    ++query.generation;
    auto workspace = std::make_unique<Workspace>();
    arduino::FieldNetworkCredentials no_ssid;
    NoNetwork network;
    arduino::FieldServicesIo io(*owner.config, *workspace, network, now, nullptr, owner.cache.get());
    arduino::FieldIoLease lease{query.generation,true,true,true,access};
    assert(io.begin(query, no_ssid, lease) && !io.quiescent());
    assert(io.poll(lease).resources_released && io.result().status == Status::Success && io.result().count == 2);
    assert(network.calls == 0);
}
bool has_fixture_bytes(const ServerPageCache& cache, const std::string& fixture) {
    const auto* first = reinterpret_cast<const char*>(&cache);
    return std::search(first, first + sizeof(cache), fixture.begin(), fixture.end()) != first + sizeof(cache);
}
void wipe_and_cancel() {
    Owner owner; Query query; query.operation = Operation::wigle_groups;
    auto result = std::make_unique<Result>();
    const std::string marker = "UNIQUE_PRIVATE_RESPONSE_FIXTURE";
    auto body = page(query.operation, 0, 10);
    body.insert(body.size() - 1, ",\"fixture_marker\":\"" + marker + "\"");
    owner.run(query, *result, body);
    assert(owner.cache->retained() && has_fixture_bytes(*owner.cache, marker));
    query.local_page = result->next_local_page;
    auto workspace = std::make_unique<Workspace>();
    arduino::FieldNetworkCredentials no_ssid;
    NoNetwork network;
    arduino::FieldServicesIo io(*owner.config, *workspace, network, now, nullptr, owner.cache.get());
    ++query.generation;
    arduino::FieldIoLease lease{query.generation,true,true,true,access};
    io.cancel(query.generation); // Before first publication/admission.
    assert(!io.begin(query, no_ssid, lease));
    assert(io.result().status == Status::Cancelled && !owner.cache->retained());
    assert(!has_fixture_bytes(*owner.cache, marker) && !network.calls);
    query.local_page = {};
    owner.run(query, *result, body);
    query.local_page = result->next_local_page; ++query.generation;
    arduino::FieldServicesIo next(*owner.config, *workspace, network, now, nullptr, owner.cache.get());
    lease.generation = query.generation;
    assert(next.begin(query, no_ssid, lease));
    ++lease.page_access.privacy_revision; // Revoke between local decode and final publication.
    assert(next.poll(lease).status == Status::Cancelled && next.quiescent());
    assert(next.result().count == 0 && !owner.cache->retained() && !has_fixture_bytes(*owner.cache, marker));
}
}
int main() {
    search_and_standings(); unpaged_snapshot_drain(); failure_and_scope(); worker_adapter_local_gate(); wipe_and_cancel();
    client_stamp_swap();
    static_assert(!std::is_copy_constructible<ServerPageCache>::value);
    std::cout << "Lossless retained pages/access/epoch/no-HTTP tests passed; cache=" << sizeof(ServerPageCache) << '\n';
}
