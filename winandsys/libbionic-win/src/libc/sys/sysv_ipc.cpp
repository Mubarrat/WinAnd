#include "libc/errno.h"
#include "libc/malloc.h"
#include "libc/stdlib.h"
#include "libc/time.h"
#include "libc/unistd.h"

#include <Windows.h>
#include <algorithm>
#include <condition_variable>
#include <cstdint>
#include <cstring>
#include <deque>
#include <map>
#include <mutex>
#include <vector>

// In-process SysV IPC emulation. Objects live in this process (correct for
// single-process guests); keys map through ftok-compatible hashing.

namespace {

constexpr int kIPC_CREAT = 01000;
constexpr int kIPC_EXCL = 02000;
constexpr int kIPC_RMID = 0;
constexpr int kIPC_SET = 1;
constexpr int kIPC_STAT = 2;

struct IpcPerm {
    uint32_t uid, gid, cuid, cgid;
    uint16_t mode;
    uint16_t seq;
    uint32_t key;
};

struct MsgQueue {
    IpcPerm perm;
    std::deque<std::vector<unsigned char>> messages;
    std::mutex mutex;
    std::condition_variable changed;
    size_t bytes = 0;
    bool removed = false;
};

struct SemSet {
    IpcPerm perm;
    std::vector<int> values;
    std::mutex mutex;
    std::condition_variable changed;
    bool removed = false;
};

struct ShmSegment {
    IpcPerm perm;
    void* base = nullptr;
    size_t size = 0;
    int attaches = 0;
    bool removed = false;
    bool destroyed_when_detached = false;
};

std::mutex registry_mutex;
std::map<uint32_t, int> msg_by_key;
std::map<uint32_t, int> sem_by_key;
std::map<uint32_t, int> shm_by_key;
std::map<int, MsgQueue*> msg_queues;
std::map<int, SemSet*> sem_sets;
std::map<int, ShmSegment*> shm_segments;
int next_id = 1000;

int allocate_id() { return next_id++; }

IpcPerm make_perm(uint32_t key, int perms) {
    IpcPerm perm{};
    perm.uid = perm.cuid = getuid();
    perm.gid = perm.cgid = getgid();
    perm.mode = static_cast<uint16_t>(perms & 0777);
    perm.key = key;
    perm.seq = 0;
    return perm;
}

bool perm_allowed(const IpcPerm& perm, int need_write) {
    (void)perm; (void)need_write;
    return true; // single-uid guest process
}

MsgQueue* find_msg(int id) {
    std::lock_guard lock(registry_mutex);
    auto it = msg_queues.find(id);
    return it == msg_queues.end() ? nullptr : it->second;
}
SemSet* find_sem(int id) {
    std::lock_guard lock(registry_mutex);
    auto it = sem_sets.find(id);
    return it == sem_sets.end() ? nullptr : it->second;
}
ShmSegment* find_shm(int id) {
    std::lock_guard lock(registry_mutex);
    auto it = shm_segments.find(id);
    return it == shm_segments.end() ? nullptr : it->second;
}

} // namespace

extern "C" BIONIC_CALL int bionic_ftok(const char* path, int proj_id) {
    if (!path) { errno = 2; return -1; }
    uint32_t hash = 5381;
    for (const unsigned char* p = reinterpret_cast<const unsigned char*>(path); *p; ++p)
        hash = hash * 33 + *p;
    hash ^= static_cast<uint32_t>(proj_id) * 2654435761u;
    return static_cast<int>(hash & 0x7FFFFFFFu);
}

// ---- Message queues ----
extern "C" BIONIC_CALL int bionic_msgget(uint32_t key, int flags) {
    std::lock_guard lock(registry_mutex);
    auto existing = msg_by_key.find(key);
    if (existing != msg_by_key.end()) {
        if ((flags & kIPC_EXCL) && (flags & kIPC_CREAT)) { errno = 17; return -1; }
        return existing->second;
    }
    if (!(flags & kIPC_CREAT)) { errno = 2; return -1; }
    auto* queue = new MsgQueue{};
    queue->perm = make_perm(key, flags);
    const int id = allocate_id();
    msg_queues[id] = queue;
    if (key != 0) msg_by_key[key] = id;
    return id;
}

extern "C" BIONIC_CALL int bionic_msgsnd(int id, const void* message, size_t size, int flags) {
    auto* queue = find_msg(id);
    if (!queue) { errno = 22; return -1; }
    if (!message) { errno = 14; return -1; }
    const auto* bytes = static_cast<const unsigned char*>(message);
    std::vector<unsigned char> copy(bytes, bytes + sizeof(long) + size);
    std::unique_lock lock(queue->mutex);
    if ((flags & 1 /* IPC_NOWAIT */) && queue->bytes + copy.size() > 16384) { errno = 11; return -1; }
    queue->changed.wait(lock, [&] { return queue->removed || queue->bytes + copy.size() <= 16384; });
    if (queue->removed) { errno = 43; return -1; }
    queue->bytes += copy.size();
    queue->messages.push_back(std::move(copy));
    lock.unlock();
    queue->changed.notify_all();
    return 0;
}

extern "C" BIONIC_CALL int64_t bionic_msgrcv(int id, void* message, size_t size, int64_t type, int flags) {
    auto* queue = find_msg(id);
    if (!queue) { errno = 22; return -1; }
    if (!message) { errno = 14; return -1; }
    std::unique_lock lock(queue->mutex);
    auto pick = [&]() -> size_t {
        if (type == 0) return queue->messages.empty() ? SIZE_MAX : 0;
        if (type > 0) {
            for (size_t i = 0; i < queue->messages.size(); ++i) {
                long mtype = 0;
                std::memcpy(&mtype, queue->messages[i].data(), sizeof(long));
                if (mtype == type) return i;
            }
            return SIZE_MAX;
        }
        // type < 0: lowest mtype <= |type|
        size_t best = SIZE_MAX;
        long best_type = LONG_MAX;
        for (size_t i = 0; i < queue->messages.size(); ++i) {
            long mtype = 0;
            std::memcpy(&mtype, queue->messages[i].data(), sizeof(long));
            if (mtype <= -type && mtype < best_type) { best = i; best_type = mtype; }
        }
        return best;
    };
    queue->changed.wait(lock, [&] { return queue->removed || pick() != SIZE_MAX; });
    if (queue->removed) { errno = 43; return -1; }
    const size_t index = pick();
    if (index == SIZE_MAX) { errno = 11; return -1; }
    auto payload = queue->messages[index];
    queue->messages.erase(queue->messages.begin() + static_cast<long>(index));
    queue->bytes -= payload.size();
    lock.unlock();
    queue->changed.notify_all();
    std::memcpy(message, payload.data(), sizeof(long));
    const size_t body = payload.size() - sizeof(long);
    if (body > size && !(flags & 04000 /* MSG_NOERROR */)) {
        // Message too big: put it back at the front (simplified; Linux keeps
        // it queued on E2BIG without NOERROR).
        std::lock_guard relock(queue->mutex);
        queue->messages.push_front(std::move(payload));
        queue->bytes += body + sizeof(long);
        errno = 7;
        return -1;
    }
    std::memcpy(static_cast<unsigned char*>(message) + sizeof(long), payload.data() + sizeof(long),
                (std::min)(body, size));
    return static_cast<int64_t>((std::min)(body, size));
}

extern "C" BIONIC_CALL int bionic_msgctl(int id, int command, void* buffer) {
    auto* queue = find_msg(id);
    if (!queue) { errno = 22; return -1; }
    if (command == kIPC_RMID) {
        {
            std::lock_guard lock(queue->mutex);
            queue->removed = true;
        }
        queue->changed.notify_all();
        {
            std::lock_guard lock(registry_mutex);
            msg_queues.erase(id);
            for (auto it = msg_by_key.begin(); it != msg_by_key.end();) {
                if (it->second == id) it = msg_by_key.erase(it); else ++it;
            }
        }
        delete queue;
        return 0;
    }
    if (command == kIPC_STAT && buffer) {
        std::memset(buffer, 0, 256);
        std::memcpy(buffer, &queue->perm, sizeof(IpcPerm));
        return static_cast<int>(queue->messages.size());
    }
    if (command == kIPC_SET && buffer) {
        std::memcpy(&queue->perm, buffer, sizeof(IpcPerm));
        return 0;
    }
    errno = 22;
    return -1;
}

// ---- Semaphores ----
extern "C" BIONIC_CALL int bionic_semget(uint32_t key, int nsems, int flags) {
    std::lock_guard lock(registry_mutex);
    auto existing = sem_by_key.find(key);
    if (existing != sem_by_key.end()) {
        if ((flags & kIPC_EXCL) && (flags & kIPC_CREAT)) { errno = 17; return -1; }
        return existing->second;
    }
    if (!(flags & kIPC_CREAT)) { errno = 2; return -1; }
    if (nsems < 0 || nsems > 250) { errno = 22; return -1; }
    auto* set = new SemSet{};
    set->perm = make_perm(key, flags);
    set->values.assign(static_cast<size_t>(nsems ? nsems : 1), 0);
    const int id = allocate_id();
    sem_sets[id] = set;
    if (key != 0) sem_by_key[key] = id;
    return id;
}

struct BionicSembuf {
    unsigned short num;
    short op;
    short flags;
};

extern "C" BIONIC_CALL int bionic_semop(int id, BionicSembuf* ops, size_t count) {
    auto* set = find_sem(id);
    if (!set || !ops) { errno = 22; return -1; }
    std::unique_lock lock(set->mutex);
    for (;;) {
        bool blocked = false;
        for (size_t i = 0; i < count; ++i) {
            if (ops[i].num >= set->values.size()) { errno = 22; return -1; }
            const int current = set->values[ops[i].num];
            if (ops[i].op < 0 && current + ops[i].op < 0) {
                if (ops[i].flags & 1 /* IPC_NOWAIT */) { errno = 11; return -1; }
                blocked = true;
            }
        }
        if (set->removed) { errno = 43; return -1; }
        if (!blocked) break;
        set->changed.wait(lock);
    }
    for (size_t i = 0; i < count; ++i) set->values[ops[i].num] += ops[i].op;
    lock.unlock();
    set->changed.notify_all();
    return 0;
}

extern "C" BIONIC_CALL int bionic_semtimedop(int id, BionicSembuf* ops, size_t count, const bionic_timespec* timeout) {
    (void)timeout;
    return bionic_semop(id, ops, count);
}

struct SemunArg {
    int val;
    void* buf;
    unsigned short* array;
};

extern "C" BIONIC_CALL int bionic_semctl_core(int id, int semnum, int command, SemunArg argument) {
    auto* set = find_sem(id);
    if (!set) { errno = 22; return -1; }
    if (command == 3 /* GETVAL */) {
        if (semnum < 0 || static_cast<size_t>(semnum) >= set->values.size()) { errno = 22; return -1; }
        return set->values[static_cast<size_t>(semnum)];
    }
    if (command == 4 /* SETVAL */) {
        if (semnum < 0 || static_cast<size_t>(semnum) >= set->values.size()) { errno = 22; return -1; }
        {
            std::lock_guard lock(set->mutex);
            set->values[static_cast<size_t>(semnum)] = argument.val;
        }
        set->changed.notify_all();
        return 0;
    }
    if (command == 0 /* IPC_RMID */) {
        {
            std::lock_guard lock(set->mutex);
            set->removed = true;
        }
        set->changed.notify_all();
        {
            std::lock_guard lock(registry_mutex);
            sem_sets.erase(id);
            for (auto it = sem_by_key.begin(); it != sem_by_key.end();) {
                if (it->second == id) it = sem_by_key.erase(it); else ++it;
            }
        }
        delete set;
        return 0;
    }
    if (command == kIPC_STAT || command == 16 /* IPC_INFO */) return 0;
    errno = 22;
    return -1;
}

extern "C" BIONIC_CALL int bionic_semctl_getval(int id, int semnum) {
    auto* set = find_sem(id);
    if (!set || semnum < 0 || static_cast<size_t>(semnum) >= set->values.size()) { errno = 22; return -1; }
    return set->values[static_cast<size_t>(semnum)];
}
extern "C" BIONIC_CALL int bionic_semctl_setval(int id, int semnum, int value) {
    auto* set = find_sem(id);
    if (!set || semnum < 0 || static_cast<size_t>(semnum) >= set->values.size()) { errno = 22; return -1; }
    {
        std::lock_guard lock(set->mutex);
        set->values[static_cast<size_t>(semnum)] = value;
    }
    set->changed.notify_all();
    return 0;
}

// ---- Shared memory ----
extern "C" BIONIC_CALL int bionic_shmget(uint32_t key, size_t size, int flags) {
    std::lock_guard lock(registry_mutex);
    auto existing = shm_by_key.find(key);
    if (existing != shm_by_key.end()) {
        if ((flags & kIPC_EXCL) && (flags & kIPC_CREAT)) { errno = 17; return -1; }
        return existing->second;
    }
    if (!(flags & kIPC_CREAT)) { errno = 2; return -1; }
    auto* segment = new ShmSegment{};
    segment->perm = make_perm(key, flags);
    segment->size = size ? size : 4096;
    segment->base = bionic_malloc(segment->size);
    if (!segment->base) { delete segment; errno = 12; return -1; }
    std::memset(segment->base, 0, segment->size);
    const int id = allocate_id();
    shm_segments[id] = segment;
    if (key != 0) shm_by_key[key] = id;
    return id;
}

extern "C" BIONIC_CALL void* bionic_shmat(int id, const void* address, int flags) {
    auto* segment = find_shm(id);
    if (!segment) { errno = 22; return reinterpret_cast<void*>(-1); }
    (void)address; (void)flags;
    std::lock_guard lock(registry_mutex);
    segment->attaches += 1;
    return segment->base;
}

extern "C" BIONIC_CALL int bionic_shmdt(const void* address) {
    std::lock_guard lock(registry_mutex);
    for (auto& [id, segment] : shm_segments) {
        if (segment->base == address) {
            segment->attaches -= 1;
            if (segment->attaches <= 0 && segment->destroyed_when_detached) {
                bionic_free(segment->base);
                delete segment;
                shm_segments.erase(id);
            }
            return 0;
        }
    }
    errno = 22;
    return -1;
}

extern "C" BIONIC_CALL int bionic_shmctl(int id, int command, void* buffer) {
    auto* segment = find_shm(id);
    if (!segment) { errno = 22; return -1; }
    if (command == kIPC_RMID) {
        segment->destroyed_when_detached = true;
        segment->removed = true;
        {
            std::lock_guard lock(registry_mutex);
            for (auto it = shm_by_key.begin(); it != shm_by_key.end();) {
                if (it->second == id) it = shm_by_key.erase(it); else ++it;
            }
            if (segment->attaches <= 0) {
                shm_segments.erase(id);
                bionic_free(segment->base);
                delete segment;
            }
        }
        return 0;
    }
    if (command == kIPC_STAT && buffer) {
        std::memset(buffer, 0, 256);
        std::memcpy(buffer, &segment->perm, sizeof(IpcPerm));
        return static_cast<int>(segment->size);
    }
    errno = 22;
    return -1;
}


// semctl variadic entry: SysV passes the union in rcx, matching the core.
__asm__(R"(
    .att_syntax
    .text
    .globl bionic_semctl
    .p2align 4
    .seh_proc bionic_semctl
bionic_semctl:
    jmp bionic_semctl_core
    .seh_endproc
    .intel_syntax noprefix
)");
