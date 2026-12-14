// Adapted from sp00nznet/psprecomp (MIT License, commit 5ca18fa, include/psprecomp/render.h).
// Reshaped to repsp types and namespace with no dependency on psprecomp headers.

#ifndef REPSP_GPU_RENDER_BACKEND_H
#define REPSP_GPU_RENDER_BACKEND_H

#include <cstdint>
#include <vector>

namespace repsp::gpu
{

// A vertex after format decoding: screen space, colour resolved, texture
// coordinates in texels (through mode addresses texels directly). Colours
// here and below are 0xAABBGGRR, the GE's own byte order.
struct Vertex
{
    int x = 0;
    int y = 0;
    float z = 0.0f;       // depth, 0..65535
    uint32_t rgba = 0;
    float u = 0.0f;
    float v = 0.0f;
    int behind = 0;       // behind the eye: triangles using it are dropped
};

// GE primitive types, from the PRIM argument's type field.
enum PrimitiveType
{
    kPrimPoints = 0,
    kPrimLines,
    kPrimLineStrip,
    kPrimTriangles,
    kPrimTriangleStrip,
    kPrimTriangleFan,
    kPrimSprites
};

// GE texture / CLUT formats (TPSM, CMODE). 0-3 are also the framebuffer and
// display formats.
enum TextureFormat
{
    kTpsm565 = 0,
    kTpsm5551,
    kTpsm4444,
    kTpsm8888,
    kTpsmT4,
    kTpsmT8,
    kTpsmT16,
    kTpsmT32,
    kTpsmDxt1,
    kTpsmDxt3,
    kTpsmDxt5
};

// Everything about the GE's state that changes what a primitive's pixels
// become. Filled by the interpreter from the state commands; read by the
// backend.
struct DrawState
{
    int clear = 0;          // CLEAR bit 0: write vertex colour, nothing else
    int clear_color = 0;    // CLEAR bit 8: ...to RGB
    int clear_alpha = 0;    // CLEAR bit 9: ...to alpha (stencil)
    int clear_depth = 0;    // CLEAR bit 10: ...to depth
    int gouraud = 0;        // SHADE

    static constexpr int kMaxTexLevels = 8;

    int tex_enable = 0;     // TME
    uint32_t tex_addr = 0;  // TBP0 + TBW0 high byte
    int tex_bw = 0;         // TBW0: buffer width, texels
    int tex_w = 1;          // TSIZE0, as sizes not logs
    int tex_h = 1;
    uint32_t tex_level_addr[kMaxTexLevels] = {0}; // TBP0..7 + TBW0..7 high byte
    int tex_level_bw[kMaxTexLevels] = {0};        // TBW0..7: buffer width, texels
    int tex_level_w[kMaxTexLevels] = {1, 1, 1, 1, 1, 1, 1, 1}; // TSIZE0..7
    int tex_level_h[kMaxTexLevels] = {1, 1, 1, 1, 1, 1, 1, 1};
    int tex_fmt = 0;        // TPSM
    int tex_swizzle = 0;    // TMODE bit 0
    int tex_max_level = 0;  // TMODE bits 16-18 (0..7)
    int tex_min_filter = 0; // TFLT bits 0-2
    int tex_mag_filter = 0; // TFLT bits 8-10 (bit 0: 0=nearest, 1=linear)
    int tex_level_mode = 0; // TEXLEVEL bits 0-1 (0=auto, 1=const, 2=slope)
    float tex_lod_bias = 0.0f; // TEXLEVEL bits 16-23 (signed 4.4 fixed-point)
    int tex_clamp_u = 0;    // TWRAP
    int tex_clamp_v = 0;
    int tex_func = 0;       // TFUNC bits 0-2
    int tex_alpha = 1;      // TFUNC bit 8: texture alpha is used
    int tex_double = 0;     // TFUNC bit 16: colour doubling
    uint32_t tex_env = 0;   // TEC, for the blend function

    const uint8_t* clut = nullptr; // bytes captured at the last CLOAD
    int clut_fmt = 0;       // CMODE bits 0-1
    int clut_shift = 0;     // CMODE bits 2-6
    int clut_mask = 0xFF;   // CMODE bits 8-15
    int clut_start = 0;     // CMODE bits 16-20, in units of 16 entries

    int blend = 0;          // ABE
    int blend_src = 0;      // ALPHA
    int blend_dst = 0;
    int blend_op = 0;
    uint32_t blend_sfix = 0; // SFIX
    uint32_t blend_dfix = 0; // DFIX

    int atest = 0;          // ATE
    int atest_func = 1;     // ATST
    int atest_ref = 0;
    int atest_mask = 0xFF;

    int ctest = 0;          // CTE (0x27)
    int ctest_func = 1;     // CTEST (0xD8): 0=never, 1=always, 2=equal, 3=notequal
    uint32_t ctest_ref = 0; // CREF (0xD9): 0x00BBGGRR
    uint32_t ctest_mask = 0xFFFFFFu; // CMSK (0xDA): 0x00BBGGRR

    int sc_x0 = 0;          // SCISSOR1/2, inclusive
    int sc_y0 = 0;
    int sc_x1 = 479;
    int sc_y1 = 271;

    int ztest = 0;          // ZTE
    int zfunc = 0;          // ZTST: 0 never .. 7 greater-or-equal
    int zwrite = 1;         // !ZMSK
    uint32_t zaddr = 0;     // ZBP/ZBW, in VRAM; 16 bits per pixel
    int zbw = 0;            // ZBW: width in pixels
};

struct RenderBackend
{
    const char* name = nullptr;

    int (*init)(int width, int height) = nullptr;
    void (*shutdown)() = nullptr;

    // GE_FBP / GE_FBW / GE_PSM: the framebuffer being drawn into.
    void (*set_target)(uint32_t addr, uint32_t stride, int fmt) = nullptr;

    // One assembled primitive. `count` vertices, already in screen space,
    // drawn with state `st`.
    void (*draw)(int prim, const Vertex* v, int count, const DrawState* st) = nullptr;

    // End of a display list -- a natural point to flush batched work.
    void (*finish)() = nullptr;

    // sceDisplaySetFrameBuf -- show what has accumulated.
    void (*present)() = nullptr;

    // Guest code may have run since the previous draw (the interpreter is
    // (re)entered after the CPU ran, or yielded to another guest thread):
    // anything cached from guest memory must be checked again before reuse.
    void (*guest_memory_may_have_changed)() = nullptr;
};

// Select a backend by name ("software", "opengl", "null"). Returns 0 on success,
// -1 if the name is unknown or unavailable, leaving the current backend in place.
int SelectRenderBackend(const char* name);

// The active backend. Never nullptr -- defaults to software.
const RenderBackend* GetRenderBackend();

extern const RenderBackend kSoftwareBackend;
extern const RenderBackend kOpenGlBackend;
extern const RenderBackend kNullBackend;

void SetInternalScale(int scale);
int GetInternalScale();

enum class TextureFilterMode
{
    kOriginal = 0,
    kLinear = 1,
    kAniso2x = 2,
    kAniso4x = 3,
    kAniso8x = 4,
    kAniso16x = 5,
};

void SetMsaaSamples(int samples);
int GetMsaaSamples();
int GetEffectiveMsaaSamples();
int GetMaxMsaaSamples();

void SetTextureFilterMode(TextureFilterMode mode);
TextureFilterMode GetTextureFilterMode();
float GetMaxAnisotropy();

struct GpuMemoryInfo
{
    bool driver_reported = false;
    uint64_t total_bytes = 0;
    uint64_t available_bytes = 0;
    uint64_t hle_textures_bytes = 0;
    uint64_t hle_targets_bytes = 0;
};

GpuMemoryInfo GetGpuMemoryInfo();

bool HasGlTargetForAddress(uint32_t addr);
bool PresentGlTarget(uint32_t addr);
bool ReadGlTargetRgba8(uint32_t addr, int output_scale, std::vector<uint8_t>& out_rgba, int& out_w, int& out_h);

struct OpenGlStats
{
    uint64_t draw_calls = 0;
    uint64_t fbo_switches = 0;
    uint64_t texture_uploads = 0;
    uint64_t texture_cache_hits = 0;
    uint64_t texture_bytes_hashed = 0;
    uint64_t cpu_write_overlaps = 0;
    uint64_t approximated_blends = 0;
    uint64_t unsupported_ops = 0;
};

OpenGlStats GetOpenGlStats();
void ResetOpenGlStats();

uint64_t GetRenderedPixelCount();
void ResetRenderedPixelCount();
uint64_t GetUnsupportedTexelCount();
uint64_t GetOutOfBoundsVramWriteCount();

// One pixel in format 0-3 (565, 5551, 4444, 8888) as 0xAABBGGRR.
uint32_t ColorExpand(uint32_t px, int fmt);

// The texel at integer coordinates (x, y), wrapped or clamped, as 0xAABBGGRR.
uint32_t TexelFetch(const DrawState& st, int x, int y);

// Test hooks: hold/release the GL backend mutex so probes can deterministically
// verify that guest threads waiting on it yield the guest CPU via ScopedHostWait.
void LockGlMutexForTest();
void UnlockGlMutexForTest();
float GetLastAppliedAnisotropyForTest();
// Test hook: decodes level 0 of st as the GL texture cache does (tex_w * tex_h RGBA8 texels into
// out_rgba8) and returns how many texels fell outside guest memory (decoded as 0).
uint64_t DecodeTextureForTest(const DrawState& st, uint8_t* out_rgba8);

} // namespace repsp::gpu

#endif // REPSP_GPU_RENDER_BACKEND_H
