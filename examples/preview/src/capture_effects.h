#pragma once

#include <atomic>
#include <memory>

#include <huxerui/avkit/resource_catalog.h>
#include <huxerui/camera.h>

namespace avkit_preview {

class CaptureEffects {
public:
  CaptureEffects(huxerui::avkit::PixelSize size, std::shared_ptr<const huxerui::avkit::ResourceCatalog> resources,
                 bool sticker, bool robot);

  void SetEnabled(bool sticker, bool robot) const;

  std::shared_ptr<const huxerui::camera::FrameProcessorFactory> Video() const { return video_; }
  std::shared_ptr<const huxerui::audio::PcmProcessorFactory> Audio() const { return audio_; }

private:
  std::shared_ptr<std::atomic_bool> sticker_, robot_;
  std::shared_ptr<const huxerui::camera::FrameProcessorFactory> video_;
  std::shared_ptr<const huxerui::audio::PcmProcessorFactory> audio_;
};

} // namespace avkit_preview
