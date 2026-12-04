#include "transition_system.h"

#include "ecs/scene_evaluation.h"
#include "ecs/decoded_image_cache.h"
#include "ecs/scene_events.h"

#include <huxerui/avkit/component.h>

#include <algorithm>
#include <cmath>
#include <stdexcept>

#include "support/animation.h"
#include "support/media_time.h"

namespace huxerui::avkit::detail {
namespace {

using media::MediaTimestamp;

float FeatherAt(const MaskTransition& spec, MediaTimestamp offset) {
  const auto& keys = spec.feather_keys;
  if (keys.empty()) return spec.feather;
  const auto upper = std::ranges::upper_bound(keys, offset, Before, &Keyframe<float>::time);
  if (upper == keys.begin()) return upper->value;
  const auto& lower = *(upper - 1);
  if (upper == keys.end() || lower.interpolation == Interpolation::Hold) return lower.value;
  const auto elapsed = Difference(offset, lower.time);
  const auto interval = Difference(upper->time, lower.time);
  const auto fraction = (double(elapsed.ticks) * interval.timescale) / (double(interval.ticks) * elapsed.timescale);
  return std::lerp(lower.value, upper->value, InterpolateProgress(lower.interpolation, static_cast<float>(fraction)));
}

} // namespace

void TransitionSystem::update(entityx::EntityManager& entities, entityx::EventManager& events, entityx::TimeDelta) {
  auto root = SceneRoot(entities);
  const auto at = root.component<const SceneFrameContext>()->time;
  auto& resources = *root.component<DecodedImageCache>();
  const auto& catalog = SceneCatalog(root);
  ClearComponents<render::MaskTransitionSample, render::PagTransitionSample>(entities);
  const auto has_picture = [](entityx::Entity clip) {
    return clip.has_component<VideoFrameRef>() ||
           (clip.has_component<ClipLocalTime>() &&
            (clip.has_component<StillImageSource>() || clip.has_component<CompositionExtent>()));
  };
  for (auto entity : entities.entities_with_components<TransitionLocalTime, TransitionLink, InstanceId>()) {
    const auto& active = *entity.component<TransitionLocalTime>();
    auto& link = *entity.component<TransitionLink>();
    if (!IsTransitionEnabled(entity, link)) continue;
    entity.component<LayerCompositing>()->order = link.from.component<const LayerCompositing>()->order;
    if (!has_picture(link.from) || !has_picture(link.to))
      throw std::runtime_error("Transition requires both source pictures");
    events.emit<TransitionSampleEvent>(entity, link.from, link.to, at, NormalizedProgress(active.elapsed, active.duration));
    if (entity.has_component<Script>() || entity.has_component<RenderEffect>()) continue;
    if (const auto pag = entity.component<PagTransition>()) {
      const auto& metadata = catalog.Get<PagMetadata>(pag->resource);
      if (!metadata.transition_slots) throw std::invalid_argument("A PAG transition needs two named image slots");
      entity.assign<render::PagTransitionSample>(pag->resource, *entity.component<InstanceId>(),
                                                 active.elapsed, active.duration);
      continue;
    }
    const auto& spec = *entity.component<MaskTransition>();
    const auto& sequence = catalog.Get<MaskSequenceData>(spec.resource);
    const auto index = UniformFrameIndex(active.elapsed, active.duration, static_cast<std::uint32_t>(sequence.frames.size()));
    const auto& bounds = *link.from.component<Transform2D>();
    const Rect region{bounds.translation.x, bounds.translation.y, bounds.scale.width, bounds.scale.height};
    entity.assign<render::MaskTransitionSample>(resources.LoadMaskFrame(catalog, spec.resource, index),
                                                FeatherAt(spec, active.elapsed), spec.inverted, region);
  }
}

} // namespace huxerui::avkit::detail
