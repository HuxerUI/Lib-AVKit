#include "pag_system.h"

#include "ecs/scene_evaluation.h"
#include "support/media_time.h"
#include "project/resource_internal.h"

#include <algorithm>
#include <stdexcept>

namespace huxerui::avkit::detail {

void PagSystem::update(entityx::EntityManager& entities, entityx::EventManager&, entityx::TimeDelta) {
  const auto root = SceneRoot(entities);
  ClearComponents<PagLayerSample>(entities);
  entities.each<PagOverlay, LayerLocalTime>([&](entityx::Entity layer, const PagOverlay& overlay,
                                                const LayerLocalTime& time) {
    if (!IsLayerEnabled(layer) || layer.has_component<render::Texture>() || layer.has_component<render::ImagePixels>() ||
        layer.has_component<HiddenLayer>()) return;
    if (const auto tracking = layer.component<LandmarkAttachment>();
        tracking && (!tracking->anchor || !tracking->anchor.has_component<Affine2D>())) return;
    if (layer.has_component<OcclusionDepth>() && !layer.has_component<DepthOcclusionSample>()) return;
    const auto id = layer.component<InstanceId>();
    const auto& metadata = SceneCatalog(root).Get<PagMetadata>(overlay.resource);
    auto slots = ResolvePagIndices(metadata, overlay.replacements);
    std::optional<Size> extent;
    if (metadata.fit_text_to_canvas) {
      const auto transform = layer.component<Transform2D>();
      if (!transform) throw std::invalid_argument("Point text needs a layer transform");
      extent = transform->scale;
    }
    layer.assign<PagLayerSample>(id ? std::optional{*id} : std::nullopt, Add(time.elapsed, overlay.animation_offset), overlay, extent, std::move(slots));
  });
}

} // namespace huxerui::avkit::detail
