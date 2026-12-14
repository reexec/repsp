#ifndef REPSP_MODULE_ISO9660_H
#define REPSP_MODULE_ISO9660_H

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

namespace repsp::module
{

// One file or directory of an ISO9660 image.
struct IsoEntry
{
    std::string name; // as recorded, without the ";1" version suffix
    uint32_t lba = 0;
    uint64_t size = 0;
    bool is_dir = false;
};

// Read-only ISO9660 (ECMA-119) image, as used by UMD dumps. The directory tree
// is read once by Open; reads are serialized internally, so one image can be
// shared by several file handles and threads.
class IsoImage
{
public:
    static std::shared_ptr<IsoImage> Open(const std::filesystem::path& path, std::string* error = nullptr);

    // Case-insensitive lookup of a '/'-separated path relative to the root.
    // The empty path (or "/") is the root directory.
    std::optional<IsoEntry> Find(const std::string& path) const;

    // Children of a directory path (empty for files and unknown paths).
    std::vector<IsoEntry> List(const std::string& dir_path) const;

    // Reads up to `size` bytes at `offset` within the file; returns bytes read.
    size_t ReadFile(const IsoEntry& entry, uint64_t offset, void* dst, size_t size) const;

    // Reads up to `size` bytes starting `offset` bytes after sector `lba`,
    // clamped to the end of the image; returns bytes read.
    size_t ReadSectors(uint32_t lba, uint64_t offset, void* dst, size_t size) const;

    // Reads a whole file by path. Returns false if it is missing or a directory.
    bool ReadWholeFile(const std::string& path, std::vector<uint8_t>* out) const;

    const std::filesystem::path& path() const { return path_; }
    const std::string& volume_id() const { return volume_id_; }
    uint32_t block_size() const { return block_size_; }
    uint32_t sector_count() const { return sector_count_; }
    uint64_t image_size() const { return image_size_; }

private:
    IsoImage() = default;

    bool Load(std::string* error);
    bool ReadDirectory(const IsoEntry& dir, const std::string& key, int depth, std::string* error);
    size_t ReadAt(uint64_t offset, void* dst, size_t size) const;

    std::filesystem::path path_;
    std::string volume_id_;
    uint32_t block_size_ = 2048;
    uint32_t sector_count_ = 0;
    uint64_t image_size_ = 0;
    size_t entry_count_ = 0;

    // Keys are upper-case paths without leading or trailing '/'; "" is the root.
    std::unordered_map<std::string, IsoEntry> entries_;
    std::unordered_map<std::string, std::vector<IsoEntry>> children_;

    mutable std::mutex mutex_;
    mutable std::ifstream file_;
};

} // namespace repsp::module

#endif // REPSP_MODULE_ISO9660_H
