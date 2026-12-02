#pragma once

#include <algorithm>
#include <cmath>
#include <stdexcept>

#include "analysis/analysis.h"
#include "project/resource_catalog.h"
#include <huxerui/avkit/scene.h>
#include <huxerui/avkit/timeline.h>

namespace huxerui::avkit::detail {

/// @brief Verifies that a clip selects the media track inspected during import.
/// @param track Source track identifier in the container.
/// @param trim Selected half-open interval on the source clock.
/// @param movie Imported track and format metadata.
/// @param kind Required source track kind.
void ValidateMediaTrack(std::uint32_t track, TimeRange trim, const MovieAsset& movie, media::TrackKind kind);

const ResourceCatalog& SceneCatalog(entityx::Entity root);

/// @brief Reads the optional provider component independently of resource lookup.
/// @param root Scene root whose analysis provider is configured for this scene.
inline std::shared_ptr<analysis::AnalysisProvider> SceneAnalysisProvider(entityx::Entity root) {
  const auto provider = root.component<const std::shared_ptr<analysis::AnalysisProvider>>();
  return provider ? *provider : nullptr;
}

inline entityx::Entity SceneRoot(entityx::EntityManager& entities) {
  const auto roots = entities.entities_with_components<SceneFrameContext>();
  const auto root = roots.begin();
  if (root == roots.end()) throw std::logic_error("The scene is missing its frame context");
  return *root;
}

inline bool IsLayerEnabled(entityx::Entity layer) {
  if (!IsEnabled(layer)) return false;
  const auto attachment = layer.component<const ClipAttachment>();
  return !attachment || IsEnabled(attachment->clip);
}

inline bool IsTransitionEnabled(entityx::Entity transition, const TransitionLink& link) {
  return IsEnabled(transition) && IsEnabled(link.from) && IsEnabled(link.to) && link.from_root && link.to_root;
}

/// @brief Fits an oriented PAG input to the output pixel budget while preserving its aspect ratio.
/// @param limit Physical preview or export dimensions.
/// @param source Visible dimensions of the input after orientation and pixel aspect correction.
inline PixelSize FitPagInputExtent(PixelSize limit, PixelSize source) {
  const auto scale = std::min({1.0, double(limit.width) / source.width, double(limit.height) / source.height});
  return {std::max(1U, static_cast<std::uint32_t>(std::lround(source.width * scale))),
          std::max(1U, static_cast<std::uint32_t>(std::lround(source.height * scale)))};
}

template<class... Components>
void ClearComponents(entityx::EntityManager& entities) {
  const auto clear = [&]<class C> {
    for (entityx::Entity entity : entities.entities_with_components<C>()) entity.remove<C>();
  };
  (clear.template operator()<Components>(), ...);
}

} // namespace huxerui::avkit::detail
