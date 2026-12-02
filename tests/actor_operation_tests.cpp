// SPDX-License-Identifier: GPL-3.0-only
#include "upload_flow/actor_operation.hpp"
#include <cstdlib>
#include <iostream>
#include <limits>

namespace {
using namespace field::upload_flow;
unsigned checks{0};
void check(bool value, const char* expression, int line) {
    ++checks;
    if (!value) { std::cerr << line << ": " << expression << '\n'; std::exit(1); }
}
#define CHECK(x) check((x), #x, __LINE__)
void sequence() {
    OperationSequence ids;
    std::uint32_t id = 0;
    for (std::uint32_t i = 1; i < 10000; ++i) CHECK(ids.reserve(id) && id == i);
    OperationSequence edge(std::numeric_limits<std::uint32_t>::max() - 1);
    CHECK(edge.reserve(id) && id == std::numeric_limits<std::uint32_t>::max());
    id = 777;
    CHECK(!edge.reserve(id) && id == 777);
    CHECK(!edge.reserve(id) && id == 777);
}
void publication() {
    OperationPublication publisher;
    View old;
    old.state = State::done; old.receipt_count = 1; old.run_count = 1;
    old.receipts[0].state = ReceiptState::accepted;
    publisher.begin(1, true);
    CHECK(publisher.update(old).operation_id == 1);
    // The next operation's first publication may be terminal: no false view needed.
    View cancelled;
    cancelled.state = State::cancelled;
    publisher.begin(2, true);
    const auto& fast = publisher.update(cancelled);
    CHECK(fast.operation_id == 2 && fast.resources_released && fast.state == State::cancelled);
    CHECK(fast.receipt_count == 0);
    publisher.begin(3, false);
    const auto& rejected = publisher.update(old);
    CHECK(rejected.operation_id == 3 && rejected.state == State::failed);
    CHECK(rejected.error == Error::selection && rejected.receipt_count == 0 && rejected.run_count == 0);
    old.resources_released = false;
    CHECK(publisher.update(old).state == State::releasing);
    CHECK(!publisher.update(old).resources_released && publisher.update(old).receipt_count == 0);
    publisher.begin(4, true);
    old.operation_id = 99;
    CHECK(publisher.update(old).operation_id == 4);
    CHECK(publisher.update(old).receipt_count == 1);
}
}
int main() {
    sequence(); publication();
    std::cout << checks << " actor operation-generation checks passed\n";
}
