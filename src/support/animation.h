#pragma once

#include <huxerui/avkit/component.h>

namespace huxerui::avkit::detail {

inline bool ValidInterpolation(Interpolation interpolation) {
  return interpolation >= Interpolation::Hold && interpolation <= Interpolation::EaseInOut;
}

inline float InterpolateProgress(Interpolation interpolation, float progress) {
  switch (interpolation) {
    case Interpolation::Hold: return 0;
    case Interpolation::EaseIn: return progress * progress * progress;
    case Interpolation::EaseOut: {
      const auto remaining = 1 - progress;
      return 1 - remaining * remaining * remaining;
    }
    case Interpolation::EaseInOut: return progress * progress * (3 - 2 * progress);
    case Interpolation::Linear: return progress;
  }
  return progress;
}

} // namespace huxerui::avkit::detail
