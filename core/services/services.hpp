// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include "wardrive_upload/upload.hpp"
#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <new>
#include <type_traits>
#include <string_view>

namespace field::services {
enum class Operation : std::uint8_t {
    wigle_search, wigle_user, wigle_standings, wigle_groups, wigle_members,
    wdgw_me, wdgw_leaderboard, wardrift_statistics
};
enum class Board : std::uint8_t { AllTime, Month, Today, Week, Gangs, Cells };
struct Bounds { double south = 0, north = 0, west = 0, east = 0; };
struct LocalPageCursor {
    std::uint64_t snapshot_token = 0;
    std::uint32_t row_offset = 0;
};
struct PageAccess {
    std::uint64_t credential_epoch = 0;
    std::uint64_t privacy_revision = 0;
};
struct Query {
    Operation operation = Operation::wigle_user;
    Board board = Board::AllTime;
    std::uint64_t generation = 0;
    std::array<char, 193> cursor{};
    std::array<char, 65> group{};
    std::uint32_t offset = 0;
    std::uint8_t page_size = 8;
    std::optional<Bounds> bounds;
    LocalPageCursor local_page{};
};
enum class Status : std::uint8_t {
    Idle, Pending, Success, Cancelled, Denied, InvalidQuery, NetworkError,
    Timeout, HttpError, InvalidResponse, TooLarge, Unsupported
};
enum class Metric : std::uint8_t {
    Rank, MonthRank, PrevRank, PrevMonthRank, WifiGps, WifiTotal, BtGps, BtTotal,
    CellGps, CellTotal, MonthCount, PrevMonthCount, TotalLocations, Members,
    Discovered, Total, Aircraft, Mesh, RecentToday, Recent7d, Reinforce, Cracked,
    Credits, GenDisc, RankToday, RankWeek, RankTopN, Cells, Count
};
struct Row {
    std::array<char, 65> name{}, id{}, ssid{}, owner{};
    std::array<char, 33> encryption{}, first_seen{}, last_seen{};
    std::array<char, 33> gang_role{};
    std::array<std::uint64_t, static_cast<unsigned>(Metric::Count)> values{};
    std::uint32_t known_metrics = 0;
    std::optional<double> latitude, longitude, wifi_percent;
    std::optional<std::uint16_t> channel;
    std::optional<bool> self, patron;
    std::optional<std::uint64_t> number(Metric metric) const {
        const auto index = static_cast<unsigned>(metric);
        return index < values.size() && (known_metrics & (1U << index))
            ? std::optional<std::uint64_t>(values[index]) : std::nullopt;
    }
};
struct Result {
    upload::Provider provider = upload::Provider::wigle;
    Operation operation = Operation::wigle_user;
    std::uint64_t generation = 0;
    Status status = Status::Idle;
    unsigned http_status = 0;
    std::array<Row, 8> rows{};
    std::size_t count = 0;
    std::array<char, 193> next_cursor{};
    std::array<char, 65> name{}, group{};
    std::array<char, 33> as_of{};
    std::optional<std::uint64_t> total;
    bool truncated = false;
    LocalPageCursor next_local_page{};
    std::optional<std::uint32_t> next_provider_offset;
};
inline void reset_result(Result& result) noexcept {
    static_assert(std::is_trivially_destructible<Result>::value);
    result.~Result();
    ::new (static_cast<void*>(&result)) Result{};
}
// Firmware owner allocates this in PSRAM, outside the per-request Workspace.
// It survives ordinary worker parking; explicit cancel/retire/account/policy
// changes must invalidate under the same owner serialization as page draining.
// Raw JSON is private and is never included in Result or a public UI snapshot.
class ServerPageCache {
public:
    ServerPageCache() = default;
    ~ServerPageCache() { invalidate(); }
    ServerPageCache(const ServerPageCache&) = delete;
    ServerPageCache& operator=(const ServerPageCache&) = delete;
    void invalidate() noexcept;
    bool retained() const { return valid_; }
    bool valid_for(const Query&, PageAccess) const;
private:
    std::array<char, 32768> body_{};
    Query origin_;
    PageAccess access_;
    std::size_t size_ = 0;
    std::uint64_t sequence_ = 0, token_ = 0;
    std::uint32_t next_row_ = 0;
    bool valid_ = false;
    bool capture(const Query&, std::string_view, PageAccess, std::uint32_t);
    friend bool decode_response(const Query&, std::string_view, Result&, ServerPageCache*, PageAccess);
};
struct Gates {
    bool enabled = false, network_connected = false, wifi_exclusive = false;
    bool system_utc_trusted = false, dns_ready = false, credential_lease = false;
    std::uint64_t generation = 0;
    PageAccess page_access{};
};
// Allocate this bulk workspace in PSRAM; no task, RTOS control, or stack in PSRAM.
// Client is single-owner and must finish/cancel before leases/workspace are released.
struct Workspace {
    std::array<char, 2048> request{};
    std::array<char, 32768> response{};
    Result result;
};
upload::Provider provider(Operation);
bool build_request(const Query&, const upload::Config&, char*, std::size_t, std::size_t&);
bool decode_response(const Query&, std::string_view body, Result&,
                     ServerPageCache* cache = nullptr, PageAccess access = {});
class Client {
public:
    Client(const upload::Config&, upload::TlsChannel&, upload::Now, void* clock, Workspace&,
           ServerPageCache* cache = nullptr);
    ~Client();
    Client(const Client&) = delete;
    Client& operator=(const Client&) = delete;
    void gates(Gates value) { gates_ = value; }
    bool begin(const Query&);
    Status poll();
    void cancel(std::uint64_t generation);
    const Result& result() const { return workspace_.result; }
    bool busy() const { return phase_ != Phase::Idle; }
private:
    enum class Phase { Idle, Connect, Write, Read };
    const upload::Config& config_;
    upload::TlsChannel& tls_;
    upload::Now now_;
    void* clock_;
    Workspace& workspace_;
    ServerPageCache* cache_ = nullptr;
    Query query_;
    Gates gates_;
    PageAccess request_access_{};
    Phase phase_ = Phase::Idle;
    std::size_t request_size_ = 0, sent_ = 0, received_ = 0;
    std::uint64_t started_ = 0, progress_ = 0;
    bool allowed() const;
    bool local_allowed() const;
    void finish(Status);
    Status response();
};
}
