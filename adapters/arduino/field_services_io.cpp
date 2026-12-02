// SPDX-License-Identifier: GPL-3.0-only
#include "field_services_io.hpp"
#include <algorithm>
#include <cstdio>
#include <cerrno>
#include <cstring>
#include <fcntl.h>
#include <limits>
#include <sys/stat.h>
#include <unistd.h>
#if defined(ARDUINO_ARCH_ESP32)
#include <WiFi.h>
#include <esp_crt_bundle.h>
#include <esp_timer.h>
#include <esp_wifi.h>
#include <lwip/dns.h>
#include <lwip/tcpip.h>
#include <ctime>
extern const std::uint8_t sdk_bundle_start[] asm("_binary_x509_crt_bundle_start");
extern const std::uint8_t sdk_bundle_end[] asm("_binary_x509_crt_bundle_end");
#endif

namespace field::arduino {
namespace {
const char* query_host(services::Operation operation) {
    const auto provider = services::provider(operation);
    return provider == upload::Provider::wigle ? "api.wigle.net" :
        provider == upload::Provider::wdgwars ? "wdgwars.pl" : nullptr;
}
bool credentials_valid(const FieldNetworkCredentials& credentials) {
    return credentials.ssid[0] && std::memchr(credentials.ssid.data(), 0, credentials.ssid.size()) &&
        std::memchr(credentials.password.data(), 0, credentials.password.size());
}
void wipe(char* bytes, std::size_t size) {
    volatile char* destination = bytes;
    for (std::size_t i = 0; i < size; ++i) destination[i] = 0;
}
}
FieldServicesIo::FieldServicesIo(const upload::Config& config, services::Workspace& workspace,
                               FieldNetworkIo& network, upload::Now now, void* clock,
                               services::ServerPageCache* cache)
    : config_(config), workspace_(workspace), network_(network), now_(now), clock_(clock),
      client_(config, network.tls(), now, clock, workspace, cache), cache_(cache) {}
bool FieldServicesIo::permitted(FieldIoLease lease) const {
    return lease.owner_acknowledged && lease.credential_lease && lease.utc_trusted &&
        lease.generation == query_.generation && query_.generation &&
        (query_.local_page.snapshot_token || network_.valid_utc()) &&
        (!cache_ || (lease.page_access.credential_epoch && lease.page_access.privacy_revision &&
            lease.page_access.credential_epoch == page_access_.credential_epoch &&
            lease.page_access.privacy_revision == page_access_.privacy_revision));
}
bool FieldServicesIo::begin(const services::Query& query, const FieldNetworkCredentials& credentials,
                            FieldIoLease lease) {
    if (!quiescent()) return false;
    active_generation_.store(query.generation);
    query_ = query;
    page_access_ = lease.page_access;
    if (cache_ && !query.local_page.snapshot_token) cache_->invalidate();
    services::reset_result(workspace_.result);
    workspace_.result.provider = services::provider(query.operation);
    workspace_.result.operation = query.operation;
    workspace_.result.generation = query.generation;
    const auto reject = [&](services::Status status) {
        if (cache_) cache_->invalidate();
        terminal_ = status;
        workspace_.result.status = status;
        state_ = FieldIoState::Done;
        active_generation_.store(0);
        return false;
    };
    if (query.generation && cancellation_.load() == query.generation)
        return reject(services::Status::Cancelled);
    if (!query_host(query.operation)) return reject(services::Status::Unsupported);
    if (!now_ || !permitted(lease)) return reject(services::Status::Denied);
    if (query.local_page.snapshot_token) {
        client_.gates({true,false,false,lease.utc_trusted,false,true,query.generation,lease.page_access});
        if (!client_.begin(query)) return reject(client_.result().status);
        terminal_ = client_.result().status;
        state_ = FieldIoState::Cleanup;
        return true;
    }
    if (!credentials_valid(credentials)) return reject(services::Status::InvalidQuery);
    const bool trust = config_.sdk_trust_bundle ||
        (config_.ca_pem[0] && std::memchr(config_.ca_pem.data(), 0, config_.ca_pem.size()));
    if (!trust || !config_.call_timeout_ms || config_.call_timeout_ms > 10000 ||
        config_.idle_timeout_ms < config_.call_timeout_ms ||
        config_.total_timeout_ms < config_.idle_timeout_ms) return reject(services::Status::Denied);
    std::size_t ignored_size = 0;
    const bool valid_request = services::build_request(query, config_, workspace_.request.data(),
                                                      workspace_.request.size(), ignored_size);
    wipe(workspace_.request.data(), workspace_.request.size());
    if (!valid_request) return reject(services::Status::InvalidQuery);
    credentials_ = &credentials;
    sta_started_ = false;
    terminal_ = services::Status::Pending;
    workspace_.result.status = services::Status::Pending;
    entered_ = previous_ = now_(clock_);
    state_ = FieldIoState::StartSta;
    return true;
}
bool FieldServicesIo::quiescent() const {
    return (state_ == FieldIoState::Idle || state_ == FieldIoState::Done) &&
        !sta_started_ && network_.dns_state() != FieldDnsState::Pending;
}
FieldIoView FieldServicesIo::view() const {
    return {state_, terminal_, query_.generation, network_.dns_state() == FieldDnsState::Pending, quiescent()};
}
void FieldServicesIo::cleanup(services::Status status) {
    terminal_ = status;
    if (cache_ && status != services::Status::Success) cache_->invalidate();
    if (client_.busy()) client_.cancel(query_.generation);
    network_.tls().close();
    wipe(workspace_.request.data(), workspace_.request.size());
    wipe(workspace_.response.data(), workspace_.response.size());
    state_ = FieldIoState::Cleanup;
}
FieldIoView FieldServicesIo::poll(FieldIoLease lease) {
    if (state_ == FieldIoState::Idle || state_ == FieldIoState::Done) return view();
    if (state_ == FieldIoState::Cleanup) {
        if (terminal_ == services::Status::Success &&
            (cancellation_.load() == query_.generation || !permitted(lease))) {
            terminal_ = services::Status::Cancelled;
            if (cache_) cache_->invalidate();
            services::reset_result(workspace_.result);
            workspace_.result.provider = services::provider(query_.operation);
            workspace_.result.operation = query_.operation;
            workspace_.result.generation = query_.generation;
        }
        // lwIP cannot cancel an outstanding resolver callback safely. Keep its
        // object and STA leased until it returns, even after the UI cancelled.
        if (network_.dns_state() == FieldDnsState::Pending) return view();
        if (sta_started_ && !network_.stop_sta()) return view();
        sta_started_ = false;
        credentials_ = nullptr;
        workspace_.result.status = terminal_;
        state_ = FieldIoState::Done;
        active_generation_.store(0);
        return view();
    }
    if (cancellation_.load() == query_.generation || !permitted(lease)) {
        cleanup(services::Status::Cancelled);
        return view();
    }
    const auto now = now_(clock_);
    if (now < previous_) { cleanup(services::Status::Timeout); return view(); }
    previous_ = now;
    switch (state_) {
    case FieldIoState::StartSta:
        if (!credentials_ || !network_.begin_sta(*credentials_)) cleanup(services::Status::NetworkError);
        else { sta_started_ = true; entered_ = now; state_ = FieldIoState::ConnectSta; }
        break;
    case FieldIoState::ConnectSta:
        if (network_.sta_status() == FieldIoStep::Error) cleanup(services::Status::NetworkError);
        else if (network_.sta_status() == FieldIoStep::Ready) state_ = FieldIoState::StartDns;
        else if (now - entered_ >= 30000) cleanup(services::Status::Timeout);
        break;
    case FieldIoState::StartDns:
        if (network_.sta_status() != FieldIoStep::Ready ||
            !network_.begin_dns(query_host(query_.operation))) cleanup(services::Status::NetworkError);
        else { entered_ = now; state_ = FieldIoState::ResolveDns; }
        break;
    case FieldIoState::ResolveDns:
        if (network_.sta_status() != FieldIoStep::Ready || network_.dns_state() == FieldDnsState::Error)
            cleanup(services::Status::NetworkError);
        else if (network_.dns_state() == FieldDnsState::Ready) {
            client_.gates({true,true,true,true,true,true,query_.generation,page_access_});
            if (!client_.begin(query_)) cleanup(client_.result().status);
            else state_ = FieldIoState::Query;
        } else if (now - entered_ >= 15000) cleanup(services::Status::Timeout);
        break;
    case FieldIoState::Query: {
        if (network_.sta_status() != FieldIoStep::Ready) { cleanup(services::Status::NetworkError); break; }
        client_.gates({true,true,true,true,network_.dns_state() == FieldDnsState::Ready,true,query_.generation,page_access_});
        const auto status = client_.poll();
        if (status != services::Status::Pending) cleanup(status);
        break;
    }
    default: break;
    }
    return view();
}

SDFileIndexIo::SDFileIndexIo(SdIndexCallbacks callbacks, std::string_view directory)
    : callbacks_(callbacks) {
    valid_ = callbacks.mounted && callbacks.card_present && callbacks.lock_spi && callbacks.unlock_spi &&
        !directory.empty() && directory.front() == '/' && directory.size() < directory_.size() &&
        directory.find('\0') == std::string_view::npos && directory.find("..") == std::string_view::npos;
    if (valid_) std::copy(directory.begin(), directory.end(), directory_.begin());
}
bool SDFileIndexIo::lock(bool require_mounted) const {
    return valid_ && (!require_mounted || callbacks_.mounted(callbacks_.context)) &&
        callbacks_.lock_spi(callbacks_.context, 5);
}
void SDFileIndexIo::unlock() const { callbacks_.unlock_spi(callbacks_.context); }
bool SDFileIndexIo::is_open() const {
    return std::all_of(descriptors_.begin(), descriptors_.end(), [](int fd) { return fd >= 0; });
}
bool SDFileIndexIo::open() {
    if (is_open()) {
        if (!lock()) return false;
        const bool present = callbacks_.card_present(callbacks_.context);
        unlock();
        return present;
    }
    if (std::any_of(descriptors_.begin(), descriptors_.end(), [](int fd) { return fd >= 0; })) return false;
    if (!lock()) return false;
    bool ok = callbacks_.card_present(callbacks_.context);
    const char* names[] = {"oui.fdb", "company.fdb", "service.fdb"};
    for (std::size_t i = 0; ok && i < descriptors_.size(); ++i) {
        std::array<char, 192> path{};
        const auto n = std::snprintf(path.data(), path.size(), "%s/%s", directory_.data(), names[i]);
        if (n <= 0 || static_cast<std::size_t>(n) >= path.size()) { ok = false; break; }
        int flags = O_RDONLY;
#ifdef O_NOFOLLOW
        flags |= O_NOFOLLOW;
#endif
        descriptors_[i] = ::open(path.data(), flags);
        struct stat info{};
        ok = descriptors_[i] >= 0 && fstat(descriptors_[i], &info) == 0 && S_ISREG(info.st_mode) &&
            info.st_size >= 16 && info.st_size <= 16 + 200000 * 192 &&
            (info.st_size - 16) % 192 == 0;
        if (ok) sizes_[i] = static_cast<std::uint64_t>(info.st_size);
    }
    ok = ok && callbacks_.card_present(callbacks_.context);
    if (!ok) {
        for (std::size_t i = 0; i < descriptors_.size(); ++i) {
            auto& fd = descriptors_[i];
            if (fd >= 0 && (::close(fd) == 0 || errno == EBADF)) fd = -1;
            if (fd < 0) sizes_[i] = 0;
        }
    }
    unlock();
    return ok;
}
bool SDFileIndexIo::close() {
    if (std::none_of(descriptors_.begin(), descriptors_.end(), [](int fd) { return fd >= 0; })) return true;
    if (!lock(false)) return false;
    for (std::size_t i = 0; i < descriptors_.size(); ++i) {
        auto& fd = descriptors_[i];
        if (fd >= 0 && (::close(fd) == 0 || errno == EBADF)) fd = -1;
        if (fd < 0) sizes_[i] = 0;
    }
    unlock();
    return std::none_of(descriptors_.begin(), descriptors_.end(), [](int fd) { return fd >= 0; });
}
std::uint64_t SDFileIndexIo::size(wardrive::classify::Database database) const {
    const auto index = static_cast<unsigned>(database);
    return index >= 1 && index <= 3 ? sizes_[index - 1] : 0;
}
bool SDFileIndexIo::read_at(wardrive::classify::Database database, std::uint64_t offset,
                           std::uint8_t* bytes, std::size_t count) {
    const auto index = static_cast<unsigned>(database);
    if (index < 1 || index > 3 || !bytes || !count || count > 192 || !is_open() ||
        offset > size(database) || count > size(database) - offset ||
        offset > static_cast<std::uint64_t>(std::numeric_limits<off_t>::max()) || !lock()) return false;
    const auto fd = descriptors_[index - 1];
    const bool ok = callbacks_.card_present(callbacks_.context) &&
        ::lseek(fd, static_cast<off_t>(offset), SEEK_SET) == static_cast<off_t>(offset) &&
        ::read(fd, bytes, count) == static_cast<ssize_t>(count) &&
        callbacks_.card_present(callbacks_.context);
    unlock();
    return ok;
}

#if defined(ARDUINO_ARCH_ESP32)
bool EspFieldNetworkIo::valid_utc() const {
    const auto utc = std::time(nullptr);
    return utc >= 1577836800LL && utc < 4133980800LL; // 2020 through 2100, actual SDK clock.
}
bool EspFieldNetworkIo::begin_sta(const FieldNetworkCredentials& credentials) {
    if (owns_sta_ || dns_state() == FieldDnsState::Pending || !valid_utc() ||
        !credentials_valid(credentials) || WiFi.getMode() != WIFI_MODE_NULL) return false;
    WiFi.persistent(false);
    const bool started = WiFi.mode(WIFI_STA);
    owns_sta_ = started || WiFi.getMode() != WIFI_MODE_NULL;
    if (!owns_sta_) return false;
    sta_error_ = !started || esp_wifi_set_storage(WIFI_STORAGE_RAM) != ESP_OK;
    if (sta_error_) return true; // Partial ownership must still be drained by runner.
    WiFi.setAutoReconnect(false);
    WiFi.begin(credentials.ssid.data(), credentials.password[0] ? credentials.password.data() : nullptr);
    return true;
}
FieldIoStep EspFieldNetworkIo::sta_status() const {
    if (!owns_sta_ || sta_error_) return FieldIoStep::Error;
    const auto status = WiFi.status();
    return status == WL_CONNECTED ? FieldIoStep::Ready :
        status == WL_CONNECT_FAILED ? FieldIoStep::Error : FieldIoStep::Pending;
}
FieldDnsState EspFieldNetworkIo::dns_state() const { return dns_.load(); }
bool EspFieldNetworkIo::begin_dns(const char* hostname) {
    if (!hostname || !owns_sta_ || sta_status() != FieldIoStep::Ready ||
        dns_state() == FieldDnsState::Pending) return false;
    if (std::strcmp(hostname, "api.wigle.net") == 0) hostname_ = "api.wigle.net";
    else if (std::strcmp(hostname, "wdgwars.pl") == 0) hostname_ = "wdgwars.pl";
    else return false;
    dns_.store(FieldDnsState::Pending);
    if (tcpip_callback(resolve_start, this) != ERR_OK) {
        dns_.store(FieldDnsState::Error);
        return false;
    }
    return true;
}
void EspFieldNetworkIo::resolve_start(void* context) {
    auto& self = *static_cast<EspFieldNetworkIo*>(context);
    const auto result = dns_gethostbyname(self.hostname_, &self.address_, resolve_done, &self);
    if (result == ERR_OK) self.dns_.store(IP_IS_V4(&self.address_) ? FieldDnsState::Ready : FieldDnsState::Error);
    else if (result != ERR_INPROGRESS) self.dns_.store(FieldDnsState::Error);
}
void EspFieldNetworkIo::resolve_done(const char*, const ip_addr_t* address, void* context) {
    auto& self = *static_cast<EspFieldNetworkIo*>(context);
    if (address && IP_IS_V4(address)) { self.address_ = *address; self.dns_.store(FieldDnsState::Ready); }
    else self.dns_.store(FieldDnsState::Error);
}
bool EspFieldNetworkIo::stop_sta() {
    if (dns_state() == FieldDnsState::Pending) return false;
    close();
    if (!owns_sta_) return true;
    WiFi.disconnect(false, false);
    if (!WiFi.mode(WIFI_OFF) || WiFi.getMode() != WIFI_MODE_NULL) return false;
    owns_sta_ = false;
    sta_error_ = false;
    hostname_ = nullptr;
    dns_.store(FieldDnsState::Idle);
    return true;
}
bool EspFieldNetworkIo::connect(const char* hostname, const char* ca, std::uint32_t timeout) {
    close();
    if (!hostname || !hostname_ || std::strcmp(hostname, hostname_) || dns_state() != FieldDnsState::Ready ||
        !owns_sta_ || WiFi.status() != WL_CONNECTED || !valid_utc() || !timeout || timeout > 10000) return false;
    if (ca) {
        if (!*ca) return false;
        client_.setCACert(ca);
    } else {
        const auto size = static_cast<std::size_t>(sdk_bundle_end - sdk_bundle_start);
        if (!size || esp_crt_bundle_set(sdk_bundle_start, size) != ESP_OK) return false;
        client_.setCACertBundle(sdk_bundle_start, size);
    }
    client_.setConnectionTimeout(timeout);
    client_.setHandshakeTimeout((timeout + 999) / 1000);
    const auto* ip = ip_2_ip4(&address_);
    const IPAddress resolved(ip4_addr1(ip), ip4_addr2(ip), ip4_addr3(ip), ip4_addr4(ip));
    return client_.connect(resolved, 443, hostname, ca, nullptr, nullptr) == 1;
}
std::size_t EspFieldNetworkIo::write(const std::uint8_t* bytes, std::size_t size) {
    return owns_sta_ && WiFi.status() == WL_CONNECTED && size <= 512 ? client_.write(bytes, size) : 0;
}
upload::Read EspFieldNetworkIo::read(std::uint8_t* bytes, std::size_t size) {
    if (!owns_sta_ || WiFi.status() != WL_CONNECTED || size > 512) return {0, upload::IoState::error};
    const int available = client_.available();
    if (available > 0) {
        const auto count = client_.read(bytes, std::min(size, static_cast<std::size_t>(available)));
        return count > 0 ? upload::Read{static_cast<std::size_t>(count), upload::IoState::data}
                         : upload::Read{0, upload::IoState::error};
    }
    return {0, client_.connected() ? upload::IoState::pending : upload::IoState::eof};
}
void EspFieldNetworkIo::close() { client_.stop(); }
std::uint64_t field_services_monotonic_ms(void*) {
    return static_cast<std::uint64_t>(esp_timer_get_time()) / 1000;
}
#endif
}
