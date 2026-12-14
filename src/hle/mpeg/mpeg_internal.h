#ifndef REPSP_HLE_MPEG_INTERNAL_H
#define REPSP_HLE_MPEG_INTERNAL_H

#include "repsp/codec/avc_decoder.h"

#include <mutex>

// Shared between the sceMpeg and scePsmfPlayer HLE sources of repsp_hle_mpeg.
// Lock order: PsmfPlayerMutex() before the sceMpeg module mutex.
namespace repsp::hle::mpeg::detail
{

// The AVC decoder currently installed with SetAvcDecoder (or the blank default).
repsp::codec::AvcDecoder* CurrentAvcDecoder();

std::mutex& PsmfPlayerMutex();
// Destroys every player's decoder stream context. Caller holds PsmfPlayerMutex().
void ReleasePsmfPlayerDecoderContextsLocked();

void RegisterPsmfPlayer();
void ShutdownPsmfPlayer();

} // namespace repsp::hle::mpeg::detail

#endif // REPSP_HLE_MPEG_INTERNAL_H
