// SPDX-License-Identifier: GPL-3.0-only
#include "services.hpp"
#include "json_view.hpp"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <charconv>

namespace field::services {
namespace {
using json::Value;
template<std::size_t N> void text(Value value, std::array<char, N>& out, Result& result) {
    if (!value || value.raw == "null") return;
    if (!value.string(out.data(), out.size())) { out[0] = 0; result.truncated = true; }
}
void metric(Row& row, Metric id, Value value) {
    auto number = value.unsigned_integer();
    if (!number) return;
    const auto at = static_cast<unsigned>(id);
    row.values[at] = *number;
    row.known_metrics |= 1U << at;
}
void rank(Row& row, Metric id, Value ranks, Value root, std::initializer_list<const char*> names) {
    for (auto source : {ranks, root}) for (const auto name : names) {
        const auto value = source.member(name);
        auto number = value.unsigned_integer();
        if (!number) {
            std::array<char, 24> text{};
            if (value.string(text.data(), text.size())) {
                std::uint64_t parsed;
                const auto size = std::char_traits<char>::length(text.data());
                const auto result = std::from_chars(text.data(), text.data() + size, parsed);
                if (size && result.ec == std::errc{} && result.ptr == text.data() + size) number = parsed;
            }
        }
        if (number) {
            const auto at = static_cast<unsigned>(id);
            row.values[at] = *number; row.known_metrics |= 1U << at;
            return;
        }
    }
}
void common(Row& row, Value v, Result& result, bool wdgw) {
    text(v.member(wdgw ? "username" : "userName"), row.name, result);
    text(v.member("first"), row.first_seen, result);
    text(v.member("last"), row.last_seen, result);
    row.self = v.member("self").boolean();
    row.patron = v.member("is_patron").boolean();
    metric(row, Metric::Rank, v.member("rank"));
    metric(row, Metric::MonthRank, v.member("monthRank"));
    metric(row, Metric::PrevRank, v.member("prevRank"));
    metric(row, Metric::PrevMonthRank, v.member("prevMonthRank"));
    metric(row, Metric::WifiGps, v.member(wdgw ? "wifi" : "discoveredWiFiGPS"));
    metric(row, Metric::WifiTotal, v.member("discoveredWiFi"));
    metric(row, Metric::BtGps, v.member(wdgw ? "ble" : "discoveredBtGPS"));
    metric(row, Metric::BtTotal, v.member("discoveredBt"));
    metric(row, Metric::CellGps, v.member("discoveredCellGPS"));
    metric(row, Metric::CellTotal, v.member("discoveredCell"));
    metric(row, Metric::MonthCount, v.member("eventMonthCount"));
    metric(row, Metric::PrevMonthCount, v.member("eventPrevMonthCount"));
    metric(row, Metric::TotalLocations, v.member("totalWiFiLocations"));
    metric(row, Metric::Total, v.member("total"));
    metric(row, Metric::Aircraft, v.member("aircraft"));
    metric(row, Metric::Mesh, v.member("mesh"));
    const auto percent = v.member("discoveredWiFiGPSPercent").number();
    if (percent && *percent >= 0 && *percent <= 100) row.wifi_percent = percent;
}
bool explicit_error(Value root) {
    const auto status = root.member("status");
    if (status && status.raw != "\"ok\"" && status.raw != "\"success\"") return true;
    const auto error_code = root.member("error_code");
    if (error_code && error_code.raw != "0" && error_code.raw != "null" && error_code.raw != "\"\"") return true;
    for (auto name : {"success", "ok", "accepted"}) {
        const auto v = root.member(name);
        if (v && v.raw != "true") return true;
    }
    for (auto name : {"error", "errors"}) {
        const auto v = root.member(name);
        if (v && v.raw != "null" && v.raw != "false" && v.raw != "\"\"" && v.raw != "[]")
            return true;
    }
    return false;
}
}
bool decode_response(const Query& query, std::string_view body, Result& out,
                     ServerPageCache* cache, PageAccess access) {
    const auto http = out.http_status;
    reset_result(out);
    out.http_status = http;
    out.provider = provider(query.operation);
    out.operation = query.operation;
    out.generation = query.generation;
    const auto fail = [&](Status status) {
        if (cache) cache->invalidate();
        reset_result(out);
        out.http_status = http;
        out.provider = provider(query.operation); out.operation = query.operation;
        out.generation = query.generation; out.status = status;
        return false;
    };
    const bool local = query.local_page.snapshot_token != 0;
    if (query.page_size < 1 || query.page_size > 20 || (!local && query.local_page.row_offset))
        return fail(Status::InvalidQuery);
    if (local) {
        if (!cache || !cache->valid_for(query, access)) return fail(Status::Denied);
        body = {cache->body_.data(), cache->size_};
    } else if (cache) cache->invalidate();
    const auto root = json::parse(body);
    if (!root.object() || explicit_error(root)) return false;
    const bool wdgw = out.provider == upload::Provider::wdgwars;
    Value rows;
    std::array<char, 193> provider_cursor{};
    switch (query.operation) {
    case Operation::wigle_search:
        if (root.member("success").boolean() != true) return false;
        rows = root.member("results");
        if (const auto cursor = root.member("searchAfter") ? root.member("searchAfter") : root.member("search_after");
            cursor && cursor.raw != "null" && !cursor.string(provider_cursor.data(), provider_cursor.size()))
            return fail(Status::TooLarge);
        out.total = root.member("totalResults").unsigned_integer();
        break;
    case Operation::wigle_standings:
        rows = root.member("results");
        out.total = root.member("totalUsers").unsigned_integer();
        text(root.member("myUsername"), out.name, out);
        break;
    case Operation::wigle_groups: rows = root.member("groups"); break;
    case Operation::wigle_members:
        rows = root.member("users");
        text(root.member("group").member("groupName"), out.group, out);
        break;
    case Operation::wdgw_leaderboard: {
        const char* key = query.board == Board::Today ? "today" : query.board == Board::Week ? "week" :
            query.board == Board::Gangs ? "gangs" : query.board == Board::Cells ? "cells" : "all_time";
        rows = root.member(key);
        text(root.member("_as_of"), out.as_of, out);
        break;
    }
    case Operation::wigle_user: {
        if (root.member("success").boolean() != true || !root.member("statistics").object()) return false;
        auto& row = out.rows[0];
        common(row, root.member("statistics"), out, false);
        text(root.member("user"), out.name, out);
        if (out.name[0]) row.name = out.name;
        metric(row, Metric::Rank, root.member("rank"));
        metric(row, Metric::MonthRank, root.member("monthRank"));
        row.self = true;
        out.count = 1;
        return true;
    }
    case Operation::wdgw_me: {
        if (root.member("ok").boolean() != true && !root.member("username")) return false;
        auto& row = out.rows[0];
        common(row, root, out, true);
        text(root.member("gang"), out.group, out);
        text(root.member("gang_role"), row.gang_role, out);
        text(root.member("username"), out.name, out);
        metric(row, Metric::RecentToday, root.member("recent_today"));
        metric(row, Metric::Recent7d, root.member("recent_7d"));
        metric(row, Metric::Reinforce, root.member("reinforce_total"));
        metric(row, Metric::Cracked, root.member("cracked"));
        metric(row, Metric::Credits, root.member("credits").member("balance"));
        const auto ranks = root.member("your_rank") ? root.member("your_rank") : root.member("rank");
        rank(row, Metric::Rank, ranks, root, {"all_time","alltime","allTime","all","overall","global","rank_all_time","rank","all_time_rank"});
        rank(row, Metric::RankToday, ranks, root, {"today","day","daily","rank_today","today_rank"});
        rank(row, Metric::RankWeek, ranks, root, {"week","weekly","7d","rank_week","week_rank"});
        rank(row, Metric::RankTopN, ranks, {}, {"top_n","topN"});
        row.self = true;
        out.count = 1;
        return true;
    }
    default: return false;
    }
    if (!rows.array()) return false;
    const auto count = rows.count();
    const auto limit = std::min<std::size_t>(out.rows.size(), query.page_size);
    const auto begin = local ? query.local_page.row_offset :
        query.operation == Operation::wigle_search || query.operation == Operation::wigle_standings ? 0U : query.offset;
    if (begin > count) return false;
    std::size_t i = begin;
    for (; i < count && out.count < limit; ++i) {
        const auto v = rows.element(i);
        if (!v.object()) return false;
        if (query.operation == Operation::wigle_members && v.member("status").raw == "\"L\"") continue;
        auto& row = out.rows[out.count++];
        common(row, v, out, wdgw);
        switch (query.operation) {
        case Operation::wigle_search: {
            text(v.member("netid"), row.id, out);
            if (!row.id[0]) return false;
            text(v.member("ssid"), row.ssid, out);
            text(v.member("encryption"), row.encryption, out);
            const auto latitude = v.member("trilat").number(), longitude = v.member("trilong").number();
            if (latitude && longitude && *latitude >= -90 && *latitude <= 90 &&
                *longitude >= -180 && *longitude <= 180) {
                row.latitude = latitude; row.longitude = longitude;
            }
            const auto channel = v.member("channel").unsigned_integer();
            if (channel && *channel >= 1 && *channel <= 255) row.channel = static_cast<std::uint16_t>(*channel);
            break;
        }
        case Operation::wigle_groups:
            if (const auto id = v.member("groupId").unsigned_integer())
                std::snprintf(row.id.data(), row.id.size(), "%llu", static_cast<unsigned long long>(*id));
            else text(v.member("groupId"), row.id, out);
            text(v.member("groupName"), row.name, out);
            text(v.member("owner"), row.owner, out);
            metric(row, Metric::Discovered, v.member("discovered"));
            metric(row, Metric::Members, v.member("members"));
            break;
        case Operation::wigle_members:
            text(v.member("username"), row.name, out);
            text(v.member("firstTransid"), row.first_seen, out);
            text(v.member("lastTransid"), row.last_seen, out);
            metric(row, Metric::Discovered, v.member("discovered"));
            metric(row, Metric::MonthCount, v.member("monthCount"));
            metric(row, Metric::PrevMonthCount, v.member("prevMonthCount"));
            metric(row, Metric::GenDisc, v.member("genDisc"));
            break;
        case Operation::wdgw_leaderboard:
            if (query.board == Board::Gangs) {
                text(v.member("name"), row.name, out);
                metric(row, Metric::Members, v.member("member_count"));
                metric(row, Metric::Total, v.member("ap_count"));
            } else if (query.board == Board::Cells) metric(row, Metric::Cells, v.member("cells"));
            break;
        default: break;
        }
    }
    // Deleted group members do not require a pointless empty local page.
    while (query.operation == Operation::wigle_members && i < count &&
           rows.element(i).member("status").raw == "\"L\"") ++i;
    if (i < count) {
        if (!cache || !access.credential_epoch || !access.privacy_revision)
            return fail(Status::TooLarge);
        if (!local && !cache->capture(query, body, access, static_cast<std::uint32_t>(i)))
            return fail(Status::TooLarge);
        cache->next_row_ = static_cast<std::uint32_t>(i);
        out.next_local_page = {cache->token_, static_cast<std::uint32_t>(i)};
        // No synthetic provider cursor/offset: retained rows must be shown first.
        return true;
    }
    if (query.operation == Operation::wigle_search) out.next_cursor = provider_cursor;
    else if (query.operation == Operation::wigle_standings && count && out.total &&
             std::uint64_t(query.offset) + count < *out.total &&
             std::uint64_t(query.offset) + count <= 1000000000U)
        out.next_provider_offset = static_cast<std::uint32_t>(query.offset + count);
    if (local) cache->invalidate();
    return true;
}
}
