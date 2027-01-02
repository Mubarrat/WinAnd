#include <crtdbg.h>
#include <stdlib.h>
#include "libc/pthread.h"
#include "libc/signal.h"
#include "libc/sys/ucontext.h"
#include "libc/sched.h"
#include "libc/sys/resource.h"
#include "libc/sys/mman.h"
#include "libc/code_execution_gate.h"
#include "libc/fcntl.h"
#include "libc/linux/ashmem.h"
#include "libc/sys/ioctl.h"
#include "libc/tls.h"
#include "libc/link.h"
#include "libc/guest_callback.h"
#include "libc/search.h"
#include "libc/stdlib.h"
#include "winand/mapped_image.h"
#include "libc/sys/utsname.h"
#include "libc/linux/futex.h"

#include <Windows.h>
#include <intrin.h>
#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <source_location>
#include <string_view>
#include <thread>
#include <string>

extern "C" BIONIC_API void __assert2(const char*, int, const char*, const char*);
#include "libc/semaphore.h"
#include "libc/unistd.h"
#include "libc/sys/time.h"
#include "libc/errno.h"

namespace {

int initializations = 0;

void BIONIC_CALL initialize() {
    ++initializations;
}

void require(bool success, std::source_location location = std::source_location::current()) {
    if (success) return;
    std::fprintf(stderr, "%s:%u: check failed\n", location.file_name(), location.line());
    std::abort();
}

void wuge_gate_rejects_entry_after_retirement() {
    bionic::libc::CodeExecutionGate gate;
    uint64_t old_generation = 0;
    require(gate.acquire(old_generation));
    require(gate.close_and_preserve_active());
    require(!gate.admit_entry(old_generation));
    gate.advance_generation();
    gate.release();
    gate.reopen();
    require(!gate.admit_entry(old_generation));
    uint64_t current_generation = 0;
    require(gate.acquire(current_generation));
    require(current_generation != old_generation);
    require(gate.admit_entry(current_generation));
    require(gate.close_and_preserve_active());
    gate.release();
    gate.reopen();
}

void recursive_mutex_tracks_lock_depth() {
    // Arrange
    pthread_mutex_t mutex = PTHREAD_RECURSIVE_MUTEX_INITIALIZER_NP;
    require(pthread_mutex_lock(&mutex) == 0);

    // Act
    const int trylock = pthread_mutex_trylock(&mutex);
    const int first_unlock = pthread_mutex_unlock(&mutex);
    const int destroy_while_locked = pthread_mutex_destroy(&mutex);
    const int last_unlock = pthread_mutex_unlock(&mutex);

    // Assert
    require(trylock == 0);
    require(first_unlock == 0);
    require(destroy_while_locked == 16);
    require(last_unlock == 0);
    require(pthread_mutex_destroy(&mutex) == 0);
}

void errorcheck_mutex_rejects_invalid_operations() {
    // Arrange
    pthread_mutex_t mutex = PTHREAD_ERRORCHECK_MUTEX_INITIALIZER_NP;
    require(pthread_mutex_lock(&mutex) == 0);

    // Act
    const int relock = pthread_mutex_lock(&mutex);
    const int trylock = pthread_mutex_trylock(&mutex);
    const int unlock = pthread_mutex_unlock(&mutex);
    const int extra_unlock = pthread_mutex_unlock(&mutex);

    // Assert
    require(relock == 35);
    require(trylock == 16);
    require(unlock == 0);
    require(extra_unlock == 1);
    require(pthread_mutex_destroy(&mutex) == 0);
}

void mutex_serializes_concurrent_updates() {
    // Arrange
    pthread_mutex_t mutex = PTHREAD_MUTEX_INITIALIZER;
    int counter = 0;
    auto work = [&] {
        for (int i = 0; i < 10000; ++i) {
            require(pthread_mutex_lock(&mutex) == 0);
            ++counter;
            require(pthread_mutex_unlock(&mutex) == 0);
        }
    };

    // Act
    std::thread first(work);
    std::thread second(work);
    first.join();
    second.join();

    // Assert
    require(counter == 20000);
    require(pthread_mutex_destroy(&mutex) == 0);
}

void condition_broadcast_releases_waiters() {
    // Arrange
    pthread_mutex_t mutex = PTHREAD_MUTEX_INITIALIZER;
    pthread_cond_t cond = PTHREAD_COND_INITIALIZER;
    pthread_cond_t started = PTHREAD_COND_INITIALIZER;
    int waiting = 0;
    int resumed = 0;
    bool ready = false;
    auto work = [&] {
        require(pthread_mutex_lock(&mutex) == 0);
        ++waiting;
        require(pthread_cond_signal(&started) == 0);
        while (!ready) require(pthread_cond_wait(&cond, &mutex) == 0);
        ++resumed;
        require(pthread_mutex_unlock(&mutex) == 0);
    };
    std::thread first(work);
    std::thread second(work);
    require(pthread_mutex_lock(&mutex) == 0);
    while (waiting != 2) require(pthread_cond_wait(&started, &mutex) == 0);

    // Act
    ready = true;
    const int broadcast = pthread_cond_broadcast(&cond);
    require(pthread_mutex_unlock(&mutex) == 0);
    first.join();
    second.join();

    // Assert
    require(broadcast == 0);
    require(resumed == 2);
    require(pthread_cond_destroy(&started) == 0);
    require(pthread_cond_destroy(&cond) == 0);
    require(pthread_mutex_destroy(&mutex) == 0);
}

void once_publishes_initialization_to_each_caller() {
    // Arrange
    pthread_once_t once = PTHREAD_ONCE_INIT;
    initializations = 0;
    std::array<int, 2> observed{};
    auto work = [&](size_t index) {
        require(pthread_once(&once, initialize) == 0);
        observed[index] = initializations;
    };

    // Act
    std::thread first(work, 0);
    std::thread second(work, 1);
    first.join();
    second.join();

    // Assert
    require((observed == std::array{1, 1}));
}

void barrier_releases_all_participants_each_round() {
    // Arrange
    constexpr size_t rounds = 2048;
    pthread_barrier_t barrier;
    require(pthread_barrier_init(&barrier, nullptr, 2) == 0);
    std::array<int, rounds> first_results{};
    std::array<int, rounds> second_results{};
    auto work = [&](auto& results) {
        for (auto& result : results) result = pthread_barrier_wait(&barrier);
    };

    // Act
    std::thread first([&] { work(first_results); });
    work(second_results);
    first.join();

    // Assert
    for (size_t i = 0; i < rounds; ++i) {
        const int a = first_results[i];
        const int b = second_results[i];
        require((a == 0 && b == PTHREAD_BARRIER_SERIAL_THREAD) ||
                (b == 0 && a == PTHREAD_BARRIER_SERIAL_THREAD));
    }
    require(pthread_barrier_destroy(&barrier) == 0);
}

void spinlock_trylock_reports_contention() {
    // Arrange
    pthread_spinlock_t lock;
    require(pthread_spin_init(&lock, PTHREAD_PROCESS_PRIVATE) == 0);
    require(pthread_spin_lock(&lock) == 0);

    // Act
    int contended = 0;
    std::thread other([&] { contended = pthread_spin_trylock(&lock); });
    other.join();
    const int unlock = pthread_spin_unlock(&lock);
    const int acquired = pthread_spin_trylock(&lock);

    // Assert
    require(contended == 16);
    require(unlock == 0);
    require(acquired == 0);
    require(pthread_spin_unlock(&lock) == 0);
    require(pthread_spin_destroy(&lock) == 0);
}

struct ThreadObservation {
    pthread_t self = 0;
    int self_join = 0;
};

void* BIONIC_CALL observe_thread(void* argument) {
    auto& observation = *static_cast<ThreadObservation*>(argument);
    observation.self = pthread_self();
    observation.self_join = pthread_join(observation.self, nullptr);
    return argument;
}

void pthread_join_returns_guest_callback_result() {
    // Arrange
    ThreadObservation observation{};
    pthread_attr_t attr;
    require(pthread_attr_init(&attr) == 0);
    require(pthread_attr_setstacksize(&attr, 2 * 1024 * 1024) == 0);
    pthread_t thread = 0;
    void* result = nullptr;

    // Act
    const int created = pthread_create(&thread, &attr, observe_thread, &observation);
    require(created == 0);
    const int joined = pthread_join(thread, &result);

    // Assert
    require(joined == 0 && result == &observation);
    require(pthread_equal(thread, observation.self) && !pthread_equal(thread, pthread_self()));
    require(observation.self_join == 35);
    require(pthread_join(thread, nullptr) == 3 && pthread_attr_destroy(&attr) == 0);
}

void* BIONIC_CALL wait_for_release(void* argument) {
    auto* events = static_cast<HANDLE*>(argument);
    require(WaitForSingleObject(events[0], INFINITE) == WAIT_OBJECT_0);
    require(SetEvent(events[1]));
    return nullptr;
}

void pthread_detach_prevents_joining_a_running_thread() {
    // Arrange
    HANDLE events[] = {CreateEventW(nullptr, TRUE, FALSE, nullptr),
                       CreateEventW(nullptr, TRUE, FALSE, nullptr)};
    require(events[0] && events[1]);
    pthread_t thread = 0;
    require(pthread_create(&thread, nullptr, wait_for_release, events) == 0);

    // Act
    const int detached = pthread_detach(thread);
    const int joined = pthread_join(thread, nullptr);
    require(SetEvent(events[0]));
    require(WaitForSingleObject(events[1], INFINITE) == WAIT_OBJECT_0);

    // Assert
    require(detached == 0 && joined == 22);
    require(CloseHandle(events[0]) && CloseHandle(events[1]));
}

struct KeyObservation {
    pthread_key_t key;
    int calls = 0;
};

void BIONIC_CALL observe_key_destruction(void* argument) {
    auto& observation = *static_cast<KeyObservation*>(argument);
    require(pthread_getspecific(observation.key) == nullptr);
    ++observation.calls;
    require(pthread_setspecific(observation.key, argument) == 0);
}

void* BIONIC_CALL exit_with_thread_local_value(void* argument) {
    auto& observation = *static_cast<KeyObservation*>(argument);
    require(pthread_setspecific(observation.key, argument) == 0);
    pthread_exit(argument);
}

void pthread_exit_runs_key_destructors_before_join() {
    // Arrange
    KeyObservation observation{};
    require(pthread_key_create(&observation.key, observe_key_destruction) == 0);
    pthread_t thread;
    void* result = nullptr;

    // Act
    require(pthread_create(&thread, nullptr, exit_with_thread_local_value, &observation) == 0);
    const int joined = pthread_join(thread, &result);

    // Assert
    require(joined == 0 && result == &observation);
    require(observation.calls == PTHREAD_DESTRUCTOR_ITERATIONS);
    require(pthread_getspecific(observation.key) == nullptr);
    require(pthread_key_delete(observation.key) == 0);
}

struct StaleDestructorObservation {
    pthread_key_t key{};
    HANDLE ready = nullptr;
    HANDLE resume = nullptr;
};

void* BIONIC_CALL exit_after_stale_destructor_is_unmapped(void* argument) {
    auto& observation = *static_cast<StaleDestructorObservation*>(argument);
    require(pthread_setspecific(observation.key, &observation) == 0);
    require(SetEvent(observation.ready));
    require(WaitForSingleObject(observation.resume, INFINITE) == WAIT_OBJECT_0);
    pthread_exit(nullptr);
}

void wuge_skips_unmapped_pthread_key_destructor() {
    auto* stale_callback = static_cast<unsigned char*>(VirtualAlloc(nullptr, 4096,
        MEM_RESERVE | MEM_COMMIT, PAGE_EXECUTE_READWRITE));
    require(stale_callback != nullptr);
    require(winand_register_guest_jit_code_range(stale_callback, 4096) == 0);

    StaleDestructorObservation observation{};
    observation.ready = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    observation.resume = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    require(observation.ready && observation.resume);
    require(pthread_key_create(&observation.key,
        reinterpret_cast<void (BIONIC_CALL *)(void*)>(stale_callback)) == 0);

    pthread_t thread{};
    require(pthread_create(&thread, nullptr,
        exit_after_stale_destructor_is_unmapped, &observation) == 0);
    require(WaitForSingleObject(observation.ready, INFINITE) == WAIT_OBJECT_0);

    winand_unregister_guest_jit_code_range(stale_callback, 4096);
    require(VirtualFree(stale_callback, 0, MEM_RELEASE));
    require(SetEvent(observation.resume));
    require(pthread_join(thread, nullptr) == 0);

    require(pthread_key_delete(observation.key) == 0);
    require(CloseHandle(observation.ready) && CloseHandle(observation.resume));
}

void recreated_pthread_key_does_not_reuse_the_old_value() {
    // Arrange
    pthread_key_t old_key;
    int data = 1;
    require(pthread_key_create(&old_key, nullptr) == 0);
    require(pthread_setspecific(old_key, &data) == 0);

    // Act
    const int deleted = pthread_key_delete(old_key);
    pthread_key_t new_key;
    const int created = pthread_key_create(&new_key, nullptr);

    // Assert
    require(deleted == 0 && created == 0 && new_key == old_key);
    require(pthread_getspecific(new_key) == nullptr);
    require(pthread_key_delete(new_key) == 0);
}

void rwlock_allows_concurrent_readers_and_excludes_writers() {
    // Arrange
    pthread_rwlock_t lock = PTHREAD_RWLOCK_INITIALIZER;
    require(pthread_rwlock_rdlock(&lock) == 0);
    int reader = -1;
    int writer = -1;

    // Act
    std::thread second([&] {
        reader = pthread_rwlock_tryrdlock(&lock);
        writer = pthread_rwlock_trywrlock(&lock);
        if (reader == 0) require(pthread_rwlock_unlock(&lock) == 0);
    });
    second.join();
    const int destroy_while_held = pthread_rwlock_destroy(&lock);
    const int unlock = pthread_rwlock_unlock(&lock);
    const int exclusive = pthread_rwlock_wrlock(&lock);
    const int read_while_exclusive = pthread_rwlock_tryrdlock(&lock);

    // Assert
    require(reader == 0 && writer == 16 && destroy_while_held == 16);
    require(unlock == 0 && exclusive == 0 && read_while_exclusive == 16);
    require(pthread_rwlock_unlock(&lock) == 0 && pthread_rwlock_destroy(&lock) == 0);
}

void rwlock_serializes_contending_writers() {
    // Arrange
    pthread_rwlockattr_t attr;
    require(pthread_rwlockattr_init(&attr) == 0);
    require(pthread_rwlockattr_setkind_np(&attr, PTHREAD_RWLOCK_PREFER_WRITER_NONRECURSIVE_NP) == 0);
    pthread_rwlock_t lock;
    require(pthread_rwlock_init(&lock, &attr) == 0);
    int counter = 0;
    auto increment = [&] {
        for (int i = 0; i < 5000; ++i) {
            require(pthread_rwlock_wrlock(&lock) == 0);
            ++counter;
            require(pthread_rwlock_unlock(&lock) == 0);
        }
    };

    // Act
    std::thread first(increment);
    std::thread second(increment);
    increment();
    first.join();
    second.join();

    // Assert
    require(counter == 15000);
    require(pthread_rwlock_destroy(&lock) == 0 && pthread_rwlockattr_destroy(&attr) == 0);
}

bionic_timespec deadline_soon() {
    bionic_timespec deadline{};
    require(clock_gettime(CLOCK_MONOTONIC, &deadline) == 0);
    deadline.tv_nsec += 20'000'000;
    deadline.tv_sec += deadline.tv_nsec / 1'000'000'000;
    deadline.tv_nsec %= 1'000'000'000;
    return deadline;
}

void timed_mutex_returns_timeout_while_another_thread_holds_it() {
    // Arrange
    pthread_mutex_t mutex = PTHREAD_MUTEX_INITIALIZER;
    require(pthread_mutex_lock(&mutex) == 0);
    int result = 0;

    // Act
    std::thread waiter([&] {
        const auto deadline = deadline_soon();
        result = pthread_mutex_clocklock(&mutex, CLOCK_MONOTONIC, &deadline);
    });
    waiter.join();

    // Assert
    require(result == 110);
    require(pthread_mutex_unlock(&mutex) == 0 && pthread_mutex_destroy(&mutex) == 0);
}

void timed_condition_reacquires_mutex_before_returning() {
    // Arrange
    pthread_condattr_t attr;
    require(pthread_condattr_init(&attr) == 0);
    require(pthread_condattr_setclock(&attr, CLOCK_MONOTONIC) == 0);
    pthread_cond_t cond;
    require(pthread_cond_init(&cond, &attr) == 0);
    pthread_mutex_t mutex = PTHREAD_ERRORCHECK_MUTEX_INITIALIZER_NP;
    require(pthread_mutex_lock(&mutex) == 0);

    // Act
    const auto deadline = deadline_soon();
    int result;
    do {
        result = pthread_cond_timedwait(&cond, &mutex, &deadline);
    } while (result == 0);
    const int unlocked = pthread_mutex_unlock(&mutex);

    // Assert
    require(result == 110 && unlocked == 0);
    require(pthread_cond_destroy(&cond) == 0 && pthread_condattr_destroy(&attr) == 0);
    require(pthread_mutex_destroy(&mutex) == 0);
}

void timed_rwlock_removes_expired_writer_from_queue() {
    // Arrange
    pthread_rwlockattr_t attr;
    require(pthread_rwlockattr_init(&attr) == 0);
    require(pthread_rwlockattr_setkind_np(&attr, PTHREAD_RWLOCK_PREFER_WRITER_NONRECURSIVE_NP) == 0);
    pthread_rwlock_t lock;
    require(pthread_rwlock_init(&lock, &attr) == 0);
    require(pthread_rwlock_rdlock(&lock) == 0);
    int result = 0;

    // Act
    std::thread writer([&] {
        const auto deadline = deadline_soon();
        result = pthread_rwlock_timedwrlock_monotonic_np(&lock, &deadline);
    });
    writer.join();
    const int reader = pthread_rwlock_tryrdlock(&lock);

    // Assert
    require(result == 110 && reader == 0);
    require(pthread_rwlock_unlock(&lock) == 0 && pthread_rwlock_unlock(&lock) == 0);
    require(pthread_rwlock_destroy(&lock) == 0 && pthread_rwlockattr_destroy(&attr) == 0);
}

void semaphore_posts_publish_data_to_waiters() {
    // Arrange
    sem_t semaphore;
    require(sem_init(&semaphore, 0, 0) == 0);
    int payload = 0;
    int observed = 0;
    std::thread consumer([&] {
        require(sem_wait(&semaphore) == 0);
        observed = payload;
    });

    // Act
    payload = 42;
    const int posted = sem_post(&semaphore);
    consumer.join();
    int remaining = -1;
    const int queried = sem_getvalue(&semaphore, &remaining);

    // Assert
    require(posted == 0 && queried == 0 && remaining == 0 && observed == 42);
    require(sem_destroy(&semaphore) == 0);
}

void semaphore_reports_timeouts_and_overflow() {
    // Arrange
    sem_t empty;
    sem_t full;
    require(sem_init(&empty, 0, 0) == 0);
    require(sem_init(&full, 0, SEM_VALUE_MAX) == 0);
    const auto deadline = deadline_soon();

    // Act
    const int unavailable = sem_trywait(&empty);
    const int unavailable_error = errno;
    const int expired = sem_timedwait_monotonic_np(&empty, &deadline);
    const int expired_error = errno;
    const int overflow = sem_post(&full);
    const int overflow_error = errno;

    // Assert
    require(unavailable == -1 && unavailable_error == 11);
    require(expired == -1 && expired_error == 110);
    require(overflow == -1 && overflow_error == 75);
    require(sem_destroy(&empty) == 0 && sem_destroy(&full) == 0);
}

void nanosleep_waits_through_requested_monotonic_interval() {
    // Arrange
    constexpr bionic_timespec duration{0, 5'000'000};
    bionic_timespec start{};
    bionic_timespec finish{};
    bionic_timespec resolution{};
    require(clock_gettime(CLOCK_MONOTONIC, &start) == 0);

    // Act
    const int waited = nanosleep(&duration, nullptr);
    const int read_end = clock_gettime(CLOCK_MONOTONIC, &finish);
    const int read_resolution = clock_getres(CLOCK_MONOTONIC, &resolution);
    const auto elapsed = (finish.tv_sec - start.tv_sec) * 1'000'000'000 +
                         finish.tv_nsec - start.tv_nsec;

    // Assert
    require(waited == 0 && read_end == 0 && elapsed >= duration.tv_nsec);
    require(read_resolution == 0 && resolution.tv_sec == 0 && resolution.tv_nsec > 0);
}

void clock_nanosleep_returns_status_without_changing_errno() {
    // Arrange
    const bionic_timespec past{0, 0};
    const bionic_timespec invalid{0, 1'000'000'000};
    errno = 77;

    // Act
    const int expired = clock_nanosleep(CLOCK_REALTIME, TIMER_ABSTIME, &past, nullptr);
    const int direct_error = clock_nanosleep(CLOCK_MONOTONIC, 0, &invalid, nullptr);
    const int retained_errno = errno;
    const int sleep_error = nanosleep(&invalid, nullptr);
    const int sleep_errno = errno;

    // Assert
    require(expired == 0 && direct_error == 22 && retained_errno == 77);
    require(sleep_error == -1 && sleep_errno == 22);
    require(usleep(0) == 0 && sleep(0) == 0);
}

void guest_system_queries_report_host_page_and_thread_identity() {
    // Arrange
    SYSTEM_INFO info{};
    GetSystemInfo(&info);

    // Act
    const auto page_size = sysconf(_SC_PAGESIZE);
    const auto process = getpid();
    const auto thread = gettid();
    const auto invalid = sysconf(-1);
    const auto error = errno;

    // Assert
    require(page_size == info.dwPageSize && page_size == getpagesize());
    require(process == static_cast<int>(GetCurrentProcessId()));
    require(thread == static_cast<int>(GetCurrentThreadId()));
    require(invalid == -1 && error == 22);
}

void guest_gettimeofday_reports_unix_seconds_and_microseconds() {
    // Arrange
    bionic_timeval value{};
    int timezone[] = {-1, -1};
    bionic_timespec before{}, after{};
    require(clock_gettime(CLOCK_REALTIME, &before) == 0);

    // Act
    const int status = gettimeofday(&value, timezone);
    require(clock_gettime(CLOCK_REALTIME, &after) == 0);

    // Assert
    require(status == 0 && value.tv_sec >= before.tv_sec && value.tv_sec <= after.tv_sec);
    require(value.tv_usec >= 0 && value.tv_usec < 1000000);
    require(timezone[0] == 0 && timezone[1] == 0);
}

struct ThreadInspection {
    std::atomic<bool> release{false};
    uintptr_t local_address = 0;
    int tid = 0;
};

void* BIONIC_CALL wait_for_inspection(void* argument) {
    auto& state = *static_cast<ThreadInspection*>(argument);
    int local = 0;
    state.local_address = reinterpret_cast<uintptr_t>(&local);
    state.tid = gettid();
    state.release.wait(false);
    return nullptr;
}

void guest_thread_attributes_report_windows_stack_and_identity() {
    // Arrange
    ThreadInspection state;
    pthread_t thread{};
    require(pthread_create(&thread, nullptr, wait_for_inspection, &state) == 0);
    pthread_attr_t attr{};
    void* base = nullptr;
    size_t size = 0;
    size_t guard = 0;
    char name[16]{};

    // Act
    const int queried = pthread_getattr_np(thread, &attr);
    const int stack = pthread_attr_getstack(&attr, &base, &size);
    const int protection = pthread_attr_getguardsize(&attr, &guard);
    const int set = pthread_setname_np(thread, "guest-worker");
    const int get = pthread_getname_np(thread, name, sizeof(name));
    const int tid = pthread_gettid_np(thread);
    state.release.store(true);
    state.release.notify_one();
    const int joined = pthread_join(thread, nullptr);

    // Assert
    const auto bottom = reinterpret_cast<uintptr_t>(base);
    require(queried == 0 && stack == 0 && protection == 0 && bottom && guard && size > guard);
    require(state.local_address >= bottom && state.local_address - bottom < size);
    require(set == 0 && get == 0 && std::string_view(name) == "guest-worker");
    require(tid > 0 && tid == state.tid && joined == 0 && pthread_gettid_np(thread) == -1);
}

void unavailable_linux_process_operations_report_enosys() {
    // Arrange
    char path[] = "/system/bin/app_process64";
    char* args[] = {path, nullptr};

    // Act and assert
    require(fork() == -1 && errno == 38);
    require(execv(path, args) == -1 && errno == 38);
    require(execve(path, args, nullptr) == -1 && errno == 38);
    require(unshare(0x00020000) == -1 && errno == 38);
    require(unshare(0) == 0);
}

void guest_cpu_clocks_report_live_thread_and_process_time() {
    // Arrange
    ThreadInspection state;
    pthread_t thread{};
    require(pthread_create(&thread, nullptr, wait_for_inspection, &state) == 0);
    int worker_clock = 0;
    bionic_timespec worker{}, process{}, self{}, resolution{};

    // Act
    const int lookup = pthread_getcpuclockid(thread, &worker_clock);
    const int worker_read = clock_gettime(worker_clock, &worker);
    const int process_read = clock_gettime(CLOCK_PROCESS_CPUTIME_ID, &process);
    const int self_read = clock_gettime(CLOCK_THREAD_CPUTIME_ID, &self);
    const int precision = clock_getres(worker_clock, &resolution);
    state.release.store(true);
    state.release.notify_one();
    const int joined = pthread_join(thread, nullptr);
    errno = 99;
    const int stale = pthread_getcpuclockid(thread, &worker_clock);
    const int saved_errno = errno;

    // Assert
    require(lookup == 0 && worker_clock < 0 && (worker_clock & 7) == 6);
    require((~static_cast<uint32_t>(worker_clock) >> 3) == static_cast<uint32_t>(state.tid));
    require(worker_read == 0 && process_read == 0 && self_read == 0);
    require(worker.tv_nsec >= 0 && worker.tv_nsec < 1000000000);
    require(process.tv_sec >= self.tv_sec && process.tv_sec >= worker.tv_sec);
    require(precision == 0 && resolution.tv_nsec > 0);
    require(joined == 0 && stale == 3 && saved_errno == 99);
}

struct SignalWait {
    bionic_sigset_t mask;
    int signal = 0;
    bionic_siginfo_t info{};
};

void* BIONIC_CALL wait_for_thread_signal(void* argument) {
    auto& wait = *static_cast<SignalWait*>(argument);
    wait.signal = sigwaitinfo64(&wait.mask, &wait.info);
    return nullptr;
}

void directed_signals_wake_a_guest_thread_waiting_with_sigwaitinfo() {
    // Arrange
    constexpr int signal = 10;
    SignalWait wait{};
    require(sigaddset(&wait.mask, signal) == 0);
    bionic_sigset_t old{};
    require(pthread_sigmask64(BIONIC_SIG_BLOCK, &wait.mask, &old) == 0);
    pthread_t thread{};
    require(pthread_create(&thread, nullptr, wait_for_thread_signal, &wait) == 0);
    require(pthread_sigmask64(BIONIC_SIG_SETMASK, &old, nullptr) == 0);

    // Act
    const int tid = pthread_gettid_np(thread);
    const int probe = tgkill(getpid(), tid, 0);
    const int sent = pthread_kill(thread, signal);
    require(sent == 0);
    const int joined = pthread_join(thread, nullptr);

    // Assert
    require(probe == 0 && joined == 0);
    require(wait.signal == signal && wait.info.si_signo == signal && wait.info.si_code == -6);
    require(pthread_kill(thread, 0) == 3);
}

struct AlternateSignalObservation {
    uintptr_t local_address;
    int flags;
    int disable_error;
};

AlternateSignalObservation alternate_signal{};

void BIONIC_CALL inspect_alternate_signal_stack(int) {
    char local = 0;
    bionic_stack_t stack{};
    alternate_signal.local_address = reinterpret_cast<uintptr_t>(&local);
    if (sigaltstack(nullptr, &stack) == 0) alternate_signal.flags = stack.ss_flags;
    const bionic_stack_t disabled{nullptr, BIONIC_SS_DISABLE, 0};
    if (sigaltstack(&disabled, nullptr) == -1) alternate_signal.disable_error = errno;
}

void guest_signal_handler_runs_on_its_registered_alternate_stack() {
    // Arrange
    constexpr int signal = 10;
    auto memory = std::make_unique<char[]>(65536);
    const bionic_stack_t stack{memory.get(), 0, 65536};
    bionic_stack_t original{};
    bionic_sigaction action{}, saved{};
    action.sa_handler = inspect_alternate_signal_stack;
    action.sa_flags = BIONIC_SA_ONSTACK;
    require(sigaltstack(&stack, &original) == 0);
    require(sigaction(signal, &action, &saved) == 0);

    // Act
    const int raised = bionic_raise(signal);
    bionic_stack_t afterward{};
    const int queried = sigaltstack(nullptr, &afterward);
    require(sigaction(signal, &saved, nullptr) == 0);
    require(sigaltstack(&original, nullptr) == 0);

    // Assert
    const auto start = reinterpret_cast<uintptr_t>(memory.get());
    require(raised == 0 && queried == 0 && afterward.ss_sp == memory.get() && afterward.ss_flags == 0);
    require(alternate_signal.local_address >= start && alternate_signal.local_address - start < stack.ss_size);
    require(alternate_signal.flags == BIONIC_SS_ONSTACK && alternate_signal.disable_error == 1);
}

int raised_signal = 0;
bionic_sigset_t handler_mask = 0;

void BIONIC_CALL record_software_signal(int signal) {
    raised_signal = signal;
    pthread_sigmask64(BIONIC_SIG_SETMASK, nullptr, &handler_mask);
}

void guest_signal_mask_defers_software_delivery_until_unblocked() {
    // Arrange
    constexpr int user_signal = 10;
    bionic_sigaction action{}, previous_action{};
    action.sa_handler = record_software_signal;
    require(sigaddset(&action.sa_mask, 12) == 0);
    require(sigaction(user_signal, &action, &previous_action) == 0);
    bionic_sigset64_t mask = 0, previous_mask = 0;
    require(sigaddset64(&mask, user_signal) == 0);

    // Act
    const int block = pthread_sigmask64(BIONIC_SIG_BLOCK, &mask, &previous_mask);
    const int sent = bionic_raise(user_signal);
    const bool deferred = raised_signal == 0;
    const int unblock = sigprocmask64(BIONIC_SIG_UNBLOCK, &mask, nullptr);
    require(pthread_sigmask64(BIONIC_SIG_SETMASK, &previous_mask, nullptr) == 0);
    require(sigaction(user_signal, &previous_action, nullptr) == 0);

    // Assert
    require(block == 0 && sent == 0 && deferred && unblock == 0);
    require(raised_signal == user_signal && sigismember(&handler_mask, user_signal) == 1);
    require(sigismember(&handler_mask, 12) == 1);
}

void guest_membarrier_requires_private_registration() {
    constexpr int membarrier_syscall = 324;
    constexpr int private_expedited = 1 << 3;
    constexpr int register_private_expedited = 1 << 4;
    constexpr int private_expedited_sync_core = 1 << 5;
    const auto module = GetModuleHandleW(L"libbionic-win.dll");
    using Syscall = int64_t (BIONIC_CALL *)(int64_t, ...);
    const auto call = reinterpret_cast<Syscall>(GetProcAddress(module, "syscall"));
    using Membarrier = int (BIONIC_CALL *)(int, int);
    const auto wrapper = reinterpret_cast<Membarrier>(GetProcAddress(module, "membarrier"));
    require(call && wrapper);
    require(call(membarrier_syscall, 0, 0, 0) == (private_expedited | register_private_expedited));
    require(wrapper(private_expedited, 0) == -1 && errno == 1);
    require(wrapper(register_private_expedited, 1) == -1 && errno == 22);
    require(wrapper(register_private_expedited, 0) == 0);
    require(call(membarrier_syscall, private_expedited, 0, 0) == 0);
    require(call(membarrier_syscall, private_expedited_sync_core, 0, 0) == -1 && errno == 22);
}

void guest_syscall_dispatch_wakes_futex_waiters_and_reports_errors() {
    // Arrange
    const auto module = GetModuleHandleW(L"libbionic-win.dll");
    using Syscall = int64_t (BIONIC_CALL *)(int64_t, ...);
    const auto call = reinterpret_cast<Syscall>(GetProcAddress(module, "syscall"));
    require(call != nullptr);
    alignas(4) uint32_t word = 0;
    const bionic_timespec timeout{2, 0};
    int64_t waited = -2;

    // Act
    const auto mismatch = call(202, &word, FUTEX_WAIT | FUTEX_PRIVATE_FLAG, 1, &timeout);
    const int mismatch_error = errno;
    std::thread worker([&] {
        waited = call(202, &word, FUTEX_WAIT | FUTEX_PRIVATE_FLAG, 0, &timeout);
    });
    int64_t woken = 0;
    for (unsigned attempt = 0; attempt < 1000 && !woken; ++attempt) {
        woken = call(202, &word, FUTEX_WAKE | FUTEX_PRIVATE_FLAG, 1);
        if (!woken) Sleep(1);
    }
    worker.join();
    const auto empty = call(202, &word, FUTEX_WAKE, 1);
    const auto unknown = call(0x7fffffff);
    const int unknown_error = errno;

    // Assert
    require(mismatch == -1 && mismatch_error == 11 && woken == 1 && waited == 0 && empty == 0);
    require(unknown == -1 && unknown_error == 38 && call(186) == gettid());
}

void guest_futex_requeues_waiters_to_the_target_word() {
    // Arrange
    const auto module = GetModuleHandleW(L"libbionic-win.dll");
    using Syscall = int64_t (BIONIC_CALL *)(int64_t, ...);
    const auto call = reinterpret_cast<Syscall>(GetProcAddress(module, "syscall"));
    require(call != nullptr);
    uint32_t source = 0;
    uint32_t target = 0;
    const bionic_timespec timeout{3, 0};
    int64_t waited = -2;

    // Act
    const auto mismatch = call(202, &source, FUTEX_CMP_REQUEUE, 0, 1, &target, 1);
    const int error = errno;
    std::thread worker([&] { waited = call(202, &source, FUTEX_WAIT, 0, &timeout); });
    int64_t moved = 0;
    for (unsigned attempt = 0; attempt < 1000 && !moved; ++attempt) {
        moved = call(202, &source, FUTEX_CMP_REQUEUE | FUTEX_PRIVATE_FLAG, 0, 1, &target, 0);
        if (!moved) Sleep(1);
    }
    const auto source_woken = call(202, &source, FUTEX_WAKE, 1);
    const auto target_woken = call(202, &target, FUTEX_WAKE, 1);
    worker.join();

    // Assert
    require(mismatch == -1 && error == 11);
    require(moved == 1 && source_woken == 0 && target_woken == 1 && waited == 0);
}

void guest_resource_queries_report_windows_cpu_time_and_identity() {
    // Arrange
    bionic_rusage process{}, thread{};
    utsname host{};
    sched_param policy{};

    // Act
    const int process_status = getrusage(RUSAGE_SELF, &process);
    const int thread_status = getrusage(RUSAGE_THREAD, &thread);
    const int identity_status = uname(&host);
    const int scheduler = sched_getscheduler(gettid());
    const int scheduler_status = sched_getparam(0, &policy);
    const int bad_scheduler = sched_getscheduler(-1);
    const int scheduler_error = errno;

    // Assert
    require(process_status == 0 && thread_status == 0 && process.ru_maxrss > 0);
    require(thread.ru_utime.tv_usec >= 0 && thread.ru_utime.tv_usec < 1000000);
    require(thread.ru_stime.tv_usec >= 0 && thread.ru_stime.tv_usec < 1000000);
    require(identity_status == 0 && std::string_view(host.sysname) == "Linux");
    require(std::string_view(host.machine) == "x86_64" && std::string_view(host.release) == "4.13.0-winand");
    require(std::string_view(host.version).starts_with("WinAnd on Windows build "));
    require(scheduler == 0 && scheduler_status == 0 && policy.sched_priority == 0);
    require(bad_scheduler == -1 && scheduler_error == 22);
}

void guest_calendar_formats_time_zone_from_android_tm() {
    // Arrange
    const int64_t seconds = 0;
    bionic_tm calendar{};
    require(bionic_gmtime_r(&seconds, &calendar) == &calendar);
    calendar.tm_gmtoff = -19800;
    calendar.tm_zone = "Test";
    char text[64]{};

    // Act
    const auto size = bionic_strftime(text, sizeof(text), "%Y-%m-%d %H:%M:%S %z %Z", &calendar);
    const auto* local = bionic_localtime(&seconds);

    // Assert
    constexpr std::string_view expected = "1970-01-01 00:00:00 -0530 Test";
    require(size == expected.size() && std::string_view(text) == expected);
    require(local && local->tm_zone);
}

void guest_signal_sets_cover_the_android_signal_number_range() {
    // Arrange
    bionic_sigset64_t mask = UINT64_MAX;
    static_assert(sizeof(mask) == 8);
    const int minimum = __libc_current_sigrtmin();
    const int maximum = __libc_current_sigrtmax();
    require(sigemptyset64(&mask) == 0);

    // Act
    const int first = sigaddset(&mask, 1);
    const int last = sigaddset64(&mask, maximum);
    const auto bits = mask;
    const int removed = sigdelset64(&mask, 1);
    const int member = sigismember(&mask, maximum);
    const int invalid = sigaddset64(&mask, maximum + 1);
    const int error = errno;
    const int filled = sigfillset(&mask);

    // Assert
    require(minimum == 42 && maximum == 64);
    require(first == 0 && last == 0 && bits == 0x8000000000000001ull);
    require(removed == 0 && member == 1 && invalid == -1 && error == 22);
    require(filled == 0 && mask == UINT64_MAX);
}

} // namespace

void run_string_tests();
extern "C" void run_bionic_full_tests();
extern "C" void run_bionic_zero_tests();
void run_vfs_path_tests();
void run_vfs_io_tests();
void run_fcntl_lock_tests();

void guest_pthread_reports_and_validates_scheduling_policy() {
    const auto thread = pthread_self();
    int policy = -1;
    sched_param param{};

    const int status = pthread_getschedparam(thread, &policy, &param);
    const int set_normal = pthread_setschedparam(thread, policy, &param);
    const int set_invalid = pthread_setschedprio(thread, 1);

    require(status == 0 && policy == 0 && param.sched_priority == 0);
    require(set_normal == 0 && set_invalid == 22 && sched_getcpu() >= 0);
}

void guest_resource_limits_report_descriptor_and_stack_bounds() {
    struct rlimit descriptors{};
    struct rlimit64 stack{};

    const int fd_status = getrlimit(RLIMIT_NOFILE, &descriptors);
    const int stack_status = getrlimit64(RLIMIT_STACK, &stack);

    require(fd_status == 0 && descriptors.rlim_cur == uint64_t{INT32_MAX} + 1);
    require(descriptors.rlim_max == descriptors.rlim_cur);
    require(stack_status == 0 && stack.rlim_cur >= PTHREAD_STACK_MIN && stack.rlim_max == stack.rlim_cur);
    require(getrlimit(-1, &descriptors) == -1 && errno == 22);
}

void guest_affinity_round_trips_on_single_group_hosts() {
    if (GetActiveProcessorGroupCount() != 1) return;
    uint64_t mask[2]{0, UINT64_MAX};
    const uint64_t empty = 0;

    const int queried = sched_getaffinity(0, sizeof(mask), &mask);
    const int invalid = sched_setaffinity(0, sizeof(empty), &empty);
    const int invalid_error = errno;

    require(queried == 0 && mask[0] != 0 && mask[1] == 0);
    require(invalid == -1 && invalid_error == 22);
    require(sched_setaffinity(0, sizeof(mask), &mask) == 0);
}

void guest_strptime_parses_calendar_and_numeric_zone() {
    bionic_tm value{};
    const char input[] = "2024-02-29 23:05:03 +0530 suffix";

    const char* remainder = bionic_strptime(input, "%F %T %z", &value);

    require(remainder && std::string_view(remainder) == " suffix");
    require(value.tm_year == 124 && value.tm_mon == 1 && value.tm_mday == 29);
    require(value.tm_hour == 23 && value.tm_min == 5 && value.tm_sec == 3);
    require(value.tm_wday == 4 && value.tm_yday == 59 && value.tm_gmtoff == 19800);
    require(bionic_strptime("13", "%m", &value) == nullptr);
}

void guest_calendar_round_trips_and_keeps_precise_differences() {
    const int64_t seconds = 1700000000;
    bionic_tm local{};
    require(bionic_localtime_r(&seconds, &local) == &local);

    const auto round_trip = bionic_mktime(&local);
    const double elapsed = bionic_difftime(INT64_MAX, INT64_MAX - 1);

    require(round_trip == seconds && elapsed == 1.0);
    require(bionic_difftime(INT64_MIN, INT64_MIN + 1) == -1.0);
}

void guest_sigqueue_preserves_realtime_payload_order() {
    const int signal = __libc_current_sigrtmin();
    bionic_sigset64_t mask = 0, previous = 0;
    require(sigaddset64(&mask, signal) == 0);
    require(pthread_sigmask64(BIONIC_SIG_BLOCK, &mask, &previous) == 0);
    bionic_sigval sent{};
    sent.sival_int = 41;
    require(sigqueue(getpid(), signal, sent) == 0);
    sent.sival_int = 42;
    require(sigqueue(getpid(), signal, sent) == 0);
    bionic_siginfo_t first{}, second{};

    const int first_signal = sigwaitinfo64(&mask, &first);
    const int second_signal = sigwaitinfo64(&mask, &second);
    require(pthread_sigmask64(BIONIC_SIG_SETMASK, &previous, nullptr) == 0);

    require(first_signal == signal && second_signal == signal);
    require(first.si_code == -1 && second.si_code == -1);
    require(first.reserved[0] == 41 && second.reserved[0] == 42);
}

void guest_signal_preserves_previous_disposition() {
    constexpr int signal = 10;
    const auto ignore = reinterpret_cast<bionic_signal_handler>(uintptr_t{1});
    const auto error = reinterpret_cast<bionic_signal_handler>(~uintptr_t{0});

    const auto previous = bionic_signal(signal, ignore);
    const int raised = bionic_raise(signal);
    const auto restored = bionic_signal(signal, previous);

    require(previous != error && raised == 0 && restored == ignore);
}

void guest_arch_prctl_updates_guest_owned_segment_bases() {
    const auto library = GetModuleHandleW(L"libbionic-win.dll");
    require(library != nullptr);
    using Syscall = int64_t (BIONIC_CALL *)(int64_t, ...);
    const auto syscall = reinterpret_cast<Syscall>(GetProcAddress(library, "syscall"));
    require(syscall != nullptr);
    const winand::GuestFsScope tls;
    require(tls.active());
    auto* state = winand_guest_thread_state_current();
    require(state != nullptr);
    constexpr int arch_prctl = 158;
    constexpr uintptr_t replacement_fs = 0x12345000;
    constexpr uintptr_t replacement_gs = 0x23456000;
    const auto original_fs = state->guest_fs_base;
    const auto original_gs = state->guest_gs_base;
    uintptr_t observed = 0;

    require(syscall(arch_prctl, 0x1003, &observed) == 0 && observed == original_fs);
    const auto fs_generation = state->guest_fs_generation;
    require(syscall(arch_prctl, 0x1002, replacement_fs) == 0);
    require(state->guest_fs_base == replacement_fs &&
            state->guest_fs_generation == fs_generation + 1);
    require(syscall(arch_prctl, 0x1003, &observed) == 0 && observed == replacement_fs);

    const auto gs_generation = state->guest_gs_generation;
    require(syscall(arch_prctl, 0x1001, replacement_gs) == 0);
    require(state->guest_gs_base == replacement_gs &&
            state->guest_gs_generation == gs_generation + 1);
    require(syscall(arch_prctl, 0x1004, &observed) == 0 && observed == replacement_gs);

    errno = 0;
    require(syscall(arch_prctl, 0x1003, uintptr_t{1}) == -1 && errno == 14);
    errno = 0;
    require(syscall(arch_prctl, 0x1004, uintptr_t{1}) == -1 && errno == 14);
    errno = 0;
    require(syscall(arch_prctl, 0x1002, uintptr_t{1} << 47) == -1 && errno == 22);
    errno = 0;
    require(syscall(arch_prctl, 0x1001, uintptr_t{1} << 47) == -1 && errno == 22);
    require(state->guest_fs_base == replacement_fs &&
            state->guest_gs_base == replacement_gs);
    require(syscall(arch_prctl, 0x1002, original_fs) == 0);
    require(syscall(arch_prctl, 0x1001, original_gs) == 0);
}

int64_t set_test_guest_gs(uintptr_t base) {
    const auto library = GetModuleHandleW(L"libbionic-win.dll");
    using Syscall = int64_t (BIONIC_CALL *)(int64_t, ...);
    const auto syscall = reinterpret_cast<Syscall>(GetProcAddress(library, "syscall"));
    require(syscall != nullptr);
    return syscall(158, 0x1001, base);
}

void* BIONIC_CALL translated_gs_child(void* argument) {
    if (winand_guest_gs_base() != 0) return nullptr;
    const auto base = reinterpret_cast<uintptr_t>(argument);
    if (set_test_guest_gs(base) != 0 || winand_guest_gs_base() != base)
        return nullptr;
    return argument;
}

void translated_gs_threads_start_with_an_independent_base() {
    // Arrange
    winand::GuestGsTranslationScope gs;
    uintptr_t parent{};
    uintptr_t child{};
    require(set_test_guest_gs(reinterpret_cast<uintptr_t>(&parent)) == 0);
    pthread_t thread{};
    void* result = nullptr;

    // Act
    const int created = pthread_create(&thread, nullptr, translated_gs_child, &child);
    require(created == 0);
    const int joined = pthread_join(thread, &result);

    // Assert
    require(joined == 0 && result == &child);
    require(winand_guest_gs_base() == reinterpret_cast<uintptr_t>(&parent));
}

void translated_guest_gs_keeps_windows_teb() {
    using Syscall = int64_t (BIONIC_CALL *)(int64_t, ...);
    const auto syscall = reinterpret_cast<Syscall>(
        GetProcAddress(GetModuleHandleW(L"libbionic-win.dll"), "syscall"));
    require(syscall != nullptr);

    const auto* teb = NtCurrentTeb();
    uintptr_t base = 1;
    uintptr_t expected_after_scope = 0;
    {
        const winand::GuestGsTranslationScope translated;
        require(syscall(158, 0x1004, &base) == 0 && base == 0);
        require(syscall(158, 0x1001, uintptr_t{0x12345000}) == 0);
        require(syscall(158, 0x1004, &base) == 0 && base == 0x12345000);
        auto* state = winand_guest_thread_state_current();
        require(state != nullptr && state->guest_gs_base == base);
        expected_after_scope = state->guest_gs_base;
        require(NtCurrentTeb() == teb);
    }
    require(syscall(158, 0x1004, &base) == 0 && base == expected_after_scope);
}

void translated_guest_gs_base_survives_scope_boundaries() {
    using Syscall = int64_t (BIONIC_CALL *)(int64_t, ...);
    const auto syscall = reinterpret_cast<Syscall>(
        GetProcAddress(GetModuleHandleW(L"libbionic-win.dll"), "syscall"));
    require(syscall != nullptr);

    uintptr_t base = 0x12345000;
    uintptr_t observed = 0;
    {
        const winand::GuestGsTranslationScope translated;
        require(syscall(158, 0x1001, base) == 0);
    }
    {
        const winand::GuestGsTranslationScope translated;
        require(syscall(158, 0x1004, &observed) == 0);
        require(observed == base);
        require(syscall(158, 0x1001, uintptr_t{0}) == 0);
    }
}

void* BIONIC_CALL wuge_anchor_child(void* argument) {
    auto* expected = reinterpret_cast<winand_guest_thread_state*>(argument);
    auto* state = winand_guest_thread_state_current();
    if (!state || state == expected) return nullptr;
    if (state->host_tid != GetCurrentThreadId()) return nullptr;
    // Anchor must agree through the API path as well.
    auto* peeked = winand_guest_thread_state_peek();
    return peeked == state ? argument : nullptr;
}

void wuge_teb_anchor_is_per_thread_and_tracks_guest_bases() {
    // Arrange: a guest FS scope on this thread creates the anchor state.
    const winand::GuestFsScope fs;
    require(fs.active());
    auto* state = winand_guest_thread_state_current();
    require(state != nullptr);
    require(winand_guest_thread_state_peek() == state);
    require(state->host_tid == GetCurrentThreadId());
    require(state->guest_fs_base != 0);
    // The anchor index is a valid TlsAlloc index; the fast-path flag is a
    // validated probe result (either value is acceptable -- correctness is
    // that both read paths agree, which peek()==current() above proves).
    require(winand_guest_thread_anchor_index() != TLS_OUT_OF_INDEXES);
    const auto bionic_self_teb_displacement = winand_guest_fs_slot_teb_displacement(0);
    if (bionic_self_teb_displacement != 0)
        require(__readgsqword(bionic_self_teb_displacement) == state->guest_fs_base);

    // GS generation bumps on every set; FS generation mirrors slot 0.
    using Syscall = int64_t (BIONIC_CALL *)(int64_t, ...);
    const auto syscall = reinterpret_cast<Syscall>(
        GetProcAddress(GetModuleHandleW(L"libbionic-win.dll"), "syscall"));
    require(syscall != nullptr);
    const winand::GuestGsTranslationScope gs;
    const uint64_t gs_before = winand_guest_thread_state_gs_generation();
    require(syscall(158, 0x1001, uintptr_t{0x12345000}) == 0);
    require(winand_guest_thread_state_gs_generation() == gs_before + 1);
    require(state->guest_gs_base == 0x12345000);
    require(winand_guest_gs_base() == 0x12345000);
    const auto teb_displacement = winand_guest_fs_slot_teb_displacement(88);
    if (teb_displacement != 0) {
        require(__readgsqword(teb_displacement) == 0x12345000);
    }

    // A new host thread gets its own state object with its own bases.
    pthread_t thread{};
    void* result = nullptr;
    require(pthread_create(&thread, nullptr, wuge_anchor_child, state) == 0);
    require(pthread_join(thread, &result) == 0);
    require(result == state);
    // Parent bases are untouched by the child.
    require(state->guest_gs_base == 0x12345000);
}

int wuge_any_size_jit_translator(void* executable_code, void* writable_alias,
                                 size_t shadow_capacity, size_t length,
                                 size_t* translated_length);

void wuge_exec_generation_tracks_executable_mappings() {
    constexpr size_t length = 8192;
    winand_guest_jit_set_translator(wuge_any_size_jit_translator);
    // Anonymous reservations may later gain execute permission through
    // mprotect; generation changes cover both the initial mapping and each
    // execute permission transition.
    void* code = mmap(nullptr, length, PROT_READ | PROT_WRITE | PROT_EXEC,
                      MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    require(code != MAP_FAILED && code != nullptr);
    const uint64_t gen1 = winand_guest_exec_generation(code);
    require(gen1 != 0);
    require(winand_guest_exec_range_generation(code, length) == gen1);
    require(winand_guest_exec_range_generation(code, length + length) == 0);

    // Dropping and regaining exec is a new generation.
    require(mprotect(code, length, PROT_READ | PROT_WRITE) == 0);
    require(mprotect(code, length, PROT_READ | PROT_EXEC) == 0);
    const uint64_t gen2 = winand_guest_exec_generation(code);
    require(gen2 != 0 && gen2 != gen1);

    // Anonymous mappings are executable-capable in this implementation
    // (mprotect may later grant PROT_EXEC, as ART's code cache relies on),
    // so they carry a generation from creation; exec transitions bump it.
    void* data = mmap(nullptr, length, PROT_READ | PROT_WRITE,
                      MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    require(data != MAP_FAILED);
    const uint64_t data_gen1 = winand_guest_exec_generation(data);
    require(data_gen1 != 0);
    require(mprotect(data, length, PROT_READ | PROT_EXEC) == 0);
    require(winand_guest_exec_generation(data) != data_gen1);
    require(munmap(data, length) == 0);
    require(winand_guest_exec_generation(data) == 0);
    require(winand_guest_exec_generation(nullptr) == 0);

    // A range extending past the executable mapping has no generation.
    require(winand_guest_exec_range_generation(code, length + length) == 0);

    // A range spanning two adjacent executable mappings has no single
    // generation (distinct generations), while each mapping alone does.
    void* adjacent = static_cast<unsigned char*>(code) + length;
    void* code2 = mmap(adjacent, length, PROT_READ | PROT_WRITE | PROT_EXEC,
                       MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, -1, 0);
    if (code2 == adjacent) {
        require(winand_guest_exec_range_generation(code2, length) != 0);
        require(winand_guest_exec_range_generation(code, length * 2) == 0);
        require(munmap(code2, length) == 0);
    }

    // msync(MS_INVALIDATE) on an executable mapping bumps the generation.
    {
        const uint64_t before = winand_guest_exec_generation(code);
        require(before != 0);
        require(msync(code, length, MS_INVALIDATE) == 0);
        const uint64_t after = winand_guest_exec_generation(code);
        require(after != 0 && after != before);
    }

    // Shrinking a mapping leaves its surviving bytes unchanged. Growing it
    // and partially unmapping it advance the surviving object's generation.
    {
        void* region = mremap(code, length, length / 2, 0);
        require(region == code);
        const uint64_t shrunk = winand_guest_exec_generation(code);
        require(shrunk != 0);
        region = mremap(code, length / 2, length, MREMAP_MAYMOVE);
        require(region != MAP_FAILED && region != nullptr);
        const uint64_t grown = winand_guest_exec_generation(region);
        require(grown != 0 && grown != shrunk);
        const uint64_t before_split = grown;
        require(munmap(static_cast<unsigned char*>(region) + length / 2, length / 2) == 0);
        const uint64_t survivor = winand_guest_exec_generation(region);
        require(survivor != 0 && survivor != before_split);
        require(munmap(region, length / 2) == 0);
        require(winand_guest_exec_generation(region) == 0);
    }
    winand_guest_jit_set_translator(nullptr);
    // `code` was consumed by the mremap sequence above.
}

void wuge_mremap_shrink_retires_removed_published_tail() {
    constexpr size_t page_size = 4096;
    constexpr size_t mapping_size = page_size * 2;
    auto* code = static_cast<unsigned char*>(mmap(nullptr, mapping_size,
        PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0));
    require(code != MAP_FAILED && code != nullptr);
    std::memset(code, 0x90, mapping_size);

    winand_guest_jit_set_translator(wuge_any_size_jit_translator);
    require(mprotect(code, page_size, PROT_READ | PROT_EXEC) == 0);
    require(mprotect(code + page_size, page_size, PROT_READ | PROT_EXEC) == 0);
    winand_guest_code_identity prefix_identity{};
    winand_guest_code_identity tail_identity{};
    require(winand_guest_jit_query(code, page_size, &prefix_identity) == 0);
    require(winand_guest_jit_query(code + page_size, page_size, &tail_identity) == 0);
    require(prefix_identity.object_id == tail_identity.object_id &&
        prefix_identity.backing_offset + page_size == tail_identity.backing_offset);
    winand_guest_code_lease prefix_lease{};
    winand_guest_code_lease tail_lease{};
    require(winand_guest_jit_acquire(code, 16, &prefix_identity, &prefix_lease) == 0);
    require(winand_guest_jit_acquire(code + page_size, 16, &tail_identity, &tail_lease) == 0);
    auto* const prefix_shadow = winand_guest_jit_lease_entry(&prefix_lease, code);
    auto* const tail_shadow = winand_guest_jit_lease_entry(&tail_lease, code + page_size);
    require(prefix_shadow != nullptr && tail_shadow != nullptr);
    winand_guest_jit_release(&tail_lease);
    winand_guest_jit_release(&prefix_lease);
    require(!prefix_lease.opaque && !tail_lease.opaque);

    require(mremap(code, mapping_size, page_size, 0) == code);
    require(winand_guest_shadow_location_for_pc(reinterpret_cast<uintptr_t>(prefix_shadow),
        nullptr, nullptr, nullptr, nullptr, nullptr));
    require(!winand_guest_shadow_location_for_pc(reinterpret_cast<uintptr_t>(tail_shadow),
        nullptr, nullptr, nullptr, nullptr, nullptr));
    require(winand_guest_jit_query(code, page_size, &prefix_identity) == 0);
    require(winand_guest_jit_query(code + page_size, 1, &tail_identity) == -1);

    // The removed tail's sealed-page record must be detached, while the
    // surviving prefix remains sealed until its own publication is retired.
    require(mprotect(code, page_size, PROT_READ | PROT_WRITE) == 0);
    require(!winand_guest_shadow_location_for_pc(reinterpret_cast<uintptr_t>(prefix_shadow),
        nullptr, nullptr, nullptr, nullptr, nullptr));
    require(munmap(code, page_size) == 0);
    winand_guest_jit_set_translator(nullptr);
}

void wuge_partial_munmap_retires_exact_shared_backing_range() {
    constexpr size_t page_size = 4096;
    constexpr size_t mapping_size = page_size * 2;
    const int fd = memfd_create("wuge-unmap-retirement", MFD_CLOEXEC);
    require(fd >= 0 && ftruncate(fd, static_cast<int64_t>(mapping_size)) == 0);
    auto* writable = static_cast<unsigned char*>(mmap(nullptr, mapping_size,
        PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0));
    auto* executable = static_cast<unsigned char*>(mmap(nullptr, mapping_size,
        PROT_READ | PROT_EXEC, MAP_SHARED, fd, 0));
    auto* executable_alias = static_cast<unsigned char*>(mmap(nullptr, mapping_size,
        PROT_READ | PROT_EXEC, MAP_SHARED, fd, 0));
    require(writable != MAP_FAILED && executable != MAP_FAILED &&
        executable_alias != MAP_FAILED);
    std::memset(writable, 0x90, mapping_size);

    winand_guest_jit_set_translator(wuge_any_size_jit_translator);
    require(winand_guest_jit_publish(executable, page_size) != 0);
    require(winand_guest_jit_publish(executable + page_size, page_size) != 0);
    winand_guest_code_identity identity{};
    winand_guest_code_identity tail_identity{};
    require(winand_guest_jit_query(executable_alias, page_size, &identity) == 0);
    require(winand_guest_jit_query(executable_alias + page_size, page_size, &tail_identity) == 0);
    winand_guest_code_lease first_lease{};
    winand_guest_code_lease second_lease{};
    require(winand_guest_jit_acquire(executable_alias, 16, &identity, &first_lease) == 0);
    require(winand_guest_jit_acquire(executable_alias + page_size, 16,
        &tail_identity, &second_lease) == 0);
    auto* const first_shadow = winand_guest_jit_lease_entry(&first_lease, executable_alias);
    auto* const second_shadow = winand_guest_jit_lease_entry(
        &second_lease, executable_alias + page_size);
    require(first_shadow != nullptr && second_shadow != nullptr);
    winand_guest_jit_release(&second_lease);
    winand_guest_jit_release(&first_lease);
    require(!first_lease.opaque && !second_lease.opaque);

    // A full unmap of one executable alias retires both backing intervals,
    // even though another executable alias still maps the same memfd.
    require(munmap(executable, mapping_size) == 0);
    require(winand_guest_jit_query(executable_alias, page_size, &identity) == -1);
    require(winand_guest_jit_query(executable_alias + page_size, page_size, &identity) == -1);
    require(!winand_guest_shadow_location_for_pc(reinterpret_cast<uintptr_t>(first_shadow),
        nullptr, nullptr, nullptr, nullptr, nullptr));
    require(!winand_guest_shadow_location_for_pc(reinterpret_cast<uintptr_t>(second_shadow),
        nullptr, nullptr, nullptr, nullptr, nullptr));
    MEMORY_BASIC_INFORMATION first_page{};
    MEMORY_BASIC_INFORMATION second_page{};
    require(VirtualQuery(writable, &first_page, sizeof(first_page)) != 0 &&
        first_page.Protect == PAGE_READWRITE);
    require(VirtualQuery(writable + page_size, &second_page, sizeof(second_page)) != 0 &&
        second_page.Protect == PAGE_READWRITE);

    require(munmap(executable_alias, mapping_size) == 0 &&
        munmap(writable, mapping_size) == 0 && close(fd) == 0);

    // Anonymous mappings support prefix and suffix unmaps. The surviving
    // published portion remains resolvable while the removed portion does not.
    auto* prefix_case = static_cast<unsigned char*>(mmap(nullptr, mapping_size,
        PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0));
    require(prefix_case != MAP_FAILED && prefix_case != nullptr);
    std::memset(prefix_case, 0x90, mapping_size);
    require(mprotect(prefix_case, page_size, PROT_READ | PROT_EXEC) == 0);
    require(mprotect(prefix_case + page_size, page_size, PROT_READ | PROT_EXEC) == 0);
    require(winand_guest_jit_query(prefix_case, page_size, &identity) == 0);
    winand_guest_code_identity prefix_tail_identity{};
    require(winand_guest_jit_query(prefix_case + page_size, page_size,
        &prefix_tail_identity) == 0);
    winand_guest_code_lease prefix_tail_lease{};
    require(winand_guest_jit_acquire(prefix_case + page_size, 16,
        &prefix_tail_identity, &prefix_tail_lease) == 0);
    auto* const prefix_tail_shadow = winand_guest_jit_lease_entry(
        &prefix_tail_lease, prefix_case + page_size);
    require(prefix_tail_shadow != nullptr);
    winand_guest_jit_release(&prefix_tail_lease);
    require(munmap(prefix_case, page_size) == 0);
    require(winand_guest_shadow_location_for_pc(
        reinterpret_cast<uintptr_t>(prefix_tail_shadow), nullptr, nullptr, nullptr, nullptr, nullptr));
    require(winand_guest_jit_query(prefix_case + page_size, page_size, &identity) == 0);
    require(munmap(prefix_case + page_size, page_size) == 0);

    auto* suffix_case = static_cast<unsigned char*>(mmap(nullptr, mapping_size,
        PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0));
    require(suffix_case != MAP_FAILED && suffix_case != nullptr);
    std::memset(suffix_case, 0x90, mapping_size);
    require(mprotect(suffix_case, page_size, PROT_READ | PROT_EXEC) == 0);
    require(mprotect(suffix_case + page_size, page_size, PROT_READ | PROT_EXEC) == 0);
    require(winand_guest_jit_query(suffix_case, page_size, &identity) == 0);
    winand_guest_code_identity suffix_tail_identity{};
    require(winand_guest_jit_query(suffix_case + page_size, page_size,
        &suffix_tail_identity) == 0);
    winand_guest_code_lease suffix_tail_lease{};
    require(winand_guest_jit_acquire(suffix_case + page_size, 16,
        &suffix_tail_identity, &suffix_tail_lease) == 0);
    auto* const suffix_tail_shadow = winand_guest_jit_lease_entry(
        &suffix_tail_lease, suffix_case + page_size);
    require(suffix_tail_shadow != nullptr);
    winand_guest_jit_release(&suffix_tail_lease);
    require(munmap(suffix_case + page_size, page_size) == 0);
    require(!winand_guest_shadow_location_for_pc(
        reinterpret_cast<uintptr_t>(suffix_tail_shadow), nullptr, nullptr, nullptr, nullptr, nullptr));
    require(winand_guest_jit_query(suffix_case, page_size, &identity) == 0);
    require(munmap(suffix_case, page_size) == 0);
    winand_guest_jit_set_translator(nullptr);
}

void wuge_fixed_mapping_transition_advances_generation() {
    constexpr size_t length = 4096;
    void* reservation = mmap(nullptr, length, PROT_NONE,
        MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    require(reservation != MAP_FAILED && reservation != nullptr);
    const auto before = winand_guest_exec_generation(reservation);
    require(before != 0);

    void* executable = mmap(reservation, length, PROT_READ | PROT_EXEC,
        MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, -1, 0);
    require(executable == reservation);
    const auto after = winand_guest_exec_generation(executable);
    require(after != 0 && after != before);

    MEMORY_BASIC_INFORMATION protection{};
    require(VirtualQuery(executable, &protection, sizeof(protection)) != 0 &&
        protection.Protect == PAGE_READONLY);

    winand_guest_code_identity identity{};
    require(winand_guest_jit_query(executable, length, &identity) == -1);
    winand_guest_jit_set_translator(wuge_any_size_jit_translator);
    require(mprotect(executable, length, PROT_READ | PROT_EXEC) == 0);
    require(winand_guest_jit_query(executable, length, &identity) == 0);
    const auto published_generation = identity.object_generation;
    require(VirtualQuery(executable, &protection, sizeof(protection)) != 0 &&
        protection.Protect == PAGE_READONLY);
    require(mprotect(executable, length, PROT_READ) == 0);
    require(winand_guest_jit_query(executable, length, &identity) == -1);
    require(mprotect(executable, length, PROT_READ | PROT_EXEC) == 0);
    require(winand_guest_jit_query(executable, length, &identity) == 0 &&
        identity.object_generation != published_generation);
    require(VirtualQuery(executable, &protection, sizeof(protection)) != 0 &&
        protection.Protect == PAGE_READONLY);
    winand_guest_jit_set_translator(nullptr);
    require(munmap(executable, length) == 0);
}

int jit_translation_hook_calls = 0;
int wuge_test_jit_translator(void* executable_code, void* writable_alias,
        size_t shadow_capacity, size_t length, size_t* translated_length) {
    if (!translated_length || shadow_capacity < length) return -1;
    *translated_length = length;
    require(executable_code != nullptr && writable_alias != nullptr && length != 0);
    auto* source = static_cast<const unsigned char*>(executable_code);
    auto* destination = static_cast<unsigned char*>(writable_alias);
    require(source[0] == destination[0]);
    if (source[0] == 0xcc) destination[0] = 0x90;
    ++jit_translation_hook_calls;
    constexpr size_t entry[] = {0};
    return winand_guest_jit_record_instruction_entries(entry, 1);
}

int wuge_mutating_failure_jit_translator(void*, void* writable_alias,
        size_t shadow_capacity, size_t length, size_t* translated_length) {
    if (!translated_length || shadow_capacity < length) return -1;
    *translated_length = length;
    require(writable_alias != nullptr && length == 8192);
    static_cast<unsigned char*>(writable_alias)[0] = 0x55;
    return -1;
}

int wuge_mprotect_jit_translator(void* executable_code, void* writable_alias,
        size_t shadow_capacity, size_t length, size_t* translated_length) {
    if (!translated_length || shadow_capacity < length) return -1;
    *translated_length = length;
    require(executable_code != nullptr && writable_alias != nullptr && length == 4096);
    auto* source = static_cast<const unsigned char*>(executable_code);
    auto* destination = static_cast<unsigned char*>(writable_alias);
    require(source[0] == destination[0]);
    if (source[0] == 0xcc) destination[0] = 0x90;
    ++jit_translation_hook_calls;
    constexpr size_t entry[] = {0};
    return winand_guest_jit_record_instruction_entries(entry, 1);
}

int wuge_instruction_prefix_jit_translator(void* executable_code, void* writable_alias,
        size_t shadow_capacity, size_t length, size_t* translated_length) {
    if (!translated_length || shadow_capacity < length) return -1;
    *translated_length = length;
    require(executable_code != nullptr && writable_alias != nullptr && length == 4096);
    auto* source = static_cast<const unsigned char*>(executable_code);
    auto* destination = static_cast<unsigned char*>(writable_alias);
    require(source[0] == 0xcc && destination[0] == 0xcc);
    destination[0] = 0x90;
    const auto entries = [] {
        std::array<size_t, 4096> offsets{};
        for (size_t index = 0; index < offsets.size(); ++index)
            offsets[index] = index;
        return offsets;
    }();
    return winand_guest_jit_record_instruction_entries(entries.data(), entries.size());
}

int wuge_execution_lease_syscall_translator(void* executable_code, void* writable_alias,
        size_t shadow_capacity, size_t length, size_t* translated_length) {
    if (!translated_length || shadow_capacity < length) return -1;
    *translated_length = length;
    constexpr size_t syscall_offset = 65;
    if (!executable_code || !writable_alias || length != 4096) return -1;
    const auto* source = static_cast<const unsigned char*>(executable_code);
    auto* destination = static_cast<unsigned char*>(writable_alias);
    if (source[0] != 0xcc || source[syscall_offset] != 0x0f ||
        source[syscall_offset + 1] != 0x05)
        return -1;
    std::memcpy(destination, source, length);
    destination[0] = 0x90;
    destination[syscall_offset + 1] = 0x0b;
    const winand_guest_pc_map_entry pc_map[] = {{0, length, 0, length, 1, 0}};
    constexpr size_t entries[] = {0, 16, syscall_offset};
    if (winand_guest_jit_record_shadow_pc_map(pc_map, 1) != 0 ||
        winand_guest_jit_record_instruction_entries(entries, 3) != 0) return -1;
    return winand_guest_jit_record_syscall_site(syscall_offset);
}

int wuge_any_size_jit_translator(void* executable_code, void* writable_alias,
        size_t shadow_capacity, size_t length, size_t* translated_length) {
    if (!translated_length || shadow_capacity < length) return -1;
    *translated_length = length;
    require(executable_code != nullptr && writable_alias != nullptr && length != 0);
    require(std::memcmp(executable_code, writable_alias, length) == 0);
    constexpr size_t entry[] = {0};
    return winand_guest_jit_record_instruction_entries(entry, 1);
}

int wuge_write_fault_syscall_translator(void* executable_code, void* writable_alias,
        size_t shadow_capacity, size_t length, size_t* translated_length) {
    if (!translated_length || shadow_capacity < length) return -1;
    *translated_length = length;
    constexpr size_t syscall_offset = 18;
    if (!executable_code || !writable_alias || length != 21) return -1;
    const auto* source = static_cast<const unsigned char*>(executable_code);
    auto* destination = static_cast<unsigned char*>(writable_alias);
    if (source[syscall_offset] != 0x0f || source[syscall_offset + 1] != 0x05)
        return -1;
    std::memcpy(destination, source, length);
    destination[syscall_offset + 1] = 0x0b;
    const winand_guest_pc_map_entry pc_map[] = {{0, length, 0, length, 1, 0}};
    constexpr size_t entries[] = {0, syscall_offset};
    if (winand_guest_jit_record_shadow_pc_map(pc_map, 1) != 0 ||
        winand_guest_jit_record_instruction_entries(entries, 2) != 0) return -1;
    return winand_guest_jit_record_syscall_site(syscall_offset);
}

int wuge_mprotect_mutating_failure_jit_translator(void*, void* writable_alias,
        size_t shadow_capacity, size_t length, size_t* translated_length) {
    if (!translated_length || shadow_capacity < length) return -1;
    *translated_length = length;
    require(writable_alias != nullptr && length == 4096);
    static_cast<unsigned char*>(writable_alias)[0] = 0x55;
    return -1;
}

uintptr_t shadow_signal_guest_pc = 0;
int shadow_signal_value = 0;
bool shadow_signal_pc_observed = false;
uintptr_t shadow_breakpoint_guest_pc = 0;
bool shadow_breakpoint_observed = false;

void BIONIC_CALL handle_translated_shadow_fault(int signal, bionic_siginfo_t*, void* raw_context) {
    auto* context = static_cast<bionic_ucontext_t*>(raw_context);
    shadow_signal_pc_observed = signal == BIONIC_SIGSEGV && context &&
        static_cast<uintptr_t>(context->uc_mcontext.gregs[REG_RIP]) ==
            shadow_signal_guest_pc;
    if (context)
        context->uc_mcontext.gregs[REG_RAX] =
            static_cast<int64_t>(reinterpret_cast<uintptr_t>(&shadow_signal_value));
}

void BIONIC_CALL handle_translated_shadow_breakpoint(
        int signal, bionic_siginfo_t* info, void* raw_context) {
    auto* context = static_cast<bionic_ucontext_t*>(raw_context);
    shadow_breakpoint_observed = signal == BIONIC_SIGTRAP && info && context &&
        info->si_code == BIONIC_TRAP_BRKPT &&
        reinterpret_cast<uintptr_t>(info->si_addr) == shadow_breakpoint_guest_pc &&
        static_cast<uintptr_t>(context->uc_mcontext.gregs[REG_RIP]) ==
            shadow_breakpoint_guest_pc &&
        context->uc_mcontext.gregs[REG_TRAPNO] == 3;
}

void wuge_shadow_int3_delivers_sigtrap_and_resumes_after_instruction() {
    constexpr size_t length = 4096;
    auto* code = static_cast<unsigned char*>(mmap(nullptr, length,
        PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0));
    require(code != MAP_FAILED && code != nullptr);
    const unsigned char instructions[]{0xb8, 42, 0, 0, 0, 0xcc, 0xc3};
    std::memcpy(code, instructions, sizeof(instructions));
    shadow_breakpoint_guest_pc = reinterpret_cast<uintptr_t>(code) + 5;
    shadow_breakpoint_observed = false;

    bionic_sigaction action{}, previous{};
    action.sa_flags = BIONIC_SA_SIGINFO;
    action.sa_sigaction = handle_translated_shadow_breakpoint;
    require(sigaction(BIONIC_SIGTRAP, &action, &previous) == 0);
    winand_guest_jit_set_translator(wuge_any_size_jit_translator);
    require(mprotect(code, length, PROT_READ | PROT_EXEC) == 0);
    winand_guest_code_identity identity{};
    require(winand_guest_jit_query(code, length, &identity) == 0);
    winand_guest_code_lease lease{};
    require(winand_guest_jit_acquire(code, length, &identity, &lease) == 0);
    auto* entry = winand_guest_jit_lease_entry(&lease, code);
    require(entry != nullptr);
    const int result = reinterpret_cast<int (BIONIC_CALL *)()>(entry)();
    require(result == 42 && shadow_breakpoint_observed);
    winand_guest_jit_release(&lease);
    require(sigaction(BIONIC_SIGTRAP, &previous, nullptr) == 0);
    require(winand_guest_jit_invalidate(code, length) != 0);
    winand_guest_jit_set_translator(nullptr);
    require(munmap(code, length) == 0);
}

volatile int guest_signal_dispatch_value = 0;

void wuge_guest_signal_callback_uses_generation_dispatch() {
    constexpr size_t length = 4096;
    constexpr uint32_t expected = 0x6a31b72d;
    auto* code = static_cast<unsigned char*>(mmap(nullptr, length,
        PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0));
    require(code != MAP_FAILED && code != nullptr);

    // movabs rax, &guest_signal_dispatch_value
    // mov dword ptr [rax], expected
    // ret
    unsigned char instructions[17]{0x48, 0xb8};
    const auto destination = reinterpret_cast<uint64_t>(&guest_signal_dispatch_value);
    std::memcpy(instructions + 2, &destination, sizeof(destination));
    instructions[10] = 0xc7;
    instructions[11] = 0x00;
    std::memcpy(instructions + 12, &expected, sizeof(expected));
    instructions[16] = 0xc3;
    std::memcpy(code, instructions, sizeof(instructions));

    require(winand_register_guest_jit_code_range(code, length) == 0);
    winand_guest_jit_set_translator(wuge_any_size_jit_translator);
    require(mprotect(code, length, PROT_READ | PROT_EXEC) == 0);

    guest_signal_dispatch_value = 0;
    bionic_sigaction action{}, previous{};
    action.sa_flags = BIONIC_SA_SIGINFO;
    action.sa_sigaction = reinterpret_cast<decltype(action.sa_sigaction)>(code);
    require(sigaction(10, &action, &previous) == 0);
    require(bionic_raise(10) == 0);
    require(guest_signal_dispatch_value == static_cast<int>(expected));

    require(sigaction(10, &previous, nullptr) == 0);
    require(winand_guest_jit_invalidate(code, length) != 0);

    // The address remains guest-owned but its publication has been withdrawn.
    // Signal delivery must fail rather than fall back to the source address.
    guest_signal_dispatch_value = 0x1234;
    bionic_sigaction unpublished_action{}, saved_action{};
    unpublished_action.sa_flags = BIONIC_SA_SIGINFO;
    unpublished_action.sa_sigaction = reinterpret_cast<decltype(unpublished_action.sa_sigaction)>(code);
    require(sigaction(10, &unpublished_action, &saved_action) == 0);
    errno = 0;
    require(bionic_raise(10) == -1 && errno == 14);
    require(guest_signal_dispatch_value == 0x1234);
    require(sigaction(10, &saved_action, nullptr) == 0);

    winand_unregister_guest_jit_code_range(code, length);
    winand_guest_jit_set_translator(nullptr);
    require(munmap(code, length) == 0);
}

uint32_t guest_generic_callback_value = 0;

void BIONIC_CALL native_generic_callback(void* argument) {
    *static_cast<uint32_t*>(argument) = 0x13579bdf;
}

void wuge_typed_callback_adapter_dispatches_and_fails_closed() {
    constexpr size_t length = 4096;
    constexpr uint32_t expected = 0x6a31b72d;
    auto* code = static_cast<unsigned char*>(mmap(nullptr, length,
        PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0));
    require(code != MAP_FAILED && code != nullptr);

    // SysV x64 void callback(void*): mov dword ptr [rdi], expected; ret
    const unsigned char instructions[]{
        0xc7, 0x07,
        static_cast<unsigned char>(expected),
        static_cast<unsigned char>(expected >> 8),
        static_cast<unsigned char>(expected >> 16),
        static_cast<unsigned char>(expected >> 24),
        0xc3
    };
    std::memcpy(code, instructions, sizeof(instructions));
    using Callback = void (BIONIC_CALL *)(void*);

    // Host-owned callbacks preserve the direct native path.
    uint32_t native_value = 0;
    require(winand_invoke_guest_callback(
        static_cast<Callback>(native_generic_callback), &native_value));
    require(native_value == 0x13579bdf);

    require(winand_register_guest_jit_code_range(code, length) == 0);
    winand_guest_jit_set_translator(wuge_any_size_jit_translator);
    require(mprotect(code, length, PROT_READ | PROT_EXEC) == 0);
    guest_generic_callback_value = 0;
    require(winand_invoke_guest_callback(
        reinterpret_cast<Callback>(code), &guest_generic_callback_value));
    require(guest_generic_callback_value == expected);
    require(winand_guest_jit_call_depth() == 0);

    // Retirement must make the same callback fail closed, never execute the
    // original guest source bytes as if they were a native function.
    guest_generic_callback_value = 0x12345678;
    require(winand_guest_jit_invalidate(code, length) != 0);
    require(!winand_invoke_guest_callback(
        reinterpret_cast<Callback>(code), &guest_generic_callback_value));
    require(guest_generic_callback_value == 0x12345678);

    // A guest callback that raises SEH must release only its nested lease.
    // The already-active caller generation must remain executable.
    auto* outer = static_cast<unsigned char*>(mmap(nullptr, length,
        PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0));
    auto* faulting = static_cast<unsigned char*>(mmap(nullptr, length,
        PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0));
    require(outer != MAP_FAILED && outer != nullptr &&
        faulting != MAP_FAILED && faulting != nullptr);
    const unsigned char outer_code[]{0xb8, 42, 0, 0, 0, 0xc3};
    constexpr uint32_t faulting_marker = 0x55aa33cc;
    const unsigned char faulting_code[]{
        0xc7, 0x07,
        static_cast<unsigned char>(faulting_marker),
        static_cast<unsigned char>(faulting_marker >> 8),
        static_cast<unsigned char>(faulting_marker >> 16),
        static_cast<unsigned char>(faulting_marker >> 24),
        0x31, 0xc0, 0x8b, 0x00, 0xc3};
    std::memcpy(outer, outer_code, sizeof(outer_code));
    std::memcpy(faulting, faulting_code, sizeof(faulting_code));
    require(winand_register_guest_jit_code_range(outer, sizeof(outer_code)) == 0);
    require(winand_register_guest_jit_code_range(faulting, sizeof(faulting_code)) == 0);
    require(mprotect(outer, length, PROT_READ | PROT_EXEC) == 0);
    require(mprotect(faulting, length, PROT_READ | PROT_EXEC) == 0);
    auto* const outer_entry = winand_guest_jit_call_begin(outer);
    require(outer_entry != nullptr && winand_guest_jit_call_depth() == 1);
    guest_generic_callback_value = 0;
    require(!winand_invoke_guest_callback(
        reinterpret_cast<Callback>(faulting), &guest_generic_callback_value));
    require(guest_generic_callback_value == faulting_marker);
    require(winand_guest_jit_call_depth() == 1);
    require(reinterpret_cast<int (BIONIC_CALL *)()>(outer_entry)() == 42);
    winand_guest_jit_call_end();
    require(winand_guest_jit_call_depth() == 0);
    require(winand_guest_jit_invalidate(outer, sizeof(outer_code)) != 0);
    require(winand_guest_jit_invalidate(faulting, sizeof(faulting_code)) != 0);
    winand_unregister_guest_jit_code_range(outer, sizeof(outer_code));
    winand_unregister_guest_jit_code_range(faulting, sizeof(faulting_code));
    require(munmap(outer, length) == 0 && munmap(faulting, length) == 0);

    winand_unregister_guest_jit_code_range(code, length);
    winand_guest_jit_set_translator(nullptr);
    require(munmap(code, length) == 0);
}

void wuge_libc_comparators_use_generation_dispatch() {
    constexpr size_t page_size = 4096;
    auto* comparator = static_cast<unsigned char*>(mmap(nullptr, page_size,
        PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0));
    auto* destructor = static_cast<unsigned char*>(mmap(nullptr, page_size,
        PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0));
    auto* initializer = static_cast<unsigned char*>(mmap(nullptr, page_size,
        PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0));
    auto* visitor = static_cast<unsigned char*>(mmap(nullptr, page_size,
        PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0));
    require(comparator != MAP_FAILED && comparator != nullptr &&
        destructor != MAP_FAILED && destructor != nullptr &&
        initializer != MAP_FAILED && initializer != nullptr &&
        visitor != MAP_FAILED && visitor != nullptr);

    // SysV int compare(const int* left, const int* right):
    // return *left - *right. The test values stay within signed range.
    constexpr unsigned char compare_code[]{0x8b, 0x07, 0x2b, 0x06, 0xc3};
    // SysV void destroy(int* key): *key = 0; ret.
    constexpr unsigned char destroy_code[]{0xc7, 0x07, 0, 0, 0, 0, 0xc3};
    // void visitor(...): lock increment a host-owned counter via an absolute address.
    static uint32_t visitor_count = 0;
    unsigned char visitor_code[14]{0x48, 0xb8};
    const auto visitor_address = reinterpret_cast<uintptr_t>(&visitor_count);
    std::memcpy(visitor_code + 2, &visitor_address, sizeof(visitor_address));
    visitor_code[10] = 0xf0;
    visitor_code[11] = 0xff;
    visitor_code[12] = 0x00;
    visitor_code[13] = 0xc3;
    static uint32_t once_value = 0;
    unsigned char init_code[17]{0x48, 0xb8};
    const auto once_address = reinterpret_cast<uintptr_t>(&once_value);
    std::memcpy(init_code + 2, &once_address, sizeof(once_address));
    init_code[10] = 0xc7;
    init_code[11] = 0x00;
    init_code[12] = 1;
    init_code[16] = 0xc3;
    std::memcpy(comparator, compare_code, sizeof(compare_code));
    std::memcpy(destructor, destroy_code, sizeof(destroy_code));
    std::memcpy(initializer, init_code, sizeof(init_code));
    std::memcpy(visitor, visitor_code, sizeof(visitor_code));
    require(winand_register_guest_jit_code_range(comparator, sizeof(compare_code)) == 0);
    require(winand_register_guest_jit_code_range(destructor, sizeof(destroy_code)) == 0);
    require(winand_register_guest_jit_code_range(initializer, sizeof(init_code)) == 0);
    require(winand_register_guest_jit_code_range(visitor, sizeof(visitor_code)) == 0);
    winand_guest_jit_set_translator(wuge_any_size_jit_translator);
    require(mprotect(comparator, page_size, PROT_READ | PROT_EXEC) == 0);
    require(mprotect(destructor, page_size, PROT_READ | PROT_EXEC) == 0);
    require(mprotect(initializer, page_size, PROT_READ | PROT_EXEC) == 0);
    require(mprotect(visitor, page_size, PROT_READ | PROT_EXEC) == 0);

    pthread_once_t once = PTHREAD_ONCE_INIT;
    require(pthread_once(&once, reinterpret_cast<void (BIONIC_CALL *)(void)>(initializer)) == 0);
    require(once_value == 1);
    require(pthread_once(&once, reinterpret_cast<void (BIONIC_CALL *)(void)>(initializer)) == 0);
    require(once_value == 1);

    using Compare = int (BIONIC_CALL *)(const void*, const void*);
    const auto compare = reinterpret_cast<Compare>(comparator);
    int values[]{7, -3, 5, 0, 2};
    bionic_qsort(values, std::size(values), sizeof(int), compare);
    require(values[0] == -3 && values[1] == 0 && values[2] == 2 &&
        values[3] == 5 && values[4] == 7);

    const auto bionic_module = GetModuleHandleW(L"libbionic-win.dll");
    require(bionic_module != nullptr);
    using BinarySearch = void* (BIONIC_CALL *)(const void*, const void*, size_t,
        size_t, Compare);
    const auto binary_search = reinterpret_cast<BinarySearch>(
        GetProcAddress(bionic_module, "bsearch"));
    require(binary_search != nullptr);
    const int key = 5;
    const int absent = 6;
    require(binary_search(&key, values, std::size(values), sizeof(int), compare) ==
        &values[3]);
    require(binary_search(&absent, values, std::size(values), sizeof(int), compare) ==
        nullptr);

    using LinearSearch = void* (BIONIC_CALL *)(const void*, void*, size_t*,
        size_t, Compare);
    using LinearFind = void* (BIONIC_CALL *)(const void*, const void*, size_t*,
        size_t, Compare);
    const auto linear_search = reinterpret_cast<LinearSearch>(
        GetProcAddress(bionic_module, "lsearch"));
    const auto linear_find = reinterpret_cast<LinearFind>(
        GetProcAddress(bionic_module, "lfind"));
    require(linear_search != nullptr && linear_find != nullptr);
    int linear_values[4]{1, 4, 7};
    size_t linear_count = 3;
    const int linear_key = 4;
    const int appended_key = 9;
    require(linear_find(&linear_key, linear_values, &linear_count,
        sizeof(int), compare) == &linear_values[1]);
    require(linear_search(&appended_key, linear_values, &linear_count,
        sizeof(int), compare) == &linear_values[3]);
    require(linear_count == 4 && linear_values[3] == 9);

    using QsortR = void (BIONIC_CALL *)(void*, size_t, size_t,
        int (BIONIC_CALL *)(const void*, const void*, void*), void*);
    const auto qsort_r = reinterpret_cast<QsortR>(
        GetProcAddress(bionic_module, "qsort_r"));
    require(qsort_r != nullptr);
    int reverse_values[]{3, -1, 4, 0};
    qsort_r(reverse_values, std::size(reverse_values), sizeof(int),
        reinterpret_cast<int (BIONIC_CALL *)(const void*, const void*, void*)>(comparator),
        nullptr);
    require(reverse_values[0] == -1 && reverse_values[1] == 0 &&
        reverse_values[2] == 3 && reverse_values[3] == 4);

    int tree_keys[]{8, 2, 11, 5};
    void* root = nullptr;
    for (auto& item : tree_keys) require(tsearch(&item, &root, compare));
    require(tfind(&tree_keys[2], &root, compare) != nullptr);
    require(tdelete(&tree_keys[1], &root, compare) != nullptr);
    using Visitor = void (BIONIC_CALL *)(const void*, void*);
    const auto twalk = reinterpret_cast<void (BIONIC_CALL *)(const void*, Visitor)>(
        GetProcAddress(bionic_module, "twalk"));
    const auto run_on_all_threads = reinterpret_cast<int (BIONIC_CALL *)(
        void*, void (BIONIC_CALL *)(void*, void*), void*)>(
        GetProcAddress(bionic_module, "android_run_on_all_threads"));
    require(twalk != nullptr && run_on_all_threads != nullptr);
    visitor_count = 0;
    twalk(root, reinterpret_cast<Visitor>(visitor));
    require(visitor_count == 3);
    require(run_on_all_threads(nullptr,
        reinterpret_cast<void (BIONIC_CALL *)(void*, void*)>(visitor), nullptr) == 0);
    require(visitor_count == 4);
    using Destructor = void (BIONIC_CALL *)(void*);
    tdestroy(root, reinterpret_cast<Destructor>(destructor));
    for (const auto item : tree_keys) {
        if (item != 2) require(item == 0);
    }

    // Once the generation is retired, comparator dispatch must fail closed;
    // it must never fall back to executing the original guest source address.
    require(winand_guest_jit_invalidate(comparator, sizeof(compare_code)) != 0);
    require(binary_search(&key, values, std::size(values), sizeof(int), compare) == nullptr);
    require(errno == 14);
    require(winand_guest_jit_invalidate(destructor, sizeof(destroy_code)) != 0);
    require(winand_guest_jit_invalidate(initializer, sizeof(init_code)) != 0);
    require(winand_guest_jit_invalidate(visitor, sizeof(visitor_code)) != 0);
    winand_unregister_guest_jit_code_range(comparator, sizeof(compare_code));
    winand_unregister_guest_jit_code_range(destructor, sizeof(destroy_code));
    winand_unregister_guest_jit_code_range(initializer, sizeof(init_code));
    winand_unregister_guest_jit_code_range(visitor, sizeof(visitor_code));
    winand_guest_jit_set_translator(nullptr);
    require(munmap(comparator, page_size) == 0);
    require(munmap(destructor, page_size) == 0);
    require(munmap(initializer, page_size) == 0);
    require(munmap(visitor, page_size) == 0);
}

void wuge_pthread_guest_start_uses_generation_dispatch() {
    constexpr size_t length = 4096;
    constexpr uintptr_t expected = 0x123456789abcdef0ull;
    auto* code = static_cast<unsigned char*>(mmap(nullptr, length,
        PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0));
    require(code != MAP_FAILED && code != nullptr);

    // movabs rax, expected; ret
    unsigned char instructions[11]{0x48, 0xb8};
    std::memcpy(instructions + 2, &expected, sizeof(expected));
    instructions[10] = 0xc3;
    std::memcpy(code, instructions, sizeof(instructions));

    require(winand_register_guest_jit_code_range(code, length) == 0);
    winand_guest_jit_set_translator(wuge_any_size_jit_translator);
    require(mprotect(code, length, PROT_READ | PROT_EXEC) == 0);

    pthread_t thread{};
    void* result = nullptr;
    using Start = void* (BIONIC_CALL *)(void*);
    require(pthread_create(&thread, nullptr, reinterpret_cast<Start>(code), nullptr) == 0);
    require(pthread_join(thread, &result) == 0);
    require(reinterpret_cast<uintptr_t>(result) == expected);

    require(winand_guest_jit_invalidate(code, length) != 0);
    winand_unregister_guest_jit_code_range(code, length);
    winand_guest_jit_set_translator(nullptr);
    require(munmap(code, length) == 0);
}

uintptr_t signal_redirect_guest_target = 0;
bool signal_redirect_handler_called = false;

void BIONIC_CALL redirect_guest_segv_to_other_generation(
        int, bionic_siginfo_t*, void* context) {
    auto* const guest = static_cast<bionic_ucontext_t*>(context);
    guest->uc_mcontext.gregs[REG_RIP] =
        static_cast<int64_t>(signal_redirect_guest_target);
    signal_redirect_handler_called = true;
}

void wuge_signal_redirect_transfers_to_target_generation() {
    constexpr size_t page_size = 4096;
    auto* source = static_cast<unsigned char*>(mmap(nullptr, page_size,
        PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0));
    auto* target = static_cast<unsigned char*>(mmap(nullptr, page_size,
        PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0));
    require(source != MAP_FAILED && source != nullptr &&
        target != MAP_FAILED && target != nullptr);

    // Source faults on a guest null read. The signal handler redirects its
    // guest RIP to a separately published target generation.
    const unsigned char source_code[]{0x31, 0xc0, 0x8b, 0x00, 0xc3};
    const unsigned char target_code[]{0xb8, 0x2a, 0x00, 0x00, 0x00, 0xc3};
    std::memcpy(source, source_code, sizeof(source_code));
    std::memcpy(target, target_code, sizeof(target_code));
    require(winand_register_guest_jit_code_range(source, sizeof(source_code)) == 0);
    require(winand_register_guest_jit_code_range(target, sizeof(target_code)) == 0);
    winand_guest_jit_set_translator(wuge_any_size_jit_translator);
    require(mprotect(source, page_size, PROT_READ | PROT_EXEC) == 0);
    require(mprotect(target, page_size, PROT_READ | PROT_EXEC) == 0);

    signal_redirect_guest_target = reinterpret_cast<uintptr_t>(target);
    signal_redirect_handler_called = false;
    bionic_sigaction action{}, previous{};
    action.sa_flags = BIONIC_SA_SIGINFO;
    action.sa_sigaction = redirect_guest_segv_to_other_generation;
    require(sigaction(BIONIC_SIGSEGV, &action, &previous) == 0);

    auto* const entry = winand_guest_jit_call_begin(source);
    require(entry != nullptr);
    const int result = reinterpret_cast<int (BIONIC_CALL *)()>(entry)();
    winand_guest_jit_call_end();
    require(result == 42 && signal_redirect_handler_called);

    require(sigaction(BIONIC_SIGSEGV, &previous, nullptr) == 0);
    require(winand_guest_jit_invalidate(source, sizeof(source_code)) != 0);
    require(winand_guest_jit_invalidate(target, sizeof(target_code)) != 0);
    winand_unregister_guest_jit_code_range(source, sizeof(source_code));
    winand_unregister_guest_jit_code_range(target, sizeof(target_code));
    winand_guest_jit_set_translator(nullptr);
    require(munmap(source, page_size) == 0);
    require(munmap(target, page_size) == 0);
}

void wuge_shadow_fault_reports_guest_pc_and_resumes_shadow() {
    constexpr size_t length = 4096;
    auto* code = static_cast<unsigned char*>(mmap(nullptr, length,
        PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0));
    require(code != MAP_FAILED && code != nullptr);
    const unsigned char instructions[]{0x31, 0xc0, 0x8b, 0x00, 0xc3};
    std::memcpy(code, instructions, sizeof(instructions));
    shadow_signal_guest_pc = reinterpret_cast<uintptr_t>(code) + 2;
    shadow_signal_value = 0x5a31;
    shadow_signal_pc_observed = false;

    bionic_sigaction action{}, previous{};
    action.sa_flags = BIONIC_SA_SIGINFO;
    action.sa_sigaction = handle_translated_shadow_fault;
    require(sigaction(BIONIC_SIGSEGV, &action, &previous) == 0);
    winand_guest_jit_set_translator(wuge_any_size_jit_translator);
    require(mprotect(code, length, PROT_READ | PROT_EXEC) == 0);
    winand_guest_code_identity identity{};
    require(winand_guest_jit_query(code, length, &identity) == 0);
    winand_guest_code_lease lease{};
    require(winand_guest_jit_acquire(code, length, &identity, &lease) == 0);
    auto* entry = winand_guest_jit_lease_entry(&lease, code);
    require(entry != nullptr);
    const int result = reinterpret_cast<int (BIONIC_CALL *)()>(entry)();
    require(result == shadow_signal_value && shadow_signal_pc_observed);
    winand_guest_jit_release(&lease);
    require(sigaction(BIONIC_SIGSEGV, &previous, nullptr) == 0);
    require(winand_guest_jit_invalidate(code, length) != 0);
    winand_guest_jit_set_translator(nullptr);
    require(munmap(code, length) == 0);
}

void wuge_jit_publication_invalidates_executable_aliases() {
    constexpr size_t length = 8192;
    const int fd = memfd_create("wuge-code", MFD_CLOEXEC);
    require(fd >= 0 && ftruncate(fd, static_cast<int64_t>(length * 3)) == 0);
    const int duplicate_fd = dup(fd);
    require(duplicate_fd >= 0);
    auto* writable = static_cast<unsigned char*>(mmap(nullptr, length,
        PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0));
    auto* executable = static_cast<unsigned char*>(mmap(nullptr, length,
        PROT_READ | PROT_EXEC, MAP_SHARED, fd, 0));
    auto* executable_alias = static_cast<unsigned char*>(mmap(nullptr, length,
        PROT_READ | PROT_EXEC, MAP_SHARED, fd, 0));
    auto* separate_fd_alias = static_cast<unsigned char*>(mmap(nullptr, length,
        PROT_READ | PROT_EXEC, MAP_SHARED, duplicate_fd, 0));
    auto* unrelated_writable = static_cast<unsigned char*>(mmap(nullptr, length,
        PROT_READ | PROT_WRITE, MAP_SHARED, fd, static_cast<int64_t>(length * 2)));
    auto* unrelated = static_cast<unsigned char*>(mmap(nullptr, length,
        PROT_READ | PROT_EXEC, MAP_SHARED, fd, static_cast<int64_t>(length * 2)));
    auto* private_view = static_cast<unsigned char*>(mmap(nullptr, length,
        PROT_READ | PROT_EXEC, MAP_PRIVATE, fd, 0));
    auto* private_alias = static_cast<unsigned char*>(mmap(nullptr, length,
        PROT_READ | PROT_EXEC, MAP_PRIVATE, fd, 0));
    require(writable != MAP_FAILED && executable != MAP_FAILED &&
        executable_alias != MAP_FAILED && separate_fd_alias != MAP_FAILED &&
        unrelated_writable != MAP_FAILED &&
        unrelated != MAP_FAILED && private_view != MAP_FAILED &&
        private_alias != MAP_FAILED);

    winand_guest_code_identity executable_identity{};
    require(winand_guest_jit_query(executable, length, &executable_identity) == -1 &&
        executable_identity.object_id == 0 && executable_identity.object_generation == 0);
    require(winand_guest_jit_query(executable_alias, length, &executable_identity) == -1 &&
        executable_identity.object_id == 0 && executable_identity.object_generation == 0);
    require(winand_guest_jit_query(separate_fd_alias, length, &executable_identity) == -1 &&
        executable_identity.object_id == 0 && executable_identity.object_generation == 0);

    winand_guest_jit_set_translator(wuge_test_jit_translator);
    const auto alias_before_publish = winand_guest_jit_generation(executable_alias, length);
    writable[0] = 0x77;
    winand_guest_jit_set_translator(wuge_mutating_failure_jit_translator);
    require(winand_guest_jit_publish(executable, length) == 0);
    require(executable[0] == 0x77 && writable[0] == 0x77);
    require(winand_guest_jit_query(executable, length, &executable_identity) == -1);

    writable[0] = 0xcc;
    winand_guest_jit_set_translator(wuge_test_jit_translator);
    const auto published = winand_guest_jit_publish(executable, length);
    require(published != 0);
    require(jit_translation_hook_calls == 1 && executable[0] == 0xcc);
    winand_guest_code_identity alias_identity{};
    winand_guest_code_identity separate_fd_identity{};
    winand_guest_code_identity unrelated_identity{};
    require(winand_guest_jit_query(executable, length, &executable_identity) == 0);
    require(winand_guest_jit_query(executable_alias, length, &alias_identity) == 0);
    require(winand_guest_jit_query(separate_fd_alias, length, &separate_fd_identity) == 0);
    require(winand_guest_jit_query(unrelated, length, &unrelated_identity) == -1 &&
        unrelated_identity.object_id == 0 && unrelated_identity.object_generation == 0);
    require(executable_identity.object_id != 0 &&
        executable_identity.object_id == alias_identity.object_id &&
        executable_identity.object_id == separate_fd_identity.object_id &&
        executable_identity.backing_offset == alias_identity.backing_offset &&
        executable_identity.backing_offset == separate_fd_identity.backing_offset &&
        executable_identity.object_generation == published &&
        alias_identity.object_generation == executable_identity.object_generation &&
        alias_identity.object_generation == winand_guest_jit_generation(executable_alias, length));

    const auto private_generation = winand_guest_jit_publish(private_view, length);
    require(private_generation != 0 &&
        winand_guest_jit_publish(private_alias, length) != 0);
    winand_guest_code_identity private_identity{};
    winand_guest_code_identity private_alias_identity{};
    require(winand_guest_jit_query(private_view, length, &private_identity) == 0 &&
        winand_guest_jit_query(private_alias, length, &private_alias_identity) == 0 &&
        private_identity.object_id != 0 && private_alias_identity.object_id != 0 &&
        private_identity.object_id != private_alias_identity.object_id &&
        private_identity.object_id != executable_identity.object_id &&
        private_identity.backing_offset == private_alias_identity.backing_offset &&
        private_identity.object_generation == private_generation);

    require(winand_guest_jit_query(executable + 1, length - 1, &alias_identity) == 0 &&
        alias_identity.backing_offset == executable_identity.backing_offset + 1);
    winand_guest_code_lease alias_lease{};
    void* alias_shadow = nullptr;
    winand_guest_code_identity resolved_alias_identity{};
    require(winand_guest_jit_acquire_guest_entry(executable_alias,
        &resolved_alias_identity, &alias_lease) == 0 &&
        resolved_alias_identity.object_id == executable_identity.object_id &&
        resolved_alias_identity.backing_offset == executable_identity.backing_offset &&
        resolved_alias_identity.object_generation == executable_identity.object_generation);
    alias_shadow = winand_guest_jit_lease_entry(&alias_lease, executable_alias);
    require(alias_shadow != nullptr);
    std::atomic<bool> cross_thread_lease_rejected{false};
    std::thread wrong_thread([&] {
        cross_thread_lease_rejected =
            winand_guest_jit_lease_entry(&alias_lease, executable_alias) == nullptr;
        winand_guest_jit_release(&alias_lease);
    });
    wrong_thread.join();
    require(cross_thread_lease_rejected.load() && alias_lease.opaque != nullptr);
    uintptr_t alias_guest_pc = 0;
    uint64_t alias_source_object = 0;
    uint64_t alias_backing_offset = 0;
    uint64_t alias_source_generation = 0;
    uintptr_t alias_shadow_offset = 0;
    require(winand_guest_shadow_location_for_pc(
        reinterpret_cast<uintptr_t>(alias_shadow) + 128, &alias_guest_pc,
        &alias_source_object, &alias_backing_offset, &alias_source_generation,
        &alias_shadow_offset));
    require(alias_guest_pc == reinterpret_cast<uintptr_t>(executable_alias) + 128 &&
        alias_source_object == executable_identity.object_id &&
        alias_backing_offset == executable_identity.backing_offset + 128 &&
        alias_source_generation == executable_identity.object_generation &&
        alias_shadow_offset == 128);
    winand_guest_jit_release(&alias_lease);
    MEMORY_BASIC_INFORMATION write_view_protection{};
    require(VirtualQuery(writable, &write_view_protection, sizeof(write_view_protection)) != 0 &&
        write_view_protection.Protect == PAGE_READONLY);
    MEMORY_BASIC_INFORMATION unrelated_write_protection{};
    require(VirtualQuery(unrelated_writable, &unrelated_write_protection,
        sizeof(unrelated_write_protection)) != 0 &&
        unrelated_write_protection.Protect == PAGE_READWRITE);
    unrelated_writable[0] = 0x6d;
    require(unrelated[0] == 0x6d);
    const auto write_upgrade = mprotect(writable, length, PROT_READ | PROT_WRITE);
    if (write_upgrade != -1)
        std::fprintf(stderr, "published writable alias mprotect returned %d\n", write_upgrade);
    require(write_upgrade == -1);
    require(mmap(nullptr, length, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0) == MAP_FAILED);
    auto* late_reader = static_cast<unsigned char*>(mmap(nullptr, length,
        PROT_READ, MAP_SHARED, fd, 0));
    require(late_reader != MAP_FAILED);
    require(mprotect(late_reader, length, PROT_READ | PROT_WRITE) == -1);
    require(munmap(late_reader, length) == 0);
    require(winand_guest_jit_publish(writable, length) == 0);
    require(winand_guest_jit_generation(executable_alias, length) != alias_before_publish);
    require(winand_guest_jit_query(private_view, length, &private_identity) == 0 &&
        private_identity.object_generation == private_generation);
    const auto alias_generation = winand_guest_jit_track_alias(
        executable, length, writable, 0);
    require(alias_generation != 0);
    require(winand_guest_jit_generation(executable, length) == published);

    // A write through an alias advances the shared object generation so no
    // executable view can keep using a cache entry from the prior version.
    const auto invalidated = winand_guest_jit_invalidate(writable, length);
    require(invalidated != 0 && invalidated != published);
    require(VirtualQuery(writable, &write_view_protection, sizeof(write_view_protection)) != 0 &&
        write_view_protection.Protect == PAGE_READWRITE);
    require(winand_guest_jit_generation(executable, length) != published);
    require(winand_guest_jit_query(executable, length, &executable_identity) == -1);
    writable[128] = 0x90;
    require(executable[128] == 0x90);
    const auto alias_after_write = winand_guest_jit_generation(executable_alias, length);

    // Distinct backing offsets share object identity and the advancing object
    // generation, while publication authorizes only translated byte ranges.
    const auto executable_generation = winand_guest_jit_generation(executable, length);
    const auto unrelated_generation = winand_guest_jit_generation(unrelated, length);
    require(executable_generation != 0 && alias_after_write != 0 && unrelated_generation != 0);
    require(winand_guest_jit_query(unrelated, length, &unrelated_identity) == -1);
    require(winand_guest_jit_invalidate(executable, length) != 0);
    require(winand_guest_jit_generation(executable_alias, length) != alias_after_write);
    require(winand_guest_jit_generation(separate_fd_alias, length) != alias_after_write);
    require(winand_guest_jit_generation(unrelated, length) != unrelated_generation);
    require(winand_guest_jit_query(executable_alias, length, &alias_identity) == -1);
    require(winand_guest_jit_publish(executable, length) != 0);
    require(winand_guest_jit_query(executable_alias, length, &alias_identity) == 0);
    require(alias_identity.object_generation ==
        winand_guest_jit_generation(executable_alias, length));
    require(winand_guest_jit_query(separate_fd_alias, length,
        &separate_fd_identity) == 0 && separate_fd_identity.object_generation ==
        alias_identity.object_generation);

    require(winand_guest_jit_publish(reinterpret_cast<void*>(uintptr_t{0x1234}), length) == 0);
    require(winand_guest_jit_generation(nullptr, length) == 0);
    require(winand_guest_jit_query(executable, length + 1, &executable_identity) == -1);
    require(executable_identity.object_id == 0 && executable_identity.object_generation == 0);
    require(winand_guest_jit_query(nullptr, length, &executable_identity) == -1);
    require(winand_guest_jit_query(executable, length, nullptr) == -1);
    require(winand_guest_jit_track_alias(executable, length, writable, length) == 0);
    require(munmap(writable, length) == 0);
    require(munmap(executable, length) == 0);
    require(munmap(executable_alias, length) == 0);
    require(munmap(separate_fd_alias, length) == 0);
    require(munmap(unrelated_writable, length) == 0);
    require(munmap(unrelated, length) == 0);
    require(munmap(private_view, length) == 0 &&
        munmap(private_alias, length) == 0);
    require(close(fd) == 0);
    require(close(duplicate_fd) == 0);
    winand_guest_jit_set_translator(nullptr);
}

void wuge_ashmem_views_share_backing_identity() {
    constexpr size_t length = 4096;
    const int fd = open("/dev/ashmem", O_RDWR | O_CLOEXEC);
    require(fd >= 3 && ioctl(fd, ASHMEM_SET_SIZE, uint64_t{length}) == 0);
    const int duplicate_fd = dup(fd);
    require(duplicate_fd >= 3);
    auto* writable = static_cast<unsigned char*>(mmap(nullptr, length,
        PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0));
    auto* executable = static_cast<unsigned char*>(mmap(nullptr, length,
        PROT_READ | PROT_EXEC, MAP_SHARED, fd, 0));
    auto* executable_alias = static_cast<unsigned char*>(mmap(nullptr, length,
        PROT_READ | PROT_EXEC, MAP_SHARED, duplicate_fd, 0));
    require(writable != MAP_FAILED && executable != MAP_FAILED &&
        executable_alias != MAP_FAILED);
    std::memset(writable, 0x90, length);

    winand_guest_jit_set_translator(wuge_any_size_jit_translator);
    const auto generation = winand_guest_jit_publish(executable, length);
    require(generation != 0);
    winand_guest_code_identity executable_identity{};
    winand_guest_code_identity writable_identity{};
    winand_guest_code_identity duplicate_identity{};
    require(winand_guest_jit_query(executable, length, &executable_identity) == 0 &&
        winand_guest_jit_query(writable, length, &writable_identity) == 0 &&
        winand_guest_jit_query(executable_alias, length, &duplicate_identity) == 0 &&
        executable_identity.object_id != 0 &&
        executable_identity.object_id == writable_identity.object_id &&
        executable_identity.object_id == duplicate_identity.object_id &&
        executable_identity.backing_offset == writable_identity.backing_offset &&
        executable_identity.backing_offset == duplicate_identity.backing_offset &&
        executable_identity.object_generation == writable_identity.object_generation &&
        executable_identity.object_generation == duplicate_identity.object_generation);
    MEMORY_BASIC_INFORMATION writable_protection{};
    require(VirtualQuery(writable, &writable_protection, sizeof(writable_protection)) != 0 &&
        writable_protection.Protect == PAGE_READONLY);
    require(winand_guest_jit_invalidate(writable, length) != 0 &&
        winand_guest_jit_query(executable, length, &executable_identity) == -1);
    require(VirtualQuery(writable, &writable_protection, sizeof(writable_protection)) != 0 &&
        writable_protection.Protect == PAGE_READWRITE);
    writable[0] = 0x41;
    require(winand_guest_jit_query(executable_alias, length, &duplicate_identity) == -1);

    require(munmap(writable, length) == 0 && munmap(executable, length) == 0 &&
        munmap(executable_alias, length) == 0 && close(duplicate_fd) == 0 &&
        close(fd) == 0);
    winand_guest_jit_set_translator(nullptr);
}

void wuge_guest_write_fault_invalidates_and_resumes() {
    constexpr size_t length = 4096;
    const int fd = memfd_create("wuge-write-fault", MFD_CLOEXEC);
    require(fd >= 0 && ftruncate(fd, static_cast<int64_t>(length)) == 0);
    auto* writable = static_cast<unsigned char*>(mmap(nullptr, length,
        PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0));
    auto* executable = static_cast<unsigned char*>(mmap(nullptr, length,
        PROT_READ | PROT_EXEC, MAP_SHARED, fd, 0));
    require(writable != MAP_FAILED && executable != MAP_FAILED);

    // movabs rax, &writable[128]; mov byte ptr [rax], 0x41;
    // mov eax, SYS_getpid; syscall; ret
    unsigned char guest_code[]{
        0x48, 0xb8, 0, 0, 0, 0, 0, 0, 0, 0,
        0xc6, 0x00, 0x41,
        0xb8, 0x27, 0x00, 0x00, 0x00,
        0x0f, 0x05, 0xc3};
    const auto guest_write_target = reinterpret_cast<uint64_t>(writable + 128);
    std::memcpy(guest_code + 2, &guest_write_target, sizeof(guest_write_target));
    std::memcpy(writable, guest_code, sizeof(guest_code));

    winand_guest_jit_set_translator(wuge_write_fault_syscall_translator);
    const auto published_generation = winand_guest_jit_publish_code(
        executable, length, sizeof(guest_code));
    require(published_generation != 0 && writable[128] == 0);
    winand_guest_code_identity identity{};
    require(winand_guest_jit_query(executable, sizeof(guest_code), &identity) == 0 &&
        identity.object_generation == published_generation);
    winand_guest_code_lease lease{};
    require(winand_guest_jit_acquire(executable, sizeof(guest_code), &identity, &lease) == 0);
    auto* shadow_entry = winand_guest_jit_lease_entry(&lease, executable);
    require(shadow_entry != nullptr);

    const auto guest_result = reinterpret_cast<int64_t (BIONIC_CALL *)()>(shadow_entry)();
    require(writable[128] == 0x41);
    require(guest_result > 0);
    require(winand_guest_jit_query(executable, sizeof(guest_code), &identity) == -1);
    require(winand_guest_jit_generation(executable, sizeof(guest_code)) !=
        published_generation);
    MEMORY_BASIC_INFORMATION writable_protection{};
    require(VirtualQuery(writable, &writable_protection, sizeof(writable_protection)) != 0 &&
        writable_protection.Protect == PAGE_READWRITE);

    uintptr_t guest_pc = 0;
    require(winand_guest_shadow_location_for_pc(
        reinterpret_cast<uintptr_t>(shadow_entry) + 1, &guest_pc,
        nullptr, nullptr, nullptr, nullptr) &&
        guest_pc == reinterpret_cast<uintptr_t>(executable) + 1);
    winand_guest_jit_release(&lease);
    require(!winand_guest_shadow_location_for_pc(
        reinterpret_cast<uintptr_t>(shadow_entry) + 1, &guest_pc,
        nullptr, nullptr, nullptr, nullptr));

    require(munmap(writable, length) == 0 && munmap(executable, length) == 0 &&
        close(fd) == 0);
    winand_guest_jit_set_translator(nullptr);
}

void wuge_host_write_fault_waits_for_concurrent_retirement() {
    constexpr size_t length = 4096;
    const int fd = memfd_create("wuge-host-write-retirement", MFD_CLOEXEC);
    require(fd >= 0 && ftruncate(fd, static_cast<int64_t>(length)) == 0);
    auto* writable = static_cast<unsigned char*>(mmap(nullptr, length,
        PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0));
    auto* executable = static_cast<unsigned char*>(mmap(nullptr, length,
        PROT_READ | PROT_EXEC, MAP_SHARED, fd, 0));
    require(writable != MAP_FAILED && executable != MAP_FAILED);
    std::memset(writable, 0x90, length);
    winand_guest_jit_set_translator(wuge_any_size_jit_translator);
    require(winand_guest_jit_publish(executable, 16) != 0);

    winand_guest_code_identity identity{};
    require(winand_guest_jit_query(executable, 16, &identity) == 0);
    std::atomic<bool> lease_acquired{false};
    std::atomic<bool> release_lease{false};
    std::thread lease_holder([&] {
        winand_guest_code_lease lease{};
        require(winand_guest_jit_acquire(executable, 16, &identity, &lease) == 0);
        lease_acquired.store(true, std::memory_order_release);
        while (!release_lease.load(std::memory_order_acquire))
            std::this_thread::yield();
        winand_guest_jit_release(&lease);
    });
    while (!lease_acquired.load(std::memory_order_acquire))
        std::this_thread::yield();

    std::atomic<uint64_t> invalidation_generation{0};
    std::thread invalidator([&] {
        invalidation_generation.store(
            winand_guest_jit_invalidate(executable, length), std::memory_order_release);
    });

    // The dormant lease keeps retirement open long enough to observe the
    // closed admission gate without relying on a scheduler delay.
    for (;;) {
        winand_guest_code_lease probe{};
        if (winand_guest_jit_acquire(executable, 16, &identity, &probe) != 0)
            break;
        winand_guest_jit_release(&probe);
        std::this_thread::yield();
    }

    std::atomic<bool> fault_handler_done{false};
    std::atomic<bool> fault_handler_result{false};
    std::thread fault_handler([&] {
        fault_handler_result.store(
            winand_guest_jit_handle_write_fault(writable + 128),
            std::memory_order_release);
        fault_handler_done.store(true, std::memory_order_release);
    });
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
    require(!fault_handler_done.load(std::memory_order_acquire));
    release_lease.store(true, std::memory_order_release);

    lease_holder.join();
    invalidator.join();
    fault_handler.join();
    require(invalidation_generation.load(std::memory_order_acquire) != 0);
    require(fault_handler_result.load(std::memory_order_acquire));
    require(winand_guest_jit_query(executable, 16, &identity) == -1);
    MEMORY_BASIC_INFORMATION protection{};
    require(VirtualQuery(writable, &protection, sizeof(protection)) != 0 &&
        protection.Protect == PAGE_READWRITE);
    writable[128] = 0x42;
    require(executable[128] == 0x42);

    require(munmap(writable, length) == 0 && munmap(executable, length) == 0 &&
        close(fd) == 0);
    winand_guest_jit_set_translator(nullptr);
}

void wuge_jit_publication_requires_a_translator() {
    constexpr size_t length = 4096;
    winand_guest_jit_set_translator(nullptr);
    void* code = mmap(nullptr, length, PROT_READ | PROT_WRITE | PROT_EXEC,
                      MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    require(code != MAP_FAILED && code != nullptr);
    require(mprotect(code, length, PROT_READ | PROT_EXEC) == -1 && errno == 95);
    MEMORY_BASIC_INFORMATION protection{};
    require(VirtualQuery(code, &protection, sizeof(protection)) != 0 &&
        protection.Protect == PAGE_READWRITE);
    require(winand_guest_jit_publish(code, length) == 0);
    winand_guest_code_identity identity{};
    require(winand_guest_jit_query(code, length, &identity) == -1);

    const auto translator_without_boundaries = [](
            void*, void*, size_t capacity, size_t source_length,
            size_t* translated_length) -> int {
        if (!translated_length || source_length > capacity) return -1;
        *translated_length = source_length;
        return 0;
    };
    winand_guest_jit_set_translator(translator_without_boundaries);
    require(winand_guest_jit_publish(code, length) == 0);
    require(winand_guest_jit_query(code, length, &identity) == -1);
    MEMORY_BASIC_INFORMATION after_failed_publication{};
    require(VirtualQuery(code, &after_failed_publication,
            sizeof(after_failed_publication)) != 0 &&
        after_failed_publication.Protect == PAGE_READWRITE);

    const auto translator_with_duplicate_boundaries = [](
            void*, void*, size_t capacity, size_t source_length,
            size_t* translated_length) -> int {
        if (!translated_length || source_length > capacity) return -1;
        *translated_length = source_length;
        constexpr size_t duplicate_entries[] = {0, 0};
        return winand_guest_jit_record_instruction_entries(duplicate_entries, 2) == 0
            ? 0 : -1;
    };
    winand_guest_jit_set_translator(translator_with_duplicate_boundaries);
    require(winand_guest_jit_publish(code, length) == 0);
    require(winand_guest_jit_query(code, length, &identity) == -1);
    require(VirtualQuery(code, &after_failed_publication,
            sizeof(after_failed_publication)) != 0 &&
        after_failed_publication.Protect == PAGE_READWRITE);

    const auto translator_with_interior_syscall = [](
            void*, void*, size_t capacity, size_t source_length,
            size_t* translated_length) -> int {
        if (!translated_length || source_length < 2 || source_length > capacity)
            return -1;
        *translated_length = source_length;
        constexpr size_t instruction_entries[] = {0};
        if (winand_guest_jit_record_instruction_entries(instruction_entries, 1) != 0)
            return -1;
        return winand_guest_jit_record_syscall_site(1) == 0 ? 0 : -1;
    };
    winand_guest_jit_set_translator(translator_with_interior_syscall);
    require(winand_guest_jit_publish(code, length) == 0);
    require(winand_guest_jit_query(code, length, &identity) == -1);
    require(VirtualQuery(code, &after_failed_publication,
            sizeof(after_failed_publication)) != 0 &&
        after_failed_publication.Protect == PAGE_READWRITE);
    winand_guest_jit_set_translator(nullptr);
    require(munmap(code, length) == 0);

    const int syscall_fd = memfd_create("wuge-unrewritten-syscall", MFD_CLOEXEC);
    require(syscall_fd >= 0 && ftruncate(syscall_fd, length) == 0);
    auto* syscall_code = static_cast<unsigned char*>(mmap(nullptr, length,
        PROT_READ | PROT_WRITE | PROT_EXEC, MAP_SHARED, syscall_fd, 0));
    require(syscall_code != MAP_FAILED && syscall_code != nullptr);
    syscall_code[0] = 0x0f;
    syscall_code[1] = 0x05;
    const auto translator_registering_unrewritten_syscall = [](
            void* source, void* shadow, size_t capacity, size_t source_length,
            size_t* translated_length) -> int {
        if (!source || !shadow || !translated_length || source_length > capacity)
            return -1;
        *translated_length = source_length;
        std::memcpy(shadow, source, source_length);
        constexpr winand_guest_pc_map_entry pc_map[] = {
            {0, 4096, 0, 4096, 1, 0}};
        constexpr size_t instruction_entries[] = {0};
        return winand_guest_jit_record_shadow_pc_map(pc_map, 1) == 0 &&
            winand_guest_jit_record_instruction_entries(instruction_entries, 1) == 0 &&
            winand_guest_jit_record_syscall_site(0) == 0 ? 0 : -1;
    };
    winand_guest_jit_set_translator(translator_registering_unrewritten_syscall);
    require(mprotect(syscall_code, length, PROT_READ | PROT_EXEC) == -1);
    require(VirtualQuery(syscall_code, &after_failed_publication,
            sizeof(after_failed_publication)) != 0 &&
        after_failed_publication.Protect == PAGE_READWRITE);
    require(winand_guest_jit_query(syscall_code, length, &identity) == -1);
    winand_guest_jit_set_translator(nullptr);
    require(munmap(syscall_code, length) == 0 && close(syscall_fd) == 0);
}

void wuge_jit_publication_seals_partial_boundary_pages() {
    constexpr size_t mapping_length = 8192;
    constexpr size_t published_length = 16;
    const int fd = memfd_create("wuge-boundary-page", MFD_CLOEXEC);
    require(fd >= 0 && ftruncate(fd, static_cast<int64_t>(mapping_length)) == 0);
    auto* writable = static_cast<unsigned char*>(mmap(nullptr, mapping_length,
        PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0));
    auto* executable = static_cast<unsigned char*>(mmap(nullptr, mapping_length,
        PROT_READ | PROT_EXEC, MAP_SHARED, fd, 0));
    require(writable != MAP_FAILED && executable != MAP_FAILED);
    std::memset(writable, 0x90, mapping_length);
    jit_translation_hook_calls = 0;
    winand_guest_jit_set_translator(wuge_test_jit_translator);

    const auto generation = winand_guest_jit_publish_code(
        executable, published_length, published_length);
    require(generation != 0);
    MEMORY_BASIC_INFORMATION protection{};
    require(VirtualQuery(writable, &protection, sizeof(protection)) != 0 &&
        protection.Protect == PAGE_READONLY);
    require(VirtualQuery(executable, &protection, sizeof(protection)) != 0 &&
        protection.Protect == PAGE_READONLY);
    require(VirtualQuery(writable + 4096, &protection, sizeof(protection)) != 0 &&
        protection.Protect == PAGE_READWRITE);

    require(winand_guest_jit_invalidate(executable, published_length) != 0);
    require(VirtualQuery(executable, &protection, sizeof(protection)) != 0 &&
        protection.Protect == PAGE_READONLY);
    require(VirtualQuery(writable, &protection, sizeof(protection)) != 0 &&
        protection.Protect == PAGE_READWRITE);
    require(munmap(writable, mapping_length) == 0);
    require(munmap(executable, mapping_length) == 0);
    require(close(fd) == 0);
    winand_guest_jit_set_translator(nullptr);
    jit_translation_hook_calls = 0;
}

void wuge_jit_publication_translates_only_instruction_prefix() {
    constexpr size_t instruction_length = 4096;
    constexpr size_t allocation_length = 8192;
    const int fd = memfd_create("wuge-code-and-literals", MFD_CLOEXEC);
    require(fd >= 0 && ftruncate(fd, static_cast<int64_t>(allocation_length)) == 0);
    auto* writable = static_cast<unsigned char*>(mmap(nullptr, allocation_length,
        PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0));
    auto* executable = static_cast<unsigned char*>(mmap(nullptr, allocation_length,
        PROT_READ | PROT_EXEC, MAP_SHARED, fd, 0));
    require(writable != MAP_FAILED && executable != MAP_FAILED);
    std::memset(writable, 0x90, instruction_length);
    writable[0] = 0xcc;
    // Literal data is not an instruction stream and deliberately contains
    // bytes that the x86 decoder rejects.
    std::memset(writable + instruction_length, 0x0f, allocation_length - instruction_length);
    winand_guest_jit_set_translator(wuge_instruction_prefix_jit_translator);
    const auto generation = winand_guest_jit_publish_code(
        executable, allocation_length, instruction_length);
    require(generation != 0 && executable[0] == 0xcc);
    require(std::all_of(executable + instruction_length, executable + allocation_length,
        [](unsigned char value) { return value == 0x0f; }));
    winand_guest_code_identity identity{};
    require(winand_guest_jit_query(executable, allocation_length, &identity) == 0 &&
        identity.object_generation == generation);
    require(winand_guest_jit_query(executable + instruction_length,
        allocation_length - instruction_length, &identity) == 0 &&
        identity.object_generation == generation);
    winand_guest_code_identity instruction_identity{};
    require(winand_guest_jit_query(executable, instruction_length,
        &instruction_identity) == 0 && instruction_identity.object_generation == generation);
    winand_guest_code_lease instruction_lease{};
    require(winand_guest_jit_acquire(executable, instruction_length,
        &instruction_identity, &instruction_lease) == 0);
    require(winand_guest_jit_lease_entry(&instruction_lease, executable) != nullptr);
    require(winand_guest_jit_lease_entry(&instruction_lease,
        executable + instruction_length) == nullptr);
    winand_guest_jit_release(&instruction_lease);

    winand_guest_code_identity resolved_identity{};
    winand_guest_code_lease resolved_lease{};
    const int resolve_entry_result = winand_guest_jit_acquire_guest_entry(executable + 1,
        &resolved_identity, &resolved_lease);
    if (resolve_entry_result != 0)
        std::fprintf(stderr, "guest entry resolution failed: errno=%d\n", errno);
    require(resolve_entry_result == 0);
    require(resolved_identity.object_id == instruction_identity.object_id &&
        resolved_identity.backing_offset == instruction_identity.backing_offset + 1 &&
        resolved_identity.object_generation == generation);
    require(winand_guest_jit_lease_entry(&resolved_lease, executable + 1) != nullptr);
    winand_guest_jit_release(&resolved_lease);

    winand_guest_code_lease literal_entry_lease{};
    require(winand_guest_jit_acquire_guest_entry(executable + instruction_length,
        &resolved_identity, &literal_entry_lease) == -1 &&
        literal_entry_lease.opaque == nullptr);
    winand_guest_code_lease literal_lease{};
    require(winand_guest_jit_acquire(executable, allocation_length,
        &identity, &literal_lease) == -1 && literal_lease.opaque == nullptr);
    // The published generation covers both the translated instruction prefix
    // and its associated literal data. Invalidating any byte retires that
    // complete generation and safely reopens its now-unpublished page.
    require(winand_guest_jit_invalidate(executable + instruction_length, 1) != 0);
    require(winand_guest_jit_query(executable, allocation_length, &identity) == -1);
    require(winand_guest_jit_invalidate(executable, allocation_length) != 0);
    require(winand_guest_jit_query(executable, allocation_length, &identity) == -1);
    require(winand_guest_jit_acquire_guest_entry(executable,
        &resolved_identity, &resolved_lease) == -1 &&
        resolved_lease.opaque == nullptr &&
        resolved_identity.object_id == 0);
    require(munmap(writable, allocation_length) == 0);
    require(munmap(executable, allocation_length) == 0);
    require(close(fd) == 0);
    winand_guest_jit_set_translator(nullptr);
}

void* BIONIC_CALL begin_and_abandon_guest_call(void* argument) {
    require(winand_guest_jit_call_begin(argument) != nullptr);
    return nullptr;
}

int static_image_prepare_calls = 0;

int BIONIC_CALL test_static_image_prepare(const void*, size_t) {
    ++static_image_prepare_calls;
    return 0;
}

int BIONIC_CALL test_static_image_dispatch(const void*, size_t, void*) {
    return 0;
}

void wuge_static_image_function_registration_is_batched() {
    auto* guest = static_cast<unsigned char*>(VirtualAlloc(nullptr, 4096,
        MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE));
    require(guest != nullptr);
    std::memset(guest, 0x90, 4096);
    DWORD previous = 0;
    require(VirtualProtect(guest, 4096, PAGE_EXECUTE_READ, &previous) != 0);
    const winand_image_segment segment{
        reinterpret_cast<uintptr_t>(guest),
        reinterpret_cast<uintptr_t>(guest) + 4096, 0};
    require(winand_register_image(guest, "wuge-batched-function-test",
        &segment, 1) == 0);
    Elf64_Phdr header{};
    header.p_type = 1;
    header.p_flags = 1;
    header.p_vaddr = 0;
    header.p_filesz = 4096;
    header.p_memsz = 4096;
    require(winand_register_phdrs(guest, "wuge-batched-function-test",
        &header, 1, 0, nullptr) == 0);

    const winand_guest_image_function functions[] = {
        {guest, 6, &test_static_image_prepare, &test_static_image_dispatch},
        {guest + 16, 6, &test_static_image_prepare, &test_static_image_dispatch}};
    static_image_prepare_calls = 0;
    require(winand_register_guest_image_functions(guest, functions,
        std::size(functions)) == 0);
    require(winand_prepare_guest_image_code(guest) == 0);
    require(winand_prepare_guest_image_code(guest + 16) == 0);
    require(static_image_prepare_calls == 2);

    const winand_guest_image_function overlapping[] = {
        {guest + 32, 6, &test_static_image_prepare, &test_static_image_dispatch},
        {guest + 34, 6, &test_static_image_prepare, &test_static_image_dispatch}};
    require(winand_register_guest_image_functions(guest, overlapping,
        std::size(overlapping)) == -1);
    // Failed batch registration must leave both indexes untouched.
    require(winand_register_guest_image_function(guest, guest + 32, 6,
        &test_static_image_prepare, &test_static_image_dispatch) == 0);
    require(winand_prepare_guest_image_code(guest + 32) == 0);
    require(static_image_prepare_calls == 3);

    winand_unregister_phdrs(guest);
}

void wuge_static_image_code_uses_generation_leases() {
    constexpr size_t code_size = 6;
    constexpr size_t second_offset = code_size;
    constexpr size_t mutated_offset = 2 * code_size;
    auto* guest = static_cast<unsigned char*>(VirtualAlloc(nullptr, 4096,
        MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE));
    require(guest != nullptr);
    const unsigned char first_code[code_size] = {0xb8, 42, 0, 0, 0, 0xc3};
    const unsigned char second_code[code_size] = {0xb8, 84, 0, 0, 0, 0xc3};
    std::memcpy(guest, first_code, sizeof(first_code));
    std::memcpy(guest + second_offset, second_code, sizeof(second_code));
    std::memcpy(guest + mutated_offset, first_code, sizeof(first_code));
    DWORD previous = 0;
    require(VirtualProtect(guest, 4096, PAGE_READONLY, &previous) != 0);
    const winand_image_segment segment{
        reinterpret_cast<uintptr_t>(guest),
        reinterpret_cast<uintptr_t>(guest) + 4096, 0};
    require(winand_register_image(guest, "wuge-static-test", &segment, 1) == 0);
    const winand_guest_image_code_range initial_ranges[] = {
        {guest, code_size}, {guest + second_offset, code_size}};
    require(winand_register_guest_image_code_ranges(guest, initial_ranges,
        std::size(initial_ranges)) == 0);
    const winand_guest_image_code_range overlapping_ranges[] = {
        {guest + 3 * code_size, code_size},
        {guest + 3 * code_size + 2, code_size}};
    require(winand_register_guest_image_code_ranges(guest, overlapping_ranges,
        std::size(overlapping_ranges)) == -1);
    // A rejected batch must not leave its first entry partially registered.
    require(winand_register_guest_image_code_range(guest,
        guest + 3 * code_size, code_size) == 0);
    require(winand_register_guest_image_code_range(guest,
        guest + 3 * code_size + 2, code_size) == -1);
    const winand_guest_pc_map_entry pc_map{0, code_size, 0, code_size, 1, 0};
    const size_t instruction_entries[] = {0, 5};
    require(winand_register_guest_image_code_range(
        guest, guest + mutated_offset, code_size) == 0);

    // Registration captures the authoritative source bytes. A later host-side
    // mutation must make publication fail even if the caller supplies a shadow
    // translated from the modified bytes.
    require(VirtualProtect(guest, 4096, PAGE_READWRITE, &previous) != 0);
    guest[mutated_offset + 1] ^= 1;
    require(VirtualProtect(guest, 4096, PAGE_READONLY, &previous) != 0);
    auto* mutated_shadow = static_cast<unsigned char*>(VirtualAlloc(nullptr, 4096,
        MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE));
    require(mutated_shadow != nullptr);
    std::memcpy(mutated_shadow, guest + mutated_offset, code_size);
    require(VirtualProtect(mutated_shadow, 4096, PAGE_EXECUTE_READ, &previous) != 0);
    require(winand_guest_jit_publish_image_code(guest + mutated_offset, code_size,
        mutated_shadow, 4096, code_size, &pc_map, 1,
        instruction_entries, 2, nullptr, 0) == -1);
    require(VirtualFree(mutated_shadow, 0, MEM_RELEASE) != 0);

    auto* first_shadow = static_cast<unsigned char*>(VirtualAlloc(nullptr, 4096,
        MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE));
    auto* second_shadow = static_cast<unsigned char*>(VirtualAlloc(nullptr, 4096,
        MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE));
    require(first_shadow != nullptr && second_shadow != nullptr);
    std::memcpy(first_shadow, first_code, sizeof(first_code));
    std::memcpy(second_shadow, second_code, sizeof(second_code));
    require(VirtualProtect(first_shadow, 4096, PAGE_EXECUTE_READ, &previous) != 0);
    require(VirtualProtect(second_shadow, 4096, PAGE_EXECUTE_READ, &previous) != 0);
    require(winand_guest_jit_publish_image_code(guest, code_size,
        first_shadow, 4096, code_size, &pc_map, 1,
        instruction_entries, 2, nullptr, 0) == 0);
    require(winand_guest_jit_publish_image_code(guest + second_offset, code_size,
        second_shadow, 4096, code_size, &pc_map, 1,
        instruction_entries, 2, nullptr, 0) == 0);

    // Re-publishing an already-owned source range with a different shadow is
    // not an idempotent success: the existing source-to-shadow association
    // must remain unique.
    auto* duplicate_shadow = static_cast<unsigned char*>(VirtualAlloc(nullptr, 4096,
        MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE));
    require(duplicate_shadow != nullptr);
    std::memcpy(duplicate_shadow, first_code, sizeof(first_code));
    require(VirtualProtect(duplicate_shadow, 4096, PAGE_EXECUTE_READ, &previous) != 0);
    require(winand_guest_jit_publish_image_code(guest, code_size,
        duplicate_shadow, 4096, code_size, &pc_map, 1,
        instruction_entries, 2, nullptr, 0) == -1);
    require(VirtualFree(duplicate_shadow, 0, MEM_RELEASE) != 0);

    auto* first_entry = winand_guest_jit_call_begin(guest);
    require(first_entry != nullptr);
    require(reinterpret_cast<int (BIONIC_CALL *)()>(first_entry)() == 42);
    winand_guest_jit_call_end();
    auto* second_entry = winand_guest_jit_call_begin(guest + second_offset);
    require(second_entry != nullptr);
    require(reinterpret_cast<int (BIONIC_CALL *)()>(second_entry)() == 84);
    winand_guest_jit_call_end();
    require(winand_guest_jit_call_begin(guest + 2 * code_size) == nullptr);

    pthread_t thread{};
    require(pthread_create(&thread, nullptr, begin_and_abandon_guest_call, guest) == 0);
    require(pthread_join(thread, nullptr) == 0);
    winand_unregister_image(guest);
    VirtualFree(guest, 0, MEM_RELEASE);
}

void wuge_nested_guest_calls_keep_distinct_generations_leased() {
    constexpr size_t length = 4096;
    struct Mapping final {
        int fd = -1;
        unsigned char* writable = nullptr;
        unsigned char* executable = nullptr;
    } first, second;
    const auto create = [](Mapping& mapping, const char* name,
                           unsigned char result) {
        mapping.fd = memfd_create(name, MFD_CLOEXEC);
        require(mapping.fd >= 0 && ftruncate(mapping.fd, length) == 0);
        mapping.writable = static_cast<unsigned char*>(mmap(nullptr, length,
            PROT_READ | PROT_WRITE, MAP_SHARED, mapping.fd, 0));
        mapping.executable = static_cast<unsigned char*>(mmap(nullptr, length,
            PROT_READ | PROT_EXEC, MAP_SHARED, mapping.fd, 0));
        require(mapping.writable != MAP_FAILED && mapping.executable != MAP_FAILED);
        const unsigned char function[] = {0xb8, result, 0, 0, 0, 0xc3};
        std::memcpy(mapping.writable, function, sizeof(function));
        require(winand_guest_jit_publish_code(mapping.executable,
            sizeof(function), sizeof(function)) != 0);
    };

    winand_guest_jit_set_translator(wuge_any_size_jit_translator);
    create(first, "wuge-first-generation", 11);
    create(second, "wuge-second-generation", 29);
    winand_guest_code_identity first_identity{};
    winand_guest_code_identity second_identity{};
    require(winand_guest_jit_query(first.executable, 6, &first_identity) == 0 &&
        winand_guest_jit_query(second.executable, 6, &second_identity) == 0 &&
        first_identity.object_id != second_identity.object_id &&
        first_identity.object_generation != 0 && second_identity.object_generation != 0);

    auto* first_entry = winand_guest_jit_call_begin(first.executable);
    require(first_entry != nullptr);
    const size_t caller_depth = winand_guest_jit_call_depth();
    require(caller_depth == 1);
    using Function = int (BIONIC_CALL *)();
    const auto first_function = reinterpret_cast<Function>(first_entry);
    require(first_function() == 11);

    auto* second_entry = winand_guest_jit_call_begin(second.executable);
    require(second_entry != nullptr);
    const auto second_function = reinterpret_cast<Function>(second_entry);
    require(winand_guest_jit_call_depth() == caller_depth + 1);
    require(second_function() == 29);
    winand_guest_jit_call_end();
    require(winand_guest_jit_call_depth() == caller_depth);

    // Exception cleanup is scoped to the nested callback boundary. It must
    // release nested leases without dropping the still-active caller lease.
    require(winand_guest_jit_call_begin(second.executable) != nullptr);
    require(winand_guest_jit_call_depth() == caller_depth + 1);
    winand_guest_jit_cleanup_to_depth(caller_depth);
    require(winand_guest_jit_call_depth() == caller_depth);
    require(first_function() == 11);

    // Re-entering the outer generation after the nested lease has ended
    // verifies that the active lease stack was restored in LIFO order.
    require(first_function() == 11);
    winand_guest_jit_call_end();

    require(munmap(first.writable, length) == 0 &&
        munmap(first.executable, length) == 0 && close(first.fd) == 0 &&
        munmap(second.writable, length) == 0 &&
        munmap(second.executable, length) == 0 && close(second.fd) == 0);
    winand_guest_jit_set_translator(nullptr);
}

void wuge_guest_call_return_resolves_guest_pc_in_caller_generation() {
    constexpr size_t code_size = 32;
    auto* caller_guest = static_cast<unsigned char*>(VirtualAlloc(nullptr, 4096,
        MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE));
    auto* callee_guest = static_cast<unsigned char*>(VirtualAlloc(nullptr, 4096,
        MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE));
    require(caller_guest != nullptr && callee_guest != nullptr);
    std::memset(caller_guest, 0x90, code_size);
    std::memset(callee_guest, 0x90, code_size);
    callee_guest[16] = 0xc3;
    DWORD previous = 0;
    require(VirtualProtect(caller_guest, 4096, PAGE_EXECUTE_READ, &previous) != 0);
    require(VirtualProtect(callee_guest, 4096, PAGE_EXECUTE_READ, &previous) != 0);
    const winand_image_segment caller_segment{
        reinterpret_cast<uintptr_t>(caller_guest),
        reinterpret_cast<uintptr_t>(caller_guest) + 4096, 0};
    const winand_image_segment callee_segment{
        reinterpret_cast<uintptr_t>(callee_guest),
        reinterpret_cast<uintptr_t>(callee_guest) + 4096, 0};
    require(winand_register_image(caller_guest, "wuge-caller-return-test",
        &caller_segment, 1) == 0);
    require(winand_register_image(callee_guest, "wuge-callee-return-test",
        &callee_segment, 1) == 0);
    require(winand_register_guest_image_code_range(caller_guest, caller_guest,
        code_size) == 0);
    require(winand_register_guest_image_code_range(callee_guest, callee_guest,
        code_size) == 0);

    auto* caller_shadow = static_cast<unsigned char*>(VirtualAlloc(nullptr, 4096,
        MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE));
    auto* callee_shadow = static_cast<unsigned char*>(VirtualAlloc(nullptr, 4096,
        MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE));
    require(caller_shadow != nullptr && callee_shadow != nullptr);
    std::memcpy(caller_shadow, caller_guest, code_size);
    std::memcpy(callee_shadow, callee_guest, code_size);
    require(VirtualProtect(caller_shadow, 4096, PAGE_EXECUTE_READ, &previous) != 0);
    require(VirtualProtect(callee_shadow, 4096, PAGE_EXECUTE_READ, &previous) != 0);
    const winand_guest_pc_map_entry pc_map{0, code_size, 0, code_size, 1, 0};
    const size_t instruction_entries[] = {0, 1, 16};
    require(winand_guest_jit_publish_image_code(caller_guest, code_size,
        caller_shadow, 4096,
        code_size, &pc_map, 1, instruction_entries,
        ARRAYSIZE(instruction_entries), nullptr, 0) == 0);
    require(winand_guest_jit_publish_image_code(callee_guest, code_size,
        callee_shadow, 4096,
        code_size, &pc_map, 1, instruction_entries,
        ARRAYSIZE(instruction_entries), nullptr, 0) == 0);

    auto* caller_entry = static_cast<unsigned char*>(
        winand_guest_jit_call_begin(caller_guest));
    require(caller_entry == caller_shadow);
    auto* callee_entry = static_cast<unsigned char*>(
        winand_guest_jit_guest_call_begin(callee_guest + 16, caller_guest + 1));
    require(callee_entry == callee_shadow + 16);

    std::atomic<bool> retirement_started = false;
    std::atomic<bool> retirement_finished = false;
    std::thread retire_callee([&] {
        retirement_started.store(true, std::memory_order_release);
        winand_unregister_image(callee_guest);
        retirement_finished.store(true, std::memory_order_release);
    });
    while (!retirement_started.load(std::memory_order_acquire))
        std::this_thread::yield();
    std::this_thread::sleep_for(std::chrono::milliseconds(25));
    require(!retirement_finished.load(std::memory_order_acquire));
    require(winand_guest_jit_guest_return(caller_guest + 2) == nullptr);
    require(winand_guest_jit_guest_return(caller_guest + 1) == caller_shadow + 1);
    retire_callee.join();
    require(retirement_finished.load(std::memory_order_acquire));
    // Resolving the caller does not end its root lease; it remains active and
    // can continue executing after the separate callee generation is released.
    require(caller_entry == caller_shadow);
    winand_guest_jit_call_end();

    // Publication transfers shadow ownership to the immutable code registry;
    // unregistering the image releases it after all leases are gone.
    winand_unregister_image(caller_guest);
    VirtualFree(callee_guest, 0, MEM_RELEASE);
    VirtualFree(caller_guest, 0, MEM_RELEASE);
}

void wuge_jit_partial_invalidation_preserves_unaffected_ranges() {
    constexpr size_t page = 4096;
    constexpr size_t length = page * 2;
    const auto verify = [=](size_t second_offset) {
        const int fd = memfd_create("wuge-alias-invalidation", MFD_CLOEXEC);
        require(fd >= 0 && ftruncate(fd, length) == 0);
        auto* writable = static_cast<unsigned char*>(mmap(nullptr, length,
            PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0));
        auto* executable = static_cast<unsigned char*>(mmap(nullptr, length,
            PROT_READ | PROT_EXEC, MAP_SHARED, fd, 0));
        require(writable != MAP_FAILED && executable != MAP_FAILED);
        std::memset(writable, 0x90, length);
        winand_guest_jit_set_translator(wuge_any_size_jit_translator);
        require(winand_guest_jit_publish_code(executable, 16, 16) != 0);
        require(winand_guest_jit_publish_code(executable + second_offset, 16, 16) != 0);

        winand_guest_code_identity first_identity{};
        winand_guest_code_identity second_identity{};
        require(winand_guest_jit_query(executable, 16, &first_identity) == 0);
        require(winand_guest_jit_query(executable + second_offset, 16,
                                       &second_identity) == 0);
        const auto original_first_generation = first_identity.object_generation;
        const auto original_second_generation = second_identity.object_generation;
        const auto first_generation = winand_guest_jit_invalidate(executable, 16);
        require(first_generation != 0 && first_generation != original_first_generation);
        require(winand_guest_jit_query(executable, 16, &first_identity) == -1);
        winand_guest_code_identity retained_identity{};
        require(winand_guest_jit_query(executable + second_offset, 16,
                                       &retained_identity) == 0);
        require(retained_identity.object_generation == original_second_generation);

        MEMORY_BASIC_INFORMATION writable_protection{};
        if (second_offset < page) {
            require(VirtualQuery(writable, &writable_protection,
                sizeof(writable_protection)) != 0);
            require(writable_protection.Protect == PAGE_READONLY);
        } else {
            require(VirtualQuery(writable, &writable_protection,
                sizeof(writable_protection)) != 0);
            require(writable_protection.Protect == PAGE_READWRITE);
            MEMORY_BASIC_INFORMATION retained_protection{};
            require(VirtualQuery(writable + page, &retained_protection,
                sizeof(retained_protection)) != 0 &&
                retained_protection.Protect == PAGE_READONLY);
            writable[0] = 0xcc;
        }

        // Retire the remaining range; the page becomes writable only after no
        // published byte can be reached through any alias on it.
        require(winand_guest_jit_invalidate(executable + second_offset, 16) != 0);
        require(winand_guest_jit_query(executable, 16, &first_identity) == -1);
        require(winand_guest_jit_query(executable + second_offset, 16,
                                       &second_identity) == -1);
        require(VirtualQuery(writable, &writable_protection,
            sizeof(writable_protection)) != 0 &&
            writable_protection.Protect == PAGE_READWRITE);
        if (second_offset >= page) {
            MEMORY_BASIC_INFORMATION second_page_protection{};
            require(VirtualQuery(writable + page, &second_page_protection,
                sizeof(second_page_protection)) != 0 &&
                second_page_protection.Protect == PAGE_READWRITE);
        }
        require(munmap(writable, length) == 0);
        require(munmap(executable, length) == 0);
        require(close(fd) == 0);
        winand_guest_jit_set_translator(nullptr);
    };

    verify(64);       // distinct methods sharing one VirtualProtect page
    verify(page + 64); // distinct pages in one shared backing object

    // A single publication may span several pages. Retiring its first page
    // must reopen that page even while the later page remains published.
    {
        const int fd = memfd_create("wuge-multipage-publication", MFD_CLOEXEC);
        require(fd >= 0 && ftruncate(fd, length) == 0);
        auto* writable = static_cast<unsigned char*>(mmap(nullptr, length,
            PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0));
        auto* executable = static_cast<unsigned char*>(mmap(nullptr, length,
            PROT_READ | PROT_EXEC, MAP_SHARED, fd, 0));
        require(writable != MAP_FAILED && executable != MAP_FAILED);
        std::memset(writable, 0x90, length);
        winand_guest_jit_set_translator(wuge_any_size_jit_translator);
        require(winand_guest_jit_publish_code(executable, length, length) != 0);
        require(winand_guest_jit_invalidate(executable, page) != 0);

        MEMORY_BASIC_INFORMATION first_page{};
        MEMORY_BASIC_INFORMATION second_page{};
        require(VirtualQuery(writable, &first_page, sizeof(first_page)) != 0 &&
            first_page.Protect == PAGE_READWRITE);
        require(VirtualQuery(writable + page, &second_page, sizeof(second_page)) != 0 &&
            second_page.Protect == PAGE_READONLY);
        writable[128] = 0x41;
        winand_guest_code_identity identity{};
        require(winand_guest_jit_query(executable, page, &identity) == -1);
        require(winand_guest_jit_query(executable + page, 16, &identity) == 0);

        require(winand_guest_jit_invalidate(executable + page, page) != 0);
        require(VirtualQuery(writable + page, &second_page, sizeof(second_page)) != 0 &&
            second_page.Protect == PAGE_READWRITE);
        require(munmap(writable, length) == 0);
        require(munmap(executable, length) == 0);
        require(close(fd) == 0);
        winand_guest_jit_set_translator(nullptr);
    }
}

void wuge_jit_execution_leases_drain_before_invalidation() {
    constexpr size_t length = 4096;
    constexpr size_t entry_offset = 16;
    constexpr size_t function_size = 52;
    const int fd = memfd_create("wuge-execution-lease", MFD_CLOEXEC);
    require(fd >= 0 && ftruncate(fd, static_cast<int64_t>(length)) == 0);
    auto* writable = static_cast<unsigned char*>(mmap(nullptr, length,
        PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0));
    auto* executable = static_cast<unsigned char*>(mmap(nullptr, length,
        PROT_READ | PROT_EXEC, MAP_SHARED, fd, 0));
    require(writable != MAP_FAILED && executable != MAP_FAILED);
    std::memset(writable, 0x90, length);
    writable[0] = 0xcc;

    // This published x64 function marks its entry, then waits on a flag in
    // host test memory. Invalidation must stay blocked while the function is
    // actually executing under its acquired code lease.
    std::array<unsigned char, function_size> function{
        0x48, 0xb8,                         // movabs rax, &entered
        0, 0, 0, 0, 0, 0, 0, 0,
        0xc7, 0x00, 0x01, 0, 0, 0,         // mov dword ptr [rax], 1
        0x48, 0xb8,                         // movabs rax, &continue_execution
        0, 0, 0, 0, 0, 0, 0, 0,
        0x83, 0x38, 0x00,                   // wait: cmp dword ptr [rax], 0
        0x74, 0xfb,                         // je wait
        0x48, 0xb8,                         // movabs rax, &writable[128]
        0, 0, 0, 0, 0, 0, 0, 0,
        0xc6, 0x00, 0x41,                   // mov byte ptr [rax], 0x41
        0xb8, 0x27, 0x00, 0x00, 0x00,     // mov eax, SYS_getpid
        0x0f, 0x05,                         // syscall through WUGE trap
        0xc3};                              // ret
    std::atomic<uint32_t> entered = 0;
    std::atomic<uint32_t> continue_execution = 0;
    const auto store_pointer = [&function](size_t offset, const void* value) {
        const auto pointer = reinterpret_cast<uintptr_t>(value);
        std::memcpy(function.data() + offset, &pointer, sizeof(pointer));
    };
    store_pointer(2, &entered);
    store_pointer(18, &continue_execution);
    store_pointer(33, writable + 128);
    std::memcpy(writable + entry_offset, function.data(), function.size());

    winand_guest_jit_set_translator(wuge_execution_lease_syscall_translator);
    require(winand_guest_jit_publish_code(executable, length, length) != 0);

    winand_guest_code_identity identity{};
    auto* entry = executable + entry_offset;
    require(winand_guest_jit_query(entry, function_size, &identity) == 0);
    const auto published_identity = identity;
    std::atomic<int> execution_acquire_result = -1;
    std::atomic<bool> execution_acquire_finished = false;
    std::atomic<uint32_t> function_result = 0;
    using WaitFunction = uint32_t (*)();
    std::thread executor([&] {
        winand_guest_code_lease execution_lease{};
        winand_guest_code_identity resolved_identity{};
        int result = winand_guest_jit_acquire_guest_entry(
            entry, &resolved_identity, &execution_lease);
        if (result == 0 && (
                resolved_identity.object_id != published_identity.object_id ||
                resolved_identity.backing_offset != published_identity.backing_offset ||
                resolved_identity.object_generation != published_identity.object_generation)) {
            winand_guest_jit_release(&execution_lease);
            result = -1;
        }
        execution_acquire_result.store(result, std::memory_order_release);
        execution_acquire_finished.store(true, std::memory_order_release);
        if (result != 0) return;
        auto* shadow_entry = winand_guest_jit_lease_entry(&execution_lease, entry);
        if (!shadow_entry) {
            winand_guest_jit_release(&execution_lease);
            return;
        }
        const auto function_pointer = reinterpret_cast<WaitFunction>(shadow_entry);
        function_result.store(function_pointer(), std::memory_order_release);
        winand_guest_jit_release(&execution_lease);
    });
    while (entered.load(std::memory_order_acquire) == 0 &&
           !(execution_acquire_finished.load(std::memory_order_acquire) &&
             execution_acquire_result.load(std::memory_order_acquire) != 0))
        std::this_thread::yield();
    require(execution_acquire_result.load(std::memory_order_acquire) == 0 &&
        entered.load(std::memory_order_acquire) == 1);

    std::atomic<bool> invalidation_started = false;
    std::atomic<bool> invalidation_finished = false;
    uint64_t invalidation_generation = 0;
    std::thread invalidator([&] {
        invalidation_started.store(true, std::memory_order_release);
        invalidation_generation = winand_guest_jit_invalidate(executable, length);
        invalidation_finished.store(true, std::memory_order_release);
    });
    while (!invalidation_started.load(std::memory_order_acquire))
        std::this_thread::yield();
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
    require(!invalidation_finished.load(std::memory_order_acquire));

    std::atomic<bool> acquisition_started = false;
    std::atomic<bool> acquisition_finished = false;
    int acquisition_result = 0;
    winand_guest_code_lease racing_lease{};
    std::thread acquirer([&] {
        acquisition_started.store(true, std::memory_order_release);
        do {
            winand_guest_code_identity racing_identity{};
            acquisition_result = winand_guest_jit_acquire_guest_entry(
                entry, &racing_identity, &racing_lease);
            if (acquisition_result == 0) {
                if (racing_identity.object_id != published_identity.object_id ||
                    racing_identity.backing_offset != published_identity.backing_offset ||
                    racing_identity.object_generation != published_identity.object_generation)
                    acquisition_result = -1;
                winand_guest_jit_release(&racing_lease);
                if (acquisition_result != 0) break;
                std::this_thread::yield();
            }
        } while (acquisition_result == 0);
        acquisition_finished.store(true, std::memory_order_release);
    });
    while (!acquisition_started.load(std::memory_order_acquire))
        std::this_thread::yield();
    std::this_thread::sleep_for(std::chrono::milliseconds(25));
    require(!acquisition_finished.load(std::memory_order_acquire));

    continue_execution.store(1, std::memory_order_release);
    executor.join();
    invalidator.join();
    acquirer.join();
    require(function_result.load(std::memory_order_acquire) > 0 &&
        writable[128] == 0x41 &&
        invalidation_finished.load(std::memory_order_acquire) &&
        invalidation_generation != 0 && acquisition_finished.load(std::memory_order_acquire) &&
        acquisition_result == -1 && racing_lease.opaque == nullptr);
    require(winand_guest_jit_query(entry, function_size, &identity) == -1);
    winand_guest_code_lease stale_lease{};
    require(winand_guest_jit_acquire(executable, 16, &published_identity, &stale_lease) == -1 &&
        stale_lease.opaque == nullptr);

    winand_guest_jit_release(&racing_lease);

    writable[0] = 0xcc;
    require(winand_guest_jit_publish_code(executable, length, length) != 0);
    winand_guest_code_identity replacement_identity{};
    require(winand_guest_jit_query(executable, 16, &replacement_identity) == 0 &&
        replacement_identity.object_generation != published_identity.object_generation);
    require(winand_guest_jit_acquire(executable, 16, &published_identity, &stale_lease) == -1 &&
        stale_lease.opaque == nullptr);
    winand_guest_code_lease unmap_lease{};
    require(winand_guest_jit_acquire(executable, 16, &replacement_identity, &unmap_lease) == 0);
    std::atomic<bool> unmap_started = false;
    std::atomic<bool> unmap_finished = false;
    int unmap_result = -1;
    std::thread unmapper([&] {
        unmap_started.store(true, std::memory_order_release);
        unmap_result = munmap(executable, length);
        unmap_finished.store(true, std::memory_order_release);
    });
    while (!unmap_started.load(std::memory_order_acquire))
        std::this_thread::yield();
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
    require(!unmap_finished.load(std::memory_order_acquire));
    winand_guest_jit_release(&unmap_lease);
    unmapper.join();
    require(unmap_finished.load(std::memory_order_acquire) && unmap_result == 0);

    require(munmap(writable, length) == 0);
    require(close(fd) == 0);
    winand_guest_jit_set_translator(nullptr);
}

struct ReachableDestructorObservation {
    pthread_key_t key{};
    HANDLE ready = nullptr;
    HANDLE resume = nullptr;
};

void* BIONIC_CALL exit_after_published_destructor_is_leased(void* argument) {
    auto& observation = *static_cast<ReachableDestructorObservation*>(argument);
    require(pthread_setspecific(observation.key, &observation) == 0);
    require(SetEvent(observation.ready));
    require(WaitForSingleObject(observation.resume, INFINITE) == WAIT_OBJECT_0);
    pthread_exit(nullptr);
}

void wuge_jit_lease_lives_while_pthread_destructor_is_reachable() {
    constexpr size_t length = 4096;
    auto* code = static_cast<unsigned char*>(mmap(nullptr, length,
        PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0));
    require(code != MAP_FAILED && code != nullptr);

    std::atomic<uint32_t> destructor_calls = 0;
    std::array<unsigned char, 14> destructor_code{
        0x48, 0xb8,                         // movabs rax, &destructor_calls
        0, 0, 0, 0, 0, 0, 0, 0,
        0xf0, 0xff, 0x00,                   // lock inc dword ptr [rax]
        0xc3};                               // ret
    const auto counter_address = reinterpret_cast<uintptr_t>(&destructor_calls);
    std::memcpy(destructor_code.data() + 2, &counter_address, sizeof(counter_address));
    std::memcpy(code, destructor_code.data(), destructor_code.size());
    winand_guest_jit_set_translator(wuge_any_size_jit_translator);
    require(mprotect(code, length, PROT_READ | PROT_EXEC) == 0);

    ReachableDestructorObservation observation{};
    observation.ready = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    observation.resume = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    require(observation.ready && observation.resume);
    require(pthread_key_create(&observation.key,
        reinterpret_cast<void (BIONIC_CALL *)(void*)>(code)) == 0);
    pthread_t thread{};
    require(pthread_create(&thread, nullptr,
        exit_after_published_destructor_is_leased, &observation) == 0);
    require(WaitForSingleObject(observation.ready, INFINITE) == WAIT_OBJECT_0);

    std::atomic<bool> invalidation_started = false;
    std::atomic<bool> invalidation_finished = false;
    uint64_t invalidation_generation = 0;
    std::thread invalidator([&] {
        invalidation_started.store(true, std::memory_order_release);
        invalidation_generation = winand_guest_jit_invalidate(code, length);
        invalidation_finished.store(true, std::memory_order_release);
    });
    while (!invalidation_started.load(std::memory_order_acquire))
        std::this_thread::yield();
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
    require(!invalidation_finished.load(std::memory_order_acquire));

    require(SetEvent(observation.resume));
    require(pthread_join(thread, nullptr) == 0);
    invalidator.join();
    // The key's lease kept the retired shadow alive while reachable, but
    // invalidation closed first-entry admission before the destructor ran.
    require(invalidation_finished.load(std::memory_order_acquire) &&
        invalidation_generation != 0 && destructor_calls.load(std::memory_order_acquire) == 0);
    require(pthread_key_delete(observation.key) == 0);
    require(CloseHandle(observation.ready) && CloseHandle(observation.resume));

    require(mprotect(code, length, PROT_READ | PROT_EXEC) == 0);
    ReachableDestructorObservation deleted_key_observation{};
    deleted_key_observation.ready = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    deleted_key_observation.resume = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    require(deleted_key_observation.ready && deleted_key_observation.resume);
    require(pthread_key_create(&deleted_key_observation.key,
        reinterpret_cast<void (BIONIC_CALL *)(void*)>(code)) == 0);
    pthread_t deleted_key_thread{};
    require(pthread_create(&deleted_key_thread, nullptr,
        exit_after_published_destructor_is_leased, &deleted_key_observation) == 0);
    require(WaitForSingleObject(deleted_key_observation.ready, INFINITE) == WAIT_OBJECT_0);

    std::atomic<bool> deleted_key_invalidation_started = false;
    std::atomic<bool> deleted_key_invalidation_finished = false;
    uint64_t deleted_key_invalidation_generation = 0;
    std::thread deleted_key_invalidator([&] {
        deleted_key_invalidation_started.store(true, std::memory_order_release);
        deleted_key_invalidation_generation = winand_guest_jit_invalidate(code, length);
        deleted_key_invalidation_finished.store(true, std::memory_order_release);
    });
    while (!deleted_key_invalidation_started.load(std::memory_order_acquire))
        std::this_thread::yield();
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
    require(!deleted_key_invalidation_finished.load(std::memory_order_acquire));
    require(pthread_key_delete(deleted_key_observation.key) == 0);
    deleted_key_invalidator.join();
    require(deleted_key_invalidation_finished.load(std::memory_order_acquire) &&
        deleted_key_invalidation_generation != 0);
    require(SetEvent(deleted_key_observation.resume));
    require(pthread_join(deleted_key_thread, nullptr) == 0);
    require(destructor_calls.load(std::memory_order_acquire) == 0);
    require(CloseHandle(deleted_key_observation.ready) &&
        CloseHandle(deleted_key_observation.resume));
    require(munmap(code, length) == 0);
    winand_guest_jit_set_translator(nullptr);
}

void wuge_map_32bit_returns_an_address_below_4gb() {
    constexpr size_t length = 4096;
    constexpr int map_32bit = 0x40;
    auto* mapping = static_cast<unsigned char*>(mmap(nullptr, length,
        PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | map_32bit, -1, 0));
    require(mapping != MAP_FAILED && mapping != nullptr);
    const auto begin = reinterpret_cast<uintptr_t>(mapping);
    constexpr uintptr_t limit = uintptr_t{4} * 1024 * 1024 * 1024;
    require(begin < limit && length <= limit - begin);
    require(munmap(mapping, length) == 0);
}

void wuge_mprotect_publishes_translated_code() {
    constexpr size_t length = 4096;
    auto* code = static_cast<unsigned char*>(mmap(nullptr, length,
        PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0));
    require(code != MAP_FAILED && code != nullptr);
    code[0] = 0xcc;
    code[1] = 0xc3;

    const int calls_before = jit_translation_hook_calls;
    winand_guest_jit_set_translator(wuge_mprotect_mutating_failure_jit_translator);
    require(mprotect(code, length, PROT_READ | PROT_EXEC) == -1);
    require(code[0] == 0xcc);
    MEMORY_BASIC_INFORMATION protection{};
    require(VirtualQuery(code, &protection, sizeof(protection)) != 0 &&
        protection.Protect == PAGE_READWRITE);

    winand_guest_jit_set_translator(wuge_mprotect_jit_translator);
    require(mprotect(code, length, PROT_READ | PROT_WRITE | PROT_EXEC) == -1);
    require(jit_translation_hook_calls == calls_before && code[0] == 0xcc);
    require(mprotect(code, length, PROT_READ | PROT_EXEC) == 0);
    require(jit_translation_hook_calls == calls_before + 1 && code[0] == 0xcc);

    winand_guest_code_identity identity{};
    require(winand_guest_jit_query(code, length, &identity) == 0);
    require(identity.object_id != 0 && identity.object_generation != 0);
    require(VirtualQuery(code, &protection, sizeof(protection)) != 0 &&
        protection.Protect == PAGE_READONLY);
    const auto published_generation = identity.object_generation;
    require(mprotect(code, length, PROT_READ | PROT_EXEC) == 0);
    require(jit_translation_hook_calls == calls_before + 1);
    require(winand_guest_jit_query(code, length, &identity) == 0 &&
        identity.object_generation == published_generation);
    require(VirtualQuery(code, &protection, sizeof(protection)) != 0 &&
        protection.Protect == PAGE_READONLY);
    winand_guest_code_lease lease{};
    require(winand_guest_jit_acquire(code, length, &identity, &lease) == 0);
    auto* shadow_entry = winand_guest_jit_lease_entry(&lease, code);
    require(shadow_entry != nullptr && shadow_entry != code);
    uintptr_t guest_pc = 0;
    uintptr_t shadow_offset = 0;
    uint64_t source_object = 0;
    uint64_t source_offset = 0;
    uint64_t source_generation = 0;
    require(winand_guest_pc_for_shadow(reinterpret_cast<uintptr_t>(shadow_entry) + 1,
                                       &guest_pc, &shadow_offset));
    require(guest_pc == reinterpret_cast<uintptr_t>(code) + 1 && shadow_offset == 1);
    require(winand_guest_shadow_location_for_pc(
        reinterpret_cast<uintptr_t>(shadow_entry) + 1, &guest_pc, &source_object,
        &source_offset, &source_generation, &shadow_offset));
    require(guest_pc == reinterpret_cast<uintptr_t>(code) + 1 &&
        source_object == identity.object_id && source_offset == identity.backing_offset + 1 &&
        source_generation == identity.object_generation && shadow_offset == 1);
    require(winand_is_guest_code_range(reinterpret_cast<uintptr_t>(shadow_entry) + 1, 1));
    char shadow_description[256]{};
    require(winand_describe_guest_address(reinterpret_cast<uintptr_t>(shadow_entry) + 1,
                                          shadow_description, sizeof(shadow_description)) > 0);
    require(std::string_view(shadow_description).find("shadow+0x1") != std::string_view::npos);
    reinterpret_cast<void (*)()>(shadow_entry)();
    winand_guest_jit_release(&lease);

    require(winand_guest_jit_invalidate(code, length) != 0);
    require(VirtualQuery(code, &protection, sizeof(protection)) != 0 &&
        protection.Protect == PAGE_READONLY);
    require(winand_guest_jit_query(code, length, &identity) == -1);
    require(!winand_guest_pc_for_shadow(reinterpret_cast<uintptr_t>(shadow_entry) + 1,
                                        &guest_pc, &shadow_offset));
    require(mprotect(code, length, PROT_READ | PROT_EXEC) == 0);
    require(jit_translation_hook_calls == calls_before + 2);
    require(winand_guest_jit_query(code, length, &identity) == 0 &&
        identity.object_generation != published_generation);
    require(VirtualQuery(code, &protection, sizeof(protection)) != 0 &&
        protection.Protect == PAGE_READONLY);

    winand_guest_jit_set_translator(nullptr);
    require(munmap(code, length) == 0);
}

void wuge_shadow_pc_maps_thunk_to_guest_site() {
    // Allocate a fake "thunk" buffer and a fake guest site inside a real
    // executable guest mapping so describe can resolve the image path.
    constexpr size_t length = 8192;
    void* code = mmap(nullptr, length, PROT_READ | PROT_WRITE | PROT_EXEC,
                      MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    require(code != MAP_FAILED && code != nullptr);
    require(winand_register_guest_thunk_range(code, 64, reinterpret_cast<uintptr_t>(code) + 0x100) == 0);
    // Duplicate registration is rejected.
    require(winand_register_guest_thunk_range(code, 64, reinterpret_cast<uintptr_t>(code)) == -1);

    uintptr_t guest_pc = 0, thunk_offset = 0;
    require(winand_guest_pc_for_shadow(reinterpret_cast<uintptr_t>(code) + 9, &guest_pc, &thunk_offset));
    require(guest_pc == reinterpret_cast<uintptr_t>(code) + 0x100);
    require(thunk_offset == 9);
    require(!winand_guest_pc_for_shadow(reinterpret_cast<uintptr_t>(code) + 64, &guest_pc, &thunk_offset));

    auto* pending_thunk = static_cast<unsigned char*>(code) + 0x200;
    auto* owner_shadow = static_cast<unsigned char*>(code) + 0x1000;
    const auto pending_guest_pc = reinterpret_cast<uintptr_t>(code) + 0x300;
    require(winand_register_guest_shadow_thunk_range(
        pending_thunk, 32, pending_guest_pc, owner_shadow) == 0);
    require(!winand_guest_pc_for_shadow(
        reinterpret_cast<uintptr_t>(pending_thunk) + 7, &guest_pc, &thunk_offset));
    require(!winand_is_guest_shadow_thunk_for_owner(
        reinterpret_cast<uintptr_t>(pending_thunk) + 7, owner_shadow));
    require(winand_guest_shadow_thunk_registered_for_owner(
        reinterpret_cast<uintptr_t>(pending_thunk) + 7, owner_shadow));
    require(!winand_guest_shadow_thunk_registered_for_owner(
        reinterpret_cast<uintptr_t>(pending_thunk) + 7,
        static_cast<unsigned char*>(owner_shadow) + 0x100));
    require(winand_register_guest_shadow_range(owner_shadow, 64,
        pending_guest_pc, 0, 0, 0) == 0);
    require(!winand_guest_shadow_location_for_pc(
        reinterpret_cast<uintptr_t>(owner_shadow) + 4, &guest_pc,
        nullptr, nullptr, nullptr, nullptr));
    require(winand_activate_guest_shadow_range(owner_shadow, 64));
    require(winand_guest_shadow_location_for_pc(
        reinterpret_cast<uintptr_t>(owner_shadow) + 4, &guest_pc,
        nullptr, nullptr, nullptr, nullptr));
    require(guest_pc == pending_guest_pc + 4);
    require(winand_guest_pc_for_shadow(
        reinterpret_cast<uintptr_t>(pending_thunk) + 7, &guest_pc, &thunk_offset));
    require(guest_pc == pending_guest_pc && thunk_offset == 7);
    require(winand_is_guest_shadow_thunk_for_owner(
        reinterpret_cast<uintptr_t>(pending_thunk) + 7, owner_shadow));
    require(winand_guest_shadow_thunk_registered_for_owner(
        reinterpret_cast<uintptr_t>(pending_thunk) + 7, owner_shadow));
    require(!winand_is_guest_shadow_thunk_for_owner(
        reinterpret_cast<uintptr_t>(pending_thunk) + 7,
        static_cast<unsigned char*>(owner_shadow) + 0x100));
    winand_unregister_guest_shadow_range(owner_shadow, 64);
    require(!winand_is_guest_shadow_thunk_for_owner(
        reinterpret_cast<uintptr_t>(pending_thunk) + 7, owner_shadow));
    require(!winand_guest_shadow_thunk_registered_for_owner(
        reinterpret_cast<uintptr_t>(pending_thunk) + 7, owner_shadow));
    require(!winand_guest_pc_for_shadow(
        reinterpret_cast<uintptr_t>(pending_thunk) + 7, &guest_pc, &thunk_offset));

    auto* failed_thunk = static_cast<unsigned char*>(code) + 0x280;
    auto* failed_owner = static_cast<unsigned char*>(code) + 0x1200;
    require(winand_register_guest_shadow_thunk_range(failed_thunk, 32,
        pending_guest_pc, failed_owner) == 0);
    require(!winand_guest_pc_for_shadow(
        reinterpret_cast<uintptr_t>(failed_thunk), &guest_pc, &thunk_offset));
    winand_unregister_guest_shadow_range(failed_owner, 64);
    require(!winand_guest_pc_for_shadow(
        reinterpret_cast<uintptr_t>(failed_thunk), &guest_pc, &thunk_offset));

    char description[256]{};
    const int written = winand_describe_guest_address(
        reinterpret_cast<uintptr_t>(code) + 9, description, sizeof(description));
    require(written > 0);
    require(std::string_view(description).find("(thunk+0x9)") != std::string_view::npos);

    winand_unregister_guest_thunk_range(code, 64);
    require(!winand_guest_pc_for_shadow(reinterpret_cast<uintptr_t>(code) + 9, &guest_pc, &thunk_offset));
    require(munmap(code, length) == 0);

    // Framework restore can stage tens of thousands of owner-bound thunks.
    // Registration, activation, and PC lookup must use ordered indexes rather
    // than rescanning every previously registered thunk on each insertion.
    constexpr size_t bulk_length = 1024 * 1024;
    constexpr size_t thunk_count = 4096;
    constexpr size_t thunk_stride = 16;
    auto* bulk = static_cast<unsigned char*>(mmap(nullptr, bulk_length,
        PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0));
    require(bulk != MAP_FAILED && bulk != nullptr);
    auto* const bulk_owner = bulk + 0x80000;
    const auto bulk_guest = reinterpret_cast<uintptr_t>(bulk + 0x40000);
    for (size_t index = 0; index < thunk_count; ++index) {
        require(winand_register_guest_shadow_thunk_range(
            bulk + index * thunk_stride, 8, bulk_guest + index, bulk_owner) == 0);
    }
    require(winand_register_guest_shadow_range(bulk_owner, 4096,
        bulk_guest, 0, 0, 0) == 0);
    require(winand_activate_guest_shadow_range(bulk_owner, 4096));
    const auto selected = thunk_count / 2;
    require(winand_guest_pc_for_shadow(
        reinterpret_cast<uintptr_t>(bulk + selected * thunk_stride + 3),
        &guest_pc, &thunk_offset));
    require(guest_pc == bulk_guest + selected && thunk_offset == 3);
    winand_unregister_guest_shadow_range(bulk_owner, 4096);
    require(!winand_guest_pc_for_shadow(
        reinterpret_cast<uintptr_t>(bulk + selected * thunk_stride + 3),
        &guest_pc, &thunk_offset));
    require(munmap(bulk, bulk_length) == 0);
}

void wuge_shadow_pc_map_reconstructs_expanded_source_offsets() {
    unsigned char source[4]{};
    auto* shadow = static_cast<unsigned char*>(VirtualAlloc(nullptr, 4096,
        MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE));
    require(shadow != nullptr);
    constexpr winand_guest_pc_map_entry map[]{
        {0, 2, 0, 2, 1, 0},
        {2, 2, 2, 1, 0, 0},
        {4, 5, 3, 0, 0, 1},
        {9, 1, 3, 1, 1, 0},
    };
    const auto guest_begin = reinterpret_cast<uintptr_t>(source);
    constexpr winand_guest_pc_map_entry invalid_continuation[]{
        {0, 1, 5, 0, 0, 1},
    };
    require(winand_register_guest_shadow_range_mapped(shadow, 1, guest_begin,
        sizeof(source), 0, 0, 0, invalid_continuation,
        ARRAYSIZE(invalid_continuation)) != 0);
    require(winand_register_guest_shadow_range_mapped(shadow, 10, guest_begin,
        sizeof(source), 0, 0, 0, map, ARRAYSIZE(map)) == 0);
    require(winand_activate_guest_shadow_range(shadow, 10));

    uintptr_t guest_pc = 0;
    uintptr_t translated_offset = 0;
    require(winand_guest_pc_for_shadow(reinterpret_cast<uintptr_t>(shadow) + 3,
        &guest_pc, &translated_offset));
    require(guest_pc == guest_begin + 2 && translated_offset == 3);
    require(winand_guest_pc_for_shadow(reinterpret_cast<uintptr_t>(shadow) + 5,
        &guest_pc, &translated_offset));
    require(guest_pc == guest_begin + 3 && translated_offset == 5);
    require(winand_guest_shadow_location_for_pc(
        reinterpret_cast<uintptr_t>(shadow) + 9, &guest_pc, nullptr,
        nullptr, nullptr, &translated_offset));
    require(guest_pc == guest_begin + 3 && translated_offset == 9);

    winand_unregister_guest_shadow_range(shadow, 10);
    require(!winand_guest_pc_for_shadow(reinterpret_cast<uintptr_t>(shadow) + 3,
        &guest_pc, &translated_offset));
    require(VirtualFree(shadow, 0, MEM_RELEASE));
}

void guest_mprotect_can_install_a_guard_below_the_windows_stack_guard() {
    pthread_attr_t attr{};
    require(pthread_getattr_np(pthread_self(), &attr) == 0);
    void* base = nullptr;
    size_t stack_size = 0;
    size_t guard_size = 0;
    require(pthread_attr_getstack(&attr, &base, &stack_size) == 0);
    require(pthread_attr_getguardsize(&attr, &guard_size) == 0);
    SYSTEM_INFO system{};
    GetSystemInfo(&system);
    const size_t page = system.dwPageSize;
    require(stack_size > guard_size + page);
    auto* target = static_cast<char*>(base) + guard_size;

    const int protected_result = mprotect(target, page, PROT_NONE);
    MEMORY_BASIC_INFORMATION region{};
    const auto queried = VirtualQuery(target, &region, sizeof(region));
    const int restored = mprotect(target, page, PROT_READ | PROT_WRITE);

    require(protected_result == 0 && queried && region.State == MEM_COMMIT);
    require(region.Protect == PAGE_NOACCESS && restored == 0);
    require(VirtualFree(target, page, MEM_DECOMMIT));
}

void guest_assert_exits_without_a_dialog() {
    wchar_t executable[32768];
    const DWORD length = GetModuleFileNameW(nullptr, executable, ARRAYSIZE(executable));
    require(length > 0 && length < ARRAYSIZE(executable));
    std::wstring command = L"\"" + std::wstring(executable, length) + L"\" --assert-child";
    STARTUPINFOW startup{};
    startup.cb = sizeof(startup);
    PROCESS_INFORMATION process{};

    require(CreateProcessW(executable, command.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW,
                           nullptr, nullptr, &startup, &process));
    const DWORD wait = WaitForSingleObject(process.hProcess, 5000);
    if (wait != WAIT_OBJECT_0) TerminateProcess(process.hProcess, 1);
    DWORD exit_code = 0;
    const BOOL read = GetExitCodeProcess(process.hProcess, &exit_code);
    CloseHandle(process.hThread);
    CloseHandle(process.hProcess);

    require(wait == WAIT_OBJECT_0 && read && exit_code == 134);
}

static void guest_pthread_guard_size_round_trips_without_rounding() {
    // Arrange
    pthread_attr_t attr{};
    require(pthread_attr_init(&attr) == 0);
    size_t guard = 0;

    // Act
    const int custom = pthread_attr_setguardsize(&attr, 4097);
    const int read_custom = pthread_attr_getguardsize(&attr, &guard);

    // Assert
    require(custom == 0 && read_custom == 0 && guard == 4097);
    require(pthread_attr_setguardsize(&attr, 0) == 0);
    require(pthread_attr_getguardsize(&attr, &guard) == 0 && guard == 0);
    require(pthread_attr_destroy(&attr) == 0);
}

int main(int argc, char** argv) {
    _set_error_mode(_OUT_TO_STDERR);
    _set_abort_behavior(0, _WRITE_ABORT_MSG | _CALL_REPORTFAULT);
    if (argc == 2 && std::string_view(argv[1]) == "--assert-child") __assert2(__FILE__, __LINE__, __func__, "intentional test failure");
    if (argc == 2 && std::string_view(argv[1]) == "--pthread-barrier") {
        barrier_releases_all_participants_each_round();
        return 0;
    }
    if (argc == 2 && std::string_view(argv[1]) == "--wuge-jit-identity") {
        wuge_gate_rejects_entry_after_retirement();
        wuge_fixed_mapping_transition_advances_generation();
        wuge_mremap_shrink_retires_removed_published_tail();
        wuge_partial_munmap_retires_exact_shared_backing_range();
        wuge_jit_publication_requires_a_translator();
        wuge_jit_publication_seals_partial_boundary_pages();
        wuge_jit_publication_invalidates_executable_aliases();
        wuge_ashmem_views_share_backing_identity();
        wuge_guest_write_fault_invalidates_and_resumes();
        wuge_host_write_fault_waits_for_concurrent_retirement();
        wuge_jit_publication_translates_only_instruction_prefix();
        wuge_static_image_function_registration_is_batched();
        wuge_static_image_code_uses_generation_leases();
        wuge_nested_guest_calls_keep_distinct_generations_leased();
        wuge_guest_call_return_resolves_guest_pc_in_caller_generation();
        wuge_jit_partial_invalidation_preserves_unaffected_ranges();
        wuge_jit_execution_leases_drain_before_invalidation();
        wuge_jit_lease_lives_while_pthread_destructor_is_reachable();
        wuge_guest_signal_callback_uses_generation_dispatch();
        wuge_pthread_guest_start_uses_generation_dispatch();
        wuge_typed_callback_adapter_dispatches_and_fails_closed();
        wuge_libc_comparators_use_generation_dispatch();
        wuge_signal_redirect_transfers_to_target_generation();
        wuge_shadow_fault_reports_guest_pc_and_resumes_shadow();
        wuge_shadow_int3_delivers_sigtrap_and_resumes_after_instruction();
        wuge_shadow_pc_map_reconstructs_expanded_source_offsets();
        wuge_map_32bit_returns_an_address_below_4gb();
        wuge_mprotect_publishes_translated_code();
        wuge_skips_unmapped_pthread_key_destructor();
        return 0;
    }
#ifdef _DEBUG
    _CrtSetReportMode(_CRT_ASSERT, _CRTDBG_MODE_DEBUG);
#endif
    guest_signal_mask_defers_software_delivery_until_unblocked();
    directed_signals_wake_a_guest_thread_waiting_with_sigwaitinfo();
    guest_signal_handler_runs_on_its_registered_alternate_stack();
    wuge_guest_signal_callback_uses_generation_dispatch();
    wuge_pthread_guest_start_uses_generation_dispatch();
    wuge_typed_callback_adapter_dispatches_and_fails_closed();
    wuge_libc_comparators_use_generation_dispatch();
    wuge_signal_redirect_transfers_to_target_generation();
    guest_membarrier_requires_private_registration();
    guest_syscall_dispatch_wakes_futex_waiters_and_reports_errors();
    guest_futex_requeues_waiters_to_the_target_word();
    guest_resource_queries_report_windows_cpu_time_and_identity();
    guest_calendar_formats_time_zone_from_android_tm();
    guest_thread_attributes_report_windows_stack_and_identity();
    guest_pthread_guard_size_round_trips_without_rounding();
    guest_cpu_clocks_report_live_thread_and_process_time();
    unavailable_linux_process_operations_report_enosys();
    guest_signal_sets_cover_the_android_signal_number_range();
    guest_gettimeofday_reports_unix_seconds_and_microseconds();
    guest_system_queries_report_host_page_and_thread_identity();
    guest_pthread_reports_and_validates_scheduling_policy();
    guest_affinity_round_trips_on_single_group_hosts();
    guest_resource_limits_report_descriptor_and_stack_bounds();
    guest_calendar_round_trips_and_keeps_precise_differences();
    guest_strptime_parses_calendar_and_numeric_zone();
    guest_signal_preserves_previous_disposition();
    guest_sigqueue_preserves_realtime_payload_order();
    guest_arch_prctl_updates_guest_owned_segment_bases();
    translated_guest_gs_keeps_windows_teb();
    translated_guest_gs_base_survives_scope_boundaries();
    wuge_teb_anchor_is_per_thread_and_tracks_guest_bases();
    wuge_exec_generation_tracks_executable_mappings();
    wuge_gate_rejects_entry_after_retirement();
    wuge_fixed_mapping_transition_advances_generation();
    wuge_mremap_shrink_retires_removed_published_tail();
    wuge_partial_munmap_retires_exact_shared_backing_range();
    wuge_jit_publication_requires_a_translator();
    wuge_jit_publication_seals_partial_boundary_pages();
    wuge_jit_publication_invalidates_executable_aliases();
    wuge_ashmem_views_share_backing_identity();
    wuge_guest_write_fault_invalidates_and_resumes();
    wuge_host_write_fault_waits_for_concurrent_retirement();
    wuge_jit_publication_translates_only_instruction_prefix();
    wuge_static_image_function_registration_is_batched();
    wuge_static_image_code_uses_generation_leases();
    wuge_jit_partial_invalidation_preserves_unaffected_ranges();
    wuge_jit_execution_leases_drain_before_invalidation();
    wuge_shadow_fault_reports_guest_pc_and_resumes_shadow();
    wuge_map_32bit_returns_an_address_below_4gb();
    wuge_mprotect_publishes_translated_code();
    wuge_shadow_pc_maps_thunk_to_guest_site();
    wuge_shadow_pc_map_reconstructs_expanded_source_offsets();
    translated_gs_threads_start_with_an_independent_base();
    guest_mprotect_can_install_a_guard_below_the_windows_stack_guard();
    guest_assert_exits_without_a_dialog();
    recursive_mutex_tracks_lock_depth();
    errorcheck_mutex_rejects_invalid_operations();
    mutex_serializes_concurrent_updates();
    condition_broadcast_releases_waiters();
    once_publishes_initialization_to_each_caller();
    barrier_releases_all_participants_each_round();
    spinlock_trylock_reports_contention();
    pthread_join_returns_guest_callback_result();
    pthread_detach_prevents_joining_a_running_thread();
    pthread_exit_runs_key_destructors_before_join();
    recreated_pthread_key_does_not_reuse_the_old_value();
    rwlock_allows_concurrent_readers_and_excludes_writers();
    rwlock_serializes_contending_writers();
    timed_mutex_returns_timeout_while_another_thread_holds_it();
    timed_condition_reacquires_mutex_before_returning();
    timed_rwlock_removes_expired_writer_from_queue();
    semaphore_posts_publish_data_to_waiters();
    semaphore_reports_timeouts_and_overflow();
    nanosleep_waits_through_requested_monotonic_interval();
    clock_nanosleep_returns_status_without_changing_errno();
    run_string_tests();
    run_bionic_full_tests();
    run_bionic_zero_tests();
    run_vfs_path_tests();
    run_fcntl_lock_tests();
    run_vfs_io_tests();
}
