#pragma once
#include "fake_rtos.hpp"
#define LOW 0
#define INPUT 1
#define EXPANDS_SD_DET 1
#define SD_CS 2
inline int SPI = 0;
struct FakeIo {
    void pinMode(int, int) {}
    int digitalRead(int) { return LOW; }
};
struct FakeBoardInstance {
    FakeIo io;
    bool lockSPI(unsigned) { return true; }
    void unlockSPI() {}
};
inline FakeBoardInstance instance;
namespace field::arduino {
class UltraBoard { public: bool ready() const { return true; } };
}
