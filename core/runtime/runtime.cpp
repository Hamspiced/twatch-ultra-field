// SPDX-License-Identifier: GPL-3.0-only
#include "runtime.hpp"

namespace watch {
Runtime::~Runtime() {
    app_.stop();
    if (spectrum_port_) spectrum_port_->stop();
}
bool Runtime::post(Command command) {
    std::lock_guard<std::mutex> lock(queue_mutex_);
    if (count_ == commands_.size()) { ++rejected_; return false; }
    commands_[(head_ + count_) % commands_.size()] = command;
    ++count_;
    return true;
}
void Runtime::request_gnss(GnssOwner owner, bool requested) {
    const auto index = static_cast<unsigned>(owner);
    if (index >= 3) return;
    const unsigned bit = 1u << index;
    if (requested) gnss_owners_.fetch_or(bit);
    else gnss_owners_.fetch_and(~bit);
}
void Runtime::execute(Command c) {
    switch (c.type) {
        case CommandType::Home:
        case CommandType::Launcher:
        case CommandType::OpenTimepieces:
        case CommandType::OpenManualTime:
        case CommandType::OpenServices:
            app_.leave();
            wanted_spectrum_ = SpectrumMode::Off;
            page_ = c.type == CommandType::Home ? Page::Home :
                    c.type == CommandType::OpenTimepieces ? Page::Timepieces :
                    c.type == CommandType::OpenManualTime ? Page::ManualTime :
                    c.type == CommandType::OpenServices ? Page::Services : Page::Launcher;
            break;
        case CommandType::OpenWardrive:
        case CommandType::OpenObservations:
            wanted_spectrum_ = SpectrumMode::Off;
            page_ = c.type == CommandType::OpenObservations ? Page::Observations : Page::Wardrive;
            app_.enter();
            break;
        case CommandType::OpenSpectrum:
            app_.leave();
            page_ = Page::Spectrum;
            break;
        case CommandType::StartWardrive:
            if (!blocked() && collection_admission_.load() && wanted_spectrum_ != SpectrumMode::EspSdr &&
                (page_ == Page::Wardrive || page_ == Page::Observations)) app_.start();
            break;
        case CommandType::StopWardrive: app_.stop(); break;
        case CommandType::BackgroundOn: app_.set_background(true); break;
        case CommandType::BackgroundOff: app_.set_background(false); break;
        case CommandType::StartLoRaSurvey:
        case CommandType::StartEspSdr:
            if (!blocked() && page_ == Page::Spectrum)
                wanted_spectrum_ = c.type == CommandType::StartLoRaSurvey ?
                    SpectrumMode::LoRaSurvey : SpectrumMode::EspSdr;
            break;
        case CommandType::StopSpectrum:
            wanted_spectrum_ = SpectrumMode::Off;
            break;
    }
}
void Runtime::reconcile() {
    const auto target = blocked() ? SpectrumMode::Off : wanted_spectrum_;
    if (blocked()) app_.suspend();
    if (spectrum_port_) spectrum_port_->maintain();
    if (spectrum_stopping_) {
        if (spectrum_port_) spectrum_port_->stop();
        if (spectrum_port_ && !spectrum_port_->released()) return;
        spectrum_ = SpectrumMode::Off;
        spectrum_stopping_ = false;
    }
    if (target != spectrum_) {
        spectrum_stopping_ = spectrum_ != SpectrumMode::Off ||
            (spectrum_port_ && !spectrum_port_->released());
        if (spectrum_port_) spectrum_port_->stop();
        if (spectrum_port_ && !spectrum_port_->released()) return;
        spectrum_ = SpectrumMode::Off;
        spectrum_stopping_ = false;
        if (target == SpectrumMode::EspSdr) app_.suspend();
        if (target != SpectrumMode::Off && spectrum_port_ &&
            spectrum_port_->released() && spectrum_port_->start(target))
            spectrum_ = target;
        else if (target != SpectrumMode::Off) {
            wanted_spectrum_ = SpectrumMode::Off;
            spectrum_stopping_ = spectrum_port_ && !spectrum_port_->released();
        }
    }
    if (blocked() || spectrum_ == SpectrumMode::EspSdr) app_.suspend();
    else if (collection_admission_.load() && app_.dashboard().state == wardrive::AppState::Paused)
        app_.resume();
}
void Runtime::tick(std::uint64_t now) {
    reconcile();
    for (unsigned budget = 0; budget < commands_.size(); ++budget) {
        Command command{};
        {
            std::lock_guard<std::mutex> lock(queue_mutex_);
            if (!count_) break;
            command = commands_[head_];
            head_ = (head_ + 1) % commands_.size();
            --count_;
        }
        execute(command);
        reconcile();
    }
    if (!blocked()) {
        app_.tick(now);
        if (spectrum_ != SpectrumMode::Off && spectrum_port_) spectrum_port_->tick(now);
    }
    if (spectrum_port_) {
        spectrum_port_->maintain();
        if (!spectrum_port_->healthy()) {
            wanted_spectrum_ = SpectrumMode::Off;
            reconcile();
        }
    }
}
RuntimeSnapshot Runtime::snapshot() const {
    return {page_, spectrum_, alarm_.load(), critical_.load(),
            !critical_.load() && gnss_owners_.load() != 0,
            rejected_.load(), app_.dashboard(),
            spectrum_stopping_,
            spectrum_port_ && !spectrum_port_->healthy()};
}
}
