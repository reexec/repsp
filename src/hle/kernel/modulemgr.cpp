#include "kernel_internal.h"
#include "repsp/hle/kernel_errors.h"
#include "repsp/platform/guarded_run.h"
#include "repsp/recomp/recomp_helpers.h"
#include "repsp/runtime/kernel_objects.h"
#include "repsp/runtime/log.h"
#include "repsp/runtime/nid_registry.h"
#include "repsp/runtime/vfs.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <filesystem>
#include <string>

namespace repsp::hle::kernel::detail
{

namespace
{

struct HleModuleEntry
{
    const char* filename_lower;
    const char* hle_library;
    // false: the module's exports are not implemented by HLE. Loading it succeeds because the
    // HLE libraries that depend on it do not need it; a title importing its library directly
    // still stops on those NIDs as unimplemented, so nothing is hidden.
    bool exports_backed;
};

// Known firmware/disc PRX modules that load as HLE modules.
constexpr std::array<HleModuleEntry, 9> kHleModuleTable = {{
    {"sc_sascore.prx", "sceSasCore", true},
    {"audiocodec.prx", "sceAudiocodec", true},
    {"libatrac3plus.prx", "sceAtrac3plus", true},
    {"videocodec.prx", "sceVideocodec", true},
    {"mpegbase.prx", "sceMpegbase", true},
    {"mpeg.prx", "sceMpeg", true},
    {"libpsmfplayer.prx", "scePsmfPlayer", true},
    // Lower library of libpsmfplayer.prx; the HLE player does not use it.
    {"psmf.prx", "scePsmf", false},
    // Font library shipped on discs; loaded by titles that may never import it.
    {"libfont.prx", "sceLibFont", false},
}};

std::string ToLowerAscii(std::string s)
{
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c)
    {
        return static_cast<char>(std::tolower(c));
    });
    return s;
}

const HleModuleEntry* LookupHleModule(const std::string& filename)
{
    const std::string lower = ToLowerAscii(filename);
    for (const auto& entry : kHleModuleTable)
    {
        if (lower == entry.filename_lower)
        {
            return &entry;
        }
    }
    return nullptr;
}

struct HleModuleObject
{
    runtime::KernelUid uid = 0;
    std::string path;
    std::string name;
    uint32_t base = 0;
    uint32_t size = 0;
};

runtime::KernelUid g_main_module_uid = 0;
uint32_t g_main_module_base = 0;
uint32_t g_main_module_size = 0;

std::string ReadGuestCString(uint32_t addr, size_t max_len = 512)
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

void HleLoadModule()
{
    uint32_t path_addr = recomp::Arg<uint32_t>(0);
    std::string path = ReadGuestCString(path_addr);

    runtime::VfsNode node;
    std::string normalized;
    auto st = runtime::GetVfs().ResolveNode(path, false, &node, &normalized);
    std::error_code ec;
    const bool exists = st == runtime::VfsResolveStatus::kOk &&
                        (node.IsImage() ? !node.entry.is_dir : std::filesystem::exists(node.host_path, ec));
    if (!exists)
    {
        runtime::Log(runtime::LogLevel::kWarn, "[ModuleMgr] LoadModule missing: %s", path.c_str());
        recomp::Return(kSceKernelErrorErrnoEnoent);
        return;
    }

    const std::string filename = node.IsImage() ? node.entry.name : node.host_path.filename().string();
    const HleModuleEntry* hle_entry = LookupHleModule(filename);
    if (hle_entry == nullptr)
    {
        runtime::Log(
            runtime::LogLevel::kWarn,
            "[ModuleMgr] LoadModule rejected non-HLE PRX: %s (%s)",
            filename.c_str(),
            normalized.c_str());
        recomp::Return(kSceKernelErrorPrxTypeUnsupported);
        return;
    }

    auto mod = std::make_shared<HleModuleObject>();
    mod->path = normalized;
    mod->name = filename;
    mod->uid = runtime::GetKernelObjects().Create(runtime::KernelObjectType::kModule, mod);
    runtime::Log(
        runtime::LogLevel::kInfo,
        hle_entry->exports_backed
            ? "[ModuleMgr] HLE module loaded: %s -> %s (uid=0x%X)"
            : "[ModuleMgr] Module loaded without HLE exports: %s (%s imports would be unimplemented, uid=0x%X)",
        mod->name.c_str(),
        hle_entry->hle_library,
        mod->uid);
    recomp::Return(mod->uid);
}

void HleStartModule()
{
    runtime::KernelUid modid = recomp::Arg<runtime::KernelUid>(0);
    uint32_t status_addr = recomp::Arg<uint32_t>(3);

    std::shared_ptr<HleModuleObject> mod;
    if (runtime::GetKernelObjects().LookupAs(modid, runtime::KernelObjectType::kModule, &mod) != runtime::LookupStatus::kOk)
    {
        recomp::Return(kSceKernelErrorError);
        return;
    }
    if (status_addr != 0)
    {
        runtime::GetGuestMemory().WriteU32(status_addr, 0);
    }
    recomp::Return(0);
}

void HleStopModule()
{
    runtime::KernelUid modid = recomp::Arg<runtime::KernelUid>(0);
    uint32_t status_addr = recomp::Arg<uint32_t>(3);

    std::shared_ptr<HleModuleObject> mod;
    if (runtime::GetKernelObjects().LookupAs(modid, runtime::KernelObjectType::kModule, &mod) != runtime::LookupStatus::kOk)
    {
        recomp::Return(kSceKernelErrorError);
        return;
    }
    if (status_addr != 0)
    {
        runtime::GetGuestMemory().WriteU32(status_addr, 0);
    }
    recomp::Return(0);
}

void HleUnloadModule()
{
    runtime::KernelUid modid = recomp::Arg<runtime::KernelUid>(0);
    if (runtime::GetKernelObjects().Remove(modid, runtime::KernelObjectType::kModule) != runtime::LookupStatus::kOk)
    {
        recomp::Return(kSceKernelErrorError);
        return;
    }
    recomp::Return(0);
}

void HleSelfStopUnloadModule()
{
    platform::RaiseStop("module self-unload");
}

void HleGetModuleId()
{
    if (g_main_module_uid <= 0)
    {
        recomp::Return(kSceKernelErrorUnknownModule);
        return;
    }
    recomp::Return(g_main_module_uid);
}

void HleGetModuleIdByAddress()
{
    uint32_t addr = recomp::Arg<uint32_t>(0);
    if (g_main_module_uid > 0 && g_main_module_size > 0 &&
        addr >= g_main_module_base &&
        static_cast<uint64_t>(addr) < static_cast<uint64_t>(g_main_module_base) + g_main_module_size)
    {
        recomp::Return(g_main_module_uid);
        return;
    }
    recomp::Return(kSceKernelErrorUnknownModule);
}

} // namespace

void ResetModules()
{
    g_main_module_uid = 0;
    g_main_module_base = 0;
    g_main_module_size = 0;
}

void RegisterModuleMgr(uint32_t main_module_base, uint32_t main_module_size)
{
    g_main_module_base = main_module_base;
    g_main_module_size = main_module_size;
    auto main_mod = std::make_shared<HleModuleObject>();
    main_mod->name = "main_module";
    main_mod->base = main_module_base;
    main_mod->size = main_module_size;
    main_mod->uid = runtime::GetKernelObjects().Create(runtime::KernelObjectType::kModule, main_mod);
    g_main_module_uid = main_mod->uid;

    auto& reg = runtime::GetNidRegistry();
    reg.RegisterByName("ModuleMgrForUser", "sceKernelLoadModule", HleLoadModule);
    reg.RegisterByName("ModuleMgrForUser", "sceKernelStartModule", HleStartModule);
    reg.RegisterByName("ModuleMgrForUser", "sceKernelStopModule", HleStopModule);
    reg.RegisterByName("ModuleMgrForUser", "sceKernelUnloadModule", HleUnloadModule);
    reg.RegisterByName("ModuleMgrForUser", "sceKernelSelfStopUnloadModule", HleSelfStopUnloadModule);
    reg.RegisterByName("ModuleMgrForUser", "sceKernelGetModuleId", HleGetModuleId);
    reg.RegisterByName("ModuleMgrForUser", "sceKernelGetModuleIdByAddress", HleGetModuleIdByAddress);
}

} // namespace repsp::hle::kernel::detail
