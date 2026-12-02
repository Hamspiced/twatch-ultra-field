// SPDX-License-Identifier: GPL-3.0-only
#include "complete_upload_actor.hpp"
#include "sd_session_worker.hpp"
#include "sd_filesystem.hpp"
#include "ultra_board.hpp"
#include "upload_flow/exporter.hpp"
#include "upload_flow/owned_export.hpp"
#include "session_storage/csv_import.hpp"
#include "worker_memory/retirement_fence.hpp"
#include <NetworkClientSecure.h>
#include <SD.h>
#include <WiFi.h>
#include <esp_crt_bundle.h>
#include <esp_heap_caps.h>
#include <esp_random.h>
#include <esp_timer.h>
#include <esp_wifi.h>
#include <lwip/dns.h>
#include <lwip/tcpip.h>
#include <algorithm>
#include <charconv>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <dirent.h>
#include <fcntl.h>
#include <optional>
#include <sys/stat.h>
#include <unistd.h>

extern const std::uint8_t sdk_bundle_start[] asm("_binary_x509_crt_bundle_start");
extern const std::uint8_t sdk_bundle_end[] asm("_binary_x509_crt_bundle_end");
namespace field::arduino {
namespace {
using namespace upload_flow;
std::uint64_t milliseconds(void* = nullptr) { return static_cast<std::uint64_t>(esp_timer_get_time()) / 1000; }
struct Spi {
    bool locked{instance.lockSPI(pdMS_TO_TICKS(5))};
    ~Spi() { if (locked) instance.unlockSPI(); }
};
void wipe(void* p, std::size_t n) {
    auto* bytes = static_cast<volatile std::uint8_t*>(p);
    for (std::size_t i = 0; i < n; ++i) bytes[i] = 0;
}
const char* host(Provider p) {
    return p == Provider::wigle ? "api.wigle.net" : p == Provider::wardrift ? "wardrift.net" : "wdgwars.pl";
}
bool card() { return instance.io.digitalRead(EXPANDS_SD_DET) == LOW; }
bool regular(int fd) {
    struct stat st{};
    return fd >= 0 && fstat(fd, &st) == 0 && S_ISREG(st.st_mode);
}
}

struct CompleteUploadActor::Work final : Platform, ExportIo {
    CompleteUploadActor& owner;
    SdPowerDomain power;
    Coordinator flow{*this};
    OperationPublication publication;
    std::optional<Exporter> exporter;
    std::uint64_t operation_revision{0};
    bool policy_current() const {
        return owner.policy_ready_.load() && operation_revision != 0 &&
            operation_revision == owner.published_policy_revision_.load();
    }
    DIR* directory{nullptr};
    std::size_t scanned{0};
    std::uint64_t catalogue_before{0};
    std::optional<Selection> catalogue_selected;
    bool catalogue_receipts{false};
    std::size_t catalogue_receipt_index{0};
    int receipt_fd{-1};
    bool mounted{false}, power_owned{false}, wifi_owned{false}, export_active{false};
    bool validate_csv{false};
    int journal_fd{-1}, csv_fd{-1}, original_csv_fd{-1};
    std::uint64_t preparing_id{0}, original_rows{0}, network_at{0};
    Run exported{};
    PreparedRuns prepared_cache;
    OwnedExport owned_export;
    bool temporary_cleanup_failed{false};
    std::optional<storage::CsvImporter> original_parser;
    const char* dns_host{nullptr};
    ip_addr_t dns_ip{};
    std::atomic<unsigned> dns_state{0}; // 1 means the callback context remains leased.
    std::uint64_t dns_at{0};
    Provider provider{Provider::wigle};
    struct File final : upload::FrozenReader {
        Work& w; int fd{-1};
        explicit File(Work& work) : w(work) {}
        bool open(const sessions::FrozenFile& f) override {
            Spi lock;
            if (!lock.locked || fd >= 0 || !w.mounted || !card()) return false;
            char path[64]; std::snprintf(path, sizeof(path), "/sd%s", f.path.data());
            fd = ::open(path, O_RDONLY);
            struct stat st{};
            if (!regular(fd) || fstat(fd, &st) != 0 || st.st_size < 0 ||
                static_cast<std::uint64_t>(st.st_size) != f.bytes) {
                if (fd >= 0) ::close(fd);
                fd = -1;
                return false;
            }
            return true;
        }
        upload::Read read(std::uint8_t* out, std::size_t count) override {
            Spi lock;
            if (!lock.locked) return {0, upload::IoState::pending};
            const auto n = fd >= 0 && card() ? ::read(fd, out, count) : -1;
            return n < 0 ? upload::Read{0, upload::IoState::error} :
                upload::Read{static_cast<std::size_t>(n), n ? upload::IoState::data : upload::IoState::eof};
        }
        bool rewind() override { Spi lock; return lock.locked && fd >= 0 && ::lseek(fd, 0, SEEK_SET) == 0; }
        void close() override {
            Spi lock;
            if (lock.locked && fd >= 0) { ::close(fd); fd = -1; }
        }
    } file{*this};
    struct Channel final : upload::TlsChannel {
        Work& w;
        NetworkClientSecure client;
        explicit Channel(Work& work) : w(work) {}
        bool connect(const char* hostname, const char* ca, std::uint32_t timeout) override {
            close();
            if (!w.policy_current() || ca != nullptr || w.dns_state.load() != 2 || std::strcmp(hostname, w.dns_host) ||
                !w.wifi_owned || WiFi.status() != WL_CONNECTED || timeout > 10000 ||
                std::time(nullptr) < 1577836800) return false;
            const auto bundle_size = static_cast<std::size_t>(sdk_bundle_end - sdk_bundle_start);
            if (!bundle_size || esp_crt_bundle_set(sdk_bundle_start, bundle_size) != ESP_OK) return false;
            client.setCACertBundle(sdk_bundle_start, bundle_size);
            client.setConnectionTimeout(timeout);
            client.setHandshakeTimeout((timeout + 999) / 1000);
            const auto* ip = ip_2_ip4(&w.dns_ip);
            IPAddress address(ip4_addr1(ip), ip4_addr2(ip), ip4_addr3(ip), ip4_addr4(ip));
            // SDK bundle + fixed hostname/SNI, with no source-level CA/IP provisioning.
            return w.policy_current() && client.connect(address, 443, hostname, nullptr, nullptr, nullptr) == 1;
        }
        std::size_t write(const std::uint8_t* bytes, std::size_t count) override {
            return w.policy_current() && WiFi.status() == WL_CONNECTED && count <= 512 ? client.write(bytes, count) : 0;
        }
        upload::Read read(std::uint8_t* bytes, std::size_t count) override {
            if (!w.policy_current()) return {0, upload::IoState::error};
            const int available = client.available();
            if (available > 0) {
                const int n = client.read(bytes, std::min(count, static_cast<std::size_t>(available)));
                return n > 0 ? upload::Read{static_cast<std::size_t>(n), upload::IoState::data} :
                               upload::Read{0, upload::IoState::error};
            }
            return {0, client.connected() ? upload::IoState::pending : upload::IoState::eof};
        }
        void close() override { client.stop(); }
    } channel{*this};
    std::optional<upload::Transport> attempt;
    static OwnedExport::Delete remove_owned_export(void*, const char* path) {
        if (::unlink(path) == 0) return OwnedExport::Delete::removed;
        return errno == ENOENT ? OwnedExport::Delete::missing : OwnedExport::Delete::retry;
    }
    OwnedExport::Cleanup cleanup_owned_export_locked() {
        const auto result = owned_export.cleanup(
            mounted && card(), file.fd < 0 && csv_fd < 0, remove_owned_export, nullptr);
        if (result == OwnedExport::Cleanup::abandoned) temporary_cleanup_failed = true;
        return result;
    }
    static wardrive::MemoryResource memory() {
        return {psram_payload_allocate, psram_payload_free, nullptr};
    }
    static storage::ByteAllocator bytes() {
        return {psram_payload_allocate, psram_payload_free, nullptr};
    }
    void bind_policy() {
        exporter.reset();
        if (!owner.policy_) throw std::bad_alloc();
        exporter.emplace(*this, owner.policy_->policy(), memory(), bytes());
        prepared_cache.invalidate(); preparing_id = 0; exported = {};
    }
    explicit Work(CompleteUploadActor& actor) : owner(actor), power(actor.board_) { bind_policy(); }
    std::uint64_t privacy_revision() const override { return owner.published_policy_revision_.load(); }
    void request_tools_quiesce() override { owner.pause_.store(true); }
    bool tools_idle() override { return owner.tools_idle_.load(); }
    bool close_logging() override {
        owner.logging_.request_upload_hold();
        return true;
    }
    Step logging_closed() override {
        SdWorkerSnapshot s;
        if (!owner.logging_.snapshot(s)) return Step::pending;
        if (s.worker_fault || (s.initialized && !s.responsive)) return Step::error;
        return owner.logging_.upload_hold_acknowledged() ? Step::ready : Step::pending;
    }
    Step acquire_storage() override {
        Spi lock;
        if (!lock.locked) return Step::pending;
        if (mounted) return card() ? Step::ready : Step::error;
        if (SD.mountpoint() != nullptr || !owner.board_.ready()) return Step::error;
        if (!power_owned) { power_owned = power.acquire(0); if (!power_owned) return Step::pending; }
        instance.io.pinMode(EXPANDS_SD_DET, INPUT);
        if (!card() || !SD.begin(SD_CS, SPI, 4000000, "/sd", 5, false)) { SD.end(); return Step::error; }
        mounted = true; return Step::ready;
    }
    void catalogue_begin(std::uint64_t before, const Selection* selected) override {
        temporary_cleanup_failed = false;
        scanned = 0; catalogue_receipts = false; catalogue_receipt_index = 0;
        catalogue_before = before;
        if (selected) catalogue_selected = *selected; else catalogue_selected.reset();
    }
    Step catalogue_tick(std::array<Run, max_runs>& runs, std::size_t& count) override {
        Spi lock;
        if (!lock.locked) return Step::pending;
        if (!card()) return Step::error;
        if (catalogue_receipts) {
            if (catalogue_receipt_index >= count) return Step::ready;
            auto& run = runs[catalogue_receipt_index];
            if (receipt_fd < 0) {
                char path[64]; std::snprintf(path, sizeof(path), "/sd/receipts-%016llx.bin",
                                           static_cast<unsigned long long>(run.id));
                receipt_fd = ::open(path, O_RDONLY);
                if (receipt_fd < 0) {
                    if (errno != ENOENT) return Step::error;
                    ++catalogue_receipt_index; return Step::pending;
                }
                struct stat st{};
                if (!regular(receipt_fd) || fstat(receipt_fd, &st) != 0 ||
                    st.st_size < 0 || st.st_size > 4096 * static_cast<off_t>(receipt_bytes)) {
                    run.receipts_corrupt = true; ::close(receipt_fd); receipt_fd = -1;
                    ++catalogue_receipt_index; return Step::pending;
                }
            }
            for (unsigned budget = 0; budget < 8; ++budget) {
                ReceiptBytes bytes{};
                const auto n = ::read(receipt_fd, bytes.data(), bytes.size());
                if (n == 0) {
                    ::close(receipt_fd); receipt_fd = -1; ++catalogue_receipt_index;
                    break;
                } else {
                    Receipt receipt;
                    if (n != static_cast<ssize_t>(bytes.size()) || !decode_receipt(bytes, receipt) ||
                        receipt.run_id != run.id) {
                        run.receipts_corrupt = true; ::close(receipt_fd); receipt_fd = -1;
                        ++catalogue_receipt_index; break;
                    } else {
                        const auto p = static_cast<unsigned>(receipt.provider);
                        run.previous_receipts[p] = receipt.state; run.receipt_mask |= 1U << p;
                    }
                }
            }
            return Step::pending;
        }
        if (!directory) { directory = ::opendir("/sd"); count = 0; if (!directory) return Step::error; }
        const auto* entry = ::readdir(directory);
        if (!entry) {
            ::closedir(directory); directory = nullptr; catalogue_receipts = true;
            return Step::pending;
        }
        if (++scanned > 4096) { ::closedir(directory); directory = nullptr; return Step::error; }
        const std::string_view name(entry->d_name);
        if (name.size() != 28 || name.substr(0, 8) != "session-" || name.substr(24) != ".csv") return Step::pending;
        std::uint64_t id = 0;
        const auto parsed = std::from_chars(name.data() + 8, name.data() + 24, id, 16);
        if (parsed.ec != std::errc{} || parsed.ptr != name.data() + 24) return Step::pending;
        if (!catalogue_matches(id, catalogue_before, catalogue_selected ? &*catalogue_selected : nullptr))
            return Step::pending;
        char path[64]; std::snprintf(path, sizeof(path), "/sd/session-%016llx.jrn", static_cast<unsigned long long>(id));
        const int fd = ::open(path, O_RDONLY);
        const bool valid = regular(fd); if (fd >= 0) ::close(fd);
        if (!valid) return Step::pending;
        Run run; run.id = id;
        std::snprintf(run.file.path.data(), run.file.path.size(), "/%s", entry->d_name);
        catalogue_insert(runs, count, run);
        return Step::pending;
    }
    static bool count_csv(void* context, const storage::CsvRow&) {
        ++static_cast<Work*>(context)->original_rows; return true;
    }
    Step prepare_run(std::uint64_t id, Run& result) override {
        if (!policy_current() || !exporter) return Step::error;
        if (!export_active && !validate_csv) {
            result = {}; result.id = id;
            if (attempt) { attempt->cancel(); attempt.reset(); }
            {
                Spi lock;
                if (!lock.locked) return Step::pending;
                if (file.fd >= 0) { ::close(file.fd); file.fd = -1; }
                const auto cleanup = cleanup_owned_export_locked();
                if (cleanup == OwnedExport::Cleanup::pending) return Step::pending;
                if (cleanup == OwnedExport::Cleanup::abandoned || owned_export.blocked())
                    return Step::error;
            }
            preparing_id = id;
            if (!exporter->begin(id)) { result = exporter->progress(); return Step::error; }
            export_active = true;
        }
        if (id != preparing_id) return Step::error;
        if (export_active) {
            const auto step = exporter->tick(exported);
            if (step == Step::error) {
                result = exporter->progress(); export_active = false; return Step::error;
            }
            if (step == Step::pending) return step;
            export_active = false; validate_csv = true; original_rows = 0;
            original_parser.emplace(storage::CsvLimits{}, count_csv, this, memory());
        }
        result = exported; result.privacy_checked = false;
        Spi lock;
        if (!lock.locked) return Step::pending;
        if (!card()) return Step::error;
        if (original_csv_fd < 0) {
            char path[64]; std::snprintf(path, sizeof(path), "/sd/session-%016llx.csv", static_cast<unsigned long long>(id));
            original_csv_fd = ::open(path, O_RDONLY);
            if (!regular(original_csv_fd)) return Step::error;
        }
        std::array<std::uint8_t, 512> bytes{};
        const auto n = ::read(original_csv_fd, bytes.data(), bytes.size());
        if (n < 0 || (n && original_parser->feed(bytes.data(), static_cast<std::size_t>(n)) != storage::Result::ok)) return Step::error;
        if (n) return Step::pending;
        const bool complete = original_parser->finish() == storage::Result::finished &&
            original_rows == exported.eligible_rows + exported.skipped_rows;
        ::close(original_csv_fd); original_csv_fd = -1; original_parser.reset(); validate_csv = false;
        if (!complete) return Step::error;
        if (flow.view().privacy_check_only) prepared_cache.remember(exported);
        else if (!prepared_cache.unchanged(exported, privacy_revision())) {
            result = exported; result.privacy_checked = false;
            return Step::error;
        }
        result = exported;
        return Step::ready;
    }
    bool network_begin(const Credentials& c) override {
        if (!policy_current()) return false;
        if (wifi_owned || WiFi.getMode() != WIFI_MODE_NULL || std::time(nullptr) < 1577836800) return false;
        WiFi.persistent(false);
        if (!WiFi.mode(WIFI_STA)) return false;
        wifi_owned = true;
        if (esp_wifi_set_storage(WIFI_STORAGE_RAM) != ESP_OK) return false;
        WiFi.setAutoReconnect(false);
        network_at = milliseconds();
        WiFi.begin(c.wifi_ssid.data(), c.wifi_password[0] ? c.wifi_password.data() : nullptr);
        return true;
    }
    Step network_tick() override {
        if (!wifi_owned || milliseconds() - network_at > 30000) return Step::error;
        return WiFi.status() == WL_CONNECTED ? Step::ready : Step::pending;
    }
    static void dns_done(const char*, const ip_addr_t* result, void* context) {
        auto& self = *static_cast<Work*>(context);
        if (result && IP_IS_V4(result)) { self.dns_ip = *result; self.dns_state.store(2); }
        else self.dns_state.store(3);
    }
    static void dns_start(void* context) {
        auto& self = *static_cast<Work*>(context);
        const auto result = dns_gethostbyname(self.dns_host, &self.dns_ip, dns_done, &self);
        if (result == ERR_OK) self.dns_state.store(IP_IS_V4(&self.dns_ip) ? 2 : 3);
        else if (result != ERR_INPROGRESS) self.dns_state.store(3);
    }
    bool resolve_begin(Provider p) override {
        if (!policy_current()) return false;
        if (dns_state.load() == 1 || !wifi_owned || WiFi.status() != WL_CONNECTED) return false;
        provider = p; dns_host = host(p); dns_at = milliseconds(); dns_state.store(1);
        if (tcpip_callback(dns_start, this) != ERR_OK) { dns_state.store(3); return false; }
        return true;
    }
    Step resolve_tick() override {
        const auto state = dns_state.load();
        if (state == 2) return Step::ready;
        return state == 3 || milliseconds() - dns_at > 15000 ? Step::error : Step::pending;
    }
    bool attempt_begin(Provider p, const Credentials& c, const Run& run) override {
        if (!policy_current() || run.privacy_revision != operation_revision) return false;
        if (attempt) { attempt->cancel(); attempt.reset(); }
        upload::Config config; config.provider = transport_provider(p); config.sdk_trust_bundle = true;
        config.api_name = c.wigle_name; config.api_token = c.wigle_token;
        config.api_key = p == Provider::wardrift ? c.wardrift_key : c.wdgwars_key;
        config.donate = c.wigle_donate; config.retry_ambiguous = false;
        config.total_timeout_ms = 180000;
        attempt.emplace(config, file, channel, milliseconds, nullptr);
        wipe(&config, sizeof(config));
        attempt->gates({true, true, true, true, true});
        return attempt->begin(run.file);
    }
    upload::Outcome attempt_tick() override {
        if (!attempt) return {sessions::UploadPoll::fatal_error, upload::Failure::configuration};
        attempt->poll(); return attempt->outcome();
    }
    void attempt_cancel() override { if (attempt) attempt->cancel(); }
    bool receipt_append(const Receipt& receipt) override {
        Spi lock;
        if (!lock.locked || !mounted || !card()) return false;
        char path[64]; std::snprintf(path, sizeof(path), "/sd/receipts-%016llx.bin", static_cast<unsigned long long>(receipt.run_id));
        const int fd = ::open(path, O_WRONLY | O_CREAT | O_APPEND, 0600);
        if (fd < 0) return false;
        struct stat st{};
        bool ok = fstat(fd, &st) == 0 && S_ISREG(st.st_mode) && st.st_size >= 0 &&
                  st.st_size % receipt_bytes == 0 && st.st_size < 4096 * static_cast<off_t>(receipt_bytes);
        const auto bytes = encode_receipt(receipt);
        if (ok) ok = ::write(fd, bytes.data(), bytes.size()) == static_cast<ssize_t>(bytes.size()) && ::fsync(fd) == 0;
        if (::close(fd) != 0) ok = false;
        return ok && card();
    }
    Step release_resources() override {
        if (attempt) { attempt->cancel(); attempt.reset(); }
        channel.close();
        if (exporter) exporter->cancel();
        {
            Spi lock;
            if (!lock.locked) return Step::pending;
            if (file.fd >= 0) { ::close(file.fd); file.fd = -1; }
            for (int* fd : {&journal_fd, &csv_fd, &original_csv_fd, &receipt_fd}) {
                if (*fd >= 0) { ::close(*fd); *fd = -1; }
            }
            if (directory) { ::closedir(directory); directory = nullptr; }
            if (cleanup_owned_export_locked() == OwnedExport::Cleanup::pending)
                return Step::pending;
            if (mounted) { SD.end(); mounted = false; }
        }
        original_parser.reset(); export_active = validate_csv = false;
        if (wifi_owned) {
            WiFi.disconnect(false, false);
            if (!WiFi.mode(WIFI_OFF)) return Step::pending;
            wifi_owned = false;
        }
        if (power_owned) { power.release(0); power_owned = false; }
        power.idle_tick();
        return power.powered() ? Step::pending : Step::ready;
    }
    bool cleanup_warning() const override {
        return temporary_cleanup_failed || owned_export.blocked();
    }
    void tools_restore(bool) override {
        owner.logging_.release_upload_hold();
        owner.tools_idle_.store(false); owner.pause_.store(false); owner.restore_.store(true);
    }
    bool begin_export(std::uint64_t id, sessions::FrozenFile& created) override {
        if (!policy_current()) return false;
        Spi lock;
        if (!lock.locked || !card() || owned_export.owned() || owned_export.blocked()) return false;
        char path[80]; std::snprintf(path, sizeof(path), "/sd/session-%016llx.jrn", static_cast<unsigned long long>(id));
        journal_fd = ::open(path, O_RDONLY);
        if (!regular(journal_fd)) return false;
        for (unsigned tries = 0; tries < 8; ++tries) {
            std::snprintf(created.path.data(), created.path.size(), "/upload-%016llx-%08x.csv",
                          static_cast<unsigned long long>(id), esp_random());
            std::snprintf(path, sizeof(path), "/sd%s", created.path.data());
            csv_fd = ::open(path, O_WRONLY | O_CREAT | O_EXCL, 0600);
            if (csv_fd >= 0) {
                // No path is owned on EEXIST/failure; generated paths are fixed-size.
                return owned_export.claim(path);
            }
            if (errno != EEXIST) return false;
        }
        return false;
    }
    upload::Read journal_read(std::uint8_t* bytes, std::size_t size) override {
        Spi lock;
        if (!lock.locked) return {0, upload::IoState::pending};
        const auto count = journal_fd >= 0 && card() ? ::read(journal_fd, bytes, size) : -1;
        return count < 0 ? upload::Read{0, upload::IoState::error} :
            upload::Read{static_cast<std::size_t>(count), count ? upload::IoState::data : upload::IoState::eof};
    }
    bool csv_write(const std::uint8_t* bytes, std::size_t size) override {
        if (!policy_current()) return false;
        Spi lock;
        return lock.locked && csv_fd >= 0 && card() &&
               ::write(csv_fd, bytes, size) == static_cast<ssize_t>(size);
    }
    bool finish_export() override {
        if (!policy_current()) return false;
        Spi lock;
        if (!lock.locked || csv_fd < 0 || !card()) return false;
        bool ok = ::fsync(csv_fd) == 0;
        if (::close(csv_fd) != 0) ok = false;
        csv_fd = -1;
        if (journal_fd >= 0) { ::close(journal_fd); journal_fd = -1; }
        return ok;
    }
    void abort_export() override {
        Spi lock;
        if (!lock.locked) return;
        if (journal_fd >= 0) { ::close(journal_fd); journal_fd = -1; }
        if (csv_fd >= 0) { ::close(csv_fd); csv_fd = -1; }
    }
    bool dormant_safe() const {
        const worker_memory::RetirementFence fence{
            flow.view().resources_released, dns_state.load() == 1,
            directory || receipt_fd >= 0 || journal_fd >= 0 || csv_fd >= 0 ||
                original_csv_fd >= 0 || file.fd >= 0 || attempt.has_value() || export_active,
            mounted || power_owned, power.powered(), wifi_owned
        };
        return fence.ready();
    }
};

CompleteUploadActor::CompleteUploadActor(UltraBoard& board, SdSessionWorker& logging,
                                         const wardrive::PrivacyPolicy& privacy)
    : board_(board), logging_(logging), initial_policy_(privacy) {}
std::atomic<bool> CompleteUploadActor::singleton_claimed_{false};
bool CompleteUploadActor::begin() {
    if (xPortInIsrContext() || !esp_ptr_internal(this)) return false;
    if (views_) return true;
    if (!board_.ready() || !logging_.begin()) return false;
    bool expected = false;
    if (!singleton_claimed_.compare_exchange_strong(expected, true)) return false;
    commands_ = xQueueCreateStatic(1, sizeof(Command), command_bytes_.data(), &commands_storage_);
    views_ = xQueueCreateStatic(1, sizeof(upload_flow::View), view_bytes_.data(), &view_storage_);
    const bool started = commands_ && views_;
    if (started) {
        try {
            void* memory = heap_caps_malloc(sizeof(upload_flow::View), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
            if (!memory) throw std::bad_alloc();
            auto* idle = new (memory) upload_flow::View{};
            const bool published = xQueueOverwrite(views_, idle) == pdTRUE;
            idle->~View();
            heap_caps_free(memory);
            if (!published) throw std::bad_alloc();
            if (!set_policy(wardrive::PrivacySnapshot(initial_policy_))) throw std::bad_alloc();
            ready_.store(true);
        } catch (...) {
            vQueueDelete(commands_); vQueueDelete(views_);
            commands_ = nullptr; views_ = nullptr; policy_ready_.store(false);
            singleton_claimed_.store(false); return false;
        }
    } else {
        if (commands_) vQueueDelete(commands_);
        if (views_) vQueueDelete(views_);
        commands_ = nullptr; views_ = nullptr;
    }
    if (!started) singleton_claimed_.store(false);
    return started;
}
bool CompleteUploadActor::set_policy(const wardrive::PrivacySnapshot& snapshot) {
    const auto revision = snapshot.revision();
    const auto published = published_policy_revision_.load();
    if (!revision || (published && published != revision) || busy_.load() ||
        !commands_ || uxQueueMessagesWaiting(commands_) != 0 || !worker_task_.poll_reap()) return false;
    // The serialized owner already proved physical reaping above, so retained
    // Work is quiescent. Do not copy its multi-KiB view onto the GUI stack.
    if (!views_ || (work_ && !work_->flow.view().resources_released)) return false;
    try {
        wardrive::PrivacySnapshot replacement(snapshot);
        policy_ready_.store(false);
        if (work_) work_->exporter.reset();
        policy_.emplace(std::move(replacement));
        if (work_) work_->bind_policy();
        published_policy_revision_.store(revision);
        cancel_.store(false); policy_ready_.store(true);
        return true;
    } catch (...) {
        // No mutable source rules or half-bound exporter may be used after failure.
        policy_ready_.store(false); published_policy_revision_.store(0);
        return false;
    }
}
bool CompleteUploadActor::request_runs(std::uint64_t before_id, std::uint32_t* operation_id) {
    worker_task_.poll_reap();
    if (!ready_.load() || !policy_ready_.load() || !privacy_revision() || !worker_task_.admission()) return false;
    bool expected = false;
    if (!busy_.compare_exchange_strong(expected, true)) return false;
    std::uint32_t id = 0;
    if (!operations_.reserve(id)) { busy_.store(false); return false; }
    if (!logging_.try_upload_hold_idle()) { busy_.store(false); return false; }
    if (!worker_task_.start(entry, "upload-flow", 24576, this, 1)) {
        logging_.release_upload_hold(); busy_.store(false); return false;
    }
    Command command; command.before_id = before_id; command.operation_id = id;
    command.worker_generation = worker_task_.lifecycle().generation;
    command.privacy_revision = privacy_revision();
    restore_.store(false); cancel_.store(false); tools_idle_.store(false); pause_.store(true);
    if (xQueueSend(commands_, &command, 0) == pdTRUE) {
        if (operation_id) *operation_id = id;
        return true;
    }
    logging_.release_upload_hold(); busy_.store(false); pause_.store(false); return false;
}
bool CompleteUploadActor::request_prepare(std::uint64_t run_id, std::uint32_t* operation_id) {
    worker_task_.poll_reap();
    if (!ready_.load() || !policy_ready_.load() || !privacy_revision() || !worker_task_.admission()) return false;
    bool expected = false;
    if (!busy_.compare_exchange_strong(expected, true)) return false;
    std::uint32_t id = 0;
    if (!operations_.reserve(id)) { busy_.store(false); return false; }
    if (!logging_.try_upload_hold_idle()) { busy_.store(false); return false; }
    if (!worker_task_.start(entry, "upload-flow", 24576, this, 1)) {
        logging_.release_upload_hold(); busy_.store(false); return false;
    }
    Command command; command.list = false; command.prepare_only = true; command.run_id = run_id;
    command.operation_id = id;
    command.worker_generation = worker_task_.lifecycle().generation;
    command.privacy_revision = privacy_revision();
    restore_.store(false); cancel_.store(false); tools_idle_.store(false); pause_.store(true);
    if (xQueueSend(commands_, &command, 0) == pdTRUE) {
        if (operation_id) *operation_id = id;
        return true;
    }
    logging_.release_upload_hold(); busy_.store(false); pause_.store(false);
    return false;
}
bool CompleteUploadActor::upload(upload_flow::Selection selected, const upload_flow::Credentials& credentials,
                                 std::uint32_t* operation_id) {
    worker_task_.poll_reap();
    if (!ready_.load() || !policy_ready_.load() || !privacy_revision() || !worker_task_.admission() || !selected.explicitly_confirmed || selected.count == 0 ||
        selected.count > max_selected || !valid_credentials(credentials, selected.provider_mask)) return false;
    for (std::size_t i = 0; i < selected.count; ++i)
        for (std::size_t j = 0; j < i; ++j) if (selected.run_ids[i] == selected.run_ids[j]) return false;
    bool expected = false;
    if (!busy_.compare_exchange_strong(expected, true)) return false;
    std::uint32_t id = 0;
    if (!operations_.reserve(id)) { busy_.store(false); return false; }
    if (!worker_task_.start(entry, "upload-flow", 24576, this, 1)) { busy_.store(false); return false; }
    Command command; command.list = false; command.selection = selected; command.credentials = credentials;
    command.operation_id = id;
    command.worker_generation = worker_task_.lifecycle().generation;
    command.privacy_revision = privacy_revision();
    restore_.store(false); cancel_.store(false); tools_idle_.store(false); pause_.store(true);
    const bool queued = xQueueSend(commands_, &command, 0) == pdTRUE;
    wipe(&command, sizeof(command));
    if (queued && operation_id) *operation_id = id;
    if (!queued) { busy_.store(false); pause_.store(false); }
    return queued;
}
bool CompleteUploadActor::snapshot(upload_flow::View& result) const {
    if (!views_ || xQueuePeek(views_, &result, 0) != pdTRUE) return false;
    const auto revision = published_policy_revision_.load();
    for (auto& run : result.runs)
        if (!policy_ready_.load() || !revision || run.privacy_revision != revision) run.privacy_checked = false;
    return true;
}
void CompleteUploadActor::entry(void* context) {
    auto& self = *static_cast<CompleteUploadActor*>(context);
    struct CommandWiper {
        Command& value;
        ~CommandWiper() { wipe(&value, sizeof(value)); }
    };
    const auto generation = self.worker_task_.lifecycle().generation;
    try {
        if (!self.work_) {
            void* memory = heap_caps_malloc(sizeof(Work), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
            if (!memory) throw std::bad_alloc();
            try { self.work_ = new (memory) Work(self); }
            catch (...) { heap_caps_free(memory); throw; }
        }
    } catch (...) {
        upload_flow::View failed; failed.state = upload_flow::State::failed;
        failed.error = upload_flow::Error::storage; xQueueOverwrite(self.views_, &failed);
    }
    self.worker_task_.ready(self.busy_.load());
    for (;;) {
        if (self.work_) {
            try {
                Command command;
                CommandWiper command_wiper{command};
                if (xQueueReceive(self.commands_, &command, 0) == pdTRUE) {
                    wipe(self.command_bytes_.data(), self.command_bytes_.size());
                    self.work_->operation_revision = command.privacy_revision;
                    const bool current = command.worker_generation == generation;
                    const bool accepted = current && (command.prepare_only ? self.work_->flow.request_prepare(command.run_id) :
                        command.list ? self.work_->flow.request_list(command.before_id) :
                        self.work_->flow.start(command.selection, command.credentials));
                    self.work_->publication.begin(command.operation_id, accepted);
                    if (!self.work_->policy_current()) self.work_->flow.cancel();
                    wipe(&command, sizeof(command)); wipe(self.command_bytes_.data(), self.command_bytes_.size());
                    if (!accepted && self.work_->flow.view().resources_released) {
                        self.logging_.release_upload_hold(); self.busy_.store(false); self.pause_.store(false);
                    } else if (!accepted) self.work_->flow.cancel();
                }
                if (self.cancel_.exchange(false)) self.work_->flow.cancel();
                const bool active_before_tick = !self.work_->flow.view().resources_released;
                self.work_->flow.tick(milliseconds());
                const auto& view = self.work_->flow.view();
                const auto& published = self.work_->publication.update(view);
                xQueueOverwrite(self.views_, &published);
                if (active_before_tick && view.resources_released) self.busy_.store(false);
            } catch (...) {
                self.work_->flow.cancel();
                self.work_->release_resources();
            }
        } else {
            Command command;
            if (xQueueReceive(self.commands_, &command, 0) == pdTRUE) {
                upload_flow::View failed; failed.operation_id = command.operation_id;
                failed.state = upload_flow::State::failed; failed.error = upload_flow::Error::storage;
                wipe(&command, sizeof(command)); wipe(self.command_bytes_.data(), self.command_bytes_.size());
                xQueueOverwrite(self.views_, &failed);
                self.logging_.release_upload_hold(); self.busy_.store(false); self.pause_.store(false);
                self.restore_.store(true);
            }
        }
        self.worker_task_.ready(self.busy_.load());
        if (!self.busy_.load() && uxQueueMessagesWaiting(self.commands_) == 0 &&
            (!self.work_ || self.work_->dormant_safe())) {
            // CAS closes the same admission gate as request_*; no command can
            // be accepted between the last empty check and retirement.
            bool idle = false;
            if (self.busy_.compare_exchange_strong(idle, true)) {
                self.worker_task_.request_retire();
                self.busy_.store(false);
                self.worker_task_.park(generation);
            }
        }
        vTaskDelay(pdMS_TO_TICKS(5) ? pdMS_TO_TICKS(5) : 1);
    }
}
} // namespace field::arduino
