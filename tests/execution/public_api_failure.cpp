// Linux ELF-only, one-shot fault injection. No production hooks.
#include <Workers/Workers.hpp>
#include <cerrno>
#include <cstdlib>
#include <dlfcn.h>
#include <new>
#include <pthread.h>
#include <iostream>
namespace {
thread_local bool fail_alloc{};
thread_local int mutex_countdown{-1};
int allocation_faults{}, mutex_faults{};
}
void* operator new(std::size_t n) {
    if (fail_alloc) {
        fail_alloc=false;
        ++allocation_faults;
        throw std::bad_alloc();
    }
    if (auto* p=std::malloc(n ? n : 1)) return p;
    throw std::bad_alloc();
}
void operator delete(void* p) noexcept { std::free(p); }
void operator delete(void* p, std::size_t) noexcept { std::free(p); }
extern "C" int pthread_mutex_lock(pthread_mutex_t* mutex) noexcept {
    using Lock=int(*)(pthread_mutex_t*);
    static auto real=reinterpret_cast<Lock>(dlsym(RTLD_NEXT,"pthread_mutex_lock"));
    if (!real) std::abort();
    if (mutex_countdown>=0 && mutex_countdown--==0) {
        ++mutex_faults;
        return EAGAIN;
    }
    return real(mutex);
}
int main() {
    // Initialize the service's local static gate without starting a worker.
    if (Workers::try_get_worker()) return 1;
    fail_alloc=true;
    auto failed=Workers::start();
    fail_alloc=false;
    if (failed.code!=Workers::ErrorCode::component_error || allocation_faults!=1) return 2;
    if (Workers::push([]{})) return 3;
    if (!Workers::start()) return 4;
    // First lock is the facade's admission gate; second is the execution
    // core's close transaction. Simulate a synchronization exception there.
    mutex_countdown=1;
    auto cleanup=Workers::stop();
    mutex_countdown=-1;
    if (cleanup.code!=Workers::ErrorCode::component_error || mutex_faults!=1) return 5;
    if (Workers::push([]{}) || Workers::try_get_worker()) return 6;
    if (!Workers::stop()) return 7;
    if (!Workers::start() || !Workers::stop()) return 8;
    std::cout << "Injected allocation and close mutex failures; ownership preserved and retry succeeded\n";
}
