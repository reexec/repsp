#include "kernel_internal.h"
#include "repsp/hle/kernel_errors.h"
#include "repsp/recomp/recomp_helpers.h"
#include "repsp/runtime/guest_memory.h"
#include "repsp/runtime/kernel_objects.h"
#include "repsp/runtime/nid_registry.h"
#include "repsp/runtime/scheduler.h"

#include <algorithm>
#include <mutex>
#include <string>
#include <vector>

// Kernel mutex (ThreadManForUser sceKernel*Mutex). The rules follow uOFW's lightweight mutex
// (src/kd/usersystemlib/lwmutex.c, MIT) with the kernel mutex error codes from uOFW
// include/common/errors.h: positive counts, recursion only with the recursive attribute,
// unlock by the owner only. Attribute bits match PSPSDK PspLwMutexAttributes.

namespace repsp::hle::kernel::detail
{

namespace
{

constexpr uint32_t kMutexAttrWaitPrio = 0x0100u;  // PSP_LW_MUTEX_ATTR_THPRI
constexpr uint32_t kMutexAttrRecursive = 0x0200u; // PSP_LW_MUTEX_ATTR_RECURSIVE

struct MutexWaiter
{
    runtime::KernelUid thread_uid = 0;
    int32_t priority = 0x20;
    int32_t count = 0;
};

struct MutexObject
{
    std::mutex mutex;
    runtime::KernelUid uid = 0;
    std::string name;
    uint32_t attr = 0;
    runtime::KernelUid owner = 0;
    int32_t lock_count = 0; // 0 = unlocked
    std::vector<MutexWaiter> waiters;
};

bool IsRecursive(const MutexObject& m)
{
    return (m.attr & kMutexAttrRecursive) != 0;
}

std::string ReadGuestName(uint32_t addr)
{
    if (addr == 0)
    {
        return "";
    }
    const char* p = reinterpret_cast<const char*>(runtime::GetGuestMemory().Translate(addr));
    std::string out;
    for (size_t i = 0; i < 31 && p[i] != '\0'; ++i)
    {
        out.push_back(p[i]);
    }
    return out;
}

std::shared_ptr<MutexObject> LookupMutex(runtime::KernelUid uid)
{
    std::shared_ptr<MutexObject> m;
    if (runtime::GetKernelObjects().LookupAs(uid, runtime::KernelObjectType::kMutex, &m) != runtime::LookupStatus::kOk)
    {
        return nullptr;
    }
    return m;
}

// Lock without waiting. Returns kSceKernelErrorMutexLocked when another thread owns it.
int32_t TryLockLocked(MutexObject& m, runtime::KernelUid cur, int32_t count)
{
    if (m.lock_count > 0 && m.owner == cur)
    {
        if (!IsRecursive(m))
        {
            return kSceKernelErrorMutexRecursiveNotAllowed;
        }
        if (m.lock_count + count < 0)
        {
            return kSceKernelErrorMutexLockOverflow;
        }
        m.lock_count += count;
        return kSceKernelErrorOk;
    }
    if (m.lock_count > 0)
    {
        return kSceKernelErrorMutexLocked;
    }
    if (count != 1 && !IsRecursive(m))
    {
        return kSceKernelErrorIllegalCount;
    }
    m.owner = cur;
    m.lock_count = count;
    return kSceKernelErrorOk;
}

// PSPSDK-style: SceUID sceKernelCreateMutex(const char *name, SceUInt attr, int initCount, void *opt).
void HleCreateMutex()
{
    const uint32_t name_addr = recomp::Arg<uint32_t>(0);
    const uint32_t attr = recomp::Arg<uint32_t>(1);
    const int32_t init_count = recomp::Arg<int32_t>(2);

    auto m = std::make_shared<MutexObject>();
    m->name = ReadGuestName(name_addr);
    m->attr = attr;
    if (init_count < 0 || (init_count > 1 && !IsRecursive(*m)))
    {
        recomp::Return(kSceKernelErrorIllegalCount);
        return;
    }
    if (init_count > 0)
    {
        m->owner = runtime::GetScheduler().GetCurrentThreadId();
        m->lock_count = init_count;
    }
    m->uid = runtime::GetKernelObjects().Create(runtime::KernelObjectType::kMutex, m);
    recomp::Return(m->uid);
}

void HleDeleteMutex()
{
    const auto uid = recomp::Arg<runtime::KernelUid>(0);
    auto m = LookupMutex(uid);
    if (m == nullptr)
    {
        recomp::Return(kSceKernelErrorMutexNotFound);
        return;
    }
    runtime::GetKernelObjects().Remove(uid, runtime::KernelObjectType::kMutex);
    std::vector<runtime::KernelUid> to_wake;
    {
        std::lock_guard<std::mutex> lock(m->mutex);
        for (const auto& w : m->waiters)
        {
            to_wake.push_back(w.thread_uid);
        }
        m->waiters.clear();
    }
    runtime::GetScheduler().WakeThreadsFromWait(to_wake, kSceKernelErrorWaitDelete);
    recomp::Return(kSceKernelErrorOk);
}

void DoLockMutex(bool allow_callbacks)
{
    const auto uid = recomp::Arg<runtime::KernelUid>(0);
    const int32_t count = recomp::Arg<int32_t>(1);
    const uint32_t timeout_addr = recomp::Arg<uint32_t>(2);

    if (count <= 0)
    {
        recomp::Return(kSceKernelErrorIllegalCount);
        return;
    }
    auto m = LookupMutex(uid);
    if (m == nullptr)
    {
        recomp::Return(kSceKernelErrorMutexNotFound);
        return;
    }

    auto& sched = runtime::GetScheduler();
    const runtime::KernelUid cur = sched.GetCurrentThreadId();
    uint32_t timeout_val = 0;
    uint32_t* timeout_ptr = nullptr;
    if (timeout_addr != 0)
    {
        timeout_val = runtime::GetGuestMemory().ReadU32(timeout_addr);
        timeout_ptr = &timeout_val;
    }

    std::string name;
    {
        std::lock_guard<std::mutex> lock(m->mutex);
        const int32_t res = TryLockLocked(*m, cur, count);
        if (res != kSceKernelErrorMutexLocked)
        {
            recomp::Return(res);
            return;
        }
        if (timeout_ptr != nullptr && *timeout_ptr == 0)
        {
            recomp::Return(kSceKernelErrorWaitTimeout);
            return;
        }
        const MutexWaiter waiter{cur, sched.GetThreadPriority(cur), count};
        if ((m->attr & kMutexAttrWaitPrio) != 0)
        {
            auto it = std::find_if(m->waiters.begin(), m->waiters.end(), [&](const MutexWaiter& w)
            {
                return waiter.priority < w.priority;
            });
            m->waiters.insert(it, waiter);
        }
        else
        {
            m->waiters.push_back(waiter);
        }
        name = m->name;
    }

    // The unlocking thread hands ownership over before waking this one.
    const int32_t wait_res = sched.WaitCurrent(
        runtime::WaitType::kCustom, uid, "LockMutex:" + name, timeout_ptr, allow_callbacks);
    if (wait_res != 0)
    {
        std::lock_guard<std::mutex> lock(m->mutex);
        m->waiters.erase(
            std::remove_if(m->waiters.begin(), m->waiters.end(), [&](const MutexWaiter& w)
            {
                return w.thread_uid == cur;
            }),
            m->waiters.end());
        recomp::Return(wait_res);
        return;
    }
    recomp::Return(kSceKernelErrorOk);
}

void HleLockMutex()
{
    DoLockMutex(false);
}

void HleLockMutexCB()
{
    DoLockMutex(true);
}

void HleTryLockMutex()
{
    const auto uid = recomp::Arg<runtime::KernelUid>(0);
    const int32_t count = recomp::Arg<int32_t>(1);
    if (count <= 0)
    {
        recomp::Return(kSceKernelErrorIllegalCount);
        return;
    }
    auto m = LookupMutex(uid);
    if (m == nullptr)
    {
        recomp::Return(kSceKernelErrorMutexNotFound);
        return;
    }
    std::lock_guard<std::mutex> lock(m->mutex);
    recomp::Return(TryLockLocked(*m, runtime::GetScheduler().GetCurrentThreadId(), count));
}

void HleUnlockMutex()
{
    const auto uid = recomp::Arg<runtime::KernelUid>(0);
    const int32_t count = recomp::Arg<int32_t>(1);
    if (count <= 0)
    {
        recomp::Return(kSceKernelErrorIllegalCount);
        return;
    }
    auto m = LookupMutex(uid);
    if (m == nullptr)
    {
        recomp::Return(kSceKernelErrorMutexNotFound);
        return;
    }

    runtime::KernelUid to_wake = 0;
    {
        std::lock_guard<std::mutex> lock(m->mutex);
        if (count != 1 && !IsRecursive(*m))
        {
            recomp::Return(kSceKernelErrorIllegalCount);
            return;
        }
        if (m->lock_count == 0 || m->owner != runtime::GetScheduler().GetCurrentThreadId())
        {
            recomp::Return(kSceKernelErrorMutexUnlocked);
            return;
        }
        if (m->lock_count - count < 0)
        {
            recomp::Return(kSceKernelErrorMutexUnlockUnderflow);
            return;
        }
        m->lock_count -= count;
        if (m->lock_count == 0)
        {
            m->owner = 0;
            if (!m->waiters.empty())
            {
                const MutexWaiter next = m->waiters.front();
                m->waiters.erase(m->waiters.begin());
                m->owner = next.thread_uid;
                m->lock_count = next.count;
                to_wake = next.thread_uid;
            }
        }
    }
    if (to_wake != 0)
    {
        runtime::GetScheduler().WakeThreadFromWait(to_wake, 0);
    }
    recomp::Return(kSceKernelErrorOk);
}

} // namespace

void RegisterThreadManMutex()
{
    auto& reg = runtime::GetNidRegistry();
    reg.RegisterByName("ThreadManForUser", "sceKernelCreateMutex", HleCreateMutex);
    reg.RegisterByName("ThreadManForUser", "sceKernelDeleteMutex", HleDeleteMutex);
    reg.RegisterByName("ThreadManForUser", "sceKernelLockMutex", HleLockMutex);
    reg.RegisterByName("ThreadManForUser", "sceKernelLockMutexCB", HleLockMutexCB);
    reg.RegisterByName("ThreadManForUser", "sceKernelTryLockMutex", HleTryLockMutex);
    reg.RegisterByName("ThreadManForUser", "sceKernelUnlockMutex", HleUnlockMutex);
}

} // namespace repsp::hle::kernel::detail
