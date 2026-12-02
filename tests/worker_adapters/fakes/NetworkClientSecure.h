#pragma once
#include <cstddef>
#include <cstdint>
struct IPAddress {
    IPAddress(std::uint8_t, std::uint8_t, std::uint8_t, std::uint8_t) {}
};
class NetworkClientSecure {
public:
    void stop() {}
    void setCACertBundle(const std::uint8_t*, std::size_t) {}
    void setConnectionTimeout(std::uint32_t) {}
    void setHandshakeTimeout(std::uint32_t) {}
    int connect(IPAddress, int, const char*, const char*, const char*, const char*) { return 0; }
    std::size_t write(const std::uint8_t*, std::size_t) { return 0; }
    int available() { return 0; }
    int read(std::uint8_t*, std::size_t) { return 0; }
    bool connected() { return false; }
};
