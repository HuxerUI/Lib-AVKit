#pragma once

#include <memory>
#include <optional>
#include <vector>

#include <huxerui/audiocapture.h>
#include <huxerui/avkit/project.h>
#include <huxerui/camera.h>

namespace huxerui::avkit {

struct SceneTemplate;
class TemplateInputs;

/// @brief Supplies live effects for Lib-Camera and Lib-AudioCapture on macOS and Android.
/// Factories are stable across setting changes and can outlive this handle. Each producer or reader
/// owns its processing state. Camera retains ownership of recording, synchronization, and file output.
class CaptureEffects {
public:
  /// @brief Creates processors with an empty overlay list and unmodified audio.
  /// @param size Physical size of the composed camera picture, in pixels.
  /// @param resources Registered resources for camera effects, retained by the processing factories.
  /// @throws std::invalid_argument If either canvas dimension is zero.
  CaptureEffects(PixelSize size, const ResourceInputs& resources = {});

  /// @brief Initializes a capture session from a scene template.
  /// @param size Physical output size of the composed camera picture.
  /// @param resources Catalog containing the template's packaged effects.
  /// @param source Template with a subject slot supplied by the camera and microphone.
  /// @param inputs Optional replacements for the template's named text slots.
  CaptureEffects(PixelSize size, const ResourceInputs& resources, const SceneTemplate& source,
                 const TemplateInputs& inputs);

  /// @brief Replaces the live overlays for the next camera frame without restarting capture.
  /// @param overlays Canvas overlays in back-to-front order with unique, nonzero instance IDs.
  /// Ranges use elapsed capture time. An empty range makes the overlay visible throughout capture.
  /// @throws std::invalid_argument If an ID is invalid, the list exceeds the draw order range,
  /// or an overlay requests clip tracking or depth.
  void SetOverlays(Overlays overlays) const;

  /// @brief Updates single-face beauty for the next camera frame, shared by preview and recording.
  /// @param beauty Skin, face and eye shaping, and lipstick settings with amounts and tint channels in [0, 1].
  void SetFaceBeauty(FaceBeauty beauty) const;

  /// @brief Changes the effect at the next PCM block boundary without restarting capture.
  /// @param effect Voice effect to apply. An empty value passes PCM through with its original timing.
  void SetVoiceEffect(std::optional<VoiceEffect> effect) const;

  /// @brief Returns the factory for CameraOptions::frame_processor_factory.
  /// Each processor publishes the same composed texture to Camera for preview and recording.
  std::shared_ptr<const camera::FrameProcessorFactory> Video() const { return video_; }

  /// @brief Returns the factory for audio::CaptureOptions::pcm_processor.
  /// Each processor preserves the capture time and the number of PCM frames.
  std::shared_ptr<const audio::PcmProcessorFactory> Audio() const { return audio_; }

private:
  struct Impl;
  std::shared_ptr<Impl> impl_;
  std::shared_ptr<const camera::FrameProcessorFactory> video_;
  std::shared_ptr<const audio::PcmProcessorFactory> audio_;
};

} // namespace huxerui::avkit
