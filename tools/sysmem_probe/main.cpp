#include "repsp/hle/kernel.h"
#include "repsp/hle/kernel_errors.h"
#include "repsp/recomp/guest_cpu.h"
#include "repsp/runtime/guest_memory.h"
#include "repsp/runtime/nid_registry.h"
#include "repsp/runtime/sha1.h"
#include "repsp/runtime/user_partition.h"

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#define TEST_ASSERT(cond) \
    do \
    { \
        if (!(cond)) \
        { \
            std::fprintf(stderr, "Assertion failed: %s at %s:%d\n", #cond, __FILE__, __LINE__); \
            std::exit(1); \
        } \
    } while (0)

namespace
{

struct FakeCpuState
{
    uint32_t gpr[32] = {};
};

FakeCpuState g_cpu;

void FakeSave(void* ctx) { std::memcpy(ctx, &g_cpu, sizeof(g_cpu)); }
void FakeRestore(const void* ctx) { std::memcpy(&g_cpu, ctx, sizeof(g_cpu)); }
uint32_t FakeGetGpr(int idx) { return (idx >= 0 && idx < 32) ? g_cpu.gpr[idx] : 0; }
void FakeSetGpr(int idx, uint32_t v) { if (idx > 0 && idx < 32) g_cpu.gpr[idx] = v; }
void FakeCallGuest(uint32_t) {}

const repsp_guest_cpu_ops g_fake_ops = {
    sizeof(FakeCpuState), FakeSave, FakeRestore, FakeGetGpr, FakeSetGpr, FakeCallGuest, nullptr, nullptr
};

int32_t CallAlloc(int32_t part, uint32_t name_addr, uint32_t type, uint32_t size, uint32_t addr)
{
    g_cpu.gpr[4] = static_cast<uint32_t>(part);
    g_cpu.gpr[5] = name_addr;
    g_cpu.gpr[6] = type;
    g_cpu.gpr[7] = size;
    g_cpu.gpr[8] = addr;
    repsp_recomp_hle_call(repsp::runtime::ComputeNid("sceKernelAllocPartitionMemory"));
    return static_cast<int32_t>(g_cpu.gpr[2]);
}

int32_t CallFree(int32_t uid)
{
    g_cpu.gpr[4] = static_cast<uint32_t>(uid);
    repsp_recomp_hle_call(repsp::runtime::ComputeNid("sceKernelFreePartitionMemory"));
    return static_cast<int32_t>(g_cpu.gpr[2]);
}

uint32_t CallGetHeadAddr(int32_t uid)
{
    g_cpu.gpr[4] = static_cast<uint32_t>(uid);
    repsp_recomp_hle_call(repsp::runtime::ComputeNid("sceKernelGetBlockHeadAddr"));
    return g_cpu.gpr[2];
}

uint32_t CallMaxFreeMemSize()
{
    repsp_recomp_hle_call(repsp::runtime::ComputeNid("sceKernelMaxFreeMemSize"));
    return g_cpu.gpr[2];
}

uint32_t CallTotalFreeMemSize()
{
    repsp_recomp_hle_call(repsp::runtime::ComputeNid("sceKernelTotalFreeMemSize"));
    return g_cpu.gpr[2];
}

int32_t CallSetCompiledSdkVersion(uint32_t ver)
{
    g_cpu.gpr[4] = ver;
    repsp_recomp_hle_call(repsp::runtime::ComputeNid("sceKernelSetCompiledSdkVersion"));
    return static_cast<int32_t>(g_cpu.gpr[2]);
}

int32_t CallSetCompilerVersion(uint32_t ver)
{
    g_cpu.gpr[4] = ver;
    repsp_recomp_hle_call(repsp::runtime::ComputeNid("sceKernelSetCompilerVersion"));
    return static_cast<int32_t>(g_cpu.gpr[2]);
}

} // namespace

int main()
{
    using namespace repsp::runtime;
    using namespace repsp::hle;

    TEST_ASSERT(GetGuestMemory().Initialize());
    repsp_recomp_register_cpu(&g_fake_ops);

    kernel::KernelConfig cfg;
    cfg.module_image_base = 0x08804000u;
    cfg.module_image_size = 0x00100000u;
    kernel::Register(cfg);

    // Put block name strings at 0x09000000
    const uint32_t name_addr = 0x09000000u;
    std::memcpy(GetGuestMemory().Translate(name_addr), "test_blk", 9);

    // 1. Refuse partition != 2
    int32_t bad_part = CallAlloc(1, name_addr, 0, 4096, 0);
    TEST_ASSERT(bad_part == kSceKernelErrorIllegalPartitionId);

    // 2. Low allocation starts after reserved module image (0x08904000)
    int32_t uid_low = CallAlloc(2, name_addr, 0 /*Low*/, 4096, 0);
    TEST_ASSERT(uid_low > 0);
    uint32_t addr_low = CallGetHeadAddr(uid_low);
    TEST_ASSERT(addr_low == 0x08904000u);

    // 3. High allocation lands at top of 24 MiB user partition (0x0A000000 - 4096)
    int32_t uid_high = CallAlloc(2, name_addr, 1 /*High*/, 4096, 0);
    TEST_ASSERT(uid_high > 0);
    uint32_t addr_high = CallGetHeadAddr(uid_high);
    TEST_ASSERT(addr_high == 0x0A000000u - 4096u);

    // 4. Fixed-address allocation succeeds when free and refuses overlap
    const uint32_t fixed_addr = 0x09200000u;
    int32_t uid_fixed = CallAlloc(2, name_addr, 2 /*Addr*/, 8192, fixed_addr);
    TEST_ASSERT(uid_fixed > 0);
    TEST_ASSERT(CallGetHeadAddr(uid_fixed) == fixed_addr);

    int32_t overlap = CallAlloc(2, name_addr, 2 /*Addr*/, 4096, fixed_addr + 4096u);
    TEST_ASSERT(overlap == kSceKernelErrorNoMemory);

    // 5. Free and reuse
    TEST_ASSERT(CallFree(uid_low) == 0);
    int32_t uid_low2 = CallAlloc(2, name_addr, 0 /*Low*/, 4096, 0);
    TEST_ASSERT(uid_low2 > 0);
    TEST_ASSERT(CallGetHeadAddr(uid_low2) == 0x08904000u);

    TEST_ASSERT(CallFree(uid_low2) == 0);
    TEST_ASSERT(CallFree(uid_high) == 0);
    TEST_ASSERT(CallFree(uid_fixed) == 0);

    // 6. Free memory queries and version-reporting calls
    uint32_t total_before = CallTotalFreeMemSize();
    uint32_t max_before = CallMaxFreeMemSize();
    TEST_ASSERT(total_before > 0);
    TEST_ASSERT(max_before == total_before);

    int32_t uid_split = CallAlloc(2, name_addr, 2 /*Addr*/, 4096, 0x09400000u);
    TEST_ASSERT(uid_split > 0);
    uint32_t total_after = CallTotalFreeMemSize();
    uint32_t max_after = CallMaxFreeMemSize();
    TEST_ASSERT(total_after == total_before - 4096u);
    TEST_ASSERT(max_after < total_after);
    TEST_ASSERT(CallFree(uid_split) == 0);
    TEST_ASSERT(CallTotalFreeMemSize() == total_before);
    TEST_ASSERT(CallMaxFreeMemSize() == max_before);

    TEST_ASSERT(CallSetCompiledSdkVersion(0x02060010u) == kSceKernelErrorOk);
    TEST_ASSERT(CallSetCompilerVersion(0x00030306u) == kSceKernelErrorOk);

    // 7. ModuleMgr GetModuleId / GetModuleIdByAddress and sceImpose
    repsp_recomp_hle_call(ComputeNid("sceKernelGetModuleId"));
    int32_t main_mod_uid = static_cast<int32_t>(g_cpu.gpr[2]);
    TEST_ASSERT(main_mod_uid > 0);

    g_cpu.gpr[4] = 0x08804000u + 0x100u;
    repsp_recomp_hle_call(ComputeNid("sceKernelGetModuleIdByAddress"));
    TEST_ASSERT(static_cast<int32_t>(g_cpu.gpr[2]) == main_mod_uid);

    g_cpu.gpr[4] = 0x09500000u;
    repsp_recomp_hle_call(ComputeNid("sceKernelGetModuleIdByAddress"));
    TEST_ASSERT(static_cast<int32_t>(g_cpu.gpr[2]) == kSceKernelErrorUnknownModule);

    const uint32_t impose_lang = 9u;   // PSP_SYSTEMPARAM_LANGUAGE_KOREAN
    const uint32_t impose_button = 1u; // cross confirms
    g_cpu.gpr[4] = impose_lang;
    g_cpu.gpr[5] = impose_button;
    repsp_recomp_hle_call(ComputeNid("sceImposeSetLanguageMode"));
    TEST_ASSERT(static_cast<int32_t>(g_cpu.gpr[2]) == kSceKernelErrorOk);

    g_cpu.gpr[4] = 1u;
    repsp_recomp_hle_call(ComputeNid("sceImposeSetUMDPopup"));
    TEST_ASSERT(static_cast<int32_t>(g_cpu.gpr[2]) == kSceKernelErrorOk);

    {
        // sceImposeGetLanguageMode reports the values set above; null pointers are skipped.
        const uint32_t lang_addr = 0x09001100u;
        const uint32_t button_addr = 0x09001104u;
        GetGuestMemory().WriteU32(lang_addr, 0xFFFFFFFFu);
        GetGuestMemory().WriteU32(button_addr, 0xFFFFFFFFu);
        g_cpu.gpr[4] = lang_addr;
        g_cpu.gpr[5] = button_addr;
        repsp_recomp_hle_call(ComputeNid("sceImposeGetLanguageMode"));
        TEST_ASSERT(static_cast<int32_t>(g_cpu.gpr[2]) == kSceKernelErrorOk);
        TEST_ASSERT(GetGuestMemory().ReadU32(lang_addr) == impose_lang);
        TEST_ASSERT(GetGuestMemory().ReadU32(button_addr) == impose_button);

        g_cpu.gpr[4] = 0u;
        g_cpu.gpr[5] = 0u;
        repsp_recomp_hle_call(ComputeNid("sceImposeGetLanguageMode"));
        TEST_ASSERT(static_cast<int32_t>(g_cpu.gpr[2]) == kSceKernelErrorOk);
    }

    // 7b. UtilsForUser libc time functions.
    {
        const uint32_t t_addr = 0x09001200u;
        GetGuestMemory().WriteU32(t_addr, 0u);
        g_cpu.gpr[4] = t_addr;
        repsp_recomp_hle_call(ComputeNid("sceKernelLibcTime"));
        const uint32_t now_sec = g_cpu.gpr[2];
        TEST_ASSERT(now_sec > 1600000000u); // after 2020-09
        TEST_ASSERT(GetGuestMemory().ReadU32(t_addr) == now_sec);
        g_cpu.gpr[4] = 0u;
        repsp_recomp_hle_call(ComputeNid("sceKernelLibcTime"));
        TEST_ASSERT(g_cpu.gpr[2] >= now_sec);

        const uint32_t tv_addr = 0x09001210u;
        g_cpu.gpr[4] = tv_addr;
        g_cpu.gpr[5] = 0u;
        repsp_recomp_hle_call(ComputeNid("sceKernelLibcGettimeofday"));
        TEST_ASSERT(g_cpu.gpr[2] == 0u);
        TEST_ASSERT(GetGuestMemory().ReadU32(tv_addr) >= now_sec);
        TEST_ASSERT(GetGuestMemory().ReadU32(tv_addr + 4u) < 1000000u);

        repsp_recomp_hle_call(ComputeNid("sceKernelLibcClock"));
        const uint32_t c0 = g_cpu.gpr[2];
        repsp_recomp_hle_call(ComputeNid("sceKernelLibcClock"));
        TEST_ASSERT(g_cpu.gpr[2] >= c0);

        g_cpu.gpr[4] = 0x09001000u;
        g_cpu.gpr[5] = 64u;
        repsp_recomp_hle_call(ComputeNid("sceKernelDcacheWritebackRange"));
    }

    // 8. sceRtcGetCurrentClockLocalTime
    g_cpu.gpr[4] = 0u;
    repsp_recomp_hle_call(ComputeNid("sceRtcGetCurrentClockLocalTime"));
    TEST_ASSERT(static_cast<int32_t>(g_cpu.gpr[2]) == static_cast<int32_t>(0x80510002u));

    const uint32_t rtc_addr = 0x09001000u;
    g_cpu.gpr[4] = rtc_addr;
    repsp_recomp_hle_call(ComputeNid("sceRtcGetCurrentClockLocalTime"));
    TEST_ASSERT(static_cast<int32_t>(g_cpu.gpr[2]) == kSceKernelErrorOk);
    {
        const uint16_t year = GetGuestMemory().ReadU16(rtc_addr + 0x00u);
        const uint16_t month = GetGuestMemory().ReadU16(rtc_addr + 0x02u);
        const uint16_t day = GetGuestMemory().ReadU16(rtc_addr + 0x04u);
        const uint16_t hour = GetGuestMemory().ReadU16(rtc_addr + 0x06u);
        const uint16_t minute = GetGuestMemory().ReadU16(rtc_addr + 0x08u);
        const uint16_t second = GetGuestMemory().ReadU16(rtc_addr + 0x0Au);
        const uint32_t usec = GetGuestMemory().ReadU32(rtc_addr + 0x0Cu);
        TEST_ASSERT(year >= 2000u && year <= 2100u);
        TEST_ASSERT(month >= 1u && month <= 12u);
        TEST_ASSERT(day >= 1u && day <= 31u);
        TEST_ASSERT(hour <= 23u);
        TEST_ASSERT(minute <= 59u);
        TEST_ASSERT(second <= 59u);
        TEST_ASSERT(usec < 1000000u);
    }

    std::printf("sysmem_probe passed.\n");
    return 0;
}
