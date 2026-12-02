// SPDX-License-Identifier: GPL-3.0-only
#pragma once
namespace field::worker_memory {
struct RetirementFence {
    bool transaction_complete = false;
    bool callback_leased = true;
    bool handles_open = true;
    bool storage_owned = true;
    bool power_pending = true;
    bool radio_owned = true;
    constexpr bool ready() const {
        return transaction_complete && !callback_leased && !handles_open &&
            !storage_owned && !power_pending && !radio_owned;
    }
};
}
