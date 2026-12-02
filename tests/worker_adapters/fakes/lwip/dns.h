#pragma once
#include <cstdint>
struct ip_addr_t { std::uint32_t addr = 0; };
inline bool IP_IS_V4(const ip_addr_t*) { return true; }
inline const ip_addr_t* ip_2_ip4(const ip_addr_t* p) { return p; }
inline std::uint8_t ip4_addr1(const ip_addr_t*) { return 127; }
inline std::uint8_t ip4_addr2(const ip_addr_t*) { return 0; }
inline std::uint8_t ip4_addr3(const ip_addr_t*) { return 0; }
inline std::uint8_t ip4_addr4(const ip_addr_t*) { return 1; }
#define ERR_OK 0
#define ERR_INPROGRESS 1
inline int dns_gethostbyname(const char*, ip_addr_t*, void (*)(const char*, const ip_addr_t*, void*), void*) { return -1; }
