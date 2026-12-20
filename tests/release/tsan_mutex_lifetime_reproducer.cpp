// Standalone diagnostic, not part of the production library or mandatory
// qualification: deliberately produces a TSan warning in two modes.
// g++ -std=c++20 -O1 -g -fsanitize=thread -pthread ... -o probe
#include <cstddef>
#include <memory>
#include <mutex>
#include <string_view>
#include <type_traits>
#include <iostream>

namespace {
void ordered(std::mutex& first, std::mutex& second) {
    const std::lock_guard a(first);
    const std::lock_guard b(second);
}
struct Slots {
    alignas(std::mutex) std::byte bytes[2][sizeof(std::mutex)];
    void independent_lifetime(unsigned first, unsigned second) {
        auto* a = std::construct_at(reinterpret_cast<std::mutex*>(bytes[first]));
        auto* b = std::construct_at(reinterpret_cast<std::mutex*>(bytes[second]));
        ordered(*a, *b);
        std::destroy_at(b);
        std::destroy_at(a);
    }
};
}
int main(int argc, char** argv) {
    if (argc != 2) return 2;
    const std::string_view mode(argv[1]);
    std::cout << "trivial std::mutex destructor: " << std::is_trivially_destructible_v<std::mutex> << std::endl;
    if (mode == "live") {
        // A genuine inconsistent lock order on the SAME two live objects.
        std::mutex a, b;
        ordered(a, b);
        ordered(b, a);
    } else {
        // Different pairs of objects: no shared lifetime across acquisitions.
        Slots slots;
        if (mode == "first" || mode == "reuse") slots.independent_lifetime(0, 1);
        if (mode == "second" || mode == "reuse") slots.independent_lifetime(1, 0);
        if (mode != "first" && mode != "second" && mode != "reuse") return 2;
    }
}
