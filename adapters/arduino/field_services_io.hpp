// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include "services/services.hpp"
#include "classify/sd_lookup.hpp"
#include <array>
#include <atomic>
#include <cstdint>
#include <string_view>
#if defined(ARDUINO_ARCH_ESP32)
#include <NetworkClientSecure.h>
#include <lwip/ip_addr.h>
#endif

namespace field::arduino {
struct FieldNetworkCredentials {
    std::array<char, 33> ssid{};
    std::array<char, 65> password{};
};
struct FieldIoLease {
    std::uint64_t generation = 0;
    bool owner_acknowledged = false, credential_lease = false, utc_trusted = false;
    services::PageAccess page_access{};
};
enum class FieldIoStep : std::uint8_t { Pending, Ready, Error };
enum class FieldDnsState : std::uint8_t { Idle, Pending, Ready, Error };
// The concrete SDK backend below owns STA only after successfully acquiring it.
// A pending DNS callback is a lifetime lease: backend and runner must outlive it.
class FieldNetworkIo {
public:
    virtual ~FieldNetworkIo() = default;
    virtual bool valid_utc() const = 0;
    virtual bool begin_sta(const FieldNetworkCredentials&) = 0;
    virtual FieldIoStep sta_status() const = 0;
    virtual bool begin_dns(const char* fixed_hostname) = 0;
    virtual FieldDnsState dns_state() const = 0;
    virtual bool stop_sta() = 0;
    virtual upload::TlsChannel& tls() = 0;
};
enum class FieldIoState : std::uint8_t { Idle, StartSta, ConnectSta, StartDns, ResolveDns, Query, Cleanup, Done };
struct FieldIoView {
    FieldIoState state = FieldIoState::Idle;
    services::Status status = services::Status::Idle;
    std::uint64_t generation = 0;
    bool dns_callback_pending = false, resources_released = true;
};
// No task is created. Call begin/poll on the existing owning worker, never UI.
// Only cancel(generation) is cross-thread safe. Config, credentials, workspace,
// backend and this object must remain alive/immutable until quiescent().
// The owner retains its radio/credential ACK until quiescent(), including DNS
// timeout/cancellation. Do not destroy/reuse the backend while DNS is pending.
// STA/DNS steps do not wait; TLS connect uses the SDK's existing bounded call
// timeout on this worker. A cancel is observed before/after that SDK call returns.
class FieldServicesIo {
public:
    FieldServicesIo(const upload::Config&, services::Workspace&, FieldNetworkIo&, upload::Now, void*,
                    services::ServerPageCache* cache = nullptr);
    bool begin(const services::Query&, const FieldNetworkCredentials&, FieldIoLease);
    FieldIoView poll(FieldIoLease current_lease);
    void cancel(std::uint64_t generation) {
        const auto active = active_generation_.load();
        if (!active || active == generation) cancellation_.store(generation);
    }
    bool quiescent() const;
    FieldIoView view() const;
    const services::Result& result() const { return workspace_.result; }
private:
    const upload::Config& config_;
    services::Workspace& workspace_;
    FieldNetworkIo& network_;
    upload::Now now_;
    void* clock_;
    services::Client client_;
    services::ServerPageCache* cache_ = nullptr;
    services::PageAccess page_access_;
    services::Query query_;
    const FieldNetworkCredentials* credentials_ = nullptr;
    std::atomic<std::uint64_t> cancellation_{0};
    std::atomic<std::uint64_t> active_generation_{0};
    FieldIoState state_ = FieldIoState::Idle;
    services::Status terminal_ = services::Status::Idle;
    std::uint64_t entered_ = 0, previous_ = 0;
    bool sta_started_ = false;
    bool permitted(FieldIoLease) const;
    void cleanup(services::Status);
};

struct SdIndexCallbacks {
    void* context = nullptr;
    bool (*mounted)(void*) = nullptr;
    bool (*card_present)(void*) = nullptr;
    bool (*lock_spi)(void*, std::uint32_t timeout_ms) = nullptr;
    void (*unlock_spi)(void*) = nullptr;
};
// Fixed trusted path supplied by firmware/host test, never an observation path.
// Mount/power ownership belongs to the caller; every filesystem operation uses
// its injected bounded SPI guard and card check. close() must finish before the
// caller releases its filesystem/mount lease. Cache resets remain caller-owned.
// Install only the hash-verified pinned index assets; this class validates file
// shape/bounds, not cryptographic asset authenticity. Do not destroy while open.
class SDFileIndexIo final : public wardrive::classify::IndexReader {
public:
    explicit SDFileIndexIo(SdIndexCallbacks, std::string_view directory = "/sd/identification");
    SDFileIndexIo(const SDFileIndexIo&) = delete;
    SDFileIndexIo& operator=(const SDFileIndexIo&) = delete;
    bool open();
    bool close();
    bool is_open() const;
    std::uint64_t size(wardrive::classify::Database) const override;
    bool read_at(wardrive::classify::Database, std::uint64_t, std::uint8_t*, std::size_t) override;
private:
    SdIndexCallbacks callbacks_;
    std::array<char, 160> directory_{};
    std::array<int, 3> descriptors_{{-1,-1,-1}};
    std::array<std::uint64_t, 3> sizes_{};
    bool valid_ = false;
    bool lock(bool require_mounted = true) const;
    void unlock() const;
};

#if defined(ARDUINO_ARCH_ESP32)
// Actual esp32 3.3.10/IDF 5.5.4 implementation; no task or global Wi-Fi owner.
// Same fixed-host DNS/SNI and SDK certificate-bundle contract as upload.
class EspFieldNetworkIo final : public FieldNetworkIo, public upload::TlsChannel {
public:
    bool valid_utc() const override;
    bool begin_sta(const FieldNetworkCredentials&) override;
    FieldIoStep sta_status() const override;
    bool begin_dns(const char*) override;
    FieldDnsState dns_state() const override;
    bool stop_sta() override;
    upload::TlsChannel& tls() override { return *this; }
    bool connect(const char*, const char*, std::uint32_t) override;
    std::size_t write(const std::uint8_t*, std::size_t) override;
    upload::Read read(std::uint8_t*, std::size_t) override;
    void close() override;
private:
    NetworkClientSecure client_;
    std::atomic<FieldDnsState> dns_{FieldDnsState::Idle};
    const char* hostname_ = nullptr;
    ip_addr_t address_{};
    bool owns_sta_ = false;
    bool sta_error_ = false;
    static void resolve_start(void*);
    static void resolve_done(const char*, const ip_addr_t*, void*);
};
std::uint64_t field_services_monotonic_ms(void*);
#endif
}
