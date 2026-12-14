#ifndef REPSP_HLE_CTRL_H
#define REPSP_HLE_CTRL_H

#include "repsp/platform/input.h"

#include <cstdint>
#include <functional>
#include <string>

namespace repsp::hle::ctrl
{

constexpr int32_t kPspCtrlModeDigital = 0;
constexpr int32_t kPspCtrlModeAnalog = 1;

struct SceCtrlData
{
    uint32_t time_stamp = 0;
    uint32_t buttons = 0;
    uint8_t lx = 128;
    uint8_t ly = 128;
    uint8_t rsrv[6] = {0, 0, 0, 0, 0, 0};
};
static_assert(sizeof(SceCtrlData) == 16, "SceCtrlData must be 16 bytes");

struct CtrlStats
{
    int32_t sampling_cycle = 0;
    int32_t sampling_mode = kPspCtrlModeDigital;
    uint64_t samples_produced = 0;
    uint64_t samples_read = 0;
};

using InputSourceFn = std::function<platform::ControllerState(uint32_t vcount)>;
using ButtonFilterFn = std::function<uint32_t(uint32_t buttons)>;
using SampleFilterFn = std::function<void(SceCtrlData& sample)>;

// Registers the sceCtrl NIDs and the sceHprm NIDs (no headphone remote: all zero).
void Register();
void Shutdown();

// Override the input source for deterministic testing (pass nullptr to restore platform polling).
void SetInputSource(InputSourceFn fn);

// Optional filter applied to button masks returned by sceCtrlReadBuffer* / sceCtrlPeekBuffer*
// on the calling guest thread (pass nullptr to clear). Input recording logs the pre-filter value.
void SetButtonFilter(ButtonFilterFn fn);

// Optional per-sample filter applied after SetButtonFilter on the calling guest thread
// (pass nullptr to clear). May modify buttons and analog axes (lx/ly). Input recording logs pre-filter values.
void SetSampleFilter(SampleFilterFn fn);

// Record button state changes in --input-script format (<vblank> <button names>).
bool StartInputRecording(const std::string& path);
void StopInputRecording();

CtrlStats GetStats();
std::string FormatStats();

} // namespace repsp::hle::ctrl

#endif // REPSP_HLE_CTRL_H
