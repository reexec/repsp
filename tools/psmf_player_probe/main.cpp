// psmf_player_probe: scePsmfPlayer HLE on a synthetic PSMF file, read from a host folder
// mount and from an ISO9660 image mount. Uses the blank AVC decoder (opaque black frames).

#include "repsp/hle/kernel.h"
#include "repsp/hle/kernel_errors.h"
#include "repsp/hle/mpeg.h"
#include "repsp/recomp/guest_cpu.h"
#include "repsp/runtime/guest_memory.h"
#include "repsp/runtime/nid_registry.h"
#include "repsp/runtime/sha1.h"

#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <thread>
#include <vector>

#define TEST_ASSERT(cond)                                                              \
    do                                                                                 \
    {                                                                                  \
        if (!(cond))                                                                   \
        {                                                                              \
            std::fprintf(stderr, "Assertion failed: %s at %s:%d\n", #cond, __FILE__, __LINE__); \
            std::exit(1);                                                              \
        }                                                                              \
    } while (0)

namespace
{

constexpr uint32_t kSector = 2048u;
constexpr uint64_t kFirstPts = 90000u;
constexpr uint64_t kFrameTicks = 3003u;
constexpr int kAuCount = 3;

// Values the player uses (inferred from a title's call sites; see docs/kb/psmf-player.md).
constexpr int32_t kStatusStopped = 2;
constexpr int32_t kStatusPlaying = 4;
constexpr int32_t kErrorNoVideoFrameYet = static_cast<int32_t>(0x8061600Cu);

void PutBe(std::vector<uint8_t>& b, size_t at, uint64_t v, int bytes)
{
    for (int i = 0; i < bytes; ++i)
    {
        b[at + static_cast<size_t>(i)] = static_cast<uint8_t>(v >> (8 * (bytes - 1 - i)));
    }
}

// Header sector plus one pack holding a video PES with kAuCount AUD-delimited AUs.
std::vector<uint8_t> BuildPsmf()
{
    std::vector<uint8_t> f(2u * kSector, 0);
    std::memcpy(f.data(), "PSMF0014", 8);
    PutBe(f, 0x08, kSector, 4);
    PutBe(f, 0x0C, kSector, 4);
    PutBe(f, 0x54, kFirstPts, 6);
    PutBe(f, 0x5A, kFirstPts + (kAuCount - 1) * kFrameTicks, 6);
    PutBe(f, 0x80, 1, 2);
    f[0x8E] = 480 / 16;
    f[0x8F] = 272 / 16;

    size_t i = kSector;
    const uint8_t pack_header[14] = {0, 0, 1, 0xBA, 0x44, 0, 4, 0, 4, 1, 0x01, 0x89, 0xC3, 0xF8};
    std::memcpy(&f[i], pack_header, sizeof(pack_header));
    i += sizeof(pack_header);

    std::vector<uint8_t> es;
    for (int au = 0; au < kAuCount; ++au)
    {
        const uint8_t aud[] = {0, 0, 0, 1, 0x09, 0xF0, 0, 0, 0, 1, 0x65};
        es.insert(es.end(), aud, aud + sizeof(aud));
        es.insert(es.end(), 32, static_cast<uint8_t>(0x10 + au));
    }
    const size_t pes_len = 3u + 5u + es.size();
    f[i + 0] = 0;
    f[i + 1] = 0;
    f[i + 2] = 1;
    f[i + 3] = 0xE0;
    PutBe(f, i + 4, pes_len, 2);
    f[i + 6] = 0x81;
    f[i + 7] = 0x80; // PTS present
    f[i + 8] = 5;
    const uint64_t pts = kFirstPts;
    f[i + 9] = static_cast<uint8_t>(0x21 | ((pts >> 29) & 0x0E));
    f[i + 10] = static_cast<uint8_t>(pts >> 22);
    f[i + 11] = static_cast<uint8_t>(0x01 | ((pts >> 14) & 0xFE));
    f[i + 12] = static_cast<uint8_t>(pts >> 7);
    f[i + 13] = static_cast<uint8_t>(0x01 | ((pts << 1) & 0xFE));
    std::memcpy(&f[i + 14], es.data(), es.size());
    i += 6u + pes_len;

    // Padding stream to the end of the pack.
    const size_t pad = 2u * kSector - i - 6u;
    f[i + 0] = 0;
    f[i + 1] = 0;
    f[i + 2] = 1;
    f[i + 3] = 0xBE;
    PutBe(f, i + 4, pad, 2);
    std::memset(&f[i + 6], 0xFF, pad);
    return f;
}

void PutBoth32(std::vector<uint8_t>& b, size_t at, uint32_t v)
{
    for (int i = 0; i < 4; ++i)
    {
        b[at + static_cast<size_t>(i)] = static_cast<uint8_t>(v >> (8 * i));
        b[at + 7u - static_cast<size_t>(i)] = static_cast<uint8_t>(v >> (8 * i));
    }
}

void PutBoth16(std::vector<uint8_t>& b, size_t at, uint16_t v)
{
    b[at + 0] = static_cast<uint8_t>(v);
    b[at + 1] = static_cast<uint8_t>(v >> 8);
    b[at + 2] = static_cast<uint8_t>(v >> 8);
    b[at + 3] = static_cast<uint8_t>(v);
}

std::vector<uint8_t> DirRecord(const std::string& name, uint32_t lba, uint32_t size, bool is_dir)
{
    size_t len = 33 + name.size();
    len += (len & 1u);
    std::vector<uint8_t> r(len, 0);
    r[0] = static_cast<uint8_t>(len);
    PutBoth32(r, 2, lba);
    PutBoth32(r, 10, size);
    r[25] = is_dir ? 0x02 : 0x00;
    PutBoth16(r, 28, 1);
    r[32] = static_cast<uint8_t>(name.size());
    std::memcpy(r.data() + 33, name.data(), name.size());
    return r;
}

// Sectors: 16 PVD, 17 terminator, 18 root directory, 19.. MOVIE.PMF.
std::vector<uint8_t> BuildIso(const std::vector<uint8_t>& file)
{
    const uint32_t file_sectors = static_cast<uint32_t>((file.size() + kSector - 1) / kSector);
    const uint32_t sectors = 19u + file_sectors;
    std::vector<uint8_t> img(static_cast<size_t>(sectors) * kSector, 0);
    const size_t pvd = 16u * kSector;
    img[pvd] = 1;
    std::memcpy(img.data() + pvd + 1, "CD001", 5);
    img[pvd + 6] = 1;
    PutBoth32(img, pvd + 80, sectors);
    PutBoth16(img, pvd + 128, static_cast<uint16_t>(kSector));
    const auto root = DirRecord(std::string(1, '\0'), 18, kSector, true);
    std::memcpy(img.data() + pvd + 156, root.data(), root.size());
    img[17u * kSector] = 255;
    std::memcpy(img.data() + 17u * kSector + 1, "CD001", 5);

    size_t pos = 18u * kSector;
    for (const auto& rec : {DirRecord(std::string(1, '\0'), 18, kSector, true),
                            DirRecord(std::string(1, '\1'), 18, kSector, true),
                            DirRecord("MOVIE.PMF;1", 19, static_cast<uint32_t>(file.size()), false)})
    {
        std::memcpy(img.data() + pos, rec.data(), rec.size());
        pos += rec.size();
    }
    std::memcpy(img.data() + 19u * kSector, file.data(), file.size());
    return img;
}

void WriteFile(const std::filesystem::path& p, const std::vector<uint8_t>& data)
{
    std::ofstream f(p, std::ios::binary | std::ios::trunc);
    f.write(reinterpret_cast<const char*>(data.data()), static_cast<std::streamsize>(data.size()));
}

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

int32_t CallHle(const char* name, uint32_t a0 = 0, uint32_t a1 = 0, uint32_t a2 = 0)
{
    g_cpu.gpr[4] = a0;
    g_cpu.gpr[5] = a1;
    g_cpu.gpr[6] = a2;
    repsp_recomp_hle_call(repsp::runtime::ComputeNid(name));
    return static_cast<int32_t>(g_cpu.gpr[2]);
}

constexpr uint32_t kSlot = 0x09000000u;
constexpr uint32_t kData = 0x09000010u;
constexpr uint32_t kPath = 0x09000100u;
constexpr uint32_t kInfo = 0x09000200u;
constexpr uint32_t kParams = 0x09000240u;
constexpr uint32_t kVideo = 0x09000280u;
constexpr uint32_t kFrame = 0x09100000u;
constexpr uint32_t kStride = 512u;
constexpr uint32_t kHeight = 272u;

void WriteGuestStr(uint32_t addr, const std::string& s)
{
    auto& mem = repsp::runtime::GetGuestMemory();
    for (size_t i = 0; i < s.size(); ++i)
    {
        mem.WriteU8(addr + static_cast<uint32_t>(i), static_cast<uint8_t>(s[i]));
    }
    mem.WriteU8(addr + static_cast<uint32_t>(s.size()), 0);
}

void PlayOnce(const std::string& path, bool loop)
{
    using namespace repsp::runtime;
    auto& mem = GetGuestMemory();

    mem.WriteU32(kData + 0u, 0x09200000u);
    mem.WriteU32(kData + 4u, 0x00300000u);
    mem.WriteU32(kData + 8u, 0x20u);
    TEST_ASSERT(CallHle("scePsmfPlayerCreate", kSlot, kData) == 0);
    TEST_ASSERT(mem.ReadU32(kSlot) != 0u);
    TEST_ASSERT(CallHle("scePsmfPlayerGetCurrentStatus", kSlot) == kStatusStopped);

    TEST_ASSERT(CallHle("scePsmfPlayerConfigPlayer", kSlot, 0u, loop ? 0u : 1u) == 0);
    TEST_ASSERT(CallHle("scePsmfPlayerConfigPlayer", kSlot, 1u, 3u) == 0);

    WriteGuestStr(kPath, "disc0:/NONE.PMF");
    TEST_ASSERT(CallHle("scePsmfPlayerSetPsmf", kSlot, kPath) == repsp::hle::kSceKernelErrorError);
    WriteGuestStr(kPath, path);
    TEST_ASSERT(CallHle("scePsmfPlayerSetPsmf", kSlot, kPath) == 0);

    TEST_ASSERT(CallHle("scePsmfPlayerGetPsmfInfo", kSlot, kInfo) == 0);
    TEST_ASSERT(mem.ReadU32(kInfo) == (kAuCount - 1) * kFrameTicks);

    for (uint32_t w = 0; w < 6; ++w)
    {
        mem.WriteU32(kParams + w * 4u, 0u);
    }
    TEST_ASSERT(CallHle("scePsmfPlayerStart", kSlot, kParams, 0u) == 0);
    TEST_ASSERT(CallHle("scePsmfPlayerGetCurrentStatus", kSlot) == kStatusPlaying);

    // No frame before the first Update.
    mem.WriteU32(kVideo + 0u, kStride);
    mem.WriteU32(kVideo + 4u, kFrame);
    TEST_ASSERT(CallHle("scePsmfPlayerGetVideoData", kSlot, kVideo) == kErrorNoVideoFrameYet);

    std::memset(mem.Translate(kFrame), 0x11, static_cast<size_t>(kStride) * kHeight * 4u);
    TEST_ASSERT(CallHle("scePsmfPlayerUpdate", kSlot) == 0);
    TEST_ASSERT(CallHle("scePsmfPlayerGetVideoData", kSlot, kVideo) == 0);
    TEST_ASSERT(mem.ReadU32(kFrame) == 0xFF000000u); // opaque black, 8888
    TEST_ASSERT(mem.ReadU32(kFrame + ((kHeight - 1u) * kStride + 479u) * 4u) == 0xFF000000u);

    // Pause and resume; play past the end of the stream (3 frames, ~67 ms).
    TEST_ASSERT(CallHle("scePsmfPlayerChangePlayMode", kSlot, 3u, 1u) == 0);
    TEST_ASSERT(CallHle("scePsmfPlayerChangePlayMode", kSlot, 0u, 1u) == 0);
    for (int i = 0; i < 10; ++i)
    {
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
        TEST_ASSERT(CallHle("scePsmfPlayerUpdate", kSlot) == 0);
        TEST_ASSERT(CallHle("scePsmfPlayerGetVideoData", kSlot, kVideo) == 0);
    }
    // Looping or not, the player keeps reporting "playing" until stopped.
    TEST_ASSERT(CallHle("scePsmfPlayerGetCurrentStatus", kSlot) == kStatusPlaying);

    TEST_ASSERT(CallHle("scePsmfPlayerStop", kSlot) == 0);
    TEST_ASSERT(CallHle("scePsmfPlayerGetCurrentStatus", kSlot) == kStatusStopped);
    TEST_ASSERT(CallHle("scePsmfPlayerReleasePsmf", kSlot) == 0);
    TEST_ASSERT(CallHle("scePsmfPlayerDelete", kSlot) == 0);
    TEST_ASSERT(CallHle("scePsmfPlayerGetCurrentStatus", kSlot) == repsp::hle::kSceKernelErrorError);
}

} // namespace

int main()
{
    using namespace repsp::runtime;
    using namespace repsp::hle;

    TEST_ASSERT(GetGuestMemory().Initialize());
    repsp_recomp_register_cpu(&g_fake_ops);

    const auto root = std::filesystem::temp_directory_path() / "repsp_psmf_player_probe";
    std::error_code ec;
    std::filesystem::remove_all(root, ec);
    std::filesystem::create_directories(root / "folder", ec);
    const auto psmf = BuildPsmf();
    WriteFile(root / "folder" / "MOVIE.PMF", psmf);
    WriteFile(root / "disc.iso", BuildIso(psmf));

    // 1. Host folder mount, looping.
    {
        kernel::KernelConfig cfg;
        cfg.mounts = {{"disc0", root / "folder", true}};
        kernel::Register(cfg);
        mpeg::Register();
        PlayOnce("disc0:/MOVIE.PMF", true);
        mpeg::Shutdown();
    }

    // 2. ISO image mount, played once.
    {
        kernel::KernelConfig cfg;
        cfg.mounts = {{"disc0", root / "disc.iso", true}};
        kernel::Register(cfg);
        mpeg::Register();
        PlayOnce("disc0:/movie.pmf", false);
        mpeg::Shutdown();
    }

    std::filesystem::remove_all(root, ec);
    GetGuestMemory().Shutdown();
    std::printf("psmf_player_probe passed.\n");
    return 0;
}
