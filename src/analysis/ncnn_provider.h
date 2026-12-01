#pragma once

#include <array>

#include "analysis.h"

#include <huxerui/avkit/resources.h>

namespace huxerui::avkit::analysis::detail {

/// @brief MediaPipe's indexed 478-point face mesh in normalized oriented input coordinates.
using FaceMeshPoints = std::array<Point, 478>;

class FaceMesh;

/// @brief Loads the configured detector and face-mesh graph pair, if available.
std::shared_ptr<const FaceMesh> LoadFaceMesh(const avkit::detail::ResourceCatalog& catalog);

/// @brief Detects and refines a single face from packed SDR pixels.
/// @param model Detector and mesh networks owned by the analysis sequence.
/// @param image Oriented RGBA or BGRA input including its row origin.
/// @param stop Cancels work between inference stages.
std::optional<FaceMeshPoints> DetectFaceMesh(const FaceMesh& model, const render::ImagePixels& image,
                                            std::stop_token stop);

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
