// SPDX-License-Identifier: GPL-3.0-only
#include "json_view.hpp"
#include <array>
#include <cassert>
#include <string>
#include <random>
using namespace field::services::json;
int main() {
    auto value = parse(R"({"success":true,"results":[{"name":"Caf\u00e9 \ud83d\ude80","count":0}],"n":null,"rank":23,"location":-12.5})");
    assert(value.object());
    assert(value.member("success").boolean() == true);
    assert(value.member("results").count() == 1);
    assert(value.member("results").element(0).member("count").unsigned_integer() == 0);
    assert(!value.member("results").element(1));
    assert(!value.member("missing").unsigned_integer());
    assert(!value.member("n").unsigned_integer());
    assert(value.member("rank").unsigned_integer() == 23);
    assert(value.member("location").number() == -12.5);
    std::array<char, 64> text{};
    assert(value.member("results").element(0).member("name").string(text.data(), text.size()));
    assert(std::string(text.data()) == "Café 🚀");
    assert(!value.member("results").element(0).member("name").string(text.data(), 3));
    assert(text[0] == 0);
    for (auto bad : {"", "{", "{\"a\":1,\"a\":2}", "{\"a\":1,}", "[1,]", "00", "true false",
                     "\"\\ud800\"", "\"\\udfff\"", "\"\\ud800\\u0000\"", "NaN", "1e", "{\"\\u0061\":1}"})
        assert(!parse(bad));
    assert(parse("\"é\""));
    assert(!parse(std::string("\"") + char(0xc0) + char(0x80) + "\""));
    assert(!parse(std::string(32769, ' ')));
    assert(!parse("[[[[[[[[[0]]]]]]]]]"));
    assert(!parse("18446744073709551616").unsigned_integer());
    assert(!parse("1e999").number());
    assert(parse("[]").count() == 0);
    assert(parse("[true, false, null, {}]").count() == 4);
    assert(!parse("\"a\\n\"").string(text.data(), text.size()));
    std::mt19937 random(0x1234);
    for (unsigned iteration = 0; iteration < 10000; ++iteration) {
        std::string bytes(random() % 128, '\0');
        for (auto& c : bytes) c = static_cast<char>(random() & 255);
        const auto result = parse(bytes);
        if (result) {
            result.member("x");
            result.element(0);
            result.count();
            result.string(text.data(), text.size());
        }
        Value{bytes}.string(text.data(), text.size());
    }
}
