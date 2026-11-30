#pragma once

#include "analysis.h"

#include <huxerui/avkit/resources.h>

namespace huxerui::avkit::analysis::detail {

/// @brief Converted ncnn graph and the matching weights read from one resource catalog.
struct NcnnModelAssets {
  Bytes parameters, weights;
};

struct NcnnBodyHandModels {
  NcnnModelAssets person_detector, body_landmarks;
  NcnnModelAssets palm_detector, hand_landmarks;
};

/// @brief Creates a scene provider that loads configured models on first use.
std::shared_ptr<AnalysisProvider> CreateNcnnAnalysisProvider(
    std::shared_ptr<const avkit::detail::ResourceCatalog> resources);

} // namespace huxerui::avkit::analysis::detail
