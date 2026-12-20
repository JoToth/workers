// Linked ONLY into a test-only copy of the exact launcher translation unit.
// First allocation receives the bounded frame; second allocation is parser work.
#include <cstddef>
#include <new>
extern "C" void* __real__Znwm(std::size_t);
extern "C" void* __wrap__Znwm(std::size_t n) {
    static unsigned calls = 0;
    if (++calls == 2) throw std::bad_alloc{};
    return __real__Znwm(n);
}
