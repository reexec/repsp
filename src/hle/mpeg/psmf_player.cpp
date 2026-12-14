// scePsmfPlayer HLE: plays the video stream of a PSMF file on top of the sceMpeg pieces
// (PSMF header parser, AvcDecoder contract).
//
// No public header documents this library. Function names are SHA-1-confirmed; argument
// layouts, the status values and the "no frame yet" return code come from a title's call
// sites (see docs/kb/psmf-player.md) and are inferred. Values no caller has been seen to use
// are not invented: unknown handles and failed opens return the generic
// SCE_KERNEL_ERROR_ERROR, and the status after a non-looping stream ends is left "playing".

#include "mpeg_internal.h"

#include "repsp/hle/kernel_errors.h"
#include "repsp/hle/mpeg.h"
#include "repsp/module/iso9660.h"
#include "repsp/recomp/recomp_helpers.h"
#include "repsp/runtime/clock.h"
#include "repsp/runtime/guest_memory.h"
#include "repsp/runtime/log.h"
#include "repsp/runtime/nid_registry.h"
#include "repsp/runtime/vfs.h"

#include <algorithm>
#include <array>
#include <cstring>
#include <deque>
#include <fstream>
#include <map>
#include <memory>
#include <string>
#include <vector>

namespace repsp::hle::mpeg::detail
{

namespace
{

// Statuses compared by the first consumer: 4 while playing, 2 once stopped (inferred).
// Before Start the player is "not playing" and reports 2 as well.
constexpr int32_t kStatusStopped = 2;
constexpr int32_t kStatusPlaying = 4;

// Returned by GetVideoData before the first frame is decoded; the first consumer calls
// Update/GetVideoData again on this value (inferred).
constexpr int32_t kErrorNoVideoFrameYet = static_cast<int32_t>(0x8061600Cu);

// ConfigPlayer keys and values used by the first consumer (inferred).
constexpr int32_t kConfigKeyLoop = 0;        // value 0 = loop, 1 = play once
constexpr int32_t kConfigKeyPixelFormat = 1; // value = repsp::codec::kAvcPixelFormat*

// ChangePlayMode modes used by the first consumer (inferred): 0 = normal, 3 = pause.
constexpr int32_t kPlayModeNormal = 0;
constexpr int32_t kPlayModePause = 3;

// Frame spacing when a PES carries no PTS: 3003 ticks at 90 kHz (29.97 fps). On the first
// consumer's streams (last_pts - first_pts) is an exact multiple of 3003.
constexpr uint64_t kDefaultFrameTicks = 3003;
constexpr uint64_t kMaxDecodesPerUpdate = 4;
constexpr uint32_t kPackSize = static_cast<uint32_t>(kMpegPacketSize);
constexpr uint8_t kVideoStreamIdBase = 0xE0;

uint32_t BytesPerPixel(uint32_t pixel_format)
{
    return pixel_format == repsp::codec::kAvcPixelFormat8888 ? 4u : 2u;
}

// Random access to a file on a folder or image mount.
class PsmfSource
{
public:
    bool Open(const std::string& guest_path)
    {
        runtime::VfsNode node;
        std::string normalized;
        if (runtime::GetVfs().ResolveNode(guest_path, false, &node, &normalized) != runtime::VfsResolveStatus::kOk)
        {
            return false;
        }
        if (node.IsImage())
        {
            if (node.entry.is_dir)
            {
                return false;
            }
            image_ = node.image;
            entry_ = node.entry;
            size_ = entry_.size;
            return true;
        }
        file_.open(node.host_path, std::ios::binary);
        if (!file_)
        {
            return false;
        }
        file_.seekg(0, std::ios::end);
        size_ = static_cast<uint64_t>(file_.tellg());
        return true;
    }

    size_t Read(uint64_t offset, uint8_t* dst, size_t size)
    {
        if (offset >= size_)
        {
            return 0;
        }
        size = static_cast<size_t>(std::min<uint64_t>(size, size_ - offset));
        if (image_ != nullptr)
        {
            return image_->ReadFile(entry_, offset, dst, size);
        }
        file_.clear();
        file_.seekg(static_cast<std::streamoff>(offset));
        file_.read(reinterpret_cast<char*>(dst), static_cast<std::streamsize>(size));
        return static_cast<size_t>(file_.gcount());
    }

    uint64_t Size() const { return size_; }

private:
    std::shared_ptr<const module::IsoImage> image_;
    module::IsoEntry entry_;
    std::ifstream file_;
    uint64_t size_ = 0;
};

struct VideoAu
{
    std::vector<uint8_t> data;
    uint64_t pts = 0;
};

struct Player
{
    uint32_t buffer_addr = 0;
    uint32_t buffer_size = 0;
    int32_t thread_priority = 0;
    bool loop = true;
    uint32_t pixel_format = repsp::codec::kAvcPixelFormat8888;
    int32_t status = kStatusStopped;

    std::string path;
    std::unique_ptr<PsmfSource> source;
    PsmfHeaderInfo header{};
    uint8_t video_stream_id = kVideoStreamIdBase;

    // Demux state.
    uint64_t read_pos = 0;
    bool eof = false;
    std::vector<uint8_t> es;                // video elementary stream not yet cut into AUs
    std::vector<uint64_t> es_anchor_offset; // es offsets where a PES with a PTS began
    std::vector<uint64_t> es_anchor_pts;
    uint64_t es_base = 0;                   // stream offset of es[0]
    int64_t au_start = -1;                  // es offset of the current AU's delimiter
    uint64_t next_pts = 0;
    std::deque<VideoAu> aus;

    // Playback clock (90 kHz).
    uint64_t start_time_us = 0;
    uint64_t start_pts = 0;
    bool paused = false;
    uint64_t paused_clock = 0;
    bool ended = false;
    bool end_logged = false;

    // Decoded frame (host copy; stride = frame_stride pixels).
    repsp::codec::AvcDecoder* decoder = nullptr;
    void* decoder_ctx = nullptr;
    std::vector<uint8_t> frame;
    uint32_t frame_stride = kMpegDefaultFrameWidth;
    bool frame_ready = false;
    uint64_t frame_pts = 0;
    uint64_t frames_decoded = 0;
};

std::mutex g_player_mutex;
std::map<uint32_t, std::unique_ptr<Player>> g_players;
uint32_t g_next_handle = 1;

void ReleaseDecoder(Player& p)
{
    if (p.decoder != nullptr && p.decoder_ctx != nullptr)
    {
        p.decoder->DestroyStreamContext(p.decoder_ctx);
    }
    p.decoder = nullptr;
    p.decoder_ctx = nullptr;
}

Player* FindPlayerLocked(uint32_t slot_addr)
{
    if (slot_addr == 0 || !runtime::GetGuestMemory().IsValidAddress(slot_addr, 4u))
    {
        return nullptr;
    }
    const uint32_t handle = runtime::GetGuestMemory().ReadU32(slot_addr);
    auto it = g_players.find(handle);
    return it == g_players.end() ? nullptr : it->second.get();
}

uint64_t PlaybackClock(const Player& p)
{
    if (p.paused)
    {
        return p.paused_clock;
    }
    const uint64_t elapsed_us = runtime::GetSystemTimeWide() - p.start_time_us;
    return p.start_pts + elapsed_us * 9u / 100u;
}

void RewindLocked(Player& p)
{
    p.read_pos = p.header.stream_offset;
    p.eof = false;
    p.es.clear();
    p.es_anchor_offset.clear();
    p.es_anchor_pts.clear();
    p.es_base = 0;
    p.au_start = -1;
    p.next_pts = p.header.first_pts;
    p.aus.clear();
    p.ended = false;
    p.end_logged = false;
    if (p.decoder != nullptr)
    {
        p.decoder->Flush(p.decoder_ctx);
    }
}

// Finds the next H.264 access unit delimiter (00 00 01 09) at or after `from` in p.es.
int64_t FindAud(const Player& p, size_t from)
{
    const auto& es = p.es;
    for (size_t i = from; i + 3 < es.size(); ++i)
    {
        if (es[i] == 0 && es[i + 1] == 0 && es[i + 2] == 1 && (es[i + 3] & 0x1F) == 9)
        {
            // Include a leading zero of a 4-byte start code.
            return (i > 0 && es[i - 1] == 0) ? static_cast<int64_t>(i - 1) : static_cast<int64_t>(i);
        }
    }
    return -1;
}

uint64_t TakePtsFor(Player& p, uint64_t au_stream_offset)
{
    // The PTS of a PES applies to the first AU that starts in it; later AUs follow at
    // kDefaultFrameTicks intervals until the next PTS.
    while (!p.es_anchor_offset.empty() && p.es_anchor_offset.front() <= au_stream_offset)
    {
        p.next_pts = p.es_anchor_pts.front();
        p.es_anchor_offset.erase(p.es_anchor_offset.begin());
        p.es_anchor_pts.erase(p.es_anchor_pts.begin());
    }
    const uint64_t pts = p.next_pts;
    p.next_pts = pts + kDefaultFrameTicks;
    return pts;
}

// Cuts complete AUs out of p.es (all remaining bytes when at end of stream).
void CutAusLocked(Player& p)
{
    if (p.au_start < 0)
    {
        p.au_start = FindAud(p, 0);
        if (p.au_start < 0)
        {
            return;
        }
    }
    for (;;)
    {
        int64_t next = FindAud(p, static_cast<size_t>(p.au_start) + 4u);
        if (next < 0)
        {
            if (!p.eof || static_cast<size_t>(p.au_start) >= p.es.size())
            {
                break;
            }
            next = static_cast<int64_t>(p.es.size());
        }
        VideoAu au;
        au.data.assign(p.es.begin() + p.au_start, p.es.begin() + next);
        au.pts = TakePtsFor(p, p.es_base + static_cast<uint64_t>(p.au_start));
        p.aus.push_back(std::move(au));
        p.au_start = next;
        if (static_cast<size_t>(next) >= p.es.size())
        {
            break;
        }
    }
    // Drop consumed bytes.
    if (p.au_start > 0)
    {
        p.es.erase(p.es.begin(), p.es.begin() + p.au_start);
        p.es_base += static_cast<uint64_t>(p.au_start);
        p.au_start = 0;
    }
}

uint64_t ParsePesPts(const uint8_t* b)
{
    return (static_cast<uint64_t>((b[0] >> 1) & 0x07u) << 30) | (static_cast<uint64_t>(b[1]) << 22) |
           (static_cast<uint64_t>(b[2] >> 1) << 15) | (static_cast<uint64_t>(b[3]) << 7) |
           static_cast<uint64_t>(b[4] >> 1);
}

// Reads one 2048-byte pack and appends its video PES payloads to p.es.
void DemuxPackLocked(Player& p)
{
    const uint64_t stream_end = static_cast<uint64_t>(p.header.stream_offset) + p.header.stream_size;
    if (p.read_pos >= stream_end || p.read_pos >= p.source->Size())
    {
        p.eof = true;
        return;
    }
    std::array<uint8_t, kPackSize> pack{};
    const size_t got = p.source->Read(p.read_pos, pack.data(), pack.size());
    p.read_pos += kPackSize;
    if (got < 6)
    {
        p.eof = true;
        return;
    }

    size_t i = 0;
    while (i + 6 <= got)
    {
        if (pack[i] != 0 || pack[i + 1] != 0 || pack[i + 2] != 1)
        {
            ++i;
            continue;
        }
        const uint8_t sid = pack[i + 3];
        if (sid == 0xBA)
        {
            // MPEG-2 pack header: 14 bytes plus stuffing.
            if (i + 14 > got)
            {
                break;
            }
            i += 14u + (pack[i + 13] & 0x07u);
            continue;
        }
        if (sid == 0xB9)
        {
            p.eof = true;
            break;
        }
        const size_t len = (static_cast<size_t>(pack[i + 4]) << 8) | pack[i + 5];
        const size_t end = std::min(got, i + 6u + len);
        if (sid == p.video_stream_id && i + 9 <= end)
        {
            const uint8_t flags = pack[i + 7];
            const size_t header_len = pack[i + 8];
            const size_t payload = i + 9u + header_len;
            if ((flags & 0x80u) != 0 && i + 14 <= end)
            {
                p.es_anchor_offset.push_back(p.es_base + p.es.size());
                p.es_anchor_pts.push_back(ParsePesPts(&pack[i + 9]));
            }
            if (payload < end)
            {
                p.es.insert(p.es.end(), pack.begin() + static_cast<std::ptrdiff_t>(payload),
                            pack.begin() + static_cast<std::ptrdiff_t>(end));
            }
        }
        i = end;
    }
}

bool EnsureAuLocked(Player& p)
{
    while (p.aus.empty() && !(p.eof && p.es.empty()))
    {
        if (p.eof)
        {
            CutAusLocked(p);
            if (p.aus.empty())
            {
                p.es.clear();
            }
            break;
        }
        DemuxPackLocked(p);
        CutAusLocked(p);
    }
    return !p.aus.empty();
}

void DecodeAuLocked(Player& p, const VideoAu& au)
{
    repsp::codec::AvcDecoder* dec = CurrentAvcDecoder();
    if (p.decoder != dec)
    {
        ReleaseDecoder(p);
        p.decoder = dec;
        p.decoder_ctx = dec->CreateStreamContext();
    }
    const uint32_t height = p.header.height;
    p.frame.resize(static_cast<size_t>(p.frame_stride) * height * BytesPerPixel(p.pixel_format));
    if (dec->DecodeAu(p.decoder_ctx, au.data, p.frame_stride, height, p.pixel_format, p.frame))
    {
        p.frame_ready = true;
        p.frame_pts = au.pts;
        p.frames_decoded += 1;
    }
}

void UpdateLocked(Player& p)
{
    if (p.status != kStatusPlaying || p.source == nullptr)
    {
        return;
    }
    const uint64_t clock = PlaybackClock(p);
    uint64_t decoded = 0;
    while (decoded < kMaxDecodesPerUpdate)
    {
        if (!EnsureAuLocked(p))
        {
            if (p.loop)
            {
                RewindLocked(p);
                p.start_time_us = runtime::GetSystemTimeWide();
                p.start_pts = p.header.first_pts;
                p.paused_clock = p.start_pts;
                return;
            }
            p.ended = true;
            if (!p.end_logged)
            {
                p.end_logged = true;
                runtime::Log(runtime::LogLevel::kInfo,
                             "[PsmfPlayer] %s ended (no loop); holding the last frame, status left playing",
                             p.path.c_str());
            }
            return;
        }
        if (p.aus.front().pts > clock && p.frame_ready)
        {
            return;
        }
        DecodeAuLocked(p, p.aus.front());
        p.aus.pop_front();
        ++decoded;
    }
    // Still behind after the per-call budget: slow the clock rather than skip reference frames.
    if (!p.aus.empty() && p.aus.front().pts < clock && !p.paused)
    {
        p.start_time_us += (clock - p.aus.front().pts) * 100u / 9u;
    }
}

int32_t ReturnBadPlayer(const char* fn, uint32_t slot_addr)
{
    runtime::Log(runtime::LogLevel::kWarn, "[PsmfPlayer] %s: unknown player 0x%08X", fn, slot_addr);
    return kSceKernelErrorError;
}

// scePsmfPlayerCreate(player, data): data = { buffer, buffer size, thread priority } (inferred).
void HleCreate()
{
    const uint32_t slot_addr = recomp::Arg<uint32_t>(0);
    const uint32_t data_addr = recomp::Arg<uint32_t>(1);
    auto& mem = runtime::GetGuestMemory();
    if (slot_addr == 0 || data_addr == 0 || !mem.IsValidAddress(slot_addr, 4u) || !mem.IsValidAddress(data_addr, 12u))
    {
        recomp::Return(kSceKernelErrorInvalidPointer);
        return;
    }
    auto p = std::make_unique<Player>();
    p->buffer_addr = mem.ReadU32(data_addr + 0u);
    p->buffer_size = mem.ReadU32(data_addr + 4u);
    p->thread_priority = static_cast<int32_t>(mem.ReadU32(data_addr + 8u));

    std::lock_guard<std::mutex> lock(g_player_mutex);
    const uint32_t handle = g_next_handle++;
    mem.WriteU32(slot_addr, handle);
    runtime::Log(runtime::LogLevel::kDebug, "[PsmfPlayer] Create(buffer=0x%08X, size=0x%X, prio=%d) -> %u",
                 p->buffer_addr, p->buffer_size, p->thread_priority, handle);
    g_players[handle] = std::move(p);
    recomp::Return(kSceKernelErrorOk);
}

void HleDelete()
{
    const uint32_t slot_addr = recomp::Arg<uint32_t>(0);
    std::lock_guard<std::mutex> lock(g_player_mutex);
    Player* p = FindPlayerLocked(slot_addr);
    if (p == nullptr)
    {
        recomp::Return(ReturnBadPlayer("Delete", slot_addr));
        return;
    }
    ReleaseDecoder(*p);
    g_players.erase(runtime::GetGuestMemory().ReadU32(slot_addr));
    recomp::Return(kSceKernelErrorOk);
}

void HleConfigPlayer()
{
    const uint32_t slot_addr = recomp::Arg<uint32_t>(0);
    const int32_t key = recomp::Arg<int32_t>(1);
    const int32_t value = recomp::Arg<int32_t>(2);
    std::lock_guard<std::mutex> lock(g_player_mutex);
    Player* p = FindPlayerLocked(slot_addr);
    if (p == nullptr)
    {
        recomp::Return(ReturnBadPlayer("ConfigPlayer", slot_addr));
        return;
    }
    if (key == kConfigKeyLoop)
    {
        p->loop = (value == 0);
    }
    else if (key == kConfigKeyPixelFormat && value >= 0 && value <= 3)
    {
        p->pixel_format = static_cast<uint32_t>(value);
    }
    else
    {
        runtime::Log(runtime::LogLevel::kWarn, "[PsmfPlayer] ConfigPlayer: unhandled key %d value %d", key, value);
    }
    runtime::Log(runtime::LogLevel::kDebug, "[PsmfPlayer] ConfigPlayer(key=%d, value=%d)", key, value);
    recomp::Return(kSceKernelErrorOk);
}

std::string ReadGuestPath(uint32_t addr)
{
    std::string out;
    auto& mem = runtime::GetGuestMemory();
    for (uint32_t i = 0; i < 256 && mem.IsValidAddress(addr + i, 1u); ++i)
    {
        const char c = static_cast<char>(mem.ReadU8(addr + i));
        if (c == '\0')
        {
            break;
        }
        out.push_back(c);
    }
    return out;
}

void HleSetPsmf()
{
    const uint32_t slot_addr = recomp::Arg<uint32_t>(0);
    const uint32_t path_addr = recomp::Arg<uint32_t>(1);
    const std::string path = ReadGuestPath(path_addr);

    std::lock_guard<std::mutex> lock(g_player_mutex);
    Player* p = FindPlayerLocked(slot_addr);
    if (p == nullptr)
    {
        recomp::Return(ReturnBadPlayer("SetPsmf", slot_addr));
        return;
    }
    auto source = std::make_unique<PsmfSource>();
    std::array<uint8_t, kPackSize> head{};
    PsmfHeaderInfo info{};
    if (!source->Open(path) || source->Read(0, head.data(), head.size()) < 0x92u ||
        !ParsePsmfHeader(std::span<const uint8_t>(head.data(), head.size()), info))
    {
        runtime::Log(runtime::LogLevel::kWarn, "[PsmfPlayer] SetPsmf: cannot open PSMF %s", path.c_str());
        recomp::Return(kSceKernelErrorError);
        return;
    }
    p->path = path;
    p->source = std::move(source);
    p->header = info;
    p->status = kStatusStopped;
    p->frame_ready = false;
    RewindLocked(*p);
    runtime::Log(runtime::LogLevel::kInfo, "[PsmfPlayer] SetPsmf %s (%ux%u, stream 0x%X+0x%X, pts %llu..%llu)",
                 path.c_str(), info.width, info.height, info.stream_offset, info.stream_size,
                 static_cast<unsigned long long>(info.first_pts), static_cast<unsigned long long>(info.last_pts));
    recomp::Return(kSceKernelErrorOk);
}

void HleReleasePsmf()
{
    const uint32_t slot_addr = recomp::Arg<uint32_t>(0);
    std::lock_guard<std::mutex> lock(g_player_mutex);
    Player* p = FindPlayerLocked(slot_addr);
    if (p == nullptr)
    {
        recomp::Return(ReturnBadPlayer("ReleasePsmf", slot_addr));
        return;
    }
    p->source.reset();
    p->status = kStatusStopped;
    p->aus.clear();
    p->es.clear();
    p->frame_ready = false;
    recomp::Return(kSceKernelErrorOk);
}

// GetPsmfInfo(player, info): the consumer reads info+0 as a length in 90 kHz ticks; it is
// written as last_pts - first_pts. Other fields are not written (inferred layout unknown).
void HleGetPsmfInfo()
{
    const uint32_t slot_addr = recomp::Arg<uint32_t>(0);
    const uint32_t info_addr = recomp::Arg<uint32_t>(1);
    std::lock_guard<std::mutex> lock(g_player_mutex);
    Player* p = FindPlayerLocked(slot_addr);
    if (p == nullptr || p->source == nullptr)
    {
        recomp::Return(ReturnBadPlayer("GetPsmfInfo", slot_addr));
        return;
    }
    auto& mem = runtime::GetGuestMemory();
    if (info_addr == 0 || !mem.IsValidAddress(info_addr, 4u))
    {
        recomp::Return(kSceKernelErrorInvalidPointer);
        return;
    }
    const uint64_t length = p->header.last_pts > p->header.first_pts ? p->header.last_pts - p->header.first_pts : 0;
    mem.WriteU32(info_addr, static_cast<uint32_t>(length));
    recomp::Return(kSceKernelErrorOk);
}

// Start(player, params, init_pts): params+4 is read as the video stream number (inferred).
void HleStart()
{
    const uint32_t slot_addr = recomp::Arg<uint32_t>(0);
    const uint32_t params_addr = recomp::Arg<uint32_t>(1);
    const uint32_t init_pts = recomp::Arg<uint32_t>(2);
    std::lock_guard<std::mutex> lock(g_player_mutex);
    Player* p = FindPlayerLocked(slot_addr);
    if (p == nullptr || p->source == nullptr)
    {
        recomp::Return(ReturnBadPlayer("Start", slot_addr));
        return;
    }
    auto& mem = runtime::GetGuestMemory();
    if (params_addr != 0 && mem.IsValidAddress(params_addr, 8u))
    {
        p->video_stream_id = static_cast<uint8_t>(kVideoStreamIdBase + (mem.ReadU32(params_addr + 4u) & 0x0Fu));
    }
    RewindLocked(*p);
    p->start_time_us = runtime::GetSystemTimeWide();
    p->start_pts = p->header.first_pts + init_pts;
    p->paused = false;
    p->status = kStatusPlaying;
    runtime::Log(runtime::LogLevel::kDebug, "[PsmfPlayer] Start(%s, stream 0x%02X, init_pts=%u)",
                 p->path.c_str(), p->video_stream_id, init_pts);
    recomp::Return(kSceKernelErrorOk);
}

void HleStop()
{
    const uint32_t slot_addr = recomp::Arg<uint32_t>(0);
    std::lock_guard<std::mutex> lock(g_player_mutex);
    Player* p = FindPlayerLocked(slot_addr);
    if (p == nullptr)
    {
        recomp::Return(ReturnBadPlayer("Stop", slot_addr));
        return;
    }
    p->status = kStatusStopped;
    recomp::Return(kSceKernelErrorOk);
}

void HleUpdate()
{
    const uint32_t slot_addr = recomp::Arg<uint32_t>(0);
    std::lock_guard<std::mutex> lock(g_player_mutex);
    Player* p = FindPlayerLocked(slot_addr);
    if (p == nullptr)
    {
        recomp::Return(ReturnBadPlayer("Update", slot_addr));
        return;
    }
    UpdateLocked(*p);
    recomp::Return(kSceKernelErrorOk);
}

// GetVideoData(player, video): video = { frame width (stride), display buffer, ... } (inferred).
void HleGetVideoData()
{
    const uint32_t slot_addr = recomp::Arg<uint32_t>(0);
    const uint32_t video_addr = recomp::Arg<uint32_t>(1);
    std::lock_guard<std::mutex> lock(g_player_mutex);
    Player* p = FindPlayerLocked(slot_addr);
    if (p == nullptr)
    {
        recomp::Return(ReturnBadPlayer("GetVideoData", slot_addr));
        return;
    }
    auto& mem = runtime::GetGuestMemory();
    if (video_addr == 0 || !mem.IsValidAddress(video_addr, 8u))
    {
        recomp::Return(kSceKernelErrorInvalidPointer);
        return;
    }
    if (!p->frame_ready)
    {
        recomp::Return(kErrorNoVideoFrameYet);
        return;
    }
    const uint32_t frame_width = mem.ReadU32(video_addr + 0u);
    const uint32_t dst_addr = mem.ReadU32(video_addr + 4u);
    const uint32_t bpp = BytesPerPixel(p->pixel_format);
    const uint32_t height = p->header.height;
    if (frame_width == 0 || !mem.IsValidAddress(dst_addr, static_cast<size_t>(frame_width) * height * bpp))
    {
        recomp::Return(kSceKernelErrorInvalidPointer);
        return;
    }
    const size_t row_bytes = static_cast<size_t>(std::min(frame_width, p->frame_stride)) * bpp;
    for (uint32_t y = 0; y < height; ++y)
    {
        const uint8_t* src = p->frame.data() + static_cast<size_t>(y) * p->frame_stride * bpp;
        mem.WriteBlock(dst_addr + y * frame_width * bpp, src, row_bytes);
    }
    recomp::Return(kSceKernelErrorOk);
}

void HleGetCurrentStatus()
{
    const uint32_t slot_addr = recomp::Arg<uint32_t>(0);
    std::lock_guard<std::mutex> lock(g_player_mutex);
    Player* p = FindPlayerLocked(slot_addr);
    if (p == nullptr)
    {
        recomp::Return(ReturnBadPlayer("GetCurrentStatus", slot_addr));
        return;
    }
    recomp::Return(p->status);
}

void HleChangePlayMode()
{
    const uint32_t slot_addr = recomp::Arg<uint32_t>(0);
    const int32_t mode = recomp::Arg<int32_t>(1);
    const int32_t speed = recomp::Arg<int32_t>(2);
    std::lock_guard<std::mutex> lock(g_player_mutex);
    Player* p = FindPlayerLocked(slot_addr);
    if (p == nullptr)
    {
        recomp::Return(ReturnBadPlayer("ChangePlayMode", slot_addr));
        return;
    }
    if (mode == kPlayModePause && !p->paused)
    {
        p->paused_clock = PlaybackClock(*p);
        p->paused = true;
    }
    else if (mode == kPlayModeNormal && p->paused)
    {
        p->start_time_us = runtime::GetSystemTimeWide();
        p->start_pts = p->paused_clock;
        p->paused = false;
    }
    else if (mode != kPlayModeNormal && mode != kPlayModePause)
    {
        runtime::Log(runtime::LogLevel::kWarn, "[PsmfPlayer] ChangePlayMode: unhandled mode %d speed %d", mode, speed);
    }
    recomp::Return(kSceKernelErrorOk);
}

} // namespace

std::mutex& PsmfPlayerMutex()
{
    return g_player_mutex;
}

void ReleasePsmfPlayerDecoderContextsLocked()
{
    for (auto& [handle, p] : g_players)
    {
        (void)handle;
        ReleaseDecoder(*p);
    }
}

void RegisterPsmfPlayer()
{
    {
        std::lock_guard<std::mutex> lock(g_player_mutex);
        ReleasePsmfPlayerDecoderContextsLocked();
        g_players.clear();
        g_next_handle = 1;
    }
    auto& reg = runtime::GetNidRegistry();
    reg.RegisterByName("scePsmfPlayer", "scePsmfPlayerCreate", HleCreate);
    reg.RegisterByName("scePsmfPlayer", "scePsmfPlayerDelete", HleDelete);
    reg.RegisterByName("scePsmfPlayer", "scePsmfPlayerConfigPlayer", HleConfigPlayer);
    reg.RegisterByName("scePsmfPlayer", "scePsmfPlayerSetPsmf", HleSetPsmf);
    reg.RegisterByName("scePsmfPlayer", "scePsmfPlayerReleasePsmf", HleReleasePsmf);
    reg.RegisterByName("scePsmfPlayer", "scePsmfPlayerGetPsmfInfo", HleGetPsmfInfo);
    reg.RegisterByName("scePsmfPlayer", "scePsmfPlayerStart", HleStart);
    reg.RegisterByName("scePsmfPlayer", "scePsmfPlayerStop", HleStop);
    reg.RegisterByName("scePsmfPlayer", "scePsmfPlayerUpdate", HleUpdate);
    reg.RegisterByName("scePsmfPlayer", "scePsmfPlayerGetVideoData", HleGetVideoData);
    reg.RegisterByName("scePsmfPlayer", "scePsmfPlayerGetCurrentStatus", HleGetCurrentStatus);
    reg.RegisterByName("scePsmfPlayer", "scePsmfPlayerChangePlayMode", HleChangePlayMode);
}

void ShutdownPsmfPlayer()
{
    std::lock_guard<std::mutex> lock(g_player_mutex);
    ReleasePsmfPlayerDecoderContextsLocked();
    g_players.clear();
}

} // namespace repsp::hle::mpeg::detail
