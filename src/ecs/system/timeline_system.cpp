#include "timeline_system.h"

#include "ecs/scene_evaluation.h"

#include <huxerui/avkit/component.h>

#include <algorithm>

#include "support/media_time.h"

namespace huxerui::avkit::detail {
namespace {

using media::MediaTimestamp;

bool Contains(TimeRange range, MediaTimestamp at) {
  return !Before(at, range.start) && Before(at, range.end);
}

} // namespace

void EffectiveClipRangeSystem::update(entityx::EntityManager& entities, entityx::EventManager&, entityx::TimeDelta) {
  const auto has_picture_source = [](entityx::Entity clip) {
    if (!IsEnabled(clip)) return false;
    const auto media = clip.component<const MediaSource>();
    return clip.has_component<CompositionExtent>() || clip.has_component<StillImageSource>() ||
           (media && media->video_track && clip.has_component<SourceTiming>());
  };
  for (auto clip : entities.entities_with_components<EffectiveClipRange>()) {
    if (!clip.has_component<ClipId>() || !clip.has_component<TimeRange>() ||
        !has_picture_source(clip)) clip.remove<EffectiveClipRange>();
  }
  entities.each<ClipId, TimeRange>([&](entityx::Entity clip, const ClipId&, const TimeRange& range) {
    if (has_picture_source(clip)) clip.replace<EffectiveClipRange>(range);
  });
  entities.each<TransitionLink, TimeRange>([](entityx::Entity transition, const TransitionLink& link, const TimeRange& range) {
    auto from = link.from, to = link.to;
    if (!from || !to || !link.from_root || !link.to_root) return;
    auto outgoing = from.component<EffectiveClipRange>();
    auto incoming = to.component<EffectiveClipRange>();
    if (!outgoing || !incoming) return;
    outgoing->range.end = std::min(outgoing->range.end, range.end, Before);
    const auto enabled = IsEnabled(transition);
    incoming->range.start = enabled ? range.start : range.end;
    incoming->starts_in_transition = enabled;
  });
  entities.each<CompositionMember, PagInputSlot, SpatialParent>([](entityx::Entity slot, const CompositionMember& member,
      const PagInputSlot&, const SpatialParent& parent) {
    const auto owner = parent.entity.component<const EffectiveClipRange>();
    if (!owner || !IsEnabled(slot)) return;
    const TimeRange visible{std::max(member.visibility.start, owner->range.start, Before),
                            std::min(member.visibility.end, owner->range.end, Before)};
    if (Before(visible.start, visible.end)) slot.assign<EffectiveClipRange>(visible, owner->starts_in_transition);
  });
}

void TimelineSystem::update(entityx::EntityManager& entities, entityx::EventManager&, entityx::TimeDelta) {
  auto root = SceneRoot(entities);
  const auto at = root.component<SceneFrameContext>()->time;
  ClearComponents<ClipLocalTime, TransitionLocalTime>(entities);
  entities.each<TimeRange, EffectiveClipRange>(
      [&](entityx::Entity clip, const TimeRange& range, const EffectiveClipRange& visibility) {
        if (IsEnabled(clip) && Contains(visibility.range, at))
          clip.assign<ClipLocalTime>(Difference(at, range.start));
      });
  for (auto entity : entities.entities_with_components<TransitionLink, TimeRange>()) {
    auto& link = *entity.component<TransitionLink>();
    if (!IsTransitionEnabled(entity, link) ||
        !link.from.has_component<EffectiveClipRange>() || !link.to.has_component<EffectiveClipRange>()) continue;
    const auto& range = *entity.component<TimeRange>();
    if (!Contains(range, at)) continue;
    entity.assign<TransitionLocalTime>(Difference(at, range.start),
                                      Difference(range.end, range.start));
  }
}

} // namespace huxerui::avkit::detail
