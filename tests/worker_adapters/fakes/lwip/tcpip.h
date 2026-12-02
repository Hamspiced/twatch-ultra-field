#pragma once
inline int tcpip_callback(void (*callback)(void*), void* p) { callback(p); return 0; }
