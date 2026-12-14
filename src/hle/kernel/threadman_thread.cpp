#include "kernel_internal.h"
#include "repsp/hle/kernel_errors.h"
#include "repsp/recomp/recomp_helpers.h"
#include "repsp/runtime/guest_memory.h"
#include "repsp/runtime/clock.h"
#include "repsp/runtime/nid_registry.h"
#include "repsp/runtime/scheduler.h"

#include <string>

#include <algorithm>

namespace repsp::hle::kernel::detail
{

namespace
{

std::string ReadGuestCString(uint32_t addr, size_t max_len = 64)
{
    if (addr == 0)
    {
        return "";
    }
    const char* p = reinterpret_cast<const char*>(runtime::GetGuestMemory().Translate(addr));
    std::string out;
    for (size_t i = 0; i < max_len && p[i] != '\0'; ++i)
    {
        out.push_back(p[i]);
    }
    return out;
}

void HleCreateThread()
{
    uint32_t name_addr = recomp::Arg<uint32_t>(0);
    uint32_t entry = recomp::Arg<uint32_t>(1);
    int32_t init_priority = recomp::Arg<int32_t>(2);
    uint32_t stack_size = recomp::Arg<uint32_t>(3);
    uint32_t attr = recomp::Arg<uint32_t>(4);
    // arg 5: option (ignored)

    std::string name = ReadGuestCString(name_addr, 31);
    uint32_t current_gp = recomp::GetGpr(28); // $gp at creation time
    int32_t uid = runtime::GetScheduler().CreateThread(name, entry, init_priority, stack_size, attr, current_gp);
    recomp::Return(uid);
}

void HleStartThread()
{
    runtime::KernelUid thid = recomp::Arg<runtime::KernelUid>(0);
    uint32_t arglen = recomp::Arg<uint32_t>(1);
    uint32_t argp = recomp::Arg<uint32_t>(2);

    int32_t res = runtime::GetScheduler().StartThread(thid, arglen, argp);
    recomp::Return(res);
}

void HleExitThread()
{
    int32_t status = recomp::Arg<int32_t>(0);
    runtime::GetScheduler().ExitThread(status, false);
}

void HleDeleteThread()
{
    runtime::KernelUid thid = recomp::Arg<runtime::KernelUid>(0);
    int32_t res = runtime::GetScheduler().DeleteThread(thid);
    recomp::Return(res);
}

void HleTerminateDeleteThread()
{
    runtime::KernelUid thid = recomp::Arg<runtime::KernelUid>(0);
    int32_t res = runtime::GetScheduler().TerminateThread(thid, true);
    recomp::Return(res);
}

void HleWaitThreadEnd()
{
    runtime::KernelUid thid = recomp::Arg<runtime::KernelUid>(0);
    uint32_t timeout_addr = recomp::Arg<uint32_t>(1);

    uint32_t timeout_val = 0;
    uint32_t* timeout_ptr = nullptr;
    if (timeout_addr != 0)
    {
        timeout_val = runtime::GetGuestMemory().ReadU32(timeout_addr);
        timeout_ptr = &timeout_val;
    }

    int32_t res = runtime::GetScheduler().WaitThreadEnd(thid, timeout_ptr, false);
    if (timeout_addr != 0 && res == 0)
    {
        runtime::GetGuestMemory().WriteU32(timeout_addr, 0);
    }
    recomp::Return(res);
}

void HleGetThreadId()
{
    recomp::Return(runtime::GetScheduler().GetCurrentThreadId());
}

// PSPSDK pspthreadman.h: int sceKernelGetThreadCurrentPriority(void).
void HleGetThreadCurrentPriority()
{
    auto& sched = runtime::GetScheduler();
    recomp::Return(sched.GetThreadPriority(sched.GetCurrentThreadId()));
}

// PSPSDK pspthreadman.h: int sceKernelExitDeleteThread(int status). Exits and deletes the
// calling thread.
void HleExitDeleteThread()
{
    const int32_t status = recomp::Arg<int32_t>(0);
    runtime::GetScheduler().ExitThread(status, true);
}

// PSPSDK pspthreadman.h: int sceKernelReferThreadRunStatus(SceUID thid, SceKernelThreadRunStatus *status).
// SceKernelThreadRunStatus is 48 bytes with 8-byte alignment: size, status, currentPriority,
// waitType, waitId, wakeupCount, runClocks (64-bit), three counters. Status uses
// PspThreadStatus (1 running, 2 ready, 4 waiting, 8 suspended, 16 stopped); an exited thread
// is reported stopped. repsp does not track wait-type codes, clocks or counters: they read 0.
// thid 0 selects the calling thread (inferred).
void HleReferThreadRunStatus()
{
    auto thid = recomp::Arg<runtime::KernelUid>(0);
    const uint32_t out_addr = recomp::Arg<uint32_t>(1);
    auto& sched = runtime::GetScheduler();
    if (thid == 0)
    {
        thid = sched.GetCurrentThreadId();
    }
    auto& mem = runtime::GetGuestMemory();
    if (out_addr == 0 || !mem.IsValidAddress(out_addr, 4u))
    {
        recomp::Return(kSceKernelErrorIllegalAddr);
        return;
    }
    for (const auto& t : sched.GetThreadsSnapshot())
    {
        if (t.uid != thid)
        {
            continue;
        }
        constexpr uint32_t kStructSize = 48u;
        const uint32_t size = std::min(mem.ReadU32(out_addr), kStructSize);
        if (!mem.IsValidAddress(out_addr, size))
        {
            recomp::Return(kSceKernelErrorIllegalAddr);
            return;
        }
        uint32_t status = 16u;
        switch (t.state)
        {
        case runtime::ThreadState::kRunning: status = 1u; break;
        case runtime::ThreadState::kReady: status = 2u; break;
        case runtime::ThreadState::kWaiting: status = 4u; break;
        case runtime::ThreadState::kSuspended: status = 8u; break;
        case runtime::ThreadState::kDormant:
        case runtime::ThreadState::kDead: status = 16u; break;
        }
        for (uint32_t off = 4u; off + 4u <= size; off += 4u)
        {
            mem.WriteU32(out_addr + off, 0u);
        }
        if (size >= 8u)
        {
            mem.WriteU32(out_addr + 4u, status);
        }
        if (size >= 12u)
        {
            mem.WriteU32(out_addr + 8u, static_cast<uint32_t>(t.current_priority));
        }
        recomp::Return(kSceKernelErrorOk);
        return;
    }
    recomp::Return(kSceKernelErrorUnknownThid);
}

void HleChangeThreadPriority()
{
    runtime::KernelUid thid = recomp::Arg<runtime::KernelUid>(0);
    int32_t priority = recomp::Arg<int32_t>(1);
    int32_t res = runtime::GetScheduler().ChangeThreadPriority(thid, priority);
    recomp::Return(res);
}

void HleSleepThread()
{
    recomp::Return(runtime::GetScheduler().SleepThread(false));
}

void HleWakeupThread()
{
    runtime::KernelUid thid = recomp::Arg<runtime::KernelUid>(0);
    recomp::Return(runtime::GetScheduler().WakeupThread(thid));
}

// Minimum duration for sceKernelDelayThread / sceKernelDelayThreadCB.
// On PSP hardware, even a very short delay incurs kernel timer and thread
// switch overhead far exceeding a few microseconds, and games' polling wait
// loops rely on each iteration taking meaningful time.
constexpr uint32_t kMinDelayThreadUs = 200u;

void HleDelayThread()
{
    const uint32_t requested_us = recomp::Arg<uint32_t>(0);
    const uint32_t effective_us = (requested_us < kMinDelayThreadUs) ? kMinDelayThreadUs : requested_us;
    recomp::Return(runtime::GetScheduler().DelayThread(effective_us, false));
}

void HleDelayThreadCB()
{
    const uint32_t requested_us = recomp::Arg<uint32_t>(0);
    const uint32_t effective_us = (requested_us < kMinDelayThreadUs) ? kMinDelayThreadUs : requested_us;
    recomp::Return(runtime::GetScheduler().DelayThread(effective_us, true));
}

void HleCreateCallback()
{
    uint32_t name_addr = recomp::Arg<uint32_t>(0);
    uint32_t func = recomp::Arg<uint32_t>(1);
    uint32_t arg = recomp::Arg<uint32_t>(2);

    std::string name = ReadGuestCString(name_addr, 31);
    int32_t cbid = runtime::GetScheduler().CreateCallback(name, func, arg);
    recomp::Return(cbid);
}

void HleCheckCallback()
{
    recomp::Return(runtime::GetScheduler().CheckCallbacks());
}

void HleGetSystemTimeWide()
{
    recomp::Return(runtime::GetSystemTimeWide());
}

void HleGetSystemTimeLow()
{
    recomp::Return(runtime::GetSystemTimeLow());
}

void HleGetSystemTime()
{
    uint32_t clock_addr = recomp::Arg<uint32_t>(0);
    if (clock_addr == 0)
    {
        recomp::Return(kSceKernelErrorIllegalAddr);
        return;
    }

    const uint64_t us = runtime::GetSystemTimeWide();
    auto& mem = runtime::GetGuestMemory();
    mem.WriteU32(clock_addr, static_cast<uint32_t>(us & 0xFFFFFFFFu));
    mem.WriteU32(clock_addr + 4u, static_cast<uint32_t>(us >> 32));
    recomp::Return(kSceKernelErrorOk);
}

void HleSysClock2USec()
{
    uint32_t clock_addr = recomp::Arg<uint32_t>(0);
    uint32_t sec_addr = recomp::Arg<uint32_t>(1);
    uint32_t usec_addr = recomp::Arg<uint32_t>(2);
    if (clock_addr == 0)
    {
        recomp::Return(kSceKernelErrorIllegalAddr);
        return;
    }

    auto& mem = runtime::GetGuestMemory();
    const uint64_t low = mem.ReadU32(clock_addr);
    const uint64_t hi = mem.ReadU32(clock_addr + 4u);
    const uint64_t total_us = low | (hi << 32);

    if (sec_addr != 0)
    {
        mem.WriteU32(sec_addr, static_cast<uint32_t>(total_us / 1000000ull));
    }
    if (usec_addr != 0)
    {
        mem.WriteU32(usec_addr, static_cast<uint32_t>(total_us % 1000000ull));
    }
    recomp::Return(kSceKernelErrorOk);
}

} // namespace

void RegisterThreadManThread()
{
    auto& reg = runtime::GetNidRegistry();
    reg.RegisterByName("ThreadManForUser", "sceKernelCreateThread", HleCreateThread);
    reg.RegisterByName("ThreadManForUser", "sceKernelStartThread", HleStartThread);
    reg.RegisterByName("ThreadManForUser", "sceKernelExitThread", HleExitThread);
    reg.RegisterByName("ThreadManForUser", "sceKernelDeleteThread", HleDeleteThread);
    reg.RegisterByName("ThreadManForUser", "sceKernelTerminateDeleteThread", HleTerminateDeleteThread);
    reg.RegisterByName("ThreadManForUser", "sceKernelWaitThreadEnd", HleWaitThreadEnd);
    reg.RegisterByName("ThreadManForUser", "sceKernelGetThreadId", HleGetThreadId);
    reg.RegisterByName("ThreadManForUser", "sceKernelChangeThreadPriority", HleChangeThreadPriority);
    reg.RegisterByName("ThreadManForUser", "sceKernelGetThreadCurrentPriority", HleGetThreadCurrentPriority);
    reg.RegisterByName("ThreadManForUser", "sceKernelExitDeleteThread", HleExitDeleteThread);
    reg.RegisterByName("ThreadManForUser", "sceKernelReferThreadRunStatus", HleReferThreadRunStatus);
    reg.RegisterByName("ThreadManForUser", "sceKernelSleepThread", HleSleepThread);
    reg.RegisterByName("ThreadManForUser", "sceKernelWakeupThread", HleWakeupThread);
    reg.RegisterByName("ThreadManForUser", "sceKernelDelayThread", HleDelayThread);
    reg.RegisterByName("ThreadManForUser", "sceKernelDelayThreadCB", HleDelayThreadCB);
    reg.RegisterByName("ThreadManForUser", "sceKernelCreateCallback", HleCreateCallback);
    reg.RegisterByName("ThreadManForUser", "sceKernelCheckCallback", HleCheckCallback);
    reg.RegisterByName("ThreadManForUser", "sceKernelGetSystemTimeWide", HleGetSystemTimeWide);
    reg.RegisterByName("ThreadManForUser", "sceKernelGetSystemTimeLow", HleGetSystemTimeLow);
    reg.RegisterByName("ThreadManForUser", "sceKernelGetSystemTime", HleGetSystemTime);
    reg.RegisterByName("ThreadManForUser", "sceKernelSysClock2USec", HleSysClock2USec);
}

} // namespace repsp::hle::kernel::detail
