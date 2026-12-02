#include "layer_timing_system.h"

#include "ecs/scene_evaluation.h"
#include "support/media_time.h"

namespace huxerui::avkit::detail {

void LayerTimingSystem::update(entityx::EntityManager& entities, entityx::EventManager&, entityx::TimeDelta) {
  const auto at = SceneRoot(entities).component<SceneFrameContext>()->time;
  ClearComponents<LayerLocalTime>(entities);
  for (auto layer : entities.entities_with_components<LayerCompositing>()) {
    // Timeline clips use their resolved presentation interval, including transition coverage.
    if (!IsLayerEnabled(layer) || layer.has_component<ClipId>()) continue;
    if (!layer.has_component<PagOverlay>() && !layer.has_component<StillImageSource>() &&
        !layer.has_component<render::Texture>() && !layer.has_component<render::ImagePixels>()) continue;
    auto local = at;
    if (const auto attachment = layer.component<ClipAttachment>()) {
      if (!attachment->clip || (!attachment->clip.has_component<VideoFrameRef>() &&
          !attachment->clip.has_component<StillImageSource>() && !attachment->clip.has_component<CompositionExtent>())) continue;
      const auto clock = attachment->clip.component<const ClipLocalTime>();
      if (!clock) continue;
      local = clock->elapsed;
    }
    if (const auto range = layer.component<TimeRange>()) {
      if (Before(local, range->start) || !Before(local, range->end)) continue;
      local = Difference(local, range->start);
    }
    layer.assign<LayerLocalTime>(local);
  }
}

} // namespace huxerui::avkit::detail
