#include "kernel_internal.h"
#include "repsp/hle/kernel_errors.h"
#include "repsp/platform/guarded_run.h"
#include "repsp/recomp/recomp_helpers.h"
#include "repsp/runtime/guest_memory.h"
#include "repsp/runtime/log.h"
#include "repsp/runtime/nid_registry.h"
#include "repsp/runtime/scheduler.h"
#include "repsp/runtime/vfs.h"

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

namespace repsp::hle::kernel::detail
{

namespace
{

constexpr uint32_t kPspORdOnly = 0x0001u;
constexpr uint32_t kPspOWrOnly = 0x0002u;
constexpr uint32_t kPspORdWr = 0x0003u;
constexpr uint32_t kPspOAppend = 0x0100u;
constexpr uint32_t kPspOCreat = 0x0200u;
constexpr uint32_t kPspOTrunc = 0x0400u;
constexpr uint32_t kPspOExcl = 0x0800u;

constexpr int32_t kPspSeekSet = 0;
constexpr int32_t kPspSeekCur = 1;
constexpr int32_t kPspSeekEnd = 2;

struct IoFileEntry
{
    int32_t fd = -1;
    std::FILE* fp = nullptr;
    // Image-backed files (disc images, sce_lbn ranges): a byte range of the image.
    std::shared_ptr<const module::IsoImage> image;
    uint32_t image_lba = 0;
    uint64_t image_size = 0;
    std::string guest_path;
    uint32_t flags = 0;
    uint64_t offset = 0;
    bool is_umd_device = false;
    uint64_t umd_generation = 0;
    bool has_async_op = false;
    bool closing_async = false;
    int64_t async_result = 0;
};

bool IsUmdGuestPath(const std::string& path)
{
    auto starts_with_ci = [&path](const char* prefix) {
        size_t i = 0;
        for (; prefix[i] != '\0'; ++i)
        {
            if (i >= path.size())
            {
                return false;
            }
            char c = path[i];
            if (c >= 'A' && c <= 'Z')
            {
                c = static_cast<char>(c - 'A' + 'a');
            }
            if (c != prefix[i])
            {
                return false;
            }
        }
        return true;
    };
    return starts_with_ci("disc0:") || starts_with_ci("umd0:");
}

std::mutex& IoMutex()
{
    static std::mutex m;
    return m;
}

std::map<int32_t, std::shared_ptr<IoFileEntry>>& IoFiles()
{
    static std::map<int32_t, std::shared_ptr<IoFileEntry>> files;
    return files;
}

int32_t& NextFd()
{
    static int32_t fd = 3;
    return fd;
}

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

int32_t MapVfsError(runtime::VfsResolveStatus st)
{
    switch (st)
    {
    case runtime::VfsResolveStatus::kReadOnly:
        return kSceKernelErrorErrnoEacces;
    case runtime::VfsResolveStatus::kInvalidPath:
    case runtime::VfsResolveStatus::kNoSuchDevice:
    case runtime::VfsResolveStatus::kEscapesRoot:
    case runtime::VfsResolveStatus::kNotFound:
    default:
        return kSceKernelErrorErrnoEnoent;
    }
}

std::FILE* OpenHostFile(const std::filesystem::path& host_path, uint32_t flags, int32_t* out_err)
{
    const uint32_t access = flags & 0x0003u;
    const bool write_access = (access == kPspOWrOnly || access == kPspORdWr);
    const bool rdwr = (access == kPspORdWr);
    const bool creat = (flags & kPspOCreat) != 0;
    const bool trunc = (flags & kPspOTrunc) != 0;
    const bool excl = (flags & kPspOExcl) != 0;
    const bool append = (flags & kPspOAppend) != 0;

    std::error_code ec;
    const bool exists = std::filesystem::exists(host_path, ec);
    if (creat && excl && exists)
    {
        *out_err = kSceKernelErrorErrnoEexist;
        return nullptr;
    }
    if (!creat && !exists)
    {
        *out_err = kSceKernelErrorErrnoEnoent;
        return nullptr;
    }
    if (exists && std::filesystem::is_directory(host_path, ec))
    {
        *out_err = kSceKernelErrorErrnoEacces;
        return nullptr;
    }

    const char* mode = "rb";
    if (!write_access)
    {
        mode = "rb";
    }
    else if (trunc || (creat && !exists))
    {
        mode = rdwr ? "w+b" : "wb";
    }
    else if (append)
    {
        mode = rdwr ? "a+b" : "ab";
    }
    else
    {
        mode = "r+b";
    }

#ifdef _WIN32
    std::wstring wmode;
    for (const char* p = mode; *p != '\0'; ++p)
    {
        wmode.push_back(static_cast<wchar_t>(*p));
    }
    std::FILE* fp = _wfopen(host_path.c_str(), wmode.c_str());
#else
    std::FILE* fp = std::fopen(host_path.c_str(), mode);
#endif
    if (fp == nullptr)
    {
        *out_err = kSceKernelErrorErrnoEnoent;
        return nullptr;
    }
    *out_err = 0;
    return fp;
}

bool ParseLbnNumber(const std::string& text, uint64_t* out)
{
    if (text.empty())
    {
        return false;
    }
    int base = 10;
    std::string digits = text;
    if (digits.size() > 2 && digits[0] == '0' && (digits[1] == 'x' || digits[1] == 'X'))
    {
        base = 16;
        digits = digits.substr(2);
    }
    if (digits.empty())
    {
        return false;
    }
    char* end = nullptr;
    const unsigned long long value = std::strtoull(digits.c_str(), &end, base);
    if (end == nullptr || *end != '\0')
    {
        return false;
    }
    *out = static_cast<uint64_t>(value);
    return true;
}

// Parses the last path component "sce_lbn<lbn>_size<size>" (raw UMD sector range;
// numbers are 0x-prefixed hex or decimal, case-insensitive).
bool ParseSceLbn(const std::string& path, uint32_t* out_lbn, uint64_t* out_size)
{
    const size_t cut = path.find_last_of("/\\:");
    std::string name = (cut == std::string::npos) ? path : path.substr(cut + 1);
    for (char& ch : name)
    {
        ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
    }
    constexpr const char* kPrefix = "sce_lbn";
    constexpr const char* kSizeTag = "_size";
    if (name.rfind(kPrefix, 0) != 0)
    {
        return false;
    }
    const size_t size_pos = name.find(kSizeTag);
    if (size_pos == std::string::npos)
    {
        return false;
    }
    uint64_t lbn = 0;
    uint64_t size = 0;
    if (!ParseLbnNumber(name.substr(7, size_pos - 7), &lbn) ||
        !ParseLbnNumber(name.substr(size_pos + 5), &size) || lbn > 0xFFFFFFFFull)
    {
        return false;
    }
    *out_lbn = static_cast<uint32_t>(lbn);
    *out_size = size;
    return true;
}

std::string DeviceOf(const std::string& path)
{
    const size_t colon = path.find(':');
    return colon == std::string::npos ? std::string() : path.substr(0, colon);
}

int32_t RegisterEntry(const std::shared_ptr<IoFileEntry>& entry, std::shared_ptr<IoFileEntry>* out_entry)
{
    std::lock_guard<std::mutex> lock(IoMutex());
    while (NextFd() < 3 || IoFiles().find(NextFd()) != IoFiles().end())
    {
        NextFd() = (NextFd() >= 0x7FFFFFFF) ? 3 : (NextFd() + 1);
    }
    entry->fd = NextFd()++;
    IoFiles()[entry->fd] = entry;
    if (out_entry != nullptr)
    {
        *out_entry = entry;
    }
    return entry->fd;
}

int32_t DoOpenSceLbn(const std::string& path, uint32_t flags, uint32_t lbn, uint64_t size,
                     std::shared_ptr<IoFileEntry>* out_entry)
{
    const uint32_t access = flags & 0x0003u;
    if (access == kPspOWrOnly || access == kPspORdWr || (flags & (kPspOCreat | kPspOTrunc)) != 0)
    {
        return kSceKernelErrorErrnoEacces;
    }
    auto image = runtime::GetVfs().GetImage(DeviceOf(path));
    if (image == nullptr)
    {
        // Folder mounts have no sector layout; without any disc the device is gone.
        return IsUmdDiscPresent() ? kSceKernelErrorErrnoEnoent : kSceKernelErrorErrnoEnodev;
    }
    const uint64_t start = static_cast<uint64_t>(lbn) * image->block_size();
    if (start >= image->image_size())
    {
        return kSceKernelErrorErrnoEnoent;
    }

    auto entry = std::make_shared<IoFileEntry>();
    entry->image = image;
    entry->image_lba = lbn;
    entry->image_size = std::min<uint64_t>(size, image->image_size() - start);
    entry->guest_path = path;
    entry->flags = flags;
    entry->is_umd_device = true;
    entry->umd_generation = GetUmdGeneration();
    const int32_t fd = RegisterEntry(entry, out_entry);
    if (runtime::GetNidRegistry().IsTraceEnabled())
    {
        runtime::Log(runtime::LogLevel::kInfo, "[IO] open(\"%s\", flags=0x%X) -> fd=%d (lbn=0x%X size=0x%llX)",
                     path.c_str(), flags, fd, lbn, static_cast<unsigned long long>(entry->image_size));
    }
    return fd;
}

int32_t DoOpen(const std::string& path, uint32_t flags, std::shared_ptr<IoFileEntry>* out_entry)
{
    uint32_t lbn = 0;
    uint64_t lbn_size = 0;
    if (IsUmdGuestPath(path) && ParseSceLbn(path, &lbn, &lbn_size))
    {
        return DoOpenSceLbn(path, flags, lbn, lbn_size, out_entry);
    }

    const uint32_t access = flags & 0x0003u;
    const bool for_write = (access == kPspOWrOnly || access == kPspORdWr) ||
                           ((flags & (kPspOCreat | kPspOTrunc)) != 0);

    runtime::VfsNode node;
    std::string normalized;
    auto st = runtime::GetVfs().ResolveNode(path, for_write, &node, &normalized);
    if (st != runtime::VfsResolveStatus::kOk)
    {
        if (st == runtime::VfsResolveStatus::kNoSuchDevice && IsUmdGuestPath(path) && !IsUmdDiscPresent())
        {
            return kSceKernelErrorErrnoEnodev;
        }
        return MapVfsError(st);
    }

    auto entry = std::make_shared<IoFileEntry>();
    if (node.IsImage())
    {
        if (node.entry.is_dir)
        {
            return kSceKernelErrorErrnoEacces;
        }
        entry->image = node.image;
        entry->image_lba = node.entry.lba;
        entry->image_size = node.entry.size;
    }
    else
    {
        int32_t err = 0;
        entry->fp = OpenHostFile(node.host_path, flags, &err);
        if (entry->fp == nullptr)
        {
            return err;
        }
    }
    entry->guest_path = normalized;
    entry->flags = flags;
    entry->offset = 0;
    entry->is_umd_device = IsUmdGuestPath(normalized);
    entry->umd_generation = entry->is_umd_device ? GetUmdGeneration() : 0;

    const int32_t fd = RegisterEntry(entry, out_entry);
    if (runtime::GetNidRegistry().IsTraceEnabled())
    {
        runtime::Log(runtime::LogLevel::kInfo, "[IO] open(\"%s\", flags=0x%X) -> fd=%d", normalized.c_str(), flags, fd);
    }
    return fd;
}

int32_t DoRead(const std::shared_ptr<IoFileEntry>& entry, uint32_t data_addr, uint32_t size)
{
    if (entry->is_umd_device && (!IsUmdDiscPresent() || entry->umd_generation != GetUmdGeneration()))
    {
        return kSceKernelErrorErrnoEnodev;
    }
    if (size == 0)
    {
        return 0;
    }
    if (data_addr == 0)
    {
        return kSceKernelErrorIllegalAddr;
    }
    uint8_t* dst = runtime::GetGuestMemory().Translate(data_addr);
    size_t read_bytes = 0;
    if (entry->image != nullptr)
    {
        if (entry->offset < entry->image_size)
        {
            const size_t want = static_cast<size_t>(std::min<uint64_t>(size, entry->image_size - entry->offset));
            read_bytes = entry->image->ReadSectors(entry->image_lba, entry->offset, dst, want);
        }
    }
    else
    {
        read_bytes = std::fread(dst, 1, size, entry->fp);
    }
    entry->offset += read_bytes;
    if (runtime::GetNidRegistry().IsTraceEnabled())
    {
        runtime::Log(runtime::LogLevel::kInfo, "[IO] read(fd=%d \"%s\", size=%u) -> %zu", entry->fd, entry->guest_path.c_str(), size, read_bytes);
    }
    return static_cast<int32_t>(read_bytes);
}

int32_t DoWrite(int32_t fd, uint32_t data_addr, uint32_t size)
{
    if (data_addr == 0 && size > 0)
    {
        return kSceKernelErrorIllegalAddr;
    }
    const uint8_t* src = (size > 0) ? runtime::GetGuestMemory().Translate(data_addr) : nullptr;

    if (fd == 1 || fd == 2)
    {
        if (size > 0)
        {
            std::string msg(reinterpret_cast<const char*>(src), size);
            while (!msg.empty() && (msg.back() == '\n' || msg.back() == '\r'))
            {
                msg.pop_back();
            }
            runtime::Log(runtime::LogLevel::kInfo, "[guest stdout] %s", msg.c_str());
        }
        return static_cast<int32_t>(size);
    }

    std::shared_ptr<IoFileEntry> entry;
    {
        std::lock_guard<std::mutex> lock(IoMutex());
        auto it = IoFiles().find(fd);
        if (it == IoFiles().end())
        {
            return kSceKernelErrorBadf;
        }
        entry = it->second;
    }

    if ((entry->flags & 0x0003u) == kPspORdOnly || entry->fp == nullptr)
    {
        return kSceKernelErrorErrnoEacces;
    }

    size_t written = std::fwrite(src, 1, size, entry->fp);
    std::fflush(entry->fp);
    entry->offset += written;
    return static_cast<int32_t>(written);
}

int64_t DoSeek(const std::shared_ptr<IoFileEntry>& entry, int64_t offset, int32_t whence)
{
    if (entry->is_umd_device && (!IsUmdDiscPresent() || entry->umd_generation != GetUmdGeneration()))
    {
        return kSceKernelErrorErrnoEnodev;
    }
    if (entry->image != nullptr)
    {
        int64_t base = 0;
        if (whence == kPspSeekSet) base = 0;
        else if (whence == kPspSeekCur) base = static_cast<int64_t>(entry->offset);
        else if (whence == kPspSeekEnd) base = static_cast<int64_t>(entry->image_size);
        else return kSceKernelErrorErrnoEinval;
        const int64_t image_pos = base + offset;
        if (image_pos < 0)
        {
            return kSceKernelErrorError;
        }
        entry->offset = static_cast<uint64_t>(image_pos);
        if (runtime::GetNidRegistry().IsTraceEnabled())
        {
            runtime::Log(runtime::LogLevel::kInfo, "[IO] lseek(fd=%d \"%s\", offset=%lld, whence=%d) -> %lld",
                         entry->fd, entry->guest_path.c_str(), static_cast<long long>(offset), whence,
                         static_cast<long long>(image_pos));
        }
        return image_pos;
    }

    int origin = SEEK_SET;
    if (whence == kPspSeekSet) origin = SEEK_SET;
    else if (whence == kPspSeekCur) origin = SEEK_CUR;
    else if (whence == kPspSeekEnd) origin = SEEK_END;
    else return kSceKernelErrorErrnoEinval;

#ifdef _WIN32
    if (_fseeki64(entry->fp, offset, origin) != 0)
    {
        return kSceKernelErrorError;
    }
    int64_t pos = _ftelli64(entry->fp);
#else
    if (fseeko(entry->fp, static_cast<off_t>(offset), origin) != 0)
    {
        return kSceKernelErrorError;
    }
    int64_t pos = static_cast<int64_t>(ftello(entry->fp));
#endif
    if (pos < 0)
    {
        return kSceKernelErrorError;
    }
    entry->offset = static_cast<uint64_t>(pos);
    if (runtime::GetNidRegistry().IsTraceEnabled())
    {
        runtime::Log(runtime::LogLevel::kInfo, "[IO] lseek(fd=%d \"%s\", offset=%lld, whence=%d) -> %lld",
                     entry->fd, entry->guest_path.c_str(), static_cast<long long>(offset), whence, static_cast<long long>(pos));
    }
    return pos;
}

void HleIoOpen()
{
    uint32_t path_addr = recomp::Arg<uint32_t>(0);
    uint32_t flags = recomp::Arg<uint32_t>(1);
    // arg 2: mode

    std::string path = ReadGuestCString(path_addr);
    int32_t res = DoOpen(path, flags, nullptr);
    recomp::Return(res);
}

void HleIoClose()
{
    int32_t fd = recomp::Arg<int32_t>(0);
    std::shared_ptr<IoFileEntry> entry;
    {
        std::lock_guard<std::mutex> lock(IoMutex());
        auto it = IoFiles().find(fd);
        if (it == IoFiles().end())
        {
            recomp::Return(kSceKernelErrorBadf);
            return;
        }
        entry = it->second;
        IoFiles().erase(it);
    }

    if (entry->fp != nullptr)
    {
        std::fclose(entry->fp);
        entry->fp = nullptr;
    }
    if (runtime::GetNidRegistry().IsTraceEnabled())
    {
        runtime::Log(runtime::LogLevel::kInfo, "[IO] close(fd=%d \"%s\")", fd, entry->guest_path.c_str());
    }
    recomp::Return(0);
}

void HleIoRead()
{
    int32_t fd = recomp::Arg<int32_t>(0);
    uint32_t data_addr = recomp::Arg<uint32_t>(1);
    uint32_t size = recomp::Arg<uint32_t>(2);

    std::shared_ptr<IoFileEntry> entry;
    {
        std::lock_guard<std::mutex> lock(IoMutex());
        auto it = IoFiles().find(fd);
        if (it == IoFiles().end())
        {
            recomp::Return(kSceKernelErrorBadf);
            return;
        }
        entry = it->second;
    }
    recomp::Return(DoRead(entry, data_addr, size));
}

void HleIoWrite()
{
    int32_t fd = recomp::Arg<int32_t>(0);
    uint32_t data_addr = recomp::Arg<uint32_t>(1);
    uint32_t size = recomp::Arg<uint32_t>(2);
    recomp::Return(DoWrite(fd, data_addr, size));
}

void HleIoLseek()
{
    int32_t fd = recomp::Arg<int32_t>(0);
    // MIPS o32 64-bit arg alignment: $a1 is padding, offset is in $a2:$a3, whence is in $t0 (index 4).
    uint32_t off_lo = recomp::Arg<uint32_t>(2);
    uint32_t off_hi = recomp::Arg<uint32_t>(3);
    int64_t offset = static_cast<int64_t>(static_cast<uint64_t>(off_lo) | (static_cast<uint64_t>(off_hi) << 32));
    int32_t whence = recomp::Arg<int32_t>(4);

    std::shared_ptr<IoFileEntry> entry;
    {
        std::lock_guard<std::mutex> lock(IoMutex());
        auto it = IoFiles().find(fd);
        if (it == IoFiles().end())
        {
            recomp::Return(static_cast<int64_t>(kSceKernelErrorBadf));
            return;
        }
        entry = it->second;
    }
    recomp::Return(DoSeek(entry, offset, whence));
}

void HleIoOpenAsync()
{
    uint32_t path_addr = recomp::Arg<uint32_t>(0);
    uint32_t flags = recomp::Arg<uint32_t>(1);

    std::string path = ReadGuestCString(path_addr);
    std::shared_ptr<IoFileEntry> entry;
    int32_t res = DoOpen(path, flags, &entry);
    if (res >= 0 && entry)
    {
        entry->has_async_op = true;
        entry->async_result = res;
    }
    recomp::Return(res);
}

void HleIoReadAsync()
{
    int32_t fd = recomp::Arg<int32_t>(0);
    uint32_t data_addr = recomp::Arg<uint32_t>(1);
    uint32_t size = recomp::Arg<uint32_t>(2);

    std::shared_ptr<IoFileEntry> entry;
    {
        std::lock_guard<std::mutex> lock(IoMutex());
        auto it = IoFiles().find(fd);
        if (it == IoFiles().end())
        {
            recomp::Return(kSceKernelErrorBadf);
            return;
        }
        entry = it->second;
        if (entry->has_async_op)
        {
            recomp::Return(kSceKernelErrorAsyncBusy);
            return;
        }
        entry->has_async_op = true;
    }

    entry->async_result = DoRead(entry, data_addr, size);
    recomp::Return(0);
}

void HleIoLseekAsync()
{
    int32_t fd = recomp::Arg<int32_t>(0);
    uint32_t off_lo = recomp::Arg<uint32_t>(2);
    uint32_t off_hi = recomp::Arg<uint32_t>(3);
    int64_t offset = static_cast<int64_t>(static_cast<uint64_t>(off_lo) | (static_cast<uint64_t>(off_hi) << 32));
    int32_t whence = recomp::Arg<int32_t>(4);

    std::shared_ptr<IoFileEntry> entry;
    {
        std::lock_guard<std::mutex> lock(IoMutex());
        auto it = IoFiles().find(fd);
        if (it == IoFiles().end())
        {
            recomp::Return(kSceKernelErrorBadf);
            return;
        }
        entry = it->second;
        if (entry->has_async_op)
        {
            recomp::Return(kSceKernelErrorAsyncBusy);
            return;
        }
        entry->has_async_op = true;
    }

    entry->async_result = DoSeek(entry, offset, whence);
    recomp::Return(0);
}

void HleIoCloseAsync()
{
    int32_t fd = recomp::Arg<int32_t>(0);
    std::shared_ptr<IoFileEntry> entry;
    {
        std::lock_guard<std::mutex> lock(IoMutex());
        auto it = IoFiles().find(fd);
        if (it == IoFiles().end())
        {
            recomp::Return(kSceKernelErrorBadf);
            return;
        }
        entry = it->second;
        if (entry->has_async_op)
        {
            recomp::Return(kSceKernelErrorAsyncBusy);
            return;
        }
        entry->has_async_op = true;
        entry->closing_async = true;
        entry->async_result = 0;
    }

    if (entry->fp != nullptr)
    {
        std::fclose(entry->fp);
        entry->fp = nullptr;
    }
    if (runtime::GetNidRegistry().IsTraceEnabled())
    {
        runtime::Log(runtime::LogLevel::kInfo, "[IO] closeAsync(fd=%d \"%s\")", fd, entry->guest_path.c_str());
    }
    recomp::Return(0);
}

int32_t FinishAsyncWait(int32_t fd, uint32_t res_addr, bool allow_callbacks)
{
    if (allow_callbacks)
    {
        runtime::GetScheduler().CheckCallbacks();
    }

    std::shared_ptr<IoFileEntry> entry;
    {
        std::lock_guard<std::mutex> lock(IoMutex());
        auto it = IoFiles().find(fd);
        if (it == IoFiles().end())
        {
            return kSceKernelErrorBadf;
        }
        entry = it->second;
        if (!entry->has_async_op)
        {
            return kSceKernelErrorError;
        }
        if (res_addr != 0)
        {
            runtime::GetGuestMemory().WriteU64(res_addr, static_cast<uint64_t>(entry->async_result));
        }
        entry->has_async_op = false;
        if (entry->closing_async)
        {
            IoFiles().erase(it);
        }
    }

    return 0;
}

void HleIoWaitAsync()
{
    int32_t fd = recomp::Arg<int32_t>(0);
    uint32_t res_addr = recomp::Arg<uint32_t>(1);
    recomp::Return(FinishAsyncWait(fd, res_addr, false));
}

void HleIoWaitAsyncCB()
{
    int32_t fd = recomp::Arg<int32_t>(0);
    uint32_t res_addr = recomp::Arg<uint32_t>(1);
    recomp::Return(FinishAsyncWait(fd, res_addr, true));
}

void HleIoPollAsync()
{
    int32_t fd = recomp::Arg<int32_t>(0);
    uint32_t res_addr = recomp::Arg<uint32_t>(1);

    std::lock_guard<std::mutex> lock(IoMutex());
    auto it = IoFiles().find(fd);
    if (it == IoFiles().end())
    {
        recomp::Return(kSceKernelErrorBadf);
        return;
    }
    auto entry = it->second;
    if (!entry->has_async_op)
    {
        recomp::Return(1);
        return;
    }
    if (res_addr != 0)
    {
        runtime::GetGuestMemory().WriteU64(res_addr, static_cast<uint64_t>(entry->async_result));
    }
    entry->has_async_op = false;
    if (entry->closing_async)
    {
        IoFiles().erase(it);
    }
    recomp::Return(0);
}

// PSPSDK pspiofilemgr_stat.h: SceIoStat (88 bytes = 0x58):
//   +0x00 u32 st_mode (FIO_S_IFDIR=0x1000, FIO_S_IFREG=0x2000, rwx=0777)
//   +0x04 u32 st_attr (FIO_SO_IFDIR=0x0010, FIO_SO_IFREG=0x0020)
//   +0x08 s64 st_size
//   +0x10..+0x3F ScePspDateTime st_ctime, st_atime, st_mtime (3 x 16 bytes)
//   +0x40..+0x57 u32 st_private[6]
constexpr uint32_t kFioSIfDir = 0x1000u;
constexpr uint32_t kFioSIfReg = 0x2000u;
constexpr uint32_t kFioSoIfDir = 0x0010u;
constexpr uint32_t kFioSoIfReg = 0x0020u;

void HleIoGetstat()
{
    const uint32_t path_addr = recomp::Arg<uint32_t>(0);
    const uint32_t stat_addr = recomp::Arg<uint32_t>(1);
    if (path_addr == 0 || stat_addr == 0)
    {
        recomp::Return(kSceKernelErrorIllegalAddr);
        return;
    }

    const std::string path = ReadGuestCString(path_addr);
    runtime::VfsNode node;
    std::string normalized;
    const auto st = runtime::GetVfs().ResolveNode(path, false, &node, &normalized);
    if (st != runtime::VfsResolveStatus::kOk)
    {
        recomp::Return(MapVfsError(st));
        return;
    }

    bool is_dir = false;
    uint64_t size = 0;
    if (node.IsImage())
    {
        is_dir = node.entry.is_dir;
        size = is_dir ? 0u : node.entry.size;
    }
    else
    {
        std::error_code ec;
        if (!std::filesystem::exists(node.host_path, ec))
        {
            recomp::Return(kSceKernelErrorErrnoEnoent);
            return;
        }
        is_dir = std::filesystem::is_directory(node.host_path, ec);
        size = is_dir ? 0u : static_cast<uint64_t>(std::filesystem::file_size(node.host_path, ec));
    }

    auto& mem = runtime::GetGuestMemory();
    std::memset(mem.Translate(stat_addr), 0, 0x58u);
    mem.WriteU32(stat_addr + 0x00u, (is_dir ? kFioSIfDir : kFioSIfReg) | 0777u);
    mem.WriteU32(stat_addr + 0x04u, is_dir ? kFioSoIfDir : kFioSoIfReg);
    mem.WriteU64(stat_addr + 0x08u, size);

    if (runtime::GetNidRegistry().IsTraceEnabled())
    {
        runtime::Log(runtime::LogLevel::kInfo, "[IO] getstat(\"%s\") -> dir=%d size=%llu",
                     normalized.c_str(), is_dir ? 1 : 0, static_cast<unsigned long long>(size));
    }
    recomp::Return(0);
}

// PSPSDK pspiofilemgr.h / Memory Stick devctl 0x02425818 (free space query).
// indata points to a 32-bit guest pointer which in turn points to a 20-byte struct:
//   u32 max_clusters, u32 free_clusters, u32 max_sectors, u32 sector_size, u32 sector_count.
constexpr uint32_t kIoDevctlMsFreeSpace = 0x02425818u;
constexpr uint32_t kMsDevctlSectorSize = 512u;
constexpr uint32_t kMsDevctlSectorCount = 64u; // 32 KiB cluster
constexpr uint32_t kMsDevctlMaxReportedFreeClusters = 32768u; // 1 GiB clamp so signed 32-bit byte product never overflows

void HleIoDevctl()
{
    const uint32_t dev_addr = recomp::Arg<uint32_t>(0);
    const uint32_t cmd = recomp::Arg<uint32_t>(1);
    const uint32_t indata_addr = recomp::Arg<uint32_t>(2);
    const int32_t inlen = recomp::Arg<int32_t>(3);
    (void)recomp::Arg<uint32_t>(4);
    (void)recomp::Arg<int32_t>(5);

    const std::string dev = ReadGuestCString(dev_addr);
    if (cmd != kIoDevctlMsFreeSpace)
    {
        char stop_buf[160] = {};
        std::snprintf(stop_buf, sizeof(stop_buf),
                      "Unimplemented sceIoDevctl(dev=\"%s\", cmd=0x%08X)", dev.c_str(), cmd);
        platform::RaiseStop(stop_buf);
    }

    auto& mem = runtime::GetGuestMemory();
    if (indata_addr == 0 || inlen < 4 || !mem.IsValidAddress(indata_addr, 4u))
    {
        recomp::Return(kSceKernelErrorErrnoEinval);
        return;
    }

    std::filesystem::path ms_root;
    const auto st = runtime::GetVfs().Resolve("ms0:/", false, &ms_root, nullptr);
    if (st != runtime::VfsResolveStatus::kOk)
    {
        recomp::Return(kSceKernelErrorErrnoEnodev);
        return;
    }

    const uint32_t out_struct_addr = mem.ReadU32(indata_addr);
    if (out_struct_addr == 0 || !mem.IsValidAddress(out_struct_addr, 20u))
    {
        recomp::Return(kSceKernelErrorIllegalAddr);
        return;
    }

    std::error_code ec;
    std::filesystem::create_directories(ms_root, ec);
    const auto space = std::filesystem::space(ms_root, ec);
    if (ec)
    {
        recomp::Return(kSceKernelErrorErrnoEnodev);
        return;
    }

    const uint64_t cluster_bytes = static_cast<uint64_t>(kMsDevctlSectorSize) * kMsDevctlSectorCount;
    const uint64_t raw_free_clusters = space.available / cluster_bytes;
    const uint32_t free_clusters = static_cast<uint32_t>(
        std::min<uint64_t>(raw_free_clusters, kMsDevctlMaxReportedFreeClusters));
    const uint64_t raw_max_clusters = space.capacity / cluster_bytes;
    const uint32_t max_clusters = static_cast<uint32_t>(
        std::max<uint64_t>(free_clusters, std::min<uint64_t>(raw_max_clusters, 65535u)));

    mem.WriteU32(out_struct_addr + 0x00u, max_clusters);
    mem.WriteU32(out_struct_addr + 0x04u, free_clusters);
    mem.WriteU32(out_struct_addr + 0x08u, free_clusters);
    mem.WriteU32(out_struct_addr + 0x0Cu, kMsDevctlSectorSize);
    mem.WriteU32(out_struct_addr + 0x10u, kMsDevctlSectorCount);

    if (runtime::GetNidRegistry().IsTraceEnabled())
    {
        runtime::Log(runtime::LogLevel::kInfo,
                     "[IO] devctl(\"%s\", 0x%08X) -> free_clusters=%u max_clusters=%u",
                     dev.c_str(), cmd, free_clusters, max_clusters);
    }
    recomp::Return(0);
}

} // namespace

void ResetIoFiles()
{
    std::lock_guard<std::mutex> lock(IoMutex());
    for (auto& kv : IoFiles())
    {
        if (kv.second->fp != nullptr)
        {
            std::fclose(kv.second->fp);
            kv.second->fp = nullptr;
        }
    }
    IoFiles().clear();
    NextFd() = 3;
}

std::vector<OpenFileInfo> SnapshotIoFiles()
{
    std::lock_guard<std::mutex> lock(IoMutex());
    std::vector<OpenFileInfo> out;
    out.reserve(IoFiles().size());
    for (const auto& kv : IoFiles())
    {
        OpenFileInfo info;
        info.fd = kv.second->fd;
        info.guest_path = kv.second->guest_path;
        info.offset = kv.second->offset;
        info.has_async_result = kv.second->has_async_op;
        out.push_back(std::move(info));
    }
    return out;
}

void RegisterIoFileMgr()
{
    auto& reg = runtime::GetNidRegistry();
    reg.RegisterByName("IoFileMgrForUser", "sceIoOpen", HleIoOpen);
    reg.RegisterByName("IoFileMgrForUser", "sceIoClose", HleIoClose);
    reg.RegisterByName("IoFileMgrForUser", "sceIoRead", HleIoRead);
    reg.RegisterByName("IoFileMgrForUser", "sceIoWrite", HleIoWrite);
    reg.RegisterByName("IoFileMgrForUser", "sceIoLseek", HleIoLseek);
    reg.RegisterByName("IoFileMgrForUser", "sceIoOpenAsync", HleIoOpenAsync);
    reg.RegisterByName("IoFileMgrForUser", "sceIoReadAsync", HleIoReadAsync);
    reg.RegisterByName("IoFileMgrForUser", "sceIoLseekAsync", HleIoLseekAsync);
    reg.RegisterByName("IoFileMgrForUser", "sceIoCloseAsync", HleIoCloseAsync);
    reg.RegisterByName("IoFileMgrForUser", "sceIoWaitAsync", HleIoWaitAsync);
    reg.RegisterByName("IoFileMgrForUser", "sceIoWaitAsyncCB", HleIoWaitAsyncCB);
    reg.RegisterByName("IoFileMgrForUser", "sceIoPollAsync", HleIoPollAsync);
    reg.RegisterByName("IoFileMgrForUser", "sceIoGetstat", HleIoGetstat);
    reg.RegisterByName("IoFileMgrForUser", "sceIoDevctl", HleIoDevctl);
}

} // namespace repsp::hle::kernel::detail
