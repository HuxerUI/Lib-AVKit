#pragma once

/// @file
/// @brief Portable bgfx compositor, preview textures, and video frame interchange.

#include "render/backend.h"
#include <huxerui/external_texture.h>
#include <huxerui/media_codec.h>

#include <cstddef>

namespace huxerui::avkit::render {

namespace detail {
void ReserveBgfxOutputSlots(RenderBackend& backend, PixelSize size, std::size_t count);

/// @brief Result of a small image transfer observed on the renderer's owning sequence.
/// The client can release its handle at any time to discard the result.
struct PendingAnalysisImage {
  bool finished{};
  std::optional<ImagePixels> pixels;
};

/// @brief Schedules a downsample in the next composite submission and returns immediately.
/// @param backend Device that owns the source texture and the next composite.
/// @param texture Source lease retained through the downsample pass.
/// @param sampling Maps analysis coordinates to logical texture UVs.
/// @param size Physical extent of the analysis image in pixels.
/// @return Pending result, or empty when a transfer is already in flight or unavailable.
std::shared_ptr<PendingAnalysisImage> QueueBgfxAnalysis(RenderBackend& backend, const Texture& texture,
                                                       SourceSampling sampling, PixelSize size);

/// @brief Checks completion and collects a ready analysis transfer without waiting for GPU progress.
void PollBgfxAnalysis(RenderBackend& backend);

/// @brief Samples a small oriented image for analysis on the render sequence.
/// This exact-frame path waits for the GPU. Use it during paused evaluation or export.
/// @param backend Device that can sample the input texture.
/// @param texture Source texture. The original color path retains it for the composite.
/// @param sampling Maps oriented analysis coordinates into logical input UVs.
/// @param size Physical readback dimensions.
/// @return Packed analysis pixels if a small readback is supported.
std::optional<ImagePixels> ReadBgfxAnalysis(RenderBackend& backend, const Texture& texture,
                                           SourceSampling sampling, PixelSize size);

/// @brief Opens a stable texture that Camera can preview and submit to its platform encoder.
std::unique_ptr<PreviewTexture> OpenCameraFrameTexture(PixelSize size);
}

/// @brief Reads a completed output lease from its owning bgfx backend.
/// The tightly packed bytes are in the surface's format and row origin. Call on the backend's
/// owning sequence. This operation waits for the GPU.
/// @param backend Owning bgfx backend.
/// @param surface Completed image lease from that backend.
/// @return Tightly packed bytes, or a diagnostic if the image cannot be read.
Result<BufferReference, RenderError> ReadBgfxPixels(RenderBackend& backend, const Texture& surface);

/// @brief Converts a completed composite to the negotiated encoder input and preserves PTS and duration.
/// Platform and CPU are distinct encoder contracts. On Unsupported, a session may negotiate a CPU
/// encoder input and retry the same output lease.
/// @param backend Owning bgfx backend.
/// @param surface Completed composite matching the encoder's coded dimensions.
/// @param config Confirmed encoder input format, storage, and color metadata.
/// @param pts Exact output time on the encoder's presentation clock.
/// @param duration Optional positive display duration.
/// @return Retained frame in the negotiated encoder layout, or a render diagnostic.
Result<media::VideoFrame, RenderError> MakeBgfxEncoderFrame(
    RenderBackend& backend, const Texture& surface, const media::VideoEncoderConfig& config,
    media::MediaTimestamp pts, std::optional<media::MediaTimestamp> duration = std::nullopt);

} // namespace huxerui::avkit::render
