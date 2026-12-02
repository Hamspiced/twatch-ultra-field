// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>

namespace field_map {
constexpr int tile_size = 256;
constexpr double max_latitude = 85.0511287798066;
struct Geo { double latitude = 0, longitude = 0; bool valid = false; };
struct Pixel { double x = 0, y = 0; };
struct Tile { std::uint32_t x = 0, y = 0; std::uint8_t z = 0; };
inline bool operator==(Tile a, Tile b) { return a.x == b.x && a.y == b.y && a.z == b.z; }
inline bool valid(Geo p) {
    return p.valid && std::isfinite(p.latitude) && std::isfinite(p.longitude) &&
           p.latitude >= -90 && p.latitude <= 90 && p.longitude >= -180 && p.longitude <= 180;
}
inline double wrap(double value, double period) {
    return value - std::floor(value / period) * period;
}
inline Pixel project(Geo p, unsigned zoom) {
    if (!valid(p)) return {NAN, NAN};
    const double world = std::ldexp(256.0, std::min(zoom, 20u));
    const auto lat = std::clamp(p.latitude, -max_latitude, max_latitude) * 3.141592653589793 / 180;
    return {wrap((p.longitude + 180) / 360 * world, world),
            std::clamp((1 - std::asinh(std::tan(lat)) / 3.141592653589793) / 2 * world, 0.0, world - 0.000001)};
}
inline Geo unproject(Pixel p, unsigned zoom) {
    if (!std::isfinite(p.x) || !std::isfinite(p.y)) return {};
    const double world = std::ldexp(256.0, std::min(zoom, 20u));
    return {std::atan(std::sinh(3.141592653589793 * (1 - 2 * std::clamp(p.y, 0.0, world) / world))) * 180 / 3.141592653589793,
            wrap(p.x, world) / world * 360 - 180, true};
}
class Viewport {
public:
    Viewport(int width, int height) : width_(std::clamp(width, 1, 1024)), height_(std::clamp(height, 1, 1024)) {}
    void center(Geo p) { if (valid(p)) center_ = unproject(project(p, zoom_), zoom_); }
    Geo center() const { return center_; }
    unsigned zoom() const { return zoom_; }
    void zoom(unsigned z) { zoom_ = std::min(z, 20u); center(center_); }
    void pan(double dx, double dy) {
        if (!std::isfinite(dx) || !std::isfinite(dy)) return;
        auto p = project(center_, zoom_); p.x -= dx; p.y -= dy;
        center_ = unproject(p, zoom_); following_ = false;
    }
    void follow(bool enabled) { following_ = enabled; }
    bool following() const { return following_; }
    void location(Geo p) { if (following_) center(p); }
    Pixel screen(Geo p) const {
        auto c = project(center_, zoom_), v = project(p, zoom_);
        const double world = std::ldexp(256.0, zoom_);
        return {wrap(v.x - c.x + world / 2, world) - world / 2 + width_ / 2.0,
                v.y - c.y + height_ / 2.0};
    }
    Geo at(Pixel p) const {
        auto c = project(center_, zoom_);
        return unproject({c.x + p.x - width_ / 2.0, c.y + p.y - height_ / 2.0}, zoom_);
    }
    int width() const { return width_; }
    int height() const { return height_; }
private:
    Geo center_{0, 0, true};
    unsigned zoom_ = 14;
    int width_, height_;
    bool following_ = true;
};
struct Marker { Geo position; std::uint64_t key = 0; std::uint32_t layer = 1; };
struct Cluster { Pixel pixel; std::uint64_t first_key = 0; std::uint32_t count = 0; };
template<std::size_t N>
std::size_t cluster(const Viewport& view, const Marker* markers, std::size_t count,
                    std::uint32_t layers, std::array<Cluster, N>& result, unsigned cell = 36) {
    std::size_t used = 0;
    cell = std::max(1u, cell);
    for (std::size_t i = 0; markers && i < count; ++i) {
        if (!valid(markers[i].position) || !(markers[i].layer & layers)) continue;
        auto p = view.screen(markers[i].position);
        if (p.x < 0 || p.y < 0 || p.x >= view.width() || p.y >= view.height()) continue;
        std::size_t slot = 0;
        for (; slot < used; ++slot)
            if (static_cast<int>(p.x) / cell == static_cast<int>(result[slot].pixel.x) / cell &&
                static_cast<int>(p.y) / cell == static_cast<int>(result[slot].pixel.y) / cell) break;
        if (slot == used) {
            if (used == N) continue;
            result[used++] = {p, markers[i].key, 0};
        }
        if (result[slot].count != UINT32_MAX) ++result[slot].count;
    }
    return used;
}
struct TileReader {
    // SD owner supplies decoded RGB565, exactly 256x256, with attribution.
    // No URL, credentials, downloads or provider policy live in this helper.
    bool (*read)(void*, Tile, std::uint16_t*, std::size_t) = nullptr;
    void* context = nullptr;
};
template<std::size_t N> class TileCache {
    static_assert(N > 0);
public:
    // Bulk storage is caller-owned PSRAM on target; never an embedded internal array.
    TileCache(std::uint16_t* storage, std::size_t pixels, TileReader reader)
        : storage_(pixels >= N * tile_size * tile_size ? storage : nullptr), reader_(reader) {}
    const std::uint16_t* get(Tile tile) {
        if (!storage_) return nullptr;
        for (std::size_t i = 0; i < N; ++i)
            if (slots_[i].valid && slots_[i].tile == tile) {
                slots_[i].stamp = ++clock_; return storage_ + i * tile_size * tile_size;
            }
        std::size_t slot = 0;
        for (std::size_t i = 0; i < N; ++i) {
            if (!slots_[i].valid) { slot = i; break; }
            if (slots_[i].stamp < slots_[slot].stamp) slot = i;
        }
        auto* pixels = storage_ + slot * tile_size * tile_size;
        slots_[slot].valid = false;
        if (!reader_.read || !reader_.read(reader_.context, tile, pixels, tile_size * tile_size)) return nullptr;
        slots_[slot] = {tile, ++clock_, true};
        return pixels;
    }
    void invalidate() { for (auto& slot : slots_) slot.valid = false; }
private:
    struct Slot { Tile tile; std::uint64_t stamp = 0; bool valid = false; };
    std::array<Slot, N> slots_{};
    std::uint16_t* storage_;
    TileReader reader_;
    std::uint64_t clock_ = 0;
};
struct RenderResult { std::size_t tiles = 0, missing = 0; bool valid = false; };
template<std::size_t N>
RenderResult render(const Viewport& view, TileCache<N>& cache, std::uint16_t* output, std::size_t capacity) {
    RenderResult result;
    if (!output || capacity < static_cast<std::size_t>(view.width()) * view.height()) return result;
    auto origin = project(view.center(), view.zoom());
    origin.x -= view.width() / 2.0;
    origin.y -= view.height() / 2.0;
    const int left = static_cast<int>(std::floor(origin.x));
    const int top = static_cast<int>(std::floor(origin.y));
    const int n = 1 << view.zoom();
    const int world = n * tile_size;
    const int first_x = static_cast<int>(std::floor(static_cast<double>(left) / tile_size));
    const int first_y = static_cast<int>(std::floor(static_cast<double>(top) / tile_size));
    const int last_x = static_cast<int>(std::floor(static_cast<double>(left + view.width() - 1) / tile_size));
    const int last_y = static_cast<int>(std::floor(static_cast<double>(top + view.height() - 1) / tile_size));
    for (int ty = first_y; ty <= last_y; ++ty) for (int tx = first_x; tx <= last_x; ++tx) {
        const auto* tile = ty >= 0 && ty < n ? cache.get({static_cast<std::uint32_t>((tx % n + n) % n), static_cast<std::uint32_t>(ty), static_cast<std::uint8_t>(view.zoom())}) : nullptr;
        ++result.tiles; if (!tile) ++result.missing;
        for (int y = std::max(0, ty * tile_size - top); y < std::min(view.height(), (ty + 1) * tile_size - top); ++y)
            for (int x = std::max(0, tx * tile_size - left); x < std::min(view.width(), (tx + 1) * tile_size - left); ++x)
                output[y * view.width() + x] = tile ? tile[((top + y) % tile_size) * tile_size + ((left + x) % world + world) % tile_size] :
                    (((x / 16) ^ (y / 16)) & 1 ? 0x2104 : 0x1082);
    }
    result.valid = true; return result;
}
inline Pixel radar(std::uint64_t key, int rssi, int radius) {
    const double angle = (key % 3600) * 3.141592653589793 / 1800;
    const double distance = std::clamp((-35.0 - rssi) / 65, 0.08, 1.0) * std::max(0, radius);
    return {std::sin(angle) * distance, -std::cos(angle) * distance};
}
struct TrackPoint { Geo position; std::uint64_t timestamp_ms = 0; bool gap_before = false; };
inline void draw_track(const Viewport& view, const TrackPoint* points, std::size_t count,
                       std::uint16_t* output, std::size_t capacity,
                       std::uint16_t color = 0x07ff, std::uint64_t max_gap_ms = 120000) {
    if (!points || !output || capacity < static_cast<std::size_t>(view.width()) * view.height()) return;
    for (std::size_t i=1; i<count; ++i) {
        const auto& a=points[i-1]; const auto& b=points[i];
        if (!valid(a.position) || !valid(b.position) || b.gap_before ||
            b.timestamp_ms<a.timestamp_ms || b.timestamp_ms-a.timestamp_ms>max_gap_ms) continue;
        const auto p=view.screen(a.position), q=view.screen(b.position);
        // Projection wrap boundary is not a connecting line across the world.
        if (std::abs(q.x-p.x)>std::ldexp(128.0,view.zoom())) continue;
        const double dx=q.x-p.x,dy=q.y-p.y;
        double first=0,last=1;
        auto clip=[&](double slope,double distance) {
            if (slope==0) return distance>=0;
            const auto t=distance/slope;
            if (slope<0) { if(t>last)return false; first=std::max(first,t); }
            else { if(t<first)return false; last=std::min(last,t); }
            return true;
        };
        if(!clip(-dx,p.x)||!clip(dx,view.width()-1-p.x)||
           !clip(-dy,p.y)||!clip(dy,view.height()-1-p.y)) continue;
        int x0=std::clamp(static_cast<int>(std::lround(p.x+first*dx)),0,view.width()-1);
        int y0=std::clamp(static_cast<int>(std::lround(p.y+first*dy)),0,view.height()-1);
        const int x1=std::clamp(static_cast<int>(std::lround(p.x+last*dx)),0,view.width()-1);
        const int y1=std::clamp(static_cast<int>(std::lround(p.y+last*dy)),0,view.height()-1);
        const int ax=std::abs(x1-x0), ay=-std::abs(y1-y0), sx=x0<x1?1:-1, sy=y0<y1?1:-1;
        int error=ax+ay;
        for (;;) {
            output[y0*view.width()+x0]=color;
            if(x0==x1 && y0==y1) break;
            const auto twice=2*error;
            if(twice>=ay) { error+=ay; x0+=sx; }
            if(twice<=ax) { error+=ax; y0+=sy; }
        }
    }
}
}
