// Linux ELF-only fault injection at the real pthread_create boundary.
// This executable is never installed or linked into production.
#include <Workers/Workers.hpp>
#include <atomic>
#include <cerrno>
#include <cstdlib>
#include <dlfcn.h>
#include <pthread.h>
#include <system_error>
#include <iostream>
#include <sched.h>
#include <new>
#include <utility>
#if WORKERS_ENABLE_PROCESS_RUNTIME
#include <csignal>
#endif
namespace {
std::atomic<int> remaining{-1};
std::atomic<int> injected{0};
std::atomic<bool> fail_affinity{false}, arm_affinity_alloc{false};
thread_local bool fail_alloc=false;
#if WORKERS_ENABLE_PROCESS_RUNTIME
thread_local bool refuse_signals{};
int signal_faults{};
#endif
}
void* operator new(std::size_t n) {
    if(std::exchange(fail_alloc,false)) throw std::bad_alloc();
    if(auto* p=std::malloc(n?n:1)) return p;
    throw std::bad_alloc();
}
void operator delete(void* p) noexcept { std::free(p); }
void operator delete(void* p,std::size_t) noexcept { std::free(p); }
extern "C" int sched_getaffinity(pid_t pid, size_t size, cpu_set_t* mask) noexcept {
    using Fn=int(*)(pid_t,size_t,cpu_set_t*);
    static auto real=reinterpret_cast<Fn>(dlsym(RTLD_NEXT,"sched_getaffinity"));
    if (!real) std::abort();
    if (fail_affinity.exchange(false)) { errno=EIO; return -1; }
    auto result=real(pid,size,mask);
    if(result==0 && arm_affinity_alloc.exchange(false)) fail_alloc=true;
    return result;
}
extern "C" int pthread_create(pthread_t* t, const pthread_attr_t* a,
                              void* (*fn)(void*), void* arg) noexcept {
    using Create = int(*)(pthread_t*, const pthread_attr_t*, void*(*)(void*), void*);
    static auto real = reinterpret_cast<Create>(dlsym(RTLD_NEXT, "pthread_create"));
    if (!real) std::abort();
    if (remaining.load() >= 0 && remaining.fetch_sub(1) == 0) {
        ++injected;
        return EAGAIN;
    }
    return real(t,a,fn,arg);
}
#if WORKERS_ENABLE_PROCESS_RUNTIME
extern "C" int kill(pid_t pid, int signal) noexcept {
    using Kill = int(*)(pid_t, int);
    static auto real = reinterpret_cast<Kill>(dlsym(RTLD_NEXT, "kill"));
    if (!real) std::abort();
    if (refuse_signals && pid > 0 && (signal == SIGTERM || signal == SIGKILL)) {
        ++signal_faults;
        errno = EPERM;
        return -1;
    }
    return real(pid, signal);
}
#endif
int main() {
    remaining=1;
    bool caught=false;
    try { Workers::Worker::ThreadPool pool({.thread_count=3}); }
    catch (const std::system_error&) { caught=true; }
    remaining=-1;
    if (!caught || injected!=1) return 1;
    Workers::Worker::ThreadPool pool({.thread_count=2});
    if (!pool.push([]{}) || !pool.drain()) return 2;
    std::cout << "Injected second pthread_create failure; partial startup joined and next pool succeeded\n";
    using namespace std::chrono_literals;
    if (!Workers::start()) return 3;
    remaining=0; // the next thread is the lazy deadline coordinator
    auto rejected=Workers::push({.timeout={.thread={.task=2s}}}, []{std::abort();});
    remaining=-1;
    if (rejected || rejected.status().code != Workers::ErrorCode::component_error || injected!=2) return 4;
    auto timed=Workers::push({.timeout={.thread={.task=2s}}}, []{return 5;});
    if (!timed || !timed.wait_until(std::chrono::steady_clock::now()+3s)) return 5;
    auto result=timed.take_result();
    if (!result || *result!=5 || !Workers::stop()) return 6;
    std::cout << "Injected timer startup failure; task rejected and next timed task succeeded\n";
#if WORKERS_ENABLE_PROCESS_RUNTIME
    Workers::execution::Runtime runtime;
    auto provision = [&](Workers::execution::ContextSpec spec) { return runtime.create_worker(Workers::execution::WorkerPlan{runtime.root(),std::move(spec),{}}); };
    remaining=0; // the plain process's existing lifecycle observer
    auto process=provision({.placement=Workers::Placement::child,.executable="/bin/sleep",.arguments={"60"}});
    if (!process) return 7;
    auto failed=runtime.start(*process);
    remaining=-1;
    if (failed.code != Workers::ErrorCode::resource_exhausted || injected!=3) return 8;
    if (!runtime.remove(*process)) return 9;
    std::cout << "Injected process observation startup failure; spawned child cleanup succeeded\n";
    auto fallback=provision({.placement=Workers::Placement::child,.executable="/bin/true"});
    if (!fallback) return 22;
    fail_affinity=true;
    if (!runtime.start(*fallback) || fail_affinity || !runtime.stop(*fallback) || !runtime.remove(*fallback)) return 23;
    auto owned=provision({.placement=Workers::Placement::child,.executable="/bin/sleep",.timeout={.process={.shutdown=20ms}},.arguments={"60"}});
    if (!owned || !runtime.start(*owned)) return 11;
    refuse_signals=true;
    auto refused=runtime.stop(*owned);
    refuse_signals=false;
    if (refused.code!=Workers::ErrorCode::cleanup_pending || signal_faults!=2) return 12;
    if (runtime.process_exit(*owned).status().code!=Workers::ErrorCode::cleanup_pending) return 13;
    if (runtime.remove(*owned).code!=Workers::ErrorCode::invalid_state) return 14;
    auto retry=runtime.stop(*owned);
    if (!retry && retry.code!=Workers::ErrorCode::cleanup_pending) return 15;
    if (!runtime.stop(*owned) || !runtime.process_exit(*owned) || !runtime.process_exit(*owned).value() || !runtime.remove(*owned) || !runtime.close()) return 16;
    std::cout << "Injected termination refusal; cleanup obligation retained, real retry reaped child\n";
#endif
    // First standalone thread and a pool-owned thread use the same real
    // pthread_create failure boundary. A failed owned startup must not leave
    // a phantom member in the pool or prevent a later successful startup.
    // The global service was explicitly stopped above; reopen it before
    // testing thread startup, as required by the facade lifecycle contract.
    if (!Workers::start()) return 17;
    const auto before = injected.load();
    remaining=0;
    auto failed_thread=Workers::create_thread({}, []{std::abort();});
    remaining=-1;
    if (failed_thread.status().code!=Workers::ErrorCode::startup_failed || injected!=before+1) return 17;
    arm_affinity_alloc=true;
    auto failed_affinity=Workers::create_thread({},[]{std::abort();});
    if(failed_affinity.status().code!=Workers::ErrorCode::startup_failed || arm_affinity_alloc) return 24;
    auto supervisor=Workers::create_pool({.lanes=2});
    if (!supervisor) return 18;
    remaining=0;
    auto failed_owned=supervisor.create_thread({}, []{std::abort();});
    remaining=-1;
    if (failed_owned.status().code!=Workers::ErrorCode::startup_failed || injected!=before+2) return 19;
    auto counts=supervisor.thread_counts();
    if (!counts || counts->owned!=2 || counts->handled!=0) return 20;
    std::atomic<bool> ran{};
    auto recovered=supervisor.create_thread({}, [&]{ran=true;});
    if (!recovered || !supervisor.stop() || !ran || !supervisor.remove() || recovered || !Workers::stop()) return 21;
    std::cout << "Injected standalone and owned thread startup failures; rollback and retry succeeded\n";
}
