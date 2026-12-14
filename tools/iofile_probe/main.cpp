#include "repsp/hle/kernel.h"
#include "repsp/hle/kernel_errors.h"
#include "repsp/recomp/guest_cpu.h"
#include "repsp/runtime/guest_memory.h"
#include "repsp/runtime/nid_registry.h"
#include "repsp/runtime/sha1.h"

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>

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

void WriteGuestStr(uint32_t addr, const std::string& s)
{
    std::memcpy(repsp::runtime::GetGuestMemory().Translate(addr), s.c_str(), s.size() + 1);
}

int32_t CallHle3(const char* name, uint32_t a0, uint32_t a1, uint32_t a2)
{
    g_cpu.gpr[4] = a0;
    g_cpu.gpr[5] = a1;
    g_cpu.gpr[6] = a2;
    repsp_recomp_hle_call(repsp::runtime::ComputeNid(name));
    return static_cast<int32_t>(g_cpu.gpr[2]);
}

int64_t CallLseek(int32_t fd, int64_t off, int32_t whence)
{
    g_cpu.gpr[4] = static_cast<uint32_t>(fd);
    g_cpu.gpr[5] = 0; // padding
    g_cpu.gpr[6] = static_cast<uint32_t>(static_cast<uint64_t>(off) & 0xFFFFFFFFu);
    g_cpu.gpr[7] = static_cast<uint32_t>(static_cast<uint64_t>(off) >> 32);
    g_cpu.gpr[8] = static_cast<uint32_t>(whence);
    repsp_recomp_hle_call(repsp::runtime::ComputeNid("sceIoLseek"));
    uint64_t res = static_cast<uint64_t>(g_cpu.gpr[2]) | (static_cast<uint64_t>(g_cpu.gpr[3]) << 32);
    return static_cast<int64_t>(res);
}

} // namespace

int main()
{
    using namespace repsp::runtime;
    using namespace repsp::hle;

    TEST_ASSERT(GetGuestMemory().Initialize());
    repsp_recomp_register_cpu(&g_fake_ops);

    std::filesystem::path tmp_root = std::filesystem::temp_directory_path() / "repsp_iofile_probe";
    std::error_code ec;
    std::filesystem::remove_all(tmp_root, ec);
    std::filesystem::create_directories(tmp_root / "disc" / "PSP_GAME" / "USRDIR", ec);
    std::filesystem::create_directories(tmp_root / "ms", ec);

    {
        std::ofstream f(tmp_root / "disc" / "PSP_GAME" / "USRDIR" / "DATA.BIN", std::ios::binary);
        f << "HELLO_PSP_VFS!";
    }

    kernel::KernelConfig cfg;
    cfg.mounts = {
        { "disc0", tmp_root / "disc", true },
        { "ms0", tmp_root / "ms", false },
    };
    kernel::Register(cfg);

    const uint32_t path_addr = 0x09000000u;
    const uint32_t buf_addr = 0x09001000u;
    const uint32_t res_addr = 0x09002000u;

    // 1. Case-insensitive open + read + seek + close
    WriteGuestStr(path_addr, "disc0:/psp_game/usrdir/data.bin");
    int32_t fd = CallHle3("sceIoOpen", path_addr, 0x0001 /*RDONLY*/, 0);
    TEST_ASSERT(fd >= 3);

    int32_t nread = CallHle3("sceIoRead", static_cast<uint32_t>(fd), buf_addr, 5);
    TEST_ASSERT(nread == 5);
    TEST_ASSERT(std::memcmp(GetGuestMemory().Translate(buf_addr), "HELLO", 5) == 0);

    int64_t pos = CallLseek(fd, 6, 0 /*SEEK_SET*/);
    TEST_ASSERT(pos == 6);
    nread = CallHle3("sceIoRead", static_cast<uint32_t>(fd), buf_addr, 8);
    TEST_ASSERT(nread == 8);
    TEST_ASSERT(std::memcmp(GetGuestMemory().Translate(buf_addr), "PSP_VFS!", 8) == 0);

    TEST_ASSERT(CallHle3("sceIoClose", static_cast<uint32_t>(fd), 0, 0) == 0);

    // 2. Refuse write on read-only device
    WriteGuestStr(path_addr, "disc0:/new.bin");
    int32_t ro_err = CallHle3("sceIoOpen", path_addr, 0x0202 /*WRONLY|CREAT*/, 0777);
    TEST_ASSERT(ro_err == kSceKernelErrorErrnoEacces);

    // 3. Refuse path escaping device root
    WriteGuestStr(path_addr, "disc0:/PSP_GAME/../../secret.txt");
    int32_t esc_err = CallHle3("sceIoOpen", path_addr, 0x0001, 0);
    TEST_ASSERT(esc_err == kSceKernelErrorErrnoEnoent);

    // 4. Async open -> wait -> read -> poll + busy check
    WriteGuestStr(path_addr, "disc0:/PSP_GAME/USRDIR/DATA.BIN");
    int32_t afd = CallHle3("sceIoOpenAsync", path_addr, 0x0001, 0);
    TEST_ASSERT(afd >= 3);

    // Busy while OpenAsync result hasn't been collected
    int32_t busy = CallHle3("sceIoReadAsync", static_cast<uint32_t>(afd), buf_addr, 4);
    TEST_ASSERT(busy == kSceKernelErrorAsyncBusy);

    TEST_ASSERT(CallHle3("sceIoWaitAsync", static_cast<uint32_t>(afd), res_addr, 0) == 0);
    TEST_ASSERT(static_cast<int64_t>(GetGuestMemory().ReadU64(res_addr)) == afd);

    TEST_ASSERT(CallHle3("sceIoReadAsync", static_cast<uint32_t>(afd), buf_addr, 5) == 0);
    TEST_ASSERT(CallHle3("sceIoPollAsync", static_cast<uint32_t>(afd), res_addr, 0) == 0);
    TEST_ASSERT(static_cast<int64_t>(GetGuestMemory().ReadU64(res_addr)) == 5);
    TEST_ASSERT(std::memcmp(GetGuestMemory().Translate(buf_addr), "HELLO", 5) == 0);

    TEST_ASSERT(CallHle3("sceIoCloseAsync", static_cast<uint32_t>(afd), 0, 0) == 0);
    // Busy while CloseAsync result has not been collected
    TEST_ASSERT(CallHle3("sceIoCloseAsync", static_cast<uint32_t>(afd), 0, 0) == kSceKernelErrorAsyncBusy);
    GetGuestMemory().WriteU64(res_addr, 0xDEADBEEFULL);
    TEST_ASSERT(CallHle3("sceIoWaitAsync", static_cast<uint32_t>(afd), res_addr, 0) == 0);
    TEST_ASSERT(static_cast<int64_t>(GetGuestMemory().ReadU64(res_addr)) == 0);
    // Descriptor is gone once CloseAsync is collected
    TEST_ASSERT(CallHle3("sceIoWaitAsync", static_cast<uint32_t>(afd), res_addr, 0) == kSceKernelErrorBadf);
    TEST_ASSERT(CallHle3("sceIoCloseAsync", static_cast<uint32_t>(afd), 0, 0) == kSceKernelErrorBadf);

    // 4b. CloseAsync collected via PollAsync
    int32_t afd2 = CallHle3("sceIoOpenAsync", path_addr, 0x0001, 0);
    TEST_ASSERT(afd2 >= 3);
    TEST_ASSERT(CallHle3("sceIoWaitAsyncCB", static_cast<uint32_t>(afd2), res_addr, 0) == 0);
    TEST_ASSERT(CallHle3("sceIoCloseAsync", static_cast<uint32_t>(afd2), 0, 0) == 0);
    TEST_ASSERT(CallHle3("sceIoPollAsync", static_cast<uint32_t>(afd2), res_addr, 0) == 0);
    TEST_ASSERT(static_cast<int64_t>(GetGuestMemory().ReadU64(res_addr)) == 0);
    TEST_ASSERT(CallHle3("sceIoPollAsync", static_cast<uint32_t>(afd2), res_addr, 0) == kSceKernelErrorBadf);

    // 4c. sceIoGetstat on file, directory, and missing path
    const uint32_t stat_addr = 0x09003000u;
    WriteGuestStr(path_addr, "disc0:/PSP_GAME/USRDIR/DATA.BIN");
    TEST_ASSERT(CallHle3("sceIoGetstat", path_addr, stat_addr, 0) == 0);
    TEST_ASSERT((GetGuestMemory().ReadU32(stat_addr + 0x00u) & 0xF000u) == 0x2000u);
    TEST_ASSERT(GetGuestMemory().ReadU32(stat_addr + 0x04u) == 0x0020u);
    TEST_ASSERT(GetGuestMemory().ReadU64(stat_addr + 0x08u) == 14u);

    WriteGuestStr(path_addr, "disc0:/PSP_GAME/USRDIR");
    TEST_ASSERT(CallHle3("sceIoGetstat", path_addr, stat_addr, 0) == 0);
    TEST_ASSERT((GetGuestMemory().ReadU32(stat_addr + 0x00u) & 0xF000u) == 0x1000u);
    TEST_ASSERT(GetGuestMemory().ReadU32(stat_addr + 0x04u) == 0x0010u);

    WriteGuestStr(path_addr, "disc0:/PSP_GAME/USRDIR/NO_SUCH_FILE.BIN");
    TEST_ASSERT(CallHle3("sceIoGetstat", path_addr, stat_addr, 0) == kSceKernelErrorErrnoEnoent);

    // 5. ModuleMgr HLE PRX whitelist checks (AV modules vs unknown PRX)
    {
        const std::filesystem::path mod_dir = tmp_root / "disc" / "PSP_GAME" / "USRDIR" / "modules";
        std::filesystem::create_directories(mod_dir, ec);
        const char* kWhitelistPrxs[] = {
            "sc_sascore.prx",
            "audiocodec.prx",
            "libatrac3plus.prx",
            "videocodec.prx",
            "mpegbase.prx",
            "mpeg.prx",
            "psmf.prx",
            "libpsmfplayer.prx",
            "libfont.prx",
        };
        for (const char* name : kWhitelistPrxs)
        {
            std::ofstream f(mod_dir / name, std::ios::binary);
            f.write("~PSP", 4);
            f.close();

            WriteGuestStr(path_addr, std::string("disc0:/PSP_GAME/USRDIR/modules/") + name);
            const int32_t modid = CallHle3("sceKernelLoadModule", path_addr, 0, 0);
            TEST_ASSERT(modid > 0);
            TEST_ASSERT(CallHle3("sceKernelStartModule", static_cast<uint32_t>(modid), 0, 0) == 0);
            TEST_ASSERT(CallHle3("sceKernelStopModule", static_cast<uint32_t>(modid), 0, 0) == 0);
            TEST_ASSERT(CallHle3("sceKernelUnloadModule", static_cast<uint32_t>(modid), 0, 0) == 0);
        }

        std::ofstream unk(mod_dir / "unknown_test.prx", std::ios::binary);
        unk.write("~PSP", 4);
        unk.close();
        WriteGuestStr(path_addr, "disc0:/PSP_GAME/USRDIR/modules/unknown_test.prx");
        const int32_t unk_err = CallHle3("sceKernelLoadModule", path_addr, 0, 0);
        TEST_ASSERT(unk_err == kSceKernelErrorPrxTypeUnsupported);
    }

    // 7. sceIoDevctl("ms0:", 0x02425818, &ptr, 4, 0, 0) free space query.
    {
        const uint32_t dev_addr = 0x09003000u;
        const uint32_t ptr_box_addr = 0x09003100u;
        const uint32_t out_struct_addr = 0x09003200u;
        WriteGuestStr(dev_addr, "ms0:");
        GetGuestMemory().WriteU32(ptr_box_addr, out_struct_addr);
        std::memset(GetGuestMemory().Translate(out_struct_addr), 0, 20u);

        g_cpu.gpr[4] = dev_addr;
        g_cpu.gpr[5] = 0x02425818u;
        g_cpu.gpr[6] = ptr_box_addr;
        g_cpu.gpr[7] = 4u;
        g_cpu.gpr[8] = 0u;
        g_cpu.gpr[9] = 0u;
        repsp_recomp_hle_call(ComputeNid("sceIoDevctl"));
        TEST_ASSERT(static_cast<int32_t>(g_cpu.gpr[2]) == 0);

        const uint32_t max_clusters = GetGuestMemory().ReadU32(out_struct_addr + 0x00u);
        const uint32_t free_clusters = GetGuestMemory().ReadU32(out_struct_addr + 0x04u);
        const uint32_t sector_size = GetGuestMemory().ReadU32(out_struct_addr + 0x0Cu);
        const uint32_t sector_count = GetGuestMemory().ReadU32(out_struct_addr + 0x10u);
        TEST_ASSERT(sector_size == 512u);
        TEST_ASSERT(sector_count == 64u);
        TEST_ASSERT(max_clusters >= free_clusters);
        TEST_ASSERT(free_clusters <= 32768u);
        // Product must fit in positive signed 32-bit integer.
        const uint64_t free_bytes = static_cast<uint64_t>(free_clusters) * sector_size * sector_count;
        TEST_ASSERT(free_bytes <= 0x40000000ull);
    }

    // 8. sceKernelVolatileMemTryLock / Unlock and double-lock failure.
    {
        const uint32_t vm_ptr_addr = 0x09003300u;
        const uint32_t vm_size_addr = 0x09003304u;
        GetGuestMemory().WriteU32(vm_ptr_addr, 0u);
        GetGuestMemory().WriteU32(vm_size_addr, 0u);

        TEST_ASSERT(CallHle3("sceKernelVolatileMemTryLock", 0u, vm_ptr_addr, vm_size_addr) == 0);
        TEST_ASSERT(GetGuestMemory().ReadU32(vm_ptr_addr) == 0x08400000u);
        TEST_ASSERT(GetGuestMemory().ReadU32(vm_size_addr) == 0x00400000u);

        // Double lock fails with SCE_POWER_ERROR_TAKEN_SLOT.
        TEST_ASSERT(CallHle3("sceKernelVolatileMemTryLock", 0u, vm_ptr_addr, vm_size_addr) == kScePowerErrorTakenSlot);

        // Unlock succeeds, double unlock fails, re-lock succeeds.
        TEST_ASSERT(CallHle3("sceKernelVolatileMemUnlock", 0u, 0u, 0u) == 0);
        TEST_ASSERT(CallHle3("sceKernelVolatileMemUnlock", 0u, 0u, 0u) != 0);
        TEST_ASSERT(CallHle3("sceKernelVolatileMemTryLock", 0u, vm_ptr_addr, vm_size_addr) == 0);
        TEST_ASSERT(CallHle3("sceKernelVolatileMemUnlock", 0u, 0u, 0u) == 0);
    }

    kernel::Register(kernel::KernelConfig{}); // closes any remaining files cleanly
    std::filesystem::remove_all(tmp_root, ec);

    std::printf("iofile_probe passed.\n");
    return 0;
}
