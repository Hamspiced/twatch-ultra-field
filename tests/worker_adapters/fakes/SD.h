#pragma once
#define CARD_NONE 0
struct FakeSd {
    const char* mountpoint() const { return nullptr; }
    bool begin(int, int, int, const char*, int, bool) { return false; }
    void end() {}
    int cardType() { return 1; }
};
inline FakeSd SD;
