#pragma once

#include <huxerui/avkit/component.h>

namespace huxerui::avkit::detail {

inline bool ValidFaceBeauty(const FaceBeauty& beauty) noexcept {
  const auto unit = [](float value) { return value >= 0 && value <= 1; };
  const auto& color = beauty.lipstick.color;
  return unit(beauty.smoothing) && unit(beauty.brightening) && unit(beauty.v_face) && unit(beauty.eye_enlargement) &&
         unit(beauty.lipstick.strength) &&
         unit(color.red) && unit(color.green) && unit(color.blue) && unit(color.alpha);
}

inline bool HasFaceBeauty(const FaceBeauty& beauty) noexcept {
  return beauty.smoothing > 0 || beauty.brightening > 0 || beauty.v_face > 0 || beauty.eye_enlargement > 0 ||
         (beauty.lipstick.strength > 0 && beauty.lipstick.color.alpha > 0);
}

} // namespace huxerui::avkit::detail
