// Verifies ISO9660 image mounts: the module::IsoImage reader, kernel file I/O
// on an image mount (sync/async read, seek, getstat, sce_lbn), sceKernelLoadModule
// lookup and UMD swapping to an image. All images are synthetic, built here.

#include "repsp/hle/kernel.h"
#include "repsp/hle/kernel_errors.h"
#include "repsp/hle/umd.h"
#include "repsp/module/iso9660.h"
#include "repsp/recomp/guest_cpu.h"
#include "repsp/runtime/guest_memory.h"
#include "repsp/runtime/nid_registry.h"
#include "repsp/runtime/sha1.h"
#include "repsp/runtime/vfs.h"

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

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

constexpr uint32_t kSector = 2048u;

// ---------------------------------------------------------------------------
// Synthetic ISO9660 builder (ECMA-119 primary volume descriptor + directories)
// ---------------------------------------------------------------------------

void PutLe16(std::vector<uint8_t>& b, size_t at, uint16_t v)
{
    b[at] = static_cast<uint8_t>(v);
    b[at + 1] = static_cast<uint8_t>(v >> 8);
}

void PutBoth16(std::vector<uint8_t>& b, size_t at, uint16_t v)
{
    PutLe16(b, at, v);
    b[at + 2] = static_cast<uint8_t>(v >> 8);
    b[at + 3] = static_cast<uint8_t>(v);
}

void PutBoth32(std::vector<uint8_t>& b, size_t at, uint32_t v)
{
    for (int i = 0; i < 4; ++i)
    {
        b[at + i] = static_cast<uint8_t>(v >> (8 * i));
        b[at + 7 - i] = static_cast<uint8_t>(v >> (8 * i));
    }
}

std::vector<uint8_t> DirRecord(const std::string& name, uint32_t lba, uint32_t size, bool is_dir)
{
    const size_t name_len = name.size();
    size_t len = 33 + name_len;
    if ((len & 1u) != 0u)
    {
        ++len;
    }
    std::vector<uint8_t> r(len, 0);
    r[0] = static_cast<uint8_t>(len);
    PutBoth32(r, 2, lba);
    PutBoth32(r, 10, size);
    r[25] = is_dir ? 0x02 : 0x00;
    PutBoth16(r, 28, 1);
    r[32] = static_cast<uint8_t>(name_len);
    std::memcpy(r.data() + 33, name.data(), name_len);
    return r;
}

struct DirEntrySpec
{
    std::string name;
    uint32_t lba;
    uint32_t size;
    bool is_dir;
};

// Writes "." and ".." then the entries, starting entries listed in
// `next_sector_from` in the next sector (leaving zero padding before it).
void WriteDir(std::vector<uint8_t>& img, uint32_t lba, uint32_t sectors, uint32_t parent_lba, uint32_t parent_size,
              const std::vector<DirEntrySpec>& entries, size_t next_sector_from = SIZE_MAX)
{
    size_t pos = static_cast<size_t>(lba) * kSector;
    auto put = [&](const std::vector<uint8_t>& rec)
    {
        std::memcpy(img.data() + pos, rec.data(), rec.size());
        pos += rec.size();
    };
    put(DirRecord(std::string(1, '\0'), lba, sectors * kSector, true));
    put(DirRecord(std::string(1, '\1'), parent_lba, parent_size, true));
    for (size_t i = 0; i < entries.size(); ++i)
    {
        if (i == next_sector_from)
        {
            pos = (static_cast<size_t>(lba) + 1u) * kSector;
        }
        const auto& e = entries[i];
        put(DirRecord(e.is_dir ? e.name : e.name + ";1", e.lba, e.size, e.is_dir));
    }
}

uint8_t Pattern(size_t i)
{
    return static_cast<uint8_t>((i * 7u + 3u) & 0xFFu);
}

// Layout (2048-byte sectors):
//   16 PVD, 17 terminator, 18 root, 19-20 PSP_GAME (padded), 21 USRDIR, 22 SYSDIR,
//   23-24 DATA.BIN (3000 bytes), 25 PARAM.SFO, 26 BOOT.BIN, 27 README.TXT, 28 X.PRX
std::vector<uint8_t> BuildIso(const std::string& tag)
{
    constexpr uint32_t kSectors = 29;
    std::vector<uint8_t> img(static_cast<size_t>(kSectors) * kSector, 0);

    const size_t pvd = 16u * kSector;
    img[pvd] = 1;
    std::memcpy(img.data() + pvd + 1, "CD001", 5);
    img[pvd + 6] = 1;
    std::memset(img.data() + pvd + 40, ' ', 32);
    std::memcpy(img.data() + pvd + 40, "TESTDISC", 8);
    PutBoth32(img, pvd + 80, kSectors);
    PutBoth16(img, pvd + 128, static_cast<uint16_t>(kSector));
    const auto root_rec = DirRecord(std::string(1, '\0'), 18, kSector, true);
    std::memcpy(img.data() + pvd + 156, root_rec.data(), root_rec.size());

    const size_t term = 17u * kSector;
    img[term] = 255;
    std::memcpy(img.data() + term + 1, "CD001", 5);

    WriteDir(img, 18, 1, 18, kSector, {
        {"PSP_GAME", 19, 2 * kSector, true},
        {"README.TXT", 27, static_cast<uint32_t>(tag.size()), false},
    });
    WriteDir(img, 19, 2, 18, kSector, {
        {"PARAM.SFO", 25, 4, false},
        {"USRDIR", 21, kSector, true},
        {"SYSDIR", 22, kSector, true},
    }, 1);
    WriteDir(img, 21, 1, 19, 2 * kSector, {
        {"DATA.BIN", 23, 3000, false},
        {"X.PRX", 28, 4, false},
    });
    WriteDir(img, 22, 1, 19, 2 * kSector, {
        {"BOOT.BIN", 26, 4, false},
    });

    for (size_t i = 0; i < 3000; ++i)
    {
        img[23u * kSector + i] = Pattern(i);
    }
    std::memcpy(img.data() + 25u * kSector, "PSF!", 4);
    std::memcpy(img.data() + 26u * kSector, "\x7f" "ELF", 4);
    std::memcpy(img.data() + 27u * kSector, tag.data(), tag.size());
    std::memcpy(img.data() + 28u * kSector, "PRX!", 4);
    return img;
}

void WriteFile(const std::filesystem::path& p, const std::vector<uint8_t>& data)
{
    std::ofstream f(p, std::ios::binary | std::ios::trunc);
    f.write(reinterpret_cast<const char*>(data.data()), static_cast<std::streamsize>(data.size()));
}

// ---------------------------------------------------------------------------
// Fake guest CPU and HLE calls (as in iofile_probe)
// ---------------------------------------------------------------------------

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

int32_t CallHle(const char* name, uint32_t a0 = 0, uint32_t a1 = 0, uint32_t a2 = 0)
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
    g_cpu.gpr[5] = 0;
    g_cpu.gpr[6] = static_cast<uint32_t>(static_cast<uint64_t>(off) & 0xFFFFFFFFu);
    g_cpu.gpr[7] = static_cast<uint32_t>(static_cast<uint64_t>(off) >> 32);
    g_cpu.gpr[8] = static_cast<uint32_t>(whence);
    repsp_recomp_hle_call(repsp::runtime::ComputeNid("sceIoLseek"));
    const uint64_t res = static_cast<uint64_t>(g_cpu.gpr[2]) | (static_cast<uint64_t>(g_cpu.gpr[3]) << 32);
    return static_cast<int64_t>(res);
}

bool MatchesPattern(const uint8_t* p, size_t offset, size_t n)
{
    for (size_t i = 0; i < n; ++i)
    {
        if (p[i] != Pattern(offset + i))
        {
            return false;
        }
    }
    return true;
}

constexpr uint32_t kPathAddr = 0x09000000u;
constexpr uint32_t kBufAddr = 0x09001000u;
constexpr uint32_t kResAddr = 0x09003000u;
constexpr uint32_t kStatAddr = 0x09004000u;

void TestReader(const std::filesystem::path& iso, const std::filesystem::path& bad)
{
    using repsp::module::IsoImage;

    std::string error;
    TEST_ASSERT(IsoImage::Open(bad, &error) == nullptr);
    TEST_ASSERT(!error.empty());
    TEST_ASSERT(IsoImage::Open(bad.parent_path() / "missing.iso", &error) == nullptr);

    auto image = IsoImage::Open(iso, &error);
    TEST_ASSERT(image != nullptr);
    TEST_ASSERT(image->volume_id() == "TESTDISC");
    TEST_ASSERT(image->sector_count() == 29u);
    TEST_ASSERT(image->block_size() == kSector);

    auto root = image->Find("");
    TEST_ASSERT(root && root->is_dir);
    auto data = image->Find("psp_game/usrdir/data.bin");
    TEST_ASSERT(data && !data->is_dir && data->size == 3000u && data->name == "DATA.BIN");
    TEST_ASSERT(image->Find("/PSP_GAME/SYSDIR/")->is_dir);
    // SYSDIR sits after zero padding in the second sector of PSP_GAME's extent.
    TEST_ASSERT(image->Find("PSP_GAME\\SYSDIR\\BOOT.BIN").has_value());
    TEST_ASSERT(!image->Find("PSP_GAME/NOPE.BIN").has_value());
    TEST_ASSERT(image->List("psp_game").size() == 3u);

    std::vector<uint8_t> buf(4096, 0);
    TEST_ASSERT(image->ReadFile(*data, 0, buf.data(), buf.size()) == 3000u);
    TEST_ASSERT(MatchesPattern(buf.data(), 0, 3000));
    TEST_ASSERT(image->ReadFile(*data, 2990, buf.data(), 100) == 10u);
    TEST_ASSERT(MatchesPattern(buf.data(), 2990, 10));
    TEST_ASSERT(image->ReadFile(*data, 3000, buf.data(), 1) == 0u);
    TEST_ASSERT(image->ReadSectors(28, 2040, buf.data(), 100) == 8u); // clamped at the image end

    std::vector<uint8_t> boot;
    TEST_ASSERT(image->ReadWholeFile("psp_game/sysdir/boot.bin", &boot));
    TEST_ASSERT(boot.size() == 4u && std::memcmp(boot.data(), "\x7f" "ELF", 4) == 0);
    TEST_ASSERT(!image->ReadWholeFile("psp_game/sysdir", &boot));
}

void TestKernelIo(const std::filesystem::path& iso, const std::filesystem::path& folder)
{
    using namespace repsp::runtime;
    using namespace repsp::hle;

    kernel::KernelConfig cfg;
    cfg.mounts = {
        {"disc0", iso, true},
        {"umd0", folder, true},
    };
    kernel::Register(cfg);

    TEST_ASSERT(GetVfs().GetImage("disc0") != nullptr);
    TEST_ASSERT(GetVfs().GetImage("umd0") == nullptr);
    std::filesystem::path host;
    TEST_ASSERT(GetVfs().Resolve("disc0:/PSP_GAME", false, &host) == VfsResolveStatus::kNotHostPath);

    uint8_t* buf = GetGuestMemory().Translate(kBufAddr);

    // Sync open/read/seek across a sector boundary, case-insensitive.
    WriteGuestStr(kPathAddr, "disc0:/psp_game/USRDIR/./data.bin");
    const int32_t fd = CallHle("sceIoOpen", kPathAddr, 0x0001u, 0);
    TEST_ASSERT(fd >= 3);
    TEST_ASSERT(CallHle("sceIoRead", static_cast<uint32_t>(fd), kBufAddr, 5) == 5);
    TEST_ASSERT(MatchesPattern(buf, 0, 5));
    TEST_ASSERT(CallLseek(fd, 2040, 0) == 2040);
    TEST_ASSERT(CallHle("sceIoRead", static_cast<uint32_t>(fd), kBufAddr, 16) == 16);
    TEST_ASSERT(MatchesPattern(buf, 2040, 16));
    TEST_ASSERT(CallLseek(fd, -4, 1) == 2052);
    TEST_ASSERT(CallLseek(fd, 0, 2) == 3000);
    TEST_ASSERT(CallHle("sceIoRead", static_cast<uint32_t>(fd), kBufAddr, 16) == 0);
    TEST_ASSERT(CallLseek(fd, -1, 0) == kSceKernelErrorError);
    TEST_ASSERT(CallHle("sceIoWrite", static_cast<uint32_t>(fd), kBufAddr, 4) == kSceKernelErrorErrnoEacces);
    TEST_ASSERT(CallHle("sceIoClose", static_cast<uint32_t>(fd)) == 0);

    // Writes, directories and missing files.
    TEST_ASSERT(CallHle("sceIoOpen", kPathAddr, 0x0202u, 0777) == kSceKernelErrorErrnoEacces);
    WriteGuestStr(kPathAddr, "disc0:/PSP_GAME/USRDIR");
    TEST_ASSERT(CallHle("sceIoOpen", kPathAddr, 0x0001u, 0) == kSceKernelErrorErrnoEacces);
    WriteGuestStr(kPathAddr, "disc0:/PSP_GAME/missing.bin");
    TEST_ASSERT(CallHle("sceIoOpen", kPathAddr, 0x0001u, 0) == kSceKernelErrorErrnoEnoent);
    WriteGuestStr(kPathAddr, "disc0:/PSP_GAME/../../README.TXT");
    TEST_ASSERT(CallHle("sceIoOpen", kPathAddr, 0x0001u, 0) == kSceKernelErrorErrnoEnoent);

    // Async path.
    WriteGuestStr(kPathAddr, "disc0:/PSP_GAME/USRDIR/DATA.BIN");
    const int32_t afd = CallHle("sceIoOpenAsync", kPathAddr, 0x0001u, 0);
    TEST_ASSERT(afd >= 3);
    TEST_ASSERT(CallHle("sceIoWaitAsync", static_cast<uint32_t>(afd), kResAddr) == 0);
    TEST_ASSERT(CallHle("sceIoReadAsync", static_cast<uint32_t>(afd), kBufAddr, 2500) == 0);
    TEST_ASSERT(CallHle("sceIoWaitAsync", static_cast<uint32_t>(afd), kResAddr) == 0);
    TEST_ASSERT(GetGuestMemory().ReadU64(kResAddr) == 2500u);
    TEST_ASSERT(MatchesPattern(buf, 0, 2500));
    TEST_ASSERT(CallHle("sceIoClose", static_cast<uint32_t>(afd)) == 0);

    // getstat: file and directory.
    WriteGuestStr(kPathAddr, "disc0:/psp_game/usrdir/data.bin");
    TEST_ASSERT(CallHle("sceIoGetstat", kPathAddr, kStatAddr) == 0);
    TEST_ASSERT((GetGuestMemory().ReadU32(kStatAddr) & 0x2000u) != 0u);
    TEST_ASSERT(GetGuestMemory().ReadU64(kStatAddr + 8u) == 3000u);
    WriteGuestStr(kPathAddr, "disc0:/PSP_GAME/SYSDIR");
    TEST_ASSERT(CallHle("sceIoGetstat", kPathAddr, kStatAddr) == 0);
    TEST_ASSERT((GetGuestMemory().ReadU32(kStatAddr) & 0x1000u) != 0u);

    // sce_lbn raw sector ranges (hex and decimal), clamped to the requested size.
    WriteGuestStr(kPathAddr, "disc0:/sce_lbn0x17_size0xBB8");
    const int32_t lfd = CallHle("sceIoOpen", kPathAddr, 0x0001u, 0);
    TEST_ASSERT(lfd >= 3);
    TEST_ASSERT(CallLseek(lfd, 2040, 0) == 2040);
    TEST_ASSERT(CallHle("sceIoRead", static_cast<uint32_t>(lfd), kBufAddr, 16) == 16);
    TEST_ASSERT(MatchesPattern(buf, 2040, 16));
    TEST_ASSERT(CallLseek(lfd, 0, 2) == 3000);
    TEST_ASSERT(CallHle("sceIoClose", static_cast<uint32_t>(lfd)) == 0);
    WriteGuestStr(kPathAddr, "DISC0:SCE_LBN23_SIZE10");
    const int32_t dfd = CallHle("sceIoOpen", kPathAddr, 0x0001u, 0);
    TEST_ASSERT(dfd >= 3);
    TEST_ASSERT(CallHle("sceIoRead", static_cast<uint32_t>(dfd), kBufAddr, 100) == 10);
    TEST_ASSERT(MatchesPattern(buf, 0, 10));
    TEST_ASSERT(CallHle("sceIoClose", static_cast<uint32_t>(dfd)) == 0);
    WriteGuestStr(kPathAddr, "disc0:/sce_lbn0x100_size0x10");
    TEST_ASSERT(CallHle("sceIoOpen", kPathAddr, 0x0001u, 0) == kSceKernelErrorErrnoEnoent);
    WriteGuestStr(kPathAddr, "umd0:/sce_lbn0x17_size0x10");
    TEST_ASSERT(CallHle("sceIoOpen", kPathAddr, 0x0001u, 0) == kSceKernelErrorErrnoEnoent);

    // sceKernelLoadModule finds image files by name (non-HLE PRX is rejected, missing is ENOENT).
    WriteGuestStr(kPathAddr, "disc0:/PSP_GAME/USRDIR/x.prx");
    TEST_ASSERT(CallHle("sceKernelLoadModule", kPathAddr, 0, 0) == kSceKernelErrorPrxTypeUnsupported);
    WriteGuestStr(kPathAddr, "disc0:/PSP_GAME/USRDIR/none.prx");
    TEST_ASSERT(CallHle("sceKernelLoadModule", kPathAddr, 0, 0) == kSceKernelErrorErrnoEnoent);

    // A bad image is not mounted.
    kernel::KernelConfig bad_cfg;
    bad_cfg.mounts = {{"disc0", folder / "bad.iso", true}};
    kernel::Register(bad_cfg);
    WriteGuestStr(kPathAddr, "disc0:/PSP_GAME/USRDIR/DATA.BIN");
    TEST_ASSERT(CallHle("sceIoOpen", kPathAddr, 0x0001u, 0) < 0);
}

void TestUmdSwap(const std::filesystem::path& iso_a, const std::filesystem::path& iso_b,
                 const std::filesystem::path& bad)
{
    using namespace repsp::runtime;
    using namespace repsp::hle;

    kernel::KernelConfig cfg;
    cfg.mounts = {{"disc0", iso_a, true}, {"umd0", iso_a, true}};
    kernel::Register(cfg);
    uint8_t* buf = GetGuestMemory().Translate(kBufAddr);

    WriteGuestStr(kPathAddr, "disc0:/README.TXT");
    const int32_t stale = CallHle("sceIoOpen", kPathAddr, 0x0001u, 0);
    TEST_ASSERT(stale >= 3);

    TEST_ASSERT(CallHle("sceUmdReplacePermit") == 0);
    TEST_ASSERT(umd::EjectDisc().ok);
    TEST_ASSERT(CallHle("sceIoRead", static_cast<uint32_t>(stale), kBufAddr, 4) == kSceKernelErrorErrnoEnodev);
    TEST_ASSERT(CallHle("sceIoOpen", kPathAddr, 0x0001u, 0) == kSceKernelErrorErrnoEnodev);
    WriteGuestStr(kPathAddr, "disc0:/sce_lbn0x17_size0x10");
    TEST_ASSERT(CallHle("sceIoOpen", kPathAddr, 0x0001u, 0) == kSceKernelErrorErrnoEnodev);
    TEST_ASSERT(CallHle("sceIoClose", static_cast<uint32_t>(stale)) == 0);

    const auto refused = umd::InsertDisc(bad);
    TEST_ASSERT(!refused.ok && refused.reason.find("could not be opened") != std::string::npos);

    umd::SetReadyDelayMs(0);
    TEST_ASSERT(umd::InsertDisc(iso_b).ok);
    TEST_ASSERT(GetVfs().GetImage("umd0") != nullptr);
    WriteGuestStr(kPathAddr, "umd0:/readme.txt");
    const int32_t fd = CallHle("sceIoOpen", kPathAddr, 0x0001u, 0);
    TEST_ASSERT(fd >= 3);
    TEST_ASSERT(CallHle("sceIoRead", static_cast<uint32_t>(fd), kBufAddr, 64) == 6);
    TEST_ASSERT(std::memcmp(buf, "DISC-B", 6) == 0);
    TEST_ASSERT(CallHle("sceIoClose", static_cast<uint32_t>(fd)) == 0);
    TEST_ASSERT(CallHle("sceUmdReplaceProhibit") == 0);
    umd::SetReadyDelayMs(umd::kDefaultReadyDelayMs);
}

} // namespace

int main()
{
    TEST_ASSERT(repsp::runtime::GetGuestMemory().Initialize());
    repsp_recomp_register_cpu(&g_fake_ops);

    const std::filesystem::path root = std::filesystem::temp_directory_path() / "repsp_iso_probe";
    std::error_code ec;
    std::filesystem::remove_all(root, ec);
    std::filesystem::create_directories(root / "folder", ec);

    const auto iso_a = root / "disc_a.iso";
    const auto iso_b = root / "disc_b.iso";
    const auto bad = root / "folder" / "bad.iso";
    WriteFile(iso_a, BuildIso("DISC-A"));
    WriteFile(iso_b, BuildIso("DISC-B"));
    WriteFile(bad, std::vector<uint8_t>(40000, 0xAB));

    TestReader(iso_a, bad);
    TestKernelIo(iso_a, root / "folder");
    TestUmdSwap(iso_a, iso_b, bad);

    std::filesystem::remove_all(root, ec);
    std::printf("iso_probe: PASS\n");
    return 0;
}
