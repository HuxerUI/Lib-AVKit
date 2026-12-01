#pragma once

#include <huxerui/avkit/component.h>
#include <huxerui/camera.h>

namespace avkit_preview {

struct CaptureDevice {
  huxerui::View preview;
  huxerui::avkit::PixelSize canvas;
  bool ready{};
  bool recording{};
  bool paused{};
  bool sticker_available{};
  bool can_flip{};
  double seconds{};
  std::string error;
  std::function<huxerui::Task<void>(huxerui::File)> photo;
  std::function<huxerui::Task<void>(huxerui::File)> record;
  std::function<void(bool)> pause;
  std::function<void()> stop;
  std::function<void()> flip;
};

huxerui::Task<void> RequestCapturePermission(huxerui::ApplicationHandle application, huxerui::Permission permission);

CaptureDevice UseCaptureDevice(huxerui::State<bool> robot, huxerui::State<bool> sticker,
                               huxerui::avkit::FaceBeauty beauty);

} // namespace avkit_preview
