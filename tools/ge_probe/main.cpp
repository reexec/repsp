#include "repsp/gpu/ge_interpreter.h"
#include "repsp/hle/ge.h"
#include "repsp/hle/kernel.h"
#include "repsp/recomp/guest_cpu.h"
#include "repsp/runtime/guest_memory.h"
#include "repsp/runtime/nid_registry.h"
#include "repsp/runtime/scheduler.h"

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <thread>
#include <vector>

#define TEST_ASSERT(cond) \
    do \
    { \
        if (!(cond)) \
        { \
            std::fprintf(stderr, "Assertion failed: %s at %s:%d\n", #cond, __FILE__, __LINE__); \
            std::fflush(nullptr); \
            std::_Exit(1); \
        } \
    } while (0)

namespace
{

struct MockCpuState
{
    uint32_t gpr[32] = {0};
    uint32_t fpr[32] = {0};
};

MockCpuState g_cpu;
int g_signal_calls = 0;
int g_finish_calls = 0;
uint32_t g_last_signal_arg0 = 0;
uint32_t g_last_signal_arg1 = 0;
uint32_t g_last_finish_arg0 = 0;
uint32_t g_last_finish_arg1 = 0;

constexpr uint32_t kSignalFuncAddr = 0x08901000u;
constexpr uint32_t kFinishFuncAddr = 0x08901100u;
constexpr uint32_t kPreemptLowEntry = 0x08901200u;
constexpr uint32_t kPreemptHighEntry = 0x08901300u;

uint32_t g_preempt_list1_addr = 0;
uint32_t g_preempt_list2_addr = 0;
int32_t g_preempt_hi_tid = -1;
bool g_long_list_done = false;
bool g_hi_woke_during_ge = false;
int32_t g_hi_enqueued_list_id = -1;

uint32_t InvokeNid(repsp::runtime::NidRegistry& reg, uint32_t nid,
                   uint32_t a0, uint32_t a1, uint32_t a2, uint32_t a3);

void MockSave(void* ctx) { std::memcpy(ctx, &g_cpu, sizeof(g_cpu)); }
void MockRestore(const void* ctx) { std::memcpy(&g_cpu, ctx, sizeof(g_cpu)); }
uint32_t MockGetGpr(int reg) { return (reg >= 0 && reg < 32) ? g_cpu.gpr[reg] : 0; }
void MockSetGpr(int reg, uint32_t val) { if (reg > 0 && reg < 32) g_cpu.gpr[reg] = val; }
uint32_t MockGetFpr(int reg) { return (reg >= 0 && reg < 32) ? g_cpu.fpr[reg] : 0; }
void MockSetFpr(int reg, uint32_t val) { if (reg >= 0 && reg < 32) g_cpu.fpr[reg] = val; }
void MockCallGuest(uint32_t addr)
{
    if (addr == kSignalFuncAddr)
    {
        ++g_signal_calls;
        g_last_signal_arg0 = g_cpu.gpr[4];
        g_last_signal_arg1 = g_cpu.gpr[5];
    }
    else if (addr == kFinishFuncAddr)
    {
        ++g_finish_calls;
        g_last_finish_arg0 = g_cpu.gpr[4];
        g_last_finish_arg1 = g_cpu.gpr[5];
    }
    else if (addr == kPreemptLowEntry)
    {
        auto& sched = repsp::runtime::GetScheduler();
        auto& nids = repsp::runtime::GetNidRegistry();
        TEST_ASSERT(sched.StartThread(g_preempt_hi_tid, 0, 0) == 0);
        const int32_t list_id = static_cast<int32_t>(
            InvokeNid(nids, 0xAB49E76Au, g_preempt_list1_addr, 0, static_cast<uint32_t>(-1), 0));
        TEST_ASSERT(list_id > 0);
        g_long_list_done = true;
        sched.ExitThread(0, false);
    }
    else if (addr == kPreemptHighEntry)
    {
        auto& sched = repsp::runtime::GetScheduler();
        auto& nids = repsp::runtime::GetNidRegistry();
        std::thread waker([&sched]()
        {
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
            sched.WakeupThread(g_preempt_hi_tid);
        });
        waker.detach();
        TEST_ASSERT(sched.SleepThread(false) == 0);
        if (!g_long_list_done)
        {
            g_hi_woke_during_ge = true;
            g_hi_enqueued_list_id = static_cast<int32_t>(
                InvokeNid(nids, 0xAB49E76Au, g_preempt_list2_addr, 0, static_cast<uint32_t>(-1), 0));
            TEST_ASSERT(g_hi_enqueued_list_id > 0);
        }
        sched.ExitThread(0, false);
    }
}

repsp_guest_cpu_ops MakeMockOps()
{
    repsp_guest_cpu_ops ops{};
    ops.context_size = sizeof(MockCpuState);
    ops.save = MockSave;
    ops.restore = MockRestore;
    ops.get_gpr = MockGetGpr;
    ops.set_gpr = MockSetGpr;
    ops.call_guest = MockCallGuest;
    ops.get_fpr = MockGetFpr;
    ops.set_fpr = MockSetFpr;
    return ops;
}

uint32_t InvokeNid(repsp::runtime::NidRegistry& reg, uint32_t nid,
                   uint32_t a0 = 0, uint32_t a1 = 0, uint32_t a2 = 0, uint32_t a3 = 0)
{
    g_cpu.gpr[4] = a0;
    g_cpu.gpr[5] = a1;
    g_cpu.gpr[6] = a2;
    g_cpu.gpr[7] = a3;
    TEST_ASSERT(reg.Invoke(nid));
    return g_cpu.gpr[2];
}

constexpr uint32_t GeCmd(uint8_t op, uint32_t arg)
{
    return (static_cast<uint32_t>(op) << 24) | (arg & 0x00FFFFFFu);
}

// GE opcodes
constexpr uint8_t kOpVaddr = 0x01;
constexpr uint8_t kOpPrim = 0x04;
constexpr uint8_t kOpBezier = 0x05;
constexpr uint8_t kOpJump = 0x08;
constexpr uint8_t kOpCall = 0x0A;
constexpr uint8_t kOpRet = 0x0B;
constexpr uint8_t kOpEnd = 0x0C;
constexpr uint8_t kOpSignal = 0x0E;
constexpr uint8_t kOpFinish = 0x0F;
constexpr uint8_t kOpBase = 0x10;
constexpr uint8_t kOpVtype = 0x12;
constexpr uint8_t kOpOffsetAddr = 0x13;
constexpr uint8_t kOpOriginAddr = 0x14;
constexpr uint8_t kOpTme = 0x1E;
constexpr uint8_t kOpShade = 0x50;
constexpr uint8_t kOpFbp = 0x9C;
constexpr uint8_t kOpFbw = 0x9D;
constexpr uint8_t kOpTbp0 = 0xA0;
constexpr uint8_t kOpTbw0 = 0xA8;
constexpr uint8_t kOpCbp = 0xB0;
constexpr uint8_t kOpCbph = 0xB1;
constexpr uint8_t kOpTsize0 = 0xB8;
constexpr uint8_t kOpTmode = 0xC2;
constexpr uint8_t kOpTpsm = 0xC3;
constexpr uint8_t kOpCload = 0xC4;
constexpr uint8_t kOpCmode = 0xC5;
constexpr uint8_t kOpTflt = 0xC6;
constexpr uint8_t kOpTexlevel = 0xC8;
constexpr uint8_t kOpTfunc = 0xC9;
constexpr uint8_t kOpPsm = 0xD2;
constexpr uint8_t kOpClear = 0xD3;
constexpr uint8_t kOpScissor1 = 0xD4;
constexpr uint8_t kOpScissor2 = 0xD5;

// NIDs
constexpr uint32_t kNidGeEdramGetAddr = 0xE47E40E4u;
constexpr uint32_t kNidGeSetCallback = 0xA4FC06A4u;
constexpr uint32_t kNidGeUnsetCallback = 0x05DB22CEu;
constexpr uint32_t kNidGeListEnQueue = 0xAB49E76Au;
constexpr uint32_t kNidGeListUpdateStallAddr = 0xE0D68148u;
constexpr uint32_t kNidGeListSync = 0x03444EB4u;
constexpr uint32_t kNidGeDrawSync = 0xB287BD61u;

struct VertexColorPos2D
{
    uint32_t color;
    int16_t x;
    int16_t y;
    int16_t z;
    int16_t pad;
};

struct VertexTexColorPos2D
{
    int16_t u;
    int16_t v;
    uint32_t color;
    int16_t x;
    int16_t y;
    int16_t z;
    int16_t pad;
};

void WriteList(uint32_t addr, const std::vector<uint32_t>& cmds)
{
    for (size_t i = 0; i < cmds.size(); ++i)
    {
        repsp_guest_write32(addr + static_cast<uint32_t>(i * 4), cmds[i]);
    }
}

uint32_t ReadVramPixel32(uint32_t fbp, uint32_t fbw, int x, int y)
{
    return repsp_guest_read32(fbp + static_cast<uint32_t>((y * static_cast<int>(fbw) + x) * 4));
}

} // namespace

int main()
{
    auto& mem = repsp::runtime::GetGuestMemory();
    TEST_ASSERT(mem.Initialize());

    auto& nids = repsp::runtime::GetNidRegistry();
    auto& sched = repsp::runtime::GetScheduler();
    repsp_guest_cpu_ops ops = MakeMockOps();
    repsp_recomp_register_cpu(&ops);
    repsp::hle::kernel::Register(repsp::hle::kernel::KernelConfig{});
    repsp::hle::ge::Register();

    // 1. sceGeEdramGetAddr
    const uint32_t edram = InvokeNid(nids, kNidGeEdramGetAddr);
    TEST_ASSERT(edram == 0x04000000u);

    constexpr uint32_t kFbAddr = 0x04000000u;
    constexpr uint32_t kFbw = 512u;
    constexpr uint32_t kListAddr = 0x08910000u;
    constexpr uint32_t kVertAddr = 0x08920000u;

    // 2. Clear + flat sprite
    {
        const VertexColorPos2D verts[4] = {
            { 0xFF102030u, 0, 0, 0, 0 },
            { 0xFF102030u, 64, 64, 0, 0 },
            { 0xFF445566u, 10, 10, 0, 0 },
            { 0xFF445566u, 20, 20, 0, 0 },
        };
        std::memcpy(mem.Translate(kVertAddr), verts, sizeof(verts));

        const std::vector<uint32_t> cmds = {
            GeCmd(kOpFbp, kFbAddr & 0x00FFFFFFu),
            GeCmd(kOpFbw, ((kFbAddr >> 8) & 0x00FF0000u) | kFbw),
            GeCmd(kOpPsm, 3), // 8888
            GeCmd(kOpScissor1, 0),
            GeCmd(kOpScissor2, (271u << 10) | 479u),
            // VTYPE: THROUGH (bit 23) | POS16 (2 << 7) | COL8888 (7 << 2)
            GeCmd(kOpVtype, (1u << 23) | (2u << 7) | (7u << 2)),
            GeCmd(kOpBase, (kVertAddr >> 8) & 0x00FF0000u),
            GeCmd(kOpVaddr, kVertAddr & 0x00FFFFFFu),
            GeCmd(kOpClear, 0x0301u), // clear + clear_color + clear_alpha
            GeCmd(kOpPrim, (6u << 16) | 2u), // sprites, 2 verts
            GeCmd(kOpClear, 0),
            GeCmd(kOpPrim, (6u << 16) | 2u), // flat sprite, next 2 verts
            GeCmd(kOpFinish, 0),
            GeCmd(kOpEnd, 0),
        };
        WriteList(kListAddr, cmds);

        const int32_t list_id = static_cast<int32_t>(
            InvokeNid(nids, kNidGeListEnQueue, kListAddr, 0, static_cast<uint32_t>(-1), 0));
        TEST_ASSERT(list_id > 0);
        TEST_ASSERT(InvokeNid(nids, kNidGeListSync, static_cast<uint32_t>(list_id), 1) == 0);
        TEST_ASSERT(InvokeNid(nids, kNidGeDrawSync, 0) == 0);

        TEST_ASSERT(ReadVramPixel32(kFbAddr, kFbw, 5, 5) == 0xFF102030u);
        TEST_ASSERT(ReadVramPixel32(kFbAddr, kFbw, 15, 15) == 0xFF445566u);
        TEST_ASSERT(ReadVramPixel32(kFbAddr, kFbw, 25, 25) == 0xFF102030u);
    }

    // 3. Vertex-colored Gouraud triangle
    {
        const VertexColorPos2D tri[3] = {
            { 0xFF0000FFu, 30, 10, 0, 0 }, // red
            { 0xFF00FF00u, 50, 10, 0, 0 }, // green
            { 0xFFFF0000u, 40, 30, 0, 0 }, // blue
        };
        std::memcpy(mem.Translate(kVertAddr), tri, sizeof(tri));

        const std::vector<uint32_t> cmds = {
            GeCmd(kOpShade, 1),
            GeCmd(kOpVtype, (1u << 23) | (2u << 7) | (7u << 2)),
            GeCmd(kOpBase, (kVertAddr >> 8) & 0x00FF0000u),
            GeCmd(kOpVaddr, kVertAddr & 0x00FFFFFFu),
            GeCmd(kOpPrim, (3u << 16) | 3u), // triangles, 3 verts
            GeCmd(kOpShade, 0),
            GeCmd(kOpFinish, 0),
            GeCmd(kOpEnd, 0),
        };
        WriteList(kListAddr, cmds);
        const int32_t list_id = static_cast<int32_t>(
            InvokeNid(nids, kNidGeListEnQueue, kListAddr, 0, static_cast<uint32_t>(-1), 0));
        TEST_ASSERT(list_id > 0);
        const uint32_t interior = ReadVramPixel32(kFbAddr, kFbw, 40, 16);
        TEST_ASSERT(interior != 0xFF102030u);
        TEST_ASSERT((interior & 0x000000FFu) > 0 && (interior & 0x0000FF00u) > 0 && (interior & 0x00FF0000u) > 0);
    }

    // 4. Textured sprites: 8888 linear, 4444 linear, T8 CLUT linear & swizzled
    {
        constexpr uint32_t kTexAddr = 0x08930000u;
        constexpr uint32_t kClutAddr = 0x08940000u;

        // 4a. 8888 linear 16x8 texture (bw=16)
        std::vector<uint32_t> tex8888(16 * 8, 0xFFABCDEFu);
        tex8888[0] = 0xFF112233u;
        tex8888[3 * 16 + 4] = 0xFF778899u;
        std::memcpy(mem.Translate(kTexAddr), tex8888.data(), tex8888.size() * 4);

        const VertexTexColorPos2D qverts[2] = {
            { 0, 0, 0xFFFFFFFFu, 0, 40, 0, 0 },
            { 16, 8, 0xFFFFFFFFu, 16, 48, 0, 0 },
        };
        std::memcpy(mem.Translate(kVertAddr), qverts, sizeof(qverts));

        const std::vector<uint32_t> cmds = {
            GeCmd(kOpTme, 1),
            GeCmd(kOpTmode, 0), // linear
            GeCmd(kOpTpsm, 3),  // 8888
            GeCmd(kOpTbp0, kTexAddr & 0x00FFFFFFu),
            GeCmd(kOpTbw0, ((kTexAddr >> 8) & 0x00FF0000u) | 16u),
            GeCmd(kOpTsize0, (3u << 8) | 4u), // 16x8
            GeCmd(kOpTfunc, 3), // REPLACE
            GeCmd(kOpVtype, (1u << 23) | (2u << 7) | (7u << 2) | 2u), // TEX16 | COL8888 | POS16 | THROUGH
            GeCmd(kOpBase, (kVertAddr >> 8) & 0x00FF0000u),
            GeCmd(kOpVaddr, kVertAddr & 0x00FFFFFFu),
            GeCmd(kOpPrim, (6u << 16) | 2u),
            GeCmd(kOpTme, 0),
            GeCmd(kOpFinish, 0),
            GeCmd(kOpEnd, 0),
        };
        WriteList(kListAddr, cmds);
        TEST_ASSERT(static_cast<int32_t>(InvokeNid(nids, kNidGeListEnQueue, kListAddr, 0, static_cast<uint32_t>(-1), 0)) > 0);
        TEST_ASSERT(ReadVramPixel32(kFbAddr, kFbw, 0, 40) == 0xFF112233u);
        TEST_ASSERT(ReadVramPixel32(kFbAddr, kFbw, 4, 43) == 0xFF778899u);

        // 4b. 4444 linear 16x8 texture
        std::vector<uint16_t> tex4444(16 * 8, 0xFFFFu);
        tex4444[2 * 16 + 5] = 0xF123u; // A=0xF, B=0x1, G=0x2, R=0x3 -> 0xFF112233
        std::memcpy(mem.Translate(kTexAddr), tex4444.data(), tex4444.size() * 2);
        const std::vector<uint32_t> cmds4444 = {
            GeCmd(kOpTme, 1),
            GeCmd(kOpTmode, 0),
            GeCmd(kOpTpsm, 2), // 4444
            GeCmd(kOpTbp0, kTexAddr & 0x00FFFFFFu),
            GeCmd(kOpTbw0, ((kTexAddr >> 8) & 0x00FF0000u) | 16u),
            GeCmd(kOpTsize0, (3u << 8) | 4u),
            GeCmd(kOpTfunc, 3),
            GeCmd(kOpVtype, (1u << 23) | (2u << 7) | (7u << 2) | 2u),
            GeCmd(kOpBase, (kVertAddr >> 8) & 0x00FF0000u),
            GeCmd(kOpVaddr, kVertAddr & 0x00FFFFFFu),
            GeCmd(kOpPrim, (6u << 16) | 2u),
            GeCmd(kOpTme, 0),
            GeCmd(kOpFinish, 0),
            GeCmd(kOpEnd, 0),
        };
        WriteList(kListAddr, cmds4444);
        TEST_ASSERT(static_cast<int32_t>(InvokeNid(nids, kNidGeListEnQueue, kListAddr, 0, static_cast<uint32_t>(-1), 0)) > 0);
        TEST_ASSERT(ReadVramPixel32(kFbAddr, kFbw, 5, 42) == 0xFF112233u);

        // 4c. T8 CLUT swizzled 16x8 texture (16 bytes wide x 8 rows = 1 swizzle block)
        uint32_t clut[256] = {0};
        clut[42] = 0xFFCCBBAAu;
        clut[99] = 0xFF334455u;
        std::memcpy(mem.Translate(kClutAddr), clut, sizeof(clut));

        std::vector<uint8_t> tex_t8(16 * 8, 42);
        // In 16-byte x 8-row swizzle, linear (x=7, y=5) is in block 0 at offset y*16 + x.
        tex_t8[5 * 16 + 7] = 99;
        std::memcpy(mem.Translate(kTexAddr), tex_t8.data(), tex_t8.size());

        const std::vector<uint32_t> cmds_t8 = {
            GeCmd(kOpCbp, kClutAddr & 0x00FFFFFFu),
            GeCmd(kOpCbph, (kClutAddr >> 8) & 0x00FF0000u),
            GeCmd(kOpCmode, 3u | (0xFFu << 8)), // 8888 CLUT, mask 0xFF
            GeCmd(kOpCload, 256u / 8u),        // 32 blocks of 8 entries
            GeCmd(kOpTme, 1),
            GeCmd(kOpTmode, 1),                // swizzled
            GeCmd(kOpTpsm, 5),                 // T8
            GeCmd(kOpTbp0, kTexAddr & 0x00FFFFFFu),
            GeCmd(kOpTbw0, ((kTexAddr >> 8) & 0x00FF0000u) | 16u),
            GeCmd(kOpTsize0, (3u << 8) | 4u),
            GeCmd(kOpTfunc, 3),
            GeCmd(kOpVtype, (1u << 23) | (2u << 7) | (7u << 2) | 2u),
            GeCmd(kOpBase, (kVertAddr >> 8) & 0x00FF0000u),
            GeCmd(kOpVaddr, kVertAddr & 0x00FFFFFFu),
            GeCmd(kOpPrim, (6u << 16) | 2u),
            GeCmd(kOpTme, 0),
            GeCmd(kOpFinish, 0),
            GeCmd(kOpEnd, 0),
        };
        WriteList(kListAddr, cmds_t8);
        TEST_ASSERT(static_cast<int32_t>(InvokeNid(nids, kNidGeListEnQueue, kListAddr, 0, static_cast<uint32_t>(-1), 0)) > 0);
        TEST_ASSERT(ReadVramPixel32(kFbAddr, kFbw, 0, 40) == 0xFFCCBBAAu);
        TEST_ASSERT(ReadVramPixel32(kFbAddr, kFbw, 7, 45) == 0xFF334455u);
    }

    // 5. Stall stop + UpdateStallAddr resume + SIGNAL/FINISH callbacks
    {
        constexpr uint32_t kCbDataAddr = 0x08950000u;
        repsp_guest_write32(kCbDataAddr + 0, kSignalFuncAddr);
        repsp_guest_write32(kCbDataAddr + 4, 0x11110001u);
        repsp_guest_write32(kCbDataAddr + 8, kFinishFuncAddr);
        repsp_guest_write32(kCbDataAddr + 12, 0x22220002u);

        const int32_t cb_id = static_cast<int32_t>(
            InvokeNid(nids, kNidGeSetCallback, kCbDataAddr));
        TEST_ASSERT(cb_id >= 0);

        const VertexColorPos2D post_stall[2] = {
            { 0xFFCAFE01u, 100, 100, 0, 0 },
            { 0xFFCAFE01u, 110, 110, 0, 0 },
        };
        std::memcpy(mem.Translate(kVertAddr), post_stall, sizeof(post_stall));

        const std::vector<uint32_t> cmds = {
            GeCmd(kOpSignal, 0x00001234u),
            GeCmd(kOpVtype, (1u << 23) | (2u << 7) | (7u << 2)),
            GeCmd(kOpBase, (kVertAddr >> 8) & 0x00FF0000u),
            GeCmd(kOpVaddr, kVertAddr & 0x00FFFFFFu), // index 3 -> stall at index 4 (16 bytes)
            GeCmd(kOpPrim, (6u << 16) | 2u),
            GeCmd(kOpFinish, 0x00005678u),
            GeCmd(kOpEnd, 0),
        };
        WriteList(kListAddr, cmds);

        const uint32_t stall1 = kListAddr + 4u * 4u;
        const uint32_t stall_end = kListAddr + static_cast<uint32_t>(cmds.size() * 4u);

        const int32_t list_id = static_cast<int32_t>(
            InvokeNid(nids, kNidGeListEnQueue, kListAddr, stall1, static_cast<uint32_t>(cb_id), 0));
        TEST_ASSERT(list_id > 0);
        TEST_ASSERT(InvokeNid(nids, kNidGeListSync, static_cast<uint32_t>(list_id), 1) ==
                    repsp::gpu::kGeListStalled);
        TEST_ASSERT(ReadVramPixel32(kFbAddr, kFbw, 105, 105) != 0xFFCAFE01u);

        TEST_ASSERT(InvokeNid(nids, kNidGeListUpdateStallAddr, static_cast<uint32_t>(list_id), stall_end) == 0);
        TEST_ASSERT(InvokeNid(nids, kNidGeListSync, static_cast<uint32_t>(list_id), 1) ==
                    repsp::gpu::kGeListDone);
        TEST_ASSERT(InvokeNid(nids, kNidGeListSync, static_cast<uint32_t>(list_id), 0) == 0);
        TEST_ASSERT(InvokeNid(nids, kNidGeDrawSync, 1) == repsp::gpu::kGeListDone);
        TEST_ASSERT(ReadVramPixel32(kFbAddr, kFbw, 105, 105) == 0xFFCAFE01u);

        sched.DeliverPendingInterrupts();
        TEST_ASSERT(g_signal_calls == 1);
        TEST_ASSERT(g_finish_calls == 1);
        TEST_ASSERT(g_last_signal_arg0 == 0x1234u);
        TEST_ASSERT(g_last_signal_arg1 == 0x11110001u);
        TEST_ASSERT(g_last_finish_arg0 == 0x5678u);
        TEST_ASSERT(g_last_finish_arg1 == 0x22220002u);

        TEST_ASSERT(InvokeNid(nids, kNidGeUnsetCallback, static_cast<uint32_t>(cb_id)) == 0);
    }

    // 6. SIGNAL + END does not terminate the list; drawing after END executes
    {
        const VertexColorPos2D sig_verts[2] = {
            { 0xFF00AAFFu, 120, 120, 0, 0 },
            { 0xFF00AAFFu, 130, 130, 0, 0 },
        };
        std::memcpy(mem.Translate(kVertAddr), sig_verts, sizeof(sig_verts));

        const std::vector<uint32_t> cmds = {
            GeCmd(kOpSignal, 0x00001111u),
            GeCmd(kOpEnd, 0),
            GeCmd(kOpVtype, (1u << 23) | (2u << 7) | (7u << 2)),
            GeCmd(kOpBase, (kVertAddr >> 8) & 0x00FF0000u),
            GeCmd(kOpVaddr, kVertAddr & 0x00FFFFFFu),
            GeCmd(kOpPrim, (6u << 16) | 2u),
            GeCmd(kOpFinish, 0),
            GeCmd(kOpEnd, 0),
        };
        WriteList(kListAddr, cmds);
        const int32_t lid = static_cast<int32_t>(
            InvokeNid(nids, kNidGeListEnQueue, kListAddr, 0, static_cast<uint32_t>(-1), 0));
        TEST_ASSERT(lid > 0);
        TEST_ASSERT(InvokeNid(nids, kNidGeListSync, static_cast<uint32_t>(lid), 1) == repsp::gpu::kGeListDone);
        TEST_ASSERT(ReadVramPixel32(kFbAddr, kFbw, 125, 125) == 0xFF00AAFFu);
    }

    // 7. CALL sub-list -> stall inside sub-list -> resume -> RET -> draw
    {
        constexpr uint32_t kSubListAddr = 0x08914000u;
        const VertexColorPos2D call_verts[2] = {
            { 0xFF123456u, 140, 140, 0, 0 },
            { 0xFF123456u, 150, 150, 0, 0 },
        };
        std::memcpy(mem.Translate(kVertAddr), call_verts, sizeof(call_verts));

        const std::vector<uint32_t> sub_cmds = {
            GeCmd(kOpBase, (kVertAddr >> 8) & 0x00FF0000u), // index 0
            GeCmd(kOpVaddr, kVertAddr & 0x00FFFFFFu),       // index 1 -> stall here (kSubListAddr + 8)
            GeCmd(kOpRet, 0),                               // index 2
        };
        WriteList(kSubListAddr, sub_cmds);

        const std::vector<uint32_t> main_cmds = {
            GeCmd(kOpVtype, (1u << 23) | (2u << 7) | (7u << 2)),
            GeCmd(kOpBase, (kSubListAddr >> 8) & 0x00FF0000u),
            GeCmd(kOpCall, kSubListAddr & 0x00FFFFFFu),
            GeCmd(kOpPrim, (6u << 16) | 2u),
            GeCmd(kOpFinish, 0),
            GeCmd(kOpEnd, 0),
        };
        WriteList(kListAddr, main_cmds);

        const uint32_t sub_stall = kSubListAddr + 2u * 4u;
        const uint32_t main_end = kListAddr + static_cast<uint32_t>(main_cmds.size() * 4u);
        const int32_t lid = static_cast<int32_t>(
            InvokeNid(nids, kNidGeListEnQueue, kListAddr, sub_stall, static_cast<uint32_t>(-1), 0));
        TEST_ASSERT(lid > 0);
        TEST_ASSERT(InvokeNid(nids, kNidGeListSync, static_cast<uint32_t>(lid), 1) == repsp::gpu::kGeListStalled);
        TEST_ASSERT(ReadVramPixel32(kFbAddr, kFbw, 145, 145) != 0xFF123456u);

        TEST_ASSERT(InvokeNid(nids, kNidGeListUpdateStallAddr, static_cast<uint32_t>(lid), main_end) == 0);
        TEST_ASSERT(InvokeNid(nids, kNidGeListSync, static_cast<uint32_t>(lid), 1) == repsp::gpu::kGeListDone);
        TEST_ASSERT(ReadVramPixel32(kFbAddr, kFbw, 145, 145) == 0xFF123456u);
    }

    // 8. ORIGIN_ADDR + relative JUMP & OFFSET_ADDR + VADDR
    {
        const VertexColorPos2D rel_verts[2] = {
            { 0xFF776655u, 160, 160, 0, 0 },
            { 0xFF776655u, 170, 170, 0, 0 },
        };
        std::memcpy(mem.Translate(kVertAddr), rel_verts, sizeof(rel_verts));

        // Base 0 + ORIGIN_ADDR (at kListAddr + 4) -> JUMP +12 skips index 2 (NOP/BAD) to index 4
        const std::vector<uint32_t> cmds = {
            GeCmd(kOpBase, 0),                              // index 0
            GeCmd(kOpOriginAddr, 0),                        // index 1: offset = kListAddr + 4
            GeCmd(kOpJump, 12u),                            // index 2: target = (kListAddr + 4) + 12 = index 4
            GeCmd(kOpFinish, 0),                            // index 3: skipped
            GeCmd(kOpVtype, (1u << 23) | (2u << 7) | (7u << 2)), // index 4
            GeCmd(kOpOffsetAddr, (kVertAddr >> 8) & 0x00FFFFFFu), // index 5: offset = kVertAddr
            GeCmd(kOpVaddr, 0),                             // index 6: vaddr = kVertAddr
            GeCmd(kOpPrim, (6u << 16) | 2u),                // index 7
            GeCmd(kOpFinish, 0),                            // index 8
            GeCmd(kOpEnd, 0),                               // index 9
        };
        WriteList(kListAddr, cmds);
        const int32_t lid = static_cast<int32_t>(
            InvokeNid(nids, kNidGeListEnQueue, kListAddr, 0, static_cast<uint32_t>(-1), 0));
        TEST_ASSERT(lid > 0);
        TEST_ASSERT(ReadVramPixel32(kFbAddr, kFbw, 165, 165) == 0xFF776655u);
    }

    // 9. Queue order: second list stays Queued while first list is stalled
    {
        constexpr uint32_t kList2Addr = 0x08918000u;
        const VertexColorPos2D q_verts[4] = {
            { 0xFFAAAAAAu, 180, 180, 0, 0 },
            { 0xFFAAAAAAu, 190, 190, 0, 0 },
            { 0xFFBBBBBBu, 180, 180, 0, 0 },
            { 0xFFBBBBBBu, 190, 190, 0, 0 },
        };
        std::memcpy(mem.Translate(kVertAddr), q_verts, sizeof(q_verts));

        const std::vector<uint32_t> cmds1 = {
            GeCmd(kOpVtype, (1u << 23) | (2u << 7) | (7u << 2)),
            GeCmd(kOpBase, (kVertAddr >> 8) & 0x00FF0000u),
            GeCmd(kOpVaddr, kVertAddr & 0x00FFFFFFu),
            GeCmd(kOpPrim, (6u << 16) | 2u),
            GeCmd(kOpFinish, 0),
            GeCmd(kOpEnd, 0),
        };
        WriteList(kListAddr, cmds1);

        const std::vector<uint32_t> cmds2 = {
            GeCmd(kOpPrim, (6u << 16) | 2u),
            GeCmd(kOpFinish, 0),
            GeCmd(kOpEnd, 0),
        };
        WriteList(kList2Addr, cmds2);

        const int32_t lid1 = static_cast<int32_t>(
            InvokeNid(nids, kNidGeListEnQueue, kListAddr, kListAddr + 3u * 4u, static_cast<uint32_t>(-1), 0));
        TEST_ASSERT(InvokeNid(nids, kNidGeListSync, static_cast<uint32_t>(lid1), 1) == repsp::gpu::kGeListStalled);

        const int32_t lid2 = static_cast<int32_t>(
            InvokeNid(nids, kNidGeListEnQueue, kList2Addr, 0, static_cast<uint32_t>(-1), 0));
        TEST_ASSERT(InvokeNid(nids, kNidGeListSync, static_cast<uint32_t>(lid2), 1) == repsp::gpu::kGeListQueued);
        TEST_ASSERT(ReadVramPixel32(kFbAddr, kFbw, 185, 185) != 0xFFBBBBBBu);

        // Resume lid1 -> both lid1 and lid2 finish in order; lid2 overwrites (185,185) with 0xFFBBBBBB
        TEST_ASSERT(InvokeNid(nids, kNidGeListUpdateStallAddr, static_cast<uint32_t>(lid1),
                              kListAddr + static_cast<uint32_t>(cmds1.size() * 4u)) == 0);
        TEST_ASSERT(InvokeNid(nids, kNidGeListSync, static_cast<uint32_t>(lid1), 1) == repsp::gpu::kGeListDone);
        TEST_ASSERT(InvokeNid(nids, kNidGeListSync, static_cast<uint32_t>(lid2), 1) == repsp::gpu::kGeListDone);
        TEST_ASSERT(ReadVramPixel32(kFbAddr, kFbw, 185, 185) == 0xFFBBBBBBu);
    }

    // 10. Triangle top-left fill rule: axis-aligned 2-triangle quad excludes bottom/right edges
    {
        const VertexColorPos2D quad[6] = {
            { 0xFF00FF00u, 10, 200, 0, 0 },
            { 0xFF00FF00u, 20, 200, 0, 0 },
            { 0xFF00FF00u, 10, 210, 0, 0 },
            { 0xFF00FF00u, 10, 210, 0, 0 },
            { 0xFF00FF00u, 20, 200, 0, 0 },
            { 0xFF00FF00u, 20, 210, 0, 0 },
        };
        constexpr uint32_t kQuadVertAddr = kVertAddr + 0x100u;
        std::memcpy(mem.Translate(kQuadVertAddr), quad, sizeof(quad));

        const std::vector<uint32_t> cmds = {
            GeCmd(kOpVtype, (1u << 23) | (2u << 7) | (7u << 2)),
            GeCmd(kOpBase, (kQuadVertAddr >> 8) & 0x00FF0000u),
            GeCmd(kOpVaddr, kQuadVertAddr & 0x00FFFFFFu),
            GeCmd(kOpPrim, (3u << 16) | 6u), // triangles, 6 verts
            GeCmd(kOpFinish, 0),
            GeCmd(kOpEnd, 0),
        };
        WriteList(kListAddr, cmds);
        TEST_ASSERT(static_cast<int32_t>(InvokeNid(nids, kNidGeListEnQueue, kListAddr, 0, static_cast<uint32_t>(-1), 0)) > 0);
        // Interior [10, 20) x [200, 210) is filled
        TEST_ASSERT(ReadVramPixel32(kFbAddr, kFbw, 10, 200) == 0xFF00FF00u);
        TEST_ASSERT(ReadVramPixel32(kFbAddr, kFbw, 19, 209) == 0xFF00FF00u);
        // Right edge (x=20) and bottom edge (y=210) remain untouched (0x00000000)
        TEST_ASSERT(ReadVramPixel32(kFbAddr, kFbw, 20, 200) == 0x00000000u);
        TEST_ASSERT(ReadVramPixel32(kFbAddr, kFbw, 10, 210) == 0x00000000u);
        TEST_ASSERT(ReadVramPixel32(kFbAddr, kFbw, 20, 210) == 0x00000000u);
    }

    // 11. Unsupported primitives & out-of-bounds VRAM write counting + sceGeBreak unregistered
    {
        const std::vector<uint32_t> cmds = {
            GeCmd(kOpPrim, (0u << 16) | 1u), // points (unsupported)
            GeCmd(kOpBezier, 0),             // bezier (unsupported)
            GeCmd(kOpFinish, 0),
            GeCmd(kOpEnd, 0),
        };
        WriteList(kListAddr, cmds);
        TEST_ASSERT(static_cast<int32_t>(InvokeNid(nids, kNidGeListEnQueue, kListAddr, 0, static_cast<uint32_t>(-1), 0)) > 0);
        const auto& st = repsp::hle::ge::GetStats();
        TEST_ASSERT(st.unsupported_prims[0] == 1);
        TEST_ASSERT(st.unsupported_bezier == 1);

        // Out-of-bounds VRAM write: FBP near end of 2 MiB VRAM with stride 512
        const uint32_t oob_fb = 0x041FF000u;
        const std::vector<uint32_t> oob_cmds = {
            GeCmd(kOpFbp, oob_fb & 0x00FFFFFFu),
            GeCmd(kOpFbw, ((oob_fb >> 8) & 0x00FF0000u) | kFbw),
            GeCmd(kOpVtype, (1u << 23) | (2u << 7) | (7u << 2)),
            GeCmd(kOpBase, (kVertAddr >> 8) & 0x00FF0000u),
            GeCmd(kOpVaddr, kVertAddr & 0x00FFFFFFu),
            GeCmd(kOpPrim, (6u << 16) | 2u), // sprite at (180,180)..(190,190) -> way past 2 MiB VRAM
            GeCmd(kOpFinish, 0),
            GeCmd(kOpEnd, 0),
        };
        WriteList(kListAddr, oob_cmds);
        TEST_ASSERT(static_cast<int32_t>(InvokeNid(nids, kNidGeListEnQueue, kListAddr, 0, static_cast<uint32_t>(-1), 0)) > 0);
        TEST_ASSERT(repsp::gpu::GetOutOfBoundsVramWriteCount() > 0);
        TEST_ASSERT(nids.Find(0xB448EC0Du) == nullptr); // sceGeBreak unregistered
        TEST_ASSERT(nids.Find(0x4C06E472u) == nullptr); // sceGeContinue unregistered
    }

    // 12. Color test (CTE/CTEST/CREF/CMSK): NOTEQUAL discards masked color-key pixels
    {
        const VertexColorPos2D bg[2] = {
            { 0xFF112233u, 30, 200, 0, 0 },
            { 0xFF112233u, 50, 220, 0, 0 },
        };
        const VertexColorPos2D key_rect[2] = {
            { 0xFFFF00FFu, 32, 202, 0, 0 },
            { 0xFFFF00FFu, 42, 212, 0, 0 },
        };
        const VertexColorPos2D pass_rect[2] = {
            { 0xFF00AA00u, 42, 202, 0, 0 },
            { 0xFF00AA00u, 48, 212, 0, 0 },
        };
        constexpr uint32_t kCtestVertAddr = kVertAddr + 0x200u;
        std::memcpy(mem.Translate(kCtestVertAddr), bg, sizeof(bg));
        std::memcpy(mem.Translate(kCtestVertAddr + 0x20u), key_rect, sizeof(key_rect));
        std::memcpy(mem.Translate(kCtestVertAddr + 0x40u), pass_rect, sizeof(pass_rect));

        const std::vector<uint32_t> cmds = {
            GeCmd(kOpFbp, kFbAddr & 0x00FFFFFFu),
            GeCmd(kOpFbw, ((kFbAddr >> 8) & 0x00FF0000u) | kFbw),
            GeCmd(kOpPsm, 3u), // 8888
            GeCmd(kOpVtype, (1u << 23) | (2u << 7) | (7u << 2)),
            GeCmd(kOpBase, (kCtestVertAddr >> 8) & 0x00FF0000u),
            GeCmd(kOpVaddr, kCtestVertAddr & 0x00FFFFFFu),
            GeCmd(0x27u, 0u), // CTE off
            GeCmd(kOpPrim, (6u << 16) | 2u),
            GeCmd(0x27u, 1u),        // CTE on
            GeCmd(0xD8u, 3u),        // CTEST = NOTEQUAL
            GeCmd(0xD9u, 0xC000C0u), // CREF = masked magenta
            GeCmd(0xDAu, 0xC0C0C0u), // CMSK
            GeCmd(kOpVaddr, (kCtestVertAddr + 0x20u) & 0x00FFFFFFu),
            GeCmd(kOpPrim, (6u << 16) | 2u), // magenta -> discarded
            GeCmd(kOpVaddr, (kCtestVertAddr + 0x40u) & 0x00FFFFFFu),
            GeCmd(kOpPrim, (6u << 16) | 2u), // green -> drawn
            GeCmd(0x27u, 0u),                // CTE off
            GeCmd(kOpFinish, 0),
            GeCmd(kOpEnd, 0),
        };
        WriteList(kListAddr, cmds);
        TEST_ASSERT(static_cast<int32_t>(InvokeNid(nids, kNidGeListEnQueue, kListAddr, 0, static_cast<uint32_t>(-1), 0)) > 0);
        TEST_ASSERT(ReadVramPixel32(kFbAddr, kFbw, 35, 205) == 0xFF112233u);
        TEST_ASSERT(ReadVramPixel32(kFbAddr, kFbw, 45, 205) == 0xFF00AA00u);
    }

    // 13. Preemption during long GE list & re-entrant ListEnQueue ordering
    {
        auto& psched = repsp::runtime::GetScheduler();
        psched.SetWakeLatencyProfiling(true);

        constexpr uint32_t kPreemptList1 = 0x08920000u;
        constexpr uint32_t kPreemptList2 = 0x08928000u;
        constexpr uint32_t kPreemptVert1 = 0x08914000u;
        constexpr uint32_t kPreemptVert2 = 0x08914100u;
        g_preempt_list1_addr = kPreemptList1;
        g_preempt_list2_addr = kPreemptList2;
        g_long_list_done = false;
        g_hi_woke_during_ge = false;
        g_hi_enqueued_list_id = -1;

        const VertexColorPos2D rect1[2] = {
            { 0xFF224466u, 0, 0, 0, 0 },
            { 0xFF224466u, 220, 220, 0, 0 },
        };
        const VertexColorPos2D rect2[2] = {
            { 0xFF998877u, 5, 5, 0, 0 },
            { 0xFF998877u, 25, 25, 0, 0 },
        };
        std::memcpy(mem.Translate(kPreemptVert1), rect1, sizeof(rect1));
        std::memcpy(mem.Translate(kPreemptVert2), rect2, sizeof(rect2));

        std::vector<uint32_t> cmds1 = {
            GeCmd(kOpFbp, kFbAddr & 0x00FFFFFFu),
            GeCmd(kOpFbw, ((kFbAddr >> 8) & 0x00FF0000u) | kFbw),
            GeCmd(kOpPsm, 3u),
            GeCmd(kOpVtype, (1u << 23) | (2u << 7) | (7u << 2)),
            GeCmd(kOpBase, (kPreemptVert1 >> 8) & 0x00FF0000u),
        };
        for (int i = 0; i < 3000; ++i)
        {
            cmds1.push_back(GeCmd(kOpVaddr, kPreemptVert1 & 0x00FFFFFFu));
            cmds1.push_back(GeCmd(kOpPrim, (6u << 16) | 2u));
        }
        cmds1.push_back(GeCmd(kOpFinish, 0));
        cmds1.push_back(GeCmd(kOpEnd, 0));
        WriteList(kPreemptList1, cmds1);

        const std::vector<uint32_t> cmds2 = {
            GeCmd(kOpFbp, kFbAddr & 0x00FFFFFFu),
            GeCmd(kOpFbw, ((kFbAddr >> 8) & 0x00FF0000u) | kFbw),
            GeCmd(kOpPsm, 3u),
            GeCmd(kOpVtype, (1u << 23) | (2u << 7) | (7u << 2)),
            GeCmd(kOpBase, (kPreemptVert2 >> 8) & 0x00FF0000u),
            GeCmd(kOpVaddr, kPreemptVert2 & 0x00FFFFFFu),
            GeCmd(kOpPrim, (6u << 16) | 2u),
            GeCmd(kOpFinish, 0),
            GeCmd(kOpEnd, 0),
        };
        WriteList(kPreemptList2, cmds2);

        const int32_t low_tid = psched.CreateThread("ge_low", kPreemptLowEntry, 0x30, 0x4000, 0, 0);
        g_preempt_hi_tid = psched.CreateThread("ge_hi", kPreemptHighEntry, 0x10, 0x4000, 0, 0);
        TEST_ASSERT(low_tid > 0 && g_preempt_hi_tid > 0);
        psched.Run(low_tid);

        TEST_ASSERT(g_long_list_done);
        TEST_ASSERT(g_hi_woke_during_ge);
        TEST_ASSERT(g_hi_enqueued_list_id > 0);
        TEST_ASSERT(repsp::hle::ge::GetStats().yield_points > 0);
        TEST_ASSERT(ReadVramPixel32(kFbAddr, kFbw, 10, 10) == 0xFF998877u);
        TEST_ASSERT(ReadVramPixel32(kFbAddr, kFbw, 50, 50) == 0xFF224466u);
    }

    // 8. Uncached (0x40000000) list/stall addresses must stall after JUMP/CALL
    {
        constexpr uint32_t kUncachedList = 0x48980000u;
        constexpr uint32_t kPhysList = 0x08980000u;
        constexpr uint32_t kStaleVerts = 0x08981000u;
        constexpr uint32_t kClearVerts = 0x08981040u;

        // Clear target region in VRAM to black (0xFF000000) before the test.
        const VertexColorPos2D clear_rect[2] = {
            { 0xFF000000u, 0, 0, 0, 0 },
            { 0xFF000000u, 40, 40, 0, 0 },
        };
        const VertexColorPos2D stale_rect[2] = {
            { 0xFF0000FFu, 0, 0, 0, 0 },
            { 0xFF0000FFu, 40, 40, 0, 0 },
        };
        std::memcpy(mem.Translate(kClearVerts), clear_rect, sizeof(clear_rect));
        std::memcpy(mem.Translate(kStaleVerts), stale_rect, sizeof(stale_rect));

        // Pre-populate the list buffer with commands:
        //   [0x00..0x0C] BASE + JUMP -> 0x08980010
        //   [0x10..0x24] clear rect to black (stall sits at 0x48980028)
        //   [0x28..0x38] stale red rect left over from a prior frame
        const uint32_t kJumpTarget = kPhysList + 0x10u;
        const uint32_t kStallAddr = kUncachedList + 0x28u;
        const std::vector<uint32_t> cmds = {
            GeCmd(kOpBase, (kJumpTarget >> 8) & 0x00FF0000u),
            GeCmd(kOpJump, kJumpTarget & 0x00FFFFFFu),
            GeCmd(0, 0),
            GeCmd(0, 0),
            // 0x10:
            GeCmd(kOpFbp, kFbAddr & 0x00FFFFFFu),
            GeCmd(kOpFbw, ((kFbAddr >> 8) & 0x00FF0000u) | kFbw),
            GeCmd(kOpPsm, 3u),
            GeCmd(kOpVtype, (1u << 23) | (2u << 7) | (7u << 2)),
            GeCmd(kOpBase, (kClearVerts >> 8) & 0x00FF0000u),
            GeCmd(kOpVaddr, kClearVerts & 0x00FFFFFFu),
            // 0x28 (stall point): stale leftover commands start here
            GeCmd(kOpBase, (kStaleVerts >> 8) & 0x00FF0000u),
            GeCmd(kOpVaddr, kStaleVerts & 0x00FFFFFFu),
            GeCmd(kOpPrim, (6u << 16) | 2u),
            GeCmd(kOpFinish, 0),
            GeCmd(kOpEnd, 0),
        };
        WriteList(kPhysList, cmds);

        // Pre-fill VRAM pixel (10, 10) with black so we detect if the stale red rect runs.
        const std::vector<uint32_t> init_clear = {
            GeCmd(kOpFbp, kFbAddr & 0x00FFFFFFu),
            GeCmd(kOpFbw, ((kFbAddr >> 8) & 0x00FF0000u) | kFbw),
            GeCmd(kOpPsm, 3u),
            GeCmd(kOpVtype, (1u << 23) | (2u << 7) | (7u << 2)),
            GeCmd(kOpBase, (kClearVerts >> 8) & 0x00FF0000u),
            GeCmd(kOpVaddr, kClearVerts & 0x00FFFFFFu),
            GeCmd(kOpPrim, (6u << 16) | 2u),
            GeCmd(kOpFinish, 0),
            GeCmd(kOpEnd, 0),
        };
        WriteList(kListAddr, init_clear);
        TEST_ASSERT(static_cast<int32_t>(InvokeNid(nids, kNidGeListEnQueue, kListAddr, 0, static_cast<uint32_t>(-1), 0)) > 0);
        TEST_ASSERT(ReadVramPixel32(kFbAddr, kFbw, 10, 10) == 0xFF000000u);

        const int32_t list_id = static_cast<int32_t>(
            InvokeNid(nids, kNidGeListEnQueue, kUncachedList, kUncachedList, static_cast<uint32_t>(-1), 0));
        TEST_ASSERT(list_id > 0);
        TEST_ASSERT(InvokeNid(nids, kNidGeListUpdateStallAddr, static_cast<uint32_t>(list_id), kStallAddr) == 0);
        TEST_ASSERT(static_cast<int32_t>(InvokeNid(nids, kNidGeListSync, static_cast<uint32_t>(list_id), 1)) ==
                    repsp::gpu::kGeListStalled);
        TEST_ASSERT(ReadVramPixel32(kFbAddr, kFbw, 10, 10) == 0xFF000000u);

        // Overwrite the stale region with FINISH + END and advance stall to complete cleanly.
        const std::vector<uint32_t> finish_tail = {
            GeCmd(kOpFinish, 0),
            GeCmd(kOpEnd, 0),
        };
        WriteList(kPhysList + 0x28u, finish_tail);
        TEST_ASSERT(InvokeNid(nids, kNidGeListUpdateStallAddr,
                              static_cast<uint32_t>(list_id), kStallAddr + 8u) == 0);
        TEST_ASSERT(InvokeNid(nids, kNidGeListSync, static_cast<uint32_t>(list_id), 0) == 0);
        TEST_ASSERT(ReadVramPixel32(kFbAddr, kFbw, 10, 10) == 0xFF000000u);
    }

    // Texture filter, mipmap level, and TEXLEVEL state decoding into DrawState.
    {
        std::vector<uint32_t> cmds;
        cmds.push_back(GeCmd(kOpTmode, (3u << 16) | 1u));
        cmds.push_back(GeCmd(kOpTflt, (1u << 8) | 5u));
        // TEXLEVEL: mode=1 (const), bias=-1.5 (-24 = 0xE8 in signed 4.4)
        cmds.push_back(GeCmd(kOpTexlevel, (0xE8u << 16) | 1u));
        for (uint8_t lvl = 0; lvl < 8; ++lvl)
        {
            const uint32_t addr = 0x04100000u + static_cast<uint32_t>(lvl) * 0x10000u;
            const uint32_t bw = 128u >> (lvl < 4 ? lvl : 4);
            const uint32_t w_log = 7u - (lvl < 7 ? lvl : 7);
            const uint32_t h_log = 6u - (lvl < 6 ? lvl : 6);
            cmds.push_back(GeCmd(static_cast<uint8_t>(kOpTbp0 + lvl), addr & 0x00FFFFFFu));
            cmds.push_back(GeCmd(static_cast<uint8_t>(kOpTbw0 + lvl), ((addr >> 8) & 0x00FF0000u) | bw));
            cmds.push_back(GeCmd(static_cast<uint8_t>(kOpTsize0 + lvl), (h_log << 8) | w_log));
        }
        cmds.push_back(GeCmd(kOpFinish, 0));
        cmds.push_back(GeCmd(kOpEnd, 0));
        WriteList(kListAddr, cmds);
        TEST_ASSERT(static_cast<int32_t>(InvokeNid(nids, kNidGeListEnQueue, kListAddr, 0, static_cast<uint32_t>(-1), 0)) > 0);

        const auto& ds = repsp::gpu::GetGeInterpreter().GetDrawState();
        TEST_ASSERT(ds.tex_swizzle == 1);
        TEST_ASSERT(ds.tex_max_level == 3);
        TEST_ASSERT(ds.tex_min_filter == 5);
        TEST_ASSERT(ds.tex_mag_filter == 1);
        TEST_ASSERT(ds.tex_level_mode == 1);
        TEST_ASSERT(ds.tex_lod_bias == -1.5f);
        TEST_ASSERT(ds.tex_addr == 0x04100000u);
        TEST_ASSERT(ds.tex_bw == 128);
        TEST_ASSERT(ds.tex_w == 128);
        TEST_ASSERT(ds.tex_h == 64);
        for (int lvl = 0; lvl < 8; ++lvl)
        {
            const uint32_t expected_addr = 0x04100000u + static_cast<uint32_t>(lvl) * 0x10000u;
            const int expected_bw = 128 >> (lvl < 4 ? lvl : 4);
            const int expected_w = 1 << (7 - (lvl < 7 ? lvl : 7));
            const int expected_h = 1 << (6 - (lvl < 6 ? lvl : 6));
            TEST_ASSERT(ds.tex_level_addr[lvl] == expected_addr);
            TEST_ASSERT(ds.tex_level_bw[lvl] == expected_bw);
            TEST_ASSERT(ds.tex_level_w[lvl] == expected_w);
            TEST_ASSERT(ds.tex_level_h[lvl] == expected_h);
        }

        // Also test positive TEXLEVEL bias (+2.25 = +36 = 0x24) and TFLT 0x000604.
        const std::vector<uint32_t> cmds2 = {
            GeCmd(kOpTflt, 0x000604u),
            GeCmd(kOpTexlevel, (0x24u << 16) | 2u),
            GeCmd(kOpFinish, 0),
            GeCmd(kOpEnd, 0),
        };
        WriteList(kListAddr, cmds2);
        TEST_ASSERT(static_cast<int32_t>(InvokeNid(nids, kNidGeListEnQueue, kListAddr, 0, static_cast<uint32_t>(-1), 0)) > 0);
        TEST_ASSERT(ds.tex_min_filter == 4);
        TEST_ASSERT(ds.tex_mag_filter == 6);
        TEST_ASSERT(ds.tex_level_mode == 2);
        TEST_ASSERT(ds.tex_lod_bias == 2.25f);
    }

    // Software renderer bilinear filtering on a 2x2 checker stretched 4x (8x8).
    {
        constexpr uint32_t kSwTexAddr = 0x08940000u;
        const uint32_t checker[4] = {
            0xFF000000u, 0xFFFFFFFFu,
            0xFFFFFFFFu, 0xFF000000u,
        };
        std::memcpy(mem.Translate(kSwTexAddr), checker, sizeof(checker));

        const VertexTexColorPos2D verts[2] = {
            { 0, 0, 0xFFFFFFFFu, 0, 0, 0, 0 },
            { 2, 2, 0xFFFFFFFFu, 8, 8, 0, 0 },
        };
        std::memcpy(mem.Translate(kVertAddr), verts, sizeof(verts));

        // Nearest (TFLT = 0x000000)
        const std::vector<uint32_t> cmds_near = {
            GeCmd(kOpFbp, kFbAddr & 0x00FFFFFFu),
            GeCmd(kOpFbw, ((kFbAddr >> 8) & 0x00FF0000u) | kFbw),
            GeCmd(kOpPsm, 3u),
            GeCmd(kOpScissor1, 0u),
            GeCmd(kOpScissor2, (271u << 10) | 479u),
            GeCmd(kOpTme, 1u),
            GeCmd(kOpTpsm, 3u),
            GeCmd(kOpTmode, 0u),
            GeCmd(kOpTbp0, kSwTexAddr & 0x00FFFFFFu),
            GeCmd(kOpTbw0, ((kSwTexAddr >> 8) & 0x00FF0000u) | 2u),
            GeCmd(kOpTsize0, (1u << 8) | 1u), // 2x2
            GeCmd(kOpTflt, 0x000000u),
            GeCmd(kOpTfunc, 3u), // REPLACE
            GeCmd(kOpVtype, (1u << 23) | (2u << 7) | (7u << 2) | 2u), // THROUGH|POS16|COL8888|TEX16
            GeCmd(kOpBase, (kVertAddr >> 8) & 0x00FF0000u),
            GeCmd(kOpVaddr, kVertAddr & 0x00FFFFFFu),
            GeCmd(kOpPrim, (6u << 16) | 2u),
            GeCmd(kOpFinish, 0u),
            GeCmd(kOpEnd, 0u),
        };
        WriteList(kListAddr, cmds_near);
        TEST_ASSERT(static_cast<int32_t>(InvokeNid(nids, kNidGeListEnQueue, kListAddr, 0, static_cast<uint32_t>(-1), 0)) > 0);
        // At x=3, y=1 (inside left-top quadrant), nearest must be pure black (0).
        const uint32_t near_px = ReadVramPixel32(kFbAddr, kFbw, 3, 1);
        TEST_ASSERT((near_px & 0xFFu) == 0u);
        // At x=4, y=1 (inside right-top quadrant), nearest must be pure white (255).
        const uint32_t near_px2 = ReadVramPixel32(kFbAddr, kFbw, 4, 1);
        TEST_ASSERT((near_px2 & 0xFFu) == 255u);

        // Linear (TFLT = 0x000101)
        std::vector<uint32_t> cmds_lin = cmds_near;
        cmds_lin[11] = GeCmd(kOpTflt, 0x000101u);
        WriteList(kListAddr, cmds_lin);
        TEST_ASSERT(static_cast<int32_t>(InvokeNid(nids, kNidGeListEnQueue, kListAddr, 0, static_cast<uint32_t>(-1), 0)) > 0);
        // At x=3, y=1 (u=0.875, v=0.375), bilinear blends texels 0 and 1 -> intermediate grey.
        const uint32_t lin_px = ReadVramPixel32(kFbAddr, kFbw, 3, 1);
        const uint32_t lin_r = lin_px & 0xFFu;
        TEST_ASSERT(lin_r > 20u && lin_r < 235u);
    }

    // GE draw & texture trace: off -> no output, out-of-range -> no output, in-range -> 1 line per draw
    // and unique texture files written once.
    {
        namespace fs = std::filesystem;
        const fs::path trace_dir = fs::temp_directory_path() / "repsp_ge_trace_probe";
        std::error_code ec;
        fs::remove_all(trace_dir, ec);

        constexpr uint32_t kTraceTexAddr = 0x08941000u;
        constexpr uint32_t kTraceClutAddr = 0x08941800u;
        const uint8_t t8_pixels[16] = { 0, 1, 2, 3, 0, 1, 2, 3, 0, 1, 2, 3, 0, 1, 2, 3 };
        const uint32_t clut32[8] = {
            0xFF000000u, 0xFF0000FFu, 0xFF00FF00u, 0xFFFF0000u,
            0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu,
        };
        std::memcpy(mem.Translate(kTraceTexAddr), t8_pixels, sizeof(t8_pixels));
        std::memcpy(mem.Translate(kTraceClutAddr), clut32, sizeof(clut32));

        const VertexTexColorPos2D verts[2] = {
            { 0, 0, 0xFFFFFFFFu, 0, 0, 0, 0 },
            { 4, 4, 0xFFFFFFFFu, 4, 4, 0, 0 },
        };
        std::memcpy(mem.Translate(kVertAddr), verts, sizeof(verts));

        const std::vector<uint32_t> cmds = {
            GeCmd(kOpFbp, kFbAddr & 0x00FFFFFFu),
            GeCmd(kOpFbw, ((kFbAddr >> 8) & 0x00FF0000u) | kFbw),
            GeCmd(kOpPsm, 3u),
            GeCmd(kOpScissor1, 0u),
            GeCmd(kOpScissor2, (271u << 10) | 479u),
            GeCmd(kOpTme, 1u),
            GeCmd(kOpTpsm, 5u), // T8
            GeCmd(kOpTmode, 0u),
            GeCmd(kOpTbp0, kTraceTexAddr & 0x00FFFFFFu),
            GeCmd(kOpTbw0, ((kTraceTexAddr >> 8) & 0x00FF0000u) | 4u),
            GeCmd(kOpTsize0, (2u << 8) | 2u), // 4x4
            GeCmd(kOpCbp, kTraceClutAddr & 0x00FFFFFFu),
            GeCmd(kOpCbph, (kTraceClutAddr >> 8) & 0x0F0000u),
            GeCmd(kOpCmode, (0xFFu << 8) | 3u), // 8888, mask=0xFF
            GeCmd(kOpCload, 1u), // 32 bytes = 8 entries
            GeCmd(kOpTflt, 0u),
            GeCmd(kOpTfunc, 3u),
            GeCmd(kOpVtype, (1u << 23) | (2u << 7) | (7u << 2) | 2u),
            GeCmd(kOpBase, (kVertAddr >> 8) & 0x00FF0000u),
            GeCmd(kOpVaddr, kVertAddr & 0x00FFFFFFu),
            GeCmd(kOpPrim, (6u << 16) | 2u),
            GeCmd(kOpVaddr, kVertAddr & 0x00FFFFFFu),
            GeCmd(kOpPrim, (6u << 16) | 2u),
            GeCmd(kOpFinish, 0u),
            GeCmd(kOpEnd, 0u),
        };
        WriteList(kListAddr, cmds);

        // 1) Disabled: nothing created.
        repsp::gpu::ConfigureGeTrace(nullptr, 0, 0);
        repsp::gpu::SetGeTraceFrame(10);
        TEST_ASSERT(static_cast<int32_t>(InvokeNid(nids, kNidGeListEnQueue, kListAddr, 0, static_cast<uint32_t>(-1), 0)) > 0);
        TEST_ASSERT(!fs::exists(trace_dir));

        // 2) Enabled for frames 10..11, draw on frame 9 (outside range): nothing created.
        const std::string dir_str = trace_dir.string();
        repsp::gpu::ConfigureGeTrace(dir_str.c_str(), 10, 11);
        repsp::gpu::SetGeTraceFrame(9);
        TEST_ASSERT(static_cast<int32_t>(InvokeNid(nids, kNidGeListEnQueue, kListAddr, 0, static_cast<uint32_t>(-1), 0)) > 0);
        TEST_ASSERT(!fs::exists(trace_dir / "ge_trace.txt"));

        // 3) Frame 10 (in range): 2 draws -> 2 lines, 1 unique texture set (raw + clut + dec).
        repsp::gpu::SetGeTraceFrame(10);
        TEST_ASSERT(static_cast<int32_t>(InvokeNid(nids, kNidGeListEnQueue, kListAddr, 0, static_cast<uint32_t>(-1), 0)) > 0);

        // 4) Frame 12 (past range): still only 2 lines.
        repsp::gpu::SetGeTraceFrame(12);
        TEST_ASSERT(static_cast<int32_t>(InvokeNid(nids, kNidGeListEnQueue, kListAddr, 0, static_cast<uint32_t>(-1), 0)) > 0);

        repsp::gpu::ConfigureGeTrace(nullptr, 0, 0);

        std::ifstream ifs(trace_dir / "ge_trace.txt");
        TEST_ASSERT(ifs.is_open());
        std::vector<std::string> lines;
        std::string line;
        while (std::getline(ifs, line))
        {
            if (!line.empty()) lines.push_back(line);
        }
        ifs.close();
        TEST_ASSERT(lines.size() == 2u);
        TEST_ASSERT(lines[0].find("f=10 ") == 0u);
        TEST_ASSERT(lines[0].find("tex=tex_0000") != std::string::npos);
        TEST_ASSERT(lines[1].find("tex=tex_0000") != std::string::npos);
        TEST_ASSERT(fs::exists(trace_dir / "tex_0000_raw.bin"));
        TEST_ASSERT(fs::exists(trace_dir / "tex_0000_clut.bin"));
        TEST_ASSERT(fs::exists(trace_dir / "tex_0000_dec.bmp"));
        TEST_ASSERT(!fs::exists(trace_dir / "tex_0001_raw.bin"));

        fs::remove_all(trace_dir, ec);
    }

    // DXT5 48-bit alpha index order: bytes 8..11 are low 32 bits, bytes 12..13 are high 16 bits.
    {
        constexpr uint32_t kDxt5Addr = 0x08942000u;
        // Build one 4x4 DXT5 block: white color (c0=0xFFFF, c1=0xFFFF, cidx=0),
        // a0=210, a1=0 (8-level interpolation: k=0->210, k=1->0, k=2->180, k=3->150,
        // k=4->120, k=5->90, k=6->60, k=7->30).
        // Assign distinct 3-bit indices k[i] = i % 8 for all 16 texels so swapping
        // the low 32 bits (blk+8..11) and high 16 bits (blk+12..13) fails immediately.
        uint64_t alpha_bits = 0;
        for (uint32_t i = 0; i < 16u; ++i)
        {
            alpha_bits |= static_cast<uint64_t>(i & 7u) << (3u * i);
        }
        uint8_t blk[16] = {0};
        // Color block: cidx=0, c0=0xFFFF, c1=0xFFFF
        blk[4] = 0xFFu;
        blk[5] = 0xFFu;
        blk[6] = 0xFFu;
        blk[7] = 0xFFu;
        // Alpha indices (little-endian 48-bit at bytes 8..13)
        for (int b = 0; b < 6; ++b)
        {
            blk[8 + b] = static_cast<uint8_t>((alpha_bits >> (8 * b)) & 0xFFu);
        }
        blk[14] = 210u; // a0
        blk[15] = 0u;   // a1
        std::memcpy(mem.Translate(kDxt5Addr), blk, sizeof(blk));

        repsp::gpu::DrawState st{};
        st.tex_enable = 1;
        st.tex_addr = kDxt5Addr;
        st.tex_fmt = repsp::gpu::kTpsmDxt5;
        st.tex_w = 4;
        st.tex_h = 4;
        st.tex_bw = 4;
        st.tex_clamp_u = 1;
        st.tex_clamp_v = 1;

        static constexpr uint8_t kExpectedAlpha[8] = { 210, 0, 180, 150, 120, 90, 60, 30 };
        for (int y = 0; y < 4; ++y)
        {
            for (int x = 0; x < 4; ++x)
            {
                const int i = y * 4 + x;
                const uint32_t px = repsp::gpu::TexelFetch(st, x, y);
                const uint8_t alpha = static_cast<uint8_t>((px >> 24) & 0xFFu);
                TEST_ASSERT(alpha == kExpectedAlpha[i & 7]);
            }
        }
    }

    // Texture decode stops at the end of guest memory: a 512x512 8888 texture at VRAM + 0x154000
    // runs 0x54000 bytes past the 2 MiB VRAM; the rows inside decode normally, the rest are 0.
    {
        constexpr uint32_t kVramBase = 0x04000000u;
        constexpr uint32_t kVramSize = 0x00200000u;
        constexpr uint32_t kTexAddr = kVramBase + 0x154000u;
        constexpr int kSize = 512;
        constexpr int kValidRows = static_cast<int>((kVramBase + kVramSize - kTexAddr) / (kSize * 4u)); // 342
        for (uint32_t a = kTexAddr; a < kVramBase + kVramSize; a += 4u)
        {
            mem.WriteU32(a, 0xFF336699u);
        }
        repsp::gpu::DrawState st{};
        st.tex_enable = 1;
        st.tex_addr = kTexAddr;
        st.tex_fmt = 3; // 8888
        st.tex_w = kSize;
        st.tex_h = kSize;
        st.tex_bw = kSize;
        std::vector<uint8_t> rgba(static_cast<size_t>(kSize) * kSize * 4u, 0xEEu);
        const uint64_t bad = repsp::gpu::DecodeTextureForTest(st, rgba.data());
        TEST_ASSERT(bad == static_cast<uint64_t>(kSize - kValidRows) * kSize);
        auto texel = [&](int x, int y) {
            const size_t i = (static_cast<size_t>(y) * kSize + static_cast<size_t>(x)) * 4u;
            return static_cast<uint32_t>(rgba[i]) | (static_cast<uint32_t>(rgba[i + 1]) << 8) |
                   (static_cast<uint32_t>(rgba[i + 2]) << 16) | (static_cast<uint32_t>(rgba[i + 3]) << 24);
        };
        TEST_ASSERT(texel(0, 0) == 0xFF336699u);
        TEST_ASSERT(texel(kSize - 1, kValidRows - 1) == 0xFF336699u);
        TEST_ASSERT(texel(0, kValidRows) == 0u);
        TEST_ASSERT(texel(kSize - 1, kSize - 1) == 0u);

        // Swizzled: whole 8-row groups only (342 rows -> 336).
        st.tex_swizzle = 1;
        std::fill(rgba.begin(), rgba.end(), static_cast<uint8_t>(0xEEu));
        TEST_ASSERT(repsp::gpu::DecodeTextureForTest(st, rgba.data()) ==
                    static_cast<uint64_t>(kSize - (kValidRows / 8) * 8) * kSize);
        TEST_ASSERT(texel(0, (kValidRows / 8) * 8 - 1) == 0xFF336699u);
        TEST_ASSERT(texel(0, (kValidRows / 8) * 8) == 0u);

        // Fully inside VRAM: nothing is cut.
        st.tex_swizzle = 0;
        st.tex_addr = kVramBase;
        st.tex_w = 64;
        st.tex_h = 64;
        st.tex_bw = 64;
        TEST_ASSERT(repsp::gpu::DecodeTextureForTest(st, rgba.data()) == 0u);
    }

    std::printf("ge_probe passed.\n");
    return 0;
}
