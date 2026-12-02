// SPDX-License-Identifier: GPL-3.0-only
#include "upload_flow/exporter.hpp"
#include "upload_flow/actor_operation.hpp"
#include "session_storage/csv_import.hpp"
#include <algorithm>
#include <cstring>
#include <cstdlib>
#include <iostream>
#include <vector>

namespace {
using namespace field;
using namespace upload_flow;
std::size_t checks{0};
void check(bool value, const char* text, int line) {
    ++checks;
    if (!value) { std::cerr << line << ": " << text << '\n'; std::exit(1); }
}
#define CHECK(v) check((v), #v, __LINE__)
template<std::size_t N> void set(std::array<char, N>& value, const char* text) {
    CHECK(std::strlen(text) < N); value.fill(0); std::strcpy(value.data(), text);
}
Credentials credentials() {
    Credentials c;
    set(c.wifi_ssid, "fixture-network"); set(c.wifi_password, "fixture-password");
    set(c.wigle_name, "fixture-name"); set(c.wigle_token, "fixture-token");
    set(c.wardrift_key, "fixture-wardrift"); set(c.wdgwars_key, "fixture-wdg");
    return c;
}
std::string response(unsigned status, std::string_view body) {
    return "HTTP/1.1 " + std::to_string(status) + " Fixture\r\nContent-Length: " +
           std::to_string(body.size()) + "\r\n\r\n" + std::string(body);
}
std::uint64_t clock_now(void* p) { return *static_cast<std::uint64_t*>(p); }
bool journal_sink(void* p, const std::uint8_t* bytes, std::size_t count) {
    auto& out = *static_cast<std::vector<std::uint8_t>*>(p);
    out.insert(out.end(), bytes, bytes + count); return true;
}
wardrive::Observation sample() {
    wardrive::Observation o;
    o.key = "00:11:22:33:44:55"; o.name = "visible,\"network\"\r\nx"; o.auth = "[WPA2]";
    o.rssi = -43; o.channel = 6; o.frequency_mhz = 2437;
    o.observed_ms = 1000; o.utc_seconds = 1700000000;
    o.location = wardrive::Location{43.1, -76.2, 5.0, 3.0, 999};
    return o;
}
struct Fake final : Platform, ExportIo {
    std::uint64_t privacy_revision() const override { return privacy.revision(); }
    std::array<std::vector<std::uint8_t>, 2> journals;
    std::vector<std::uint8_t> csv;
    std::vector<ReceiptBytes> receipts;
    std::array<std::string, 3> wires{};
    wardrive::PrivacyPolicy privacy;
    Exporter exporter{*this, privacy};
    std::optional<upload::Transport> attempt;
    std::size_t selected{0}, journal_offset{0};
    bool preparing{false}, held{false}, net{false}, paused{false}, closed{false};
    bool tools_ack{true}, reject_storage{false}, reject_network{false}, reject_dns{false};
    bool fail_export_write{false}, fail_receipt{false}, reject_wdg{false};
    bool corrupt_receipts{false};
    bool warn_cleanup{false};
    bool prechecking{false};
    bool drift_on_started_receipt{false};
    PreparedRuns prepared_cache;
    unsigned network_calls{0}, dns_calls{0};
    unsigned io{0}, restored{0}, attempts{0}, release_wait{0}, receipt_calls{0}, receipt_fail_at{0};
    Provider provider{Provider::wigle};
    std::uint64_t now{0};
    struct File final : upload::FrozenReader {
        Fake& owner; std::size_t at{0};
        explicit File(Fake& f) : owner(f) {}
        bool open(const sessions::FrozenFile& f) override { at = 0; return f.bytes == owner.csv.size(); }
        upload::Read read(std::uint8_t* out, std::size_t capacity) override {
            CHECK(owner.held);
            const auto n = std::min(capacity, owner.csv.size() - at);
            std::copy_n(owner.csv.data() + at, n, out); at += n;
            return {n, n ? upload::IoState::data : upload::IoState::eof};
        }
        bool rewind() override { at = 0; return true; }
        void close() override {}
    } file{*this};
    struct Tls final : upload::TlsChannel {
        Fake& owner;
        std::string incoming; std::size_t at{0};
        explicit Tls(Fake& f) : owner(f) {}
        bool connect(const char* hostname, const char* ca, std::uint32_t timeout) override {
            CHECK(owner.net && owner.held && owner.closed && owner.paused);
            CHECK(ca == nullptr && timeout > 0);
            const auto expected = owner.provider == Provider::wigle ? "api.wigle.net" :
                owner.provider == Provider::wardrift ? "wardrift.net" : "wdgwars.pl";
            CHECK(std::string_view(hostname) == expected);
            incoming = response(200, owner.provider == Provider::wigle ? "{\"success\":true}" :
                owner.provider == Provider::wardrift ? "{\"duplicate\":true,\"item_count\":0}" :
                owner.reject_wdg ? "{\"ok\":false,\"error\":\"rejected\"}" : "{\"ok\":true}");
            at = 0; return true;
        }
        std::size_t write(const std::uint8_t* bytes, std::size_t count) override {
            count = std::min<std::size_t>(count, 7);
            owner.wires[static_cast<unsigned>(owner.provider)].append(reinterpret_cast<const char*>(bytes), count);
            return count;
        }
        upload::Read read(std::uint8_t* out, std::size_t capacity) override {
            const auto n = std::min({capacity, std::size_t{9}, incoming.size() - at});
            std::copy_n(incoming.data() + at, n, out); at += n;
            return {n, n ? upload::IoState::data : upload::IoState::eof};
        }
        void close() override {}
    } tls{*this};
    Fake() {
        for (auto& bytes : journals) {
            storage::JournalWriter writer({}, journal_sink, &bytes);
            CHECK(writer.append(sample()) == storage::Result::ok);
            auto no_time = sample(); no_time.utc_seconds.reset();
            CHECK(writer.append(no_time) == storage::Result::ok);
            auto client = sample(); client.wifi_client = true;
            CHECK(writer.append(client) == storage::Result::ok);
            auto opted = sample(); opted.name = "home_nomap";
            CHECK(writer.append(opted) == storage::Result::ok);
        }
    }
    void request_tools_quiesce() override { paused = true; ++io; }
    bool tools_idle() override { return tools_ack; }
    bool close_logging() override { CHECK(paused && tools_ack); closed = true; ++io; return true; }
    Step logging_closed() override { return closed ? Step::ready : Step::pending; }
    Step acquire_storage() override {
        CHECK(closed && paused); ++io;
        if (reject_storage) return Step::error;
        held = true; return Step::ready;
    }
    void catalogue_begin(std::uint64_t, const Selection* selected_runs) override {
        CHECK(held); ++io;
        prechecking = selected_runs && selected_runs->provider_mask == 0;
    }
    Step catalogue_tick(std::array<Run, max_runs>& rows, std::size_t& count) override {
        CHECK(held); count = 2; rows[0].id = 10; rows[1].id = 20;
        rows[0].receipts_corrupt = corrupt_receipts;
        return Step::ready;
    }
    Step prepare_run(std::uint64_t id, Run& result) override {
        CHECK(held);
        if (!preparing) { if (!exporter.begin(id)) return Step::error; preparing = true; }
        const auto step = exporter.tick(result);
        if (step != Step::pending) preparing = false;
        if (step == Step::error) result = exporter.progress();
        if (step == Step::ready) {
            if (prechecking) prepared_cache.remember(result);
            else if (!prepared_cache.unchanged(result, privacy.revision())) {
                result.privacy_checked = false;
                return Step::error;
            }
        }
        return step;
    }
    bool network_begin(const Credentials& c) override {
        ++network_calls;
        CHECK(held && closed && c.wifi_ssid[0]); ++io;
        net = !reject_network; return net;
    }
    Step network_tick() override { return net ? Step::ready : Step::error; }
    bool resolve_begin(Provider p) override { ++dns_calls; CHECK(net && held); provider = p; return true; }
    Step resolve_tick() override { return reject_dns ? Step::error : Step::ready; }
    bool attempt_begin(Provider p, const Credentials& c, const Run& run) override {
        CHECK(p == provider && net && held && run.privacy_checked);
        CHECK(run.eligible_rows == 1 && run.skipped_rows == 3);
        ++attempts;
        upload::Config config; config.provider = transport_provider(p); config.sdk_trust_bundle = true;
        config.api_name = c.wigle_name; config.api_token = c.wigle_token;
        config.api_key = p == Provider::wardrift ? c.wardrift_key : c.wdgwars_key;
        attempt.reset(); attempt.emplace(config, file, tls, clock_now, &now);
        attempt->gates({true, true, true, true, true});
        return attempt->begin(run.file);
    }
    upload::Outcome attempt_tick() override {
        CHECK(attempt.has_value()); attempt->poll(); return attempt->outcome();
    }
    void attempt_cancel() override { if (attempt) attempt->cancel(); }
    bool receipt_append(const Receipt& r) override {
        CHECK(held); ++receipt_calls;
        if (drift_on_started_receipt && r.state == ReceiptState::started)
            CHECK(privacy.block("00:00:00:00:00:99"));
        if (fail_receipt || receipt_calls == receipt_fail_at) return false;
        receipts.push_back(encode_receipt(r)); return true;
    }
    Step release_resources() override {
        ++io;
        if (attempt) { attempt->cancel(); attempt.reset(); }
        if (preparing) { exporter.cancel(); preparing = false; }
        if (release_wait) { --release_wait; return Step::pending; }
        net = false; held = false; return Step::ready;
    }
    void tools_restore(bool) override { CHECK(!net && !held); ++restored; paused = false; }
    bool cleanup_warning() const override { return warn_cleanup; }
    bool begin_export(std::uint64_t id, sessions::FrozenFile& output) override {
        CHECK(held && closed);
        if (id != 10 && id != 20) return false;
        selected = id == 10 ? 0 : 1; journal_offset = 0; csv.clear();
        set(output.path, "/upload-0000000000000001.csv"); return true;
    }
    upload::Read journal_read(std::uint8_t* out, std::size_t capacity) override {
        const auto& data = journals[selected];
        const auto n = std::min({capacity, std::size_t{19}, data.size() - journal_offset});
        std::copy_n(data.data() + journal_offset, n, out); journal_offset += n;
        return {n, n ? upload::IoState::data : upload::IoState::eof};
    }
    bool csv_write(const std::uint8_t* p, std::size_t n) override {
        if (fail_export_write) return false;
        csv.insert(csv.end(), p, p + n); return true;
    }
    bool finish_export() override { return true; }
    void abort_export() override {}
};
Selection selection(unsigned mask = 7) {
    Selection s; s.run_ids[0] = 10; s.count = 1; s.provider_mask = mask; s.explicitly_confirmed = true; return s;
}
bool terminal(const Coordinator& c) {
    return c.view().state == State::done || c.view().state == State::failed || c.view().state == State::cancelled;
}
void run(Coordinator& coordinator, Fake& fake) {
    for (unsigned n = 0; n < 10000; ++n) {
        coordinator.tick(++fake.now);
        if (terminal(coordinator)) return;
    }
    CHECK(false);
}
void full_flow() {
    Fake fake;
    Coordinator coordinator(fake);
    auto selected = selection(); selected.run_ids[1] = 20; selected.count = 2;
    CHECK(coordinator.start(selected, credentials()));
    CHECK(fake.io == 0 && fake.attempts == 0);
    run(coordinator, fake);
    CHECK(coordinator.view().state == State::done && coordinator.view().resources_released);
    CHECK(fake.restored == 1 && fake.attempts == 6 && coordinator.view().receipt_count == 6);
    CHECK(fake.receipts.size() == 12);
    for (const auto& bytes : fake.receipts) {
        Receipt decoded;
        CHECK(decode_receipt(bytes, decoded));
        CHECK(decoded.run_id == 10 || decoded.run_id == 20);
    }
    for (const auto& receipt : coordinator.view().receipts) {
        if (!receipt.durable) continue;
        CHECK(receipt.state == (receipt.provider == Provider::wardrift ? ReceiptState::duplicate : ReceiptState::accepted));
    }
    const auto& wardrift = fake.wires[1];
    CHECK(wardrift.find("POST /v1/ingest/signals HTTP/1.1") == 0);
    CHECK(wardrift.find("X-API-Key: fixture-wardrift\r\n") != std::string::npos);
    CHECK(wardrift.find("multipart") == std::string::npos && wardrift.find("fixture-wdg") == std::string::npos);
    CHECK(fake.wires[2].find("X-API-Key: fixture-wdg\r\n") != std::string::npos);
    CHECK(fake.wires[0].find("Authorization: Basic ") != std::string::npos);
    CHECK(wardrift.find("home_nomap") == std::string::npos);
    CHECK(wardrift.find("visible") != std::string::npos);
}
void list_and_failures() {
    {
        Fake fake; Coordinator c(fake);
        CHECK(c.request_list()); run(c, fake);
        CHECK(c.view().state == State::done && c.view().run_count == 2 && !fake.net && fake.attempts == 0);
    }
    for (unsigned error = 0; error < 7; ++error) {
        Fake fake; Coordinator c(fake);
        if (error == 0) fake.reject_storage = true;
        if (error == 1) fake.reject_network = true;
        if (error == 2) fake.reject_dns = true;
        if (error == 3) fake.fail_export_write = true;
        if (error == 4) fake.receipt_fail_at = 1;
        if (error == 5) fake.journals[0].pop_back();
        if (error == 6) fake.receipt_fail_at = 2;
        CHECK(c.start(selection(1), credentials())); run(c, fake);
        CHECK(c.view().state == State::failed && c.view().resources_released && fake.restored == 1);
        CHECK(!fake.held && !fake.net);
        if (error == 4 || error == 5) CHECK(fake.attempts == 0);
        if (error == 6) CHECK(c.view().receipts[0].state == ReceiptState::accepted && !c.view().receipts[0].durable);
    }
    {
        Fake fake; fake.reject_wdg = true; Coordinator c(fake);
        CHECK(c.start(selection(), credentials())); run(c, fake);
        CHECK(c.view().state == State::failed && c.view().receipt_count == 3);
        CHECK(c.view().receipts[0].state == ReceiptState::accepted);
        CHECK(c.view().receipts[1].state == ReceiptState::duplicate);
        CHECK(c.view().receipts[2].state == ReceiptState::failed);
    }
}
void cancellation() {
    for (bool after_send : {false, true}) {
        Fake fake; Coordinator c(fake);
        CHECK(c.start(selection(), credentials()));
        while (c.view().state != State::uploading) c.tick(++fake.now);
        if (after_send) {
            unsigned budget = 0;
            while (fake.wires[0].find("WigleWifi-1.6") == std::string::npos && budget++ < 10000)
                c.tick(++fake.now);
            CHECK(fake.wires[0].find("WigleWifi-1.6") != std::string::npos);
        }
        fake.release_wait = 3;
        c.cancel(); c.tick(++fake.now);
        CHECK(c.view().state == State::releasing && fake.restored == 0);
        run(c, fake);
        CHECK(c.view().state == State::cancelled && fake.restored == 1 && fake.attempts == 1);
        const auto expected = after_send ? ReceiptState::ambiguous : ReceiptState::cancelled;
        CHECK(c.view().receipts[0].state == expected);
        CHECK(c.view().receipts[0].outcome.delivery_ambiguous == after_send);
        CHECK(!fake.receipts.empty());
        Receipt reloaded;
        CHECK(decode_receipt(fake.receipts.back(), reloaded));
        CHECK(reloaded.state == expected && reloaded.outcome.delivery_ambiguous == after_send);
    }
}
void exact_raw_and_guards() {
    {
        Fake fake; Coordinator c(fake);
        CHECK(c.start(selection(2), credentials())); run(c, fake);
        const auto& wire = fake.wires[1];
        const auto split = wire.find("\r\n\r\n");
        CHECK(split != std::string::npos);
        CHECK(wire.substr(split + 4) == std::string(fake.csv.begin(), fake.csv.end()));
        CHECK(wire.find("Content-Length: " + std::to_string(fake.csv.size()) + "\r\n") != std::string::npos);
        CHECK(c.view().runs[0].privacy_checked && c.view().runs[0].eligible_rows == 1);
        CHECK(fake.wires[0].empty() && fake.wires[2].empty());
    }
    {
        Fake fake; fake.corrupt_receipts = true; Coordinator c(fake);
        CHECK(c.start(selection(), credentials())); run(c, fake);
        CHECK(c.view().state == State::failed && c.view().error == Error::receipt && fake.attempts == 0);
    }
    {
        Fake fake; fake.tools_ack = false; Coordinator c(fake);
        CHECK(c.start(selection(), credentials())); c.tick(10);
        CHECK(c.view().state == State::quiescing && !fake.held && !fake.closed);
        fake.now = 180011; c.tick(fake.now);
        if (!terminal(c)) run(c, fake);
        CHECK(c.view().state == State::failed && c.view().error == Error::timeout);
        CHECK(!fake.held && !fake.net && fake.restored == 1);
    }
    {
        Fake fake; Coordinator c(fake); auto s = selection(); s.run_ids[0] = 30;
        CHECK(c.start(s, credentials())); run(c, fake);
        CHECK(c.view().error == Error::selection && fake.attempts == 0);
    }
}

void wardrift_contract() {
    upload::Config config; config.provider = upload::Provider::wardrift; config.sdk_trust_bundle = true;
    set(config.api_key, "fixture-wardrift");
    sessions::FrozenFile file; set(file.path, "/run.csv"); file.bytes = 10485760;
    upload::Request request;
    CHECK(upload::build_request(config, file, request));
    CHECK(request.content_length == file.bytes && request.preamble_size == 0 && request.trailer_size == 0);
    ++file.bytes; CHECK(!upload::build_request(config, file, request));
    for (const auto& body : {"{\"duplicate\":true}", "{\"item_count\":1}", "{\"ok\":true,\"item_count\":2}"})
        CHECK(upload::parse_response(upload::Provider::wardrift, response(200, body)).result == sessions::UploadPoll::success);
    for (const auto& body : {"{}", "{\"item_count\":0}", "{\"error\":\"bad\",\"item_count\":4}",
         "{\"ok\":false,\"duplicate\":true}", "{\"success\":false,\"item_count\":4}",
         "{\"nested\":{\"duplicate\":true}}", "{\"duplicate\":true,\"duplicate\":false}"})
        CHECK(upload::parse_response(upload::Provider::wardrift, response(200, body)).result != sessions::UploadPoll::success);
    CHECK(upload::parse_response(upload::Provider::wardrift, response(400, "{\"item_count\":1}")).result == sessions::UploadPoll::fatal_error);
    CHECK(upload::parse_response(upload::Provider::wardrift, response(409, "{\"duplicate\":true}")).result == sessions::UploadPoll::fatal_error);
}
void receipt_and_credentials() {
    Receipt r; r.run_id = 77; r.provider = Provider::wardrift; r.state = ReceiptState::duplicate;
    r.outcome.http_status = 200; r.outcome.duplicate = true;
    const auto bytes = encode_receipt(r);
    Receipt read;
    CHECK(decode_receipt(bytes, read) && read.run_id == 77 && read.provider == Provider::wardrift);
    for (std::size_t i = 0; i < bytes.size(); ++i) {
        auto corrupt = bytes; corrupt[i] ^= 1; CHECK(!decode_receipt(corrupt, read));
    }
    auto c = credentials();
    CHECK(valid_credentials(c, 7));
    c.wifi_password.fill(0); CHECK(valid_credentials(c, 7));
    c.wifi_password.fill('a'); c.wifi_password.back() = 0; CHECK(valid_credentials(c, 7));
    c.wifi_password[0] = 'z'; CHECK(!valid_credentials(c, 7));
    c = credentials(); c.wardrift_key.fill('x'); c.wardrift_key.back() = 0;
    CHECK(valid_credentials(c, 2));
    c.wardrift_key[0] = '\n'; CHECK(!valid_credentials(c, 2));
    Fake fake; Coordinator flow(fake);
    auto s = selection(); s.explicitly_confirmed = false;
    CHECK(!flow.start(s, credentials()) && fake.io == 0);
}
void catalogue_pages() {
    std::array<Run, max_runs> rows{};
    std::size_t count = 0;
    for (std::uint64_t id = 1; id <= 50; ++id) {
        if (!catalogue_matches(id, 0, nullptr)) continue;
        Run run; run.id = id; catalogue_insert(rows, count, run);
        CHECK(count <= max_runs);
    }
    CHECK(count == 16 && rows[0].id == 50 && rows[15].id == 35);
    count = 0;
    for (std::uint64_t id = 1; id <= 50; ++id) {
        if (!catalogue_matches(id, 35, nullptr)) continue;
        Run run; run.id = id; catalogue_insert(rows, count, run);
    }
    CHECK(count == 16 && rows[0].id == 34 && rows[15].id == 19);
    Selection selected; selected.count = 2; selected.run_ids[0] = 1; selected.run_ids[1] = 50;
    count = 0;
    for (std::uint64_t id = 1; id <= 50; ++id) {
        if (!catalogue_matches(id, 0, &selected)) continue;
        Run run; run.id = id; catalogue_insert(rows, count, run);
    }
    CHECK(count == 2 && rows[0].id == 50 && rows[1].id == 1);
    catalogue_insert(rows, count, rows[0]); CHECK(count == 2);
}
void privacy_precheck() {
    {
        Fake fake; Coordinator flow(fake);
        CHECK(flow.request_prepare(10));
        CHECK(fake.io == 0 && fake.network_calls == 0 && fake.dns_calls == 0);
        run(flow, fake);
        CHECK(flow.view().state == State::done && flow.view().privacy_check_only);
        CHECK(flow.view().resources_released && !fake.held && !fake.net && fake.restored == 1);
        const auto& checked = flow.view().runs[0];
        CHECK(checked.id == 10 && checked.privacy_checked && checked.eligible_rows == 1 && checked.skipped_rows == 3);
        CHECK(checked.file.bytes == fake.csv.size() && checked.file.crc32 != 0);
        CHECK(std::string_view(checked.file.path.data()).substr(0, 8) == "/upload-");
        CHECK(fake.network_calls == 0 && fake.dns_calls == 0 && fake.attempts == 0 && fake.receipts.empty());
        CHECK(flow.start(selection(1), credentials())); run(flow, fake);
        CHECK(flow.view().state == State::done && !flow.view().privacy_check_only);
        CHECK(fake.network_calls == 1 && fake.attempts == 1);
    }
    {
        Fake fake; Coordinator flow(fake);
        CHECK(flow.request_prepare(10)); run(flow, fake);
        const auto first = flow.view().runs[0].file;
        storage::JournalWriter writer({}, journal_sink, &fake.journals[0]);
        auto additional = sample(); additional.name = "changed after privacy check";
        CHECK(writer.append(additional) == storage::Result::ok);
        CHECK(flow.start(selection(1), credentials())); run(flow, fake);
        CHECK(flow.view().state == State::failed && flow.view().error == Error::export_empty_or_invalid);
        CHECK(!flow.view().runs[0].privacy_checked && fake.network_calls == 0 && fake.attempts == 0);
        CHECK(flow.request_prepare(10)); run(flow, fake);
        CHECK(flow.view().state == State::done && flow.view().runs[0].eligible_rows == 2);
        CHECK(flow.view().runs[0].file.crc32 != first.crc32);
        CHECK(fake.network_calls == 0 && fake.dns_calls == 0);
    }
    {
        Fake fake; Coordinator flow(fake);
        CHECK(fake.privacy.block("00:11:22:33:44:55"));
        CHECK(flow.request_prepare(10)); run(flow, fake);
        CHECK(flow.view().state == State::failed && !flow.view().runs[0].privacy_checked);
        CHECK(flow.view().runs[0].eligible_rows == 0 && flow.view().runs[0].skipped_rows == 4);
        CHECK(fake.network_calls == 0 && fake.dns_calls == 0 && fake.receipts.empty());
    }
    {
        Fake fake; Coordinator flow(fake);
        fake.journals[0].pop_back();
        CHECK(flow.request_prepare(10)); run(flow, fake);
        CHECK(flow.view().state == State::failed && !flow.view().runs[0].privacy_checked);
        CHECK(fake.network_calls == 0 && fake.dns_calls == 0 && fake.restored == 1);
    }
    {
        Fake fake; Coordinator flow(fake);
        CHECK(flow.request_prepare(10));
        while (flow.view().state != State::preparing) flow.tick(++fake.now);
        flow.tick(++fake.now);
        flow.cancel(); run(flow, fake);
        CHECK(flow.view().state == State::cancelled && flow.view().resources_released);
        CHECK(!flow.view().runs[0].privacy_checked && fake.restored == 1);
        CHECK(fake.network_calls == 0 && fake.dns_calls == 0 && fake.attempts == 0 && fake.receipts.empty());
    }
}
void late_cancel_preserves_result() {
    for (bool rejected : {false, true}) {
        Fake fake; Coordinator flow(fake);
        fake.reject_wdg = rejected;
        fake.release_wait = 3;
        CHECK(flow.start(selection(rejected ? 4 : 1), credentials()));
        unsigned budget = 0;
        while (flow.view().state != State::releasing && budget++ < 10000)
            flow.tick(++fake.now);
        CHECK(flow.view().state == State::releasing && fake.restored == 0);
        CHECK(flow.view().receipt_count == 1);
        const auto decided = flow.view().receipts[0];
        CHECK(decided.state == (rejected ? ReceiptState::failed : ReceiptState::accepted));
        const auto error = flow.view().error;
        flow.cancel();
        flow.tick(++fake.now);
        CHECK(flow.view().state == State::releasing && fake.restored == 0);
        run(flow, fake);
        CHECK(flow.view().state == (rejected ? State::failed : State::done));
        CHECK(flow.view().error == error);
        if (!rejected) CHECK(flow.view().error == Error::none);
        CHECK(flow.view().receipts[0].state == decided.state);
        CHECK(fake.restored == 1 && flow.view().resources_released);
        Receipt reloaded;
        CHECK(decode_receipt(fake.receipts.back(), reloaded) && reloaded.state == decided.state);
        flow.cancel();
        CHECK(flow.view().state == (rejected ? State::failed : State::done));
    }
}
}
void cancel_before_first_publication_has_identity() {
    OperationSequence ids;
    OperationPublication publication;
    Fake fake; Coordinator flow(fake);
    std::uint32_t first = 0, second = 0;
    CHECK(ids.reserve(first) && flow.request_prepare(10));
    publication.begin(first, true);
    flow.cancel(); flow.tick(++fake.now);
    const auto& first_view = publication.update(flow.view());
    CHECK(first_view.state == State::cancelled && first_view.resources_released);
    CHECK(first_view.operation_id == first && first_view.operation_id != 0);
    CHECK(fake.network_calls == 0 && fake.dns_calls == 0);
    CHECK(ids.reserve(second) && second != first);
    CHECK(publication.update(flow.view()).operation_id != second); // Stale terminal ignored.
    CHECK(flow.request_list()); publication.begin(second, true);
    flow.cancel(); flow.tick(++fake.now);
    const auto& second_view = publication.update(flow.view());
    CHECK(second_view.state == State::cancelled && second_view.resources_released);
    CHECK(second_view.operation_id == second && fake.restored == 2);
}
void cleanup_failure_preserves_acceptance() {
    Fake fake; Coordinator flow(fake);
    fake.warn_cleanup = true;
    CHECK(flow.start(selection(1), credentials())); run(flow, fake);
    CHECK(flow.view().state == State::failed && flow.view().error == Error::storage);
    CHECK(flow.view().temporary_cleanup_failed && flow.view().resources_released);
    CHECK(flow.view().receipt_count == 1 && flow.view().receipts[0].state == ReceiptState::accepted);
    CHECK(flow.view().receipts[0].durable && fake.restored == 1 && !fake.held && !fake.net);
}
void privacy_generation_races() {
    for (const auto state : {State::preparing, State::connecting, State::resolving, State::uploading}) {
        Fake fake; Coordinator flow(fake);
        CHECK(flow.start(selection(1), credentials()));
        unsigned guard = 0;
        while (flow.view().state != state && guard++ < 10000) flow.tick(++fake.now);
        CHECK(flow.view().state == state);
        if (state == State::preparing) flow.tick(++fake.now); // Snapshot already captured.
        CHECK(fake.privacy.block("00:00:00:00:00:99"));
        run(flow, fake);
        CHECK(flow.view().state == State::failed && flow.view().resources_released);
        CHECK(flow.view().error == (state == State::preparing ? Error::export_empty_or_invalid : Error::privacy_changed));
        CHECK(fake.wires[0].empty());
        if (state != State::uploading) CHECK(fake.attempts == 0);
    }
    {
        Fake fake; Coordinator flow(fake);
        fake.drift_on_started_receipt = true;
        CHECK(flow.start(selection(1), credentials())); run(flow, fake);
        CHECK(flow.view().error == Error::privacy_changed && fake.attempts == 0 && fake.wires[0].empty());
    }
    {
        Fake fake; Coordinator flow(fake);
        CHECK(flow.start(selection(1), credentials()));
        unsigned guard = 0;
        while (fake.wires[0].find("WigleWifi-1.6") == std::string::npos && guard++ < 10000)
            flow.tick(++fake.now);
        CHECK(fake.wires[0].find("WigleWifi-1.6") != std::string::npos);
        const auto sent = fake.wires[0].size();
        CHECK(fake.privacy.block("00:00:00:00:00:99"));
        run(flow, fake);
        CHECK(flow.view().error == Error::privacy_changed && fake.wires[0].size() == sent);
        CHECK(flow.view().receipts[0].state == ReceiptState::ambiguous);
    }
    {
        Fake fake; Coordinator flow(fake);
        CHECK(flow.request_prepare(10)); run(flow, fake);
        auto prepared = flow.view().runs[0];
        CHECK(fake.prepared_cache.unchanged(prepared, fake.privacy.revision()));
        CHECK(fake.privacy.block("00:00:00:00:00:99"));
        CHECK(!fake.prepared_cache.unchanged(prepared, fake.privacy.revision()));
        CHECK(flow.start(selection(1), credentials())); run(flow, fake);
        CHECK(flow.view().state == State::failed && fake.network_calls == 0 && fake.attempts == 0);
    }
}
int main() {
    privacy_generation_races();
    cancel_before_first_publication_has_identity();
    cleanup_failure_preserves_acceptance();
    wardrift_contract(); receipt_and_credentials(); full_flow(); list_and_failures(); cancellation(); late_cancel_preserves_result(); exact_raw_and_guards(); catalogue_pages(); privacy_precheck();
    std::cout << checks << " deterministic end-to-end checks passed\n";
}
