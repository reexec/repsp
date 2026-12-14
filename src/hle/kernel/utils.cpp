#include "kernel_internal.h"
#include "repsp/recomp/recomp_helpers.h"
#include "repsp/runtime/clock.h"
#include "repsp/runtime/guest_memory.h"
#include "repsp/runtime/log.h"
#include "repsp/runtime/nid_registry.h"

#include <chrono>

namespace repsp::hle::kernel::detail
{

namespace
{

uint32_t g_gpo_value = 0;

void HleDcacheWritebackAll()
{
    recomp::Return();
}

void HleDcacheWritebackInvalidateAll()
{
    recomp::Return();
}

// PSPSDK psputils.h: void sceKernelDcacheWritebackRange(const void *p, unsigned int size).
// Guest memory has no data cache, so there is nothing to write back.
void HleDcacheWritebackRange()
{
    recomp::Return();
}

// Host wall clock as seconds and microseconds since the Unix epoch (UTC).
void HostTimeOfDay(uint32_t* sec, uint32_t* usec)
{
    const auto now = std::chrono::system_clock::now().time_since_epoch();
    const auto us = std::chrono::duration_cast<std::chrono::microseconds>(now).count();
    *sec = static_cast<uint32_t>(us / 1000000);
    *usec = static_cast<uint32_t>(us % 1000000);
}

// PSPSDK psputils.h: time_t sceKernelLibcTime(time_t *t). The PSP time_t is 32 bits;
// the value is also stored through t when it is not null.
void HleLibcTime()
{
    const uint32_t out_addr = recomp::Arg<uint32_t>(0);
    uint32_t sec = 0;
    uint32_t usec = 0;
    HostTimeOfDay(&sec, &usec);
    if (out_addr != 0)
    {
        runtime::GetGuestMemory().WriteU32(out_addr, sec);
    }
    recomp::Return(sec);
}

// PSPSDK psputils.h: clock_t sceKernelLibcClock(void). Microseconds (CLOCKS_PER_SEC is
// 1000000 on the PSP), taken from the same clock as sceKernelGetSystemTimeLow.
void HleLibcClock()
{
    recomp::Return(runtime::GetSystemTimeLow());
}

// PSPSDK psputils.h: int sceKernelLibcGettimeofday(struct timeval *tp, struct timezone *tzp).
// timeval is two 32-bit words (seconds, microseconds). The timezone contents have no
// confirmed source, so tzp is left untouched.
void HleLibcGettimeofday()
{
    const uint32_t tp_addr = recomp::Arg<uint32_t>(0);
    if (tp_addr != 0)
    {
        uint32_t sec = 0;
        uint32_t usec = 0;
        HostTimeOfDay(&sec, &usec);
        auto& mem = runtime::GetGuestMemory();
        mem.WriteU32(tp_addr + 0u, sec);
        mem.WriteU32(tp_addr + 4u, usec);
    }
    recomp::Return(0);
}

void HleGetGpi()
{
    recomp::Return(0u);
}

void HleSetGpo()
{
    uint32_t val = recomp::Arg<uint32_t>(0);
    g_gpo_value = val;
    runtime::Log(runtime::LogLevel::kDebug, "[Utils] sceKernelSetGPO(0x%08X)", val);
    recomp::Return();
}

} // namespace

void RegisterUtils()
{
    g_gpo_value = 0;
    auto& reg = runtime::GetNidRegistry();
    reg.RegisterByName("UtilsForUser", "sceKernelDcacheWritebackAll", HleDcacheWritebackAll);
    reg.RegisterByName("UtilsForUser", "sceKernelDcacheWritebackInvalidateAll", HleDcacheWritebackInvalidateAll);
    reg.RegisterByName("UtilsForUser", "sceKernelDcacheWritebackRange", HleDcacheWritebackRange);
    reg.RegisterByName("UtilsForUser", "sceKernelLibcTime", HleLibcTime);
    reg.RegisterByName("UtilsForUser", "sceKernelLibcClock", HleLibcClock);
    reg.RegisterByName("UtilsForUser", "sceKernelLibcGettimeofday", HleLibcGettimeofday);
    reg.RegisterByName("UtilsForUser", "sceKernelGetGPI", HleGetGpi);
    reg.RegisterByName("UtilsForUser", "sceKernelSetGPO", HleSetGpo);
}

} // namespace repsp::hle::kernel::detail
