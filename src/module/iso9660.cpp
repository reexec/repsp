#include "repsp/module/iso9660.h"

#include <algorithm>
#include <cctype>
#include <cstring>

namespace repsp::module
{

namespace
{

// ECMA-119 layout constants.
constexpr uint64_t kSystemAreaBytes = 16u * 2048u; // volume descriptors start at sector 16 (2048-byte units)
constexpr size_t kDescriptorSize = 2048u;
constexpr size_t kPvdVolumeIdOffset = 40u;
constexpr size_t kPvdVolumeIdSize = 32u;
constexpr size_t kPvdVolumeSpaceOffset = 80u;
constexpr size_t kPvdBlockSizeOffset = 128u;
constexpr size_t kPvdRootRecordOffset = 156u;
constexpr size_t kDirRecordMinSize = 34u;
constexpr uint8_t kDirFlagDirectory = 0x02u;
constexpr uint8_t kDirFlagMultiExtent = 0x80u;
constexpr int kMaxDepth = 64;
constexpr size_t kMaxEntries = 1u << 20;
constexpr uint64_t kMaxDirectoryBytes = 64u * 1024u * 1024u;

uint16_t ReadLe16(const uint8_t* p)
{
    return static_cast<uint16_t>(p[0] | (p[1] << 8));
}

uint32_t ReadLe32(const uint8_t* p)
{
    return static_cast<uint32_t>(p[0]) | (static_cast<uint32_t>(p[1]) << 8) |
           (static_cast<uint32_t>(p[2]) << 16) | (static_cast<uint32_t>(p[3]) << 24);
}

std::string ToUpperAscii(std::string s)
{
    for (char& ch : s)
    {
        ch = static_cast<char>(std::toupper(static_cast<unsigned char>(ch)));
    }
    return s;
}

std::string TrimRight(std::string s)
{
    while (!s.empty() && (s.back() == ' ' || s.back() == '\0'))
    {
        s.pop_back();
    }
    return s;
}

// Upper-case key of a '/' or '\' separated path, without empty components.
std::string NormalizeKey(const std::string& path)
{
    std::string key;
    std::string part;
    auto flush = [&]()
    {
        if (!part.empty())
        {
            if (!key.empty())
            {
                key.push_back('/');
            }
            key += ToUpperAscii(part);
            part.clear();
        }
    };
    for (char ch : path)
    {
        if (ch == '/' || ch == '\\')
        {
            flush();
        }
        else
        {
            part.push_back(ch);
        }
    }
    flush();
    return key;
}

void SetError(std::string* error, const std::string& message)
{
    if (error != nullptr)
    {
        *error = message;
    }
}

} // namespace

std::shared_ptr<IsoImage> IsoImage::Open(const std::filesystem::path& path, std::string* error)
{
    std::shared_ptr<IsoImage> image(new IsoImage());
    image->path_ = path;
    if (!image->Load(error))
    {
        return nullptr;
    }
    return image;
}

bool IsoImage::Load(std::string* error)
{
    std::error_code ec;
    if (!std::filesystem::is_regular_file(path_, ec))
    {
        SetError(error, "Not a file: " + path_.string());
        return false;
    }
    image_size_ = static_cast<uint64_t>(std::filesystem::file_size(path_, ec));
    if (ec)
    {
        SetError(error, "Cannot read the size of " + path_.string());
        return false;
    }
    file_.open(path_, std::ios::binary);
    if (!file_.is_open())
    {
        SetError(error, "Cannot open " + path_.string());
        return false;
    }

    uint8_t pvd[kDescriptorSize] = {};
    if (ReadAt(kSystemAreaBytes, pvd, sizeof(pvd)) != sizeof(pvd) || pvd[0] != 1u ||
        std::memcmp(pvd + 1, "CD001", 5) != 0)
    {
        SetError(error, "No ISO9660 primary volume descriptor at sector 16");
        return false;
    }

    block_size_ = ReadLe16(pvd + kPvdBlockSizeOffset);
    if (block_size_ < 512u || block_size_ > 2048u || (block_size_ & (block_size_ - 1u)) != 0u)
    {
        SetError(error, "Unsupported logical block size " + std::to_string(block_size_));
        return false;
    }
    sector_count_ = ReadLe32(pvd + kPvdVolumeSpaceOffset);
    volume_id_ = TrimRight(std::string(reinterpret_cast<const char*>(pvd + kPvdVolumeIdOffset), kPvdVolumeIdSize));

    const uint8_t* root = pvd + kPvdRootRecordOffset;
    if (root[0] < kDirRecordMinSize || (root[25] & kDirFlagDirectory) == 0u)
    {
        SetError(error, "Invalid root directory record");
        return false;
    }
    IsoEntry root_entry;
    root_entry.lba = ReadLe32(root + 2);
    root_entry.size = ReadLe32(root + 10);
    root_entry.is_dir = true;
    entries_[""] = root_entry;
    return ReadDirectory(root_entry, "", 0, error);
}

bool IsoImage::ReadDirectory(const IsoEntry& dir, const std::string& key, int depth, std::string* error)
{
    if (depth > kMaxDepth)
    {
        SetError(error, "Directory tree too deep at /" + key);
        return false;
    }
    if (dir.size > kMaxDirectoryBytes)
    {
        SetError(error, "Directory extent too large at /" + key);
        return false;
    }
    std::vector<uint8_t> data(static_cast<size_t>(dir.size));
    const uint64_t start = static_cast<uint64_t>(dir.lba) * block_size_;
    if (ReadAt(start, data.data(), data.size()) != data.size())
    {
        SetError(error, "Directory extent outside the image at /" + key);
        return false;
    }

    std::vector<IsoEntry>& children = children_[key];
    size_t pos = 0;
    while (pos < data.size())
    {
        const uint8_t rec_len = data[pos];
        if (rec_len == 0u)
        {
            // Records never cross a logical block; the rest of this block is padding.
            pos = (pos / block_size_ + 1u) * block_size_;
            continue;
        }
        if (rec_len < kDirRecordMinSize || pos + rec_len > data.size())
        {
            SetError(error, "Malformed directory record at /" + key);
            return false;
        }
        const uint8_t* rec = data.data() + pos;
        pos += rec_len;

        const uint8_t name_len = rec[32];
        if (33u + name_len > rec_len)
        {
            SetError(error, "Malformed directory record name at /" + key);
            return false;
        }
        if (name_len == 1u && (rec[33] == 0u || rec[33] == 1u))
        {
            continue; // self and parent
        }
        const uint8_t flags = rec[25];
        if ((flags & kDirFlagMultiExtent) != 0u || rec[26] != 0u)
        {
            SetError(error, "Multi-extent or interleaved files are not supported (/" + key + ")");
            return false;
        }

        std::string name(reinterpret_cast<const char*>(rec + 33), name_len);
        const size_t semicolon = name.find(';');
        if (semicolon != std::string::npos)
        {
            name.erase(semicolon);
        }
        if (!name.empty() && name.back() == '.')
        {
            name.pop_back();
        }
        if (name.empty() || name.find('/') != std::string::npos || name.find('\\') != std::string::npos)
        {
            continue;
        }

        IsoEntry entry;
        entry.name = name;
        entry.lba = ReadLe32(rec + 2);
        entry.size = ReadLe32(rec + 10);
        entry.is_dir = (flags & kDirFlagDirectory) != 0u;

        const std::string child_key = key.empty() ? ToUpperAscii(name) : key + "/" + ToUpperAscii(name);
        if (entries_.count(child_key) != 0u)
        {
            continue;
        }
        if (++entry_count_ > kMaxEntries)
        {
            SetError(error, "Too many directory entries");
            return false;
        }
        entries_[child_key] = entry;
        children.push_back(entry);
        if (entry.is_dir && !ReadDirectory(entry, child_key, depth + 1, error))
        {
            return false;
        }
    }
    return true;
}

size_t IsoImage::ReadAt(uint64_t offset, void* dst, size_t size) const
{
    if (offset >= image_size_ || size == 0u)
    {
        return 0;
    }
    const uint64_t available = image_size_ - offset;
    const size_t want = static_cast<size_t>(std::min<uint64_t>(size, available));
    std::lock_guard<std::mutex> lock(mutex_);
    file_.clear();
    file_.seekg(static_cast<std::streamoff>(offset), std::ios::beg);
    if (!file_)
    {
        return 0;
    }
    file_.read(static_cast<char*>(dst), static_cast<std::streamsize>(want));
    return static_cast<size_t>(file_.gcount());
}

std::optional<IsoEntry> IsoImage::Find(const std::string& path) const
{
    auto it = entries_.find(NormalizeKey(path));
    if (it == entries_.end())
    {
        return std::nullopt;
    }
    return it->second;
}

std::vector<IsoEntry> IsoImage::List(const std::string& dir_path) const
{
    auto it = children_.find(NormalizeKey(dir_path));
    if (it == children_.end())
    {
        return {};
    }
    return it->second;
}

size_t IsoImage::ReadFile(const IsoEntry& entry, uint64_t offset, void* dst, size_t size) const
{
    if (entry.is_dir || offset >= entry.size)
    {
        return 0;
    }
    const size_t want = static_cast<size_t>(std::min<uint64_t>(size, entry.size - offset));
    return ReadSectors(entry.lba, offset, dst, want);
}

size_t IsoImage::ReadSectors(uint32_t lba, uint64_t offset, void* dst, size_t size) const
{
    return ReadAt(static_cast<uint64_t>(lba) * block_size_ + offset, dst, size);
}

bool IsoImage::ReadWholeFile(const std::string& path, std::vector<uint8_t>* out) const
{
    const auto entry = Find(path);
    if (!entry || entry->is_dir || out == nullptr)
    {
        return false;
    }
    out->assign(static_cast<size_t>(entry->size), 0u);
    return ReadFile(*entry, 0, out->data(), out->size()) == out->size();
}

} // namespace repsp::module
