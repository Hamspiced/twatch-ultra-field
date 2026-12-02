#pragma once
#define WIFI_MODE_NULL 0
#define WIFI_STA 1
#define WIFI_OFF 0
#define WL_CONNECTED 3
namespace fake { inline unsigned network_submissions = 0; }
struct FakeWifi {
    int getMode() { return WIFI_MODE_NULL; }
    int status() { return 0; }
    void persistent(bool) {}
    bool mode(int) { return true; }
    void setAutoReconnect(bool) {}
    void begin(const char*, const char*) { ++fake::network_submissions; }
    void disconnect(bool, bool) {}
};
inline FakeWifi WiFi;
