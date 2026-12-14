#ifndef REPSP_RUNTIME_VFS_H
#define REPSP_RUNTIME_VFS_H

#include "repsp/module/iso9660.h"

#include <filesystem>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

namespace repsp::runtime
{

enum class VfsResolveStatus
{
    kOk = 0,
    kInvalidPath,
    kNoSuchDevice,
    kEscapesRoot,
    kReadOnly,
    kNotFound,
    kNotHostPath, // the device is an image mount; use ResolveNode
};

struct VfsMount
{
    std::filesystem::path host_root;
    bool read_only = false;
};

// A resolved path: a host path on a folder mount, or an entry of a disc image.
struct VfsNode
{
    std::filesystem::path host_path;
    std::shared_ptr<const module::IsoImage> image;
    module::IsoEntry entry;

    bool IsImage() const { return image != nullptr; }
};

class Vfs
{
public:
    void Mount(const std::string& device, const std::filesystem::path& host_root, bool read_only);
    // Mounts a disc image; image mounts are always read-only.
    void MountImage(const std::string& device, std::shared_ptr<const module::IsoImage> image);
    void Unmount(const std::string& device);
    void Clear();

    // Resolves to a host path. Returns kNotHostPath on an image mount.
    VfsResolveStatus Resolve(const std::string& guest_path, bool for_write, std::filesystem::path* out_host_path, std::string* out_normalized_guest_path = nullptr) const;

    // Resolves to a host path or an image entry.
    VfsResolveStatus ResolveNode(const std::string& guest_path, bool for_write, VfsNode* out_node, std::string* out_normalized_guest_path = nullptr) const;

    // The image mounted on a device, or null for folder mounts and unknown devices.
    std::shared_ptr<const module::IsoImage> GetImage(const std::string& device) const;

private:
    struct MountEntry
    {
        std::filesystem::path host_root;
        std::shared_ptr<const module::IsoImage> image;
        bool read_only = false;
    };

    VfsResolveStatus Split(const std::string& guest_path, bool for_write, MountEntry* out_mount,
                           std::vector<std::string>* out_parts, std::string* out_normalized_guest_path) const;
    static VfsResolveStatus ResolveHost(const std::filesystem::path& host_root, const std::vector<std::string>& parts,
                                        bool for_write, std::filesystem::path* out_host_path);

    static std::string NormalizeDeviceName(const std::string& device);

    mutable std::mutex mutex_;
    std::unordered_map<std::string, MountEntry> mounts_;
};

Vfs& GetVfs();

} // namespace repsp::runtime

#endif // REPSP_RUNTIME_VFS_H
