// SPDX-License-Identifier: GPL-3.0-only
#include "core/runtime/runtime.hpp"
#include <iostream>
struct Port final : watch::SpectrumPort {
    bool live = false, free = true, stopping = false;
    bool start(watch::SpectrumMode) override { live = true; free = false; return true; }
    void stop() override { stopping = true; }
    void tick(std::uint64_t) override {}
    bool released() const override { return free; }
    void ack_stop() { live = false; free = true; }
};
int main() {
    wardrive::WardriveApp app;
    Port port;
    watch::Runtime runtime(app,&port);
    runtime.post({watch::CommandType::OpenSpectrum});
    runtime.post({watch::CommandType::StartEspSdr});
    runtime.tick(0);
    runtime.set_alarm(true); runtime.tick(1);
    runtime.set_alarm(false); runtime.tick(2); // Preemption ends BEFORE stop ACK.
    port.ack_stop(); runtime.tick(3);
    if (runtime.snapshot().spectrum == watch::SpectrumMode::EspSdr && !port.live) {
        std::cerr<<"BUG: Runtime remains EspSdr after RF port became released/idle\n";
        return 1;
    }
    std::cout<<"Async stop settled before desired mode resumed or cancelled\n";
}
