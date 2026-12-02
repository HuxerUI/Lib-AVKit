#include "video_source_system.h"

#include <algorithm>
#include <array>

#include "ecs/scene_evaluation.h"
#include "media/timeline_video_source.h"
#include "support/media_time.h"

namespace huxerui::avkit::detail {
namespace {

std::vector<VideoClipSource> CollectSources(entityx::EntityManager& entities, const TimelineServices& sources) {
  std::vector<VideoClipSource> result;
  entities.each<MediaSource, TimeRange, SourceTiming, EffectiveClipRange>([&](entityx::Entity clip,
      const MediaSource& source, const TimeRange& range, const SourceTiming& timing,
      const EffectiveClipRange& visibility) {
    if (!IsEnabled(clip) || !source.video_track) return;
    const auto& movie = sources.movie(source.resource);
    ValidateMediaTrack(*source.video_track, timing.trim, movie, media::TrackKind::Video);
    result.push_back({clip, &movie, *source.video_track, range, timing, visibility});
  });
  return result;
}

bool CanPreroll(const VideoClipSource& clip, std::span<const VideoClipSource> sources) {
  if (clip.timing.reverse) return true;
  const auto at = clip.visibility.range.start;
  if (clip.visibility.starts_in_transition ||
      !Before(clip.movie->video_range.start, clip.PresentationTime(at)))
    return false;
  return std::ranges::any_of(sources, [&](const VideoClipSource& other) {
    return Before(other.visibility.range.start, at) && Before(at, other.visibility.range.end);
  });
}

} // namespace

void VideoSourceSystem::update(entityx::EntityManager& entities, entityx::EventManager& events, entityx::TimeDelta) {
  auto root = SceneRoot(entities);
  const auto sources = root.component<const TimelineServices>();
  auto& video = sources->video;
  const auto clips = CollectSources(entities, *sources);
  video.SetSources(clips, events);
  const auto evaluation = root.component<const VideoEvaluationOptions>();
  const auto& frame = *root.component<const SceneFrameContext>();
  video.PrepareFrame(frame.time, events);
  for (const auto& clip : clips) {
    auto entity = clip.clip;
    if (!entity.has_component<ClipLocalTime>()) continue;
    auto extent = frame.target.size;
    if (entity.has_component<PagInputSlot>()) {
      const auto asset = SceneCatalog(root).FindMedia(entity.component<const MediaSource>()->resource);
      const auto track = std::ranges::find(asset->tracks, clip.track, &AssetTrack::id);
      if (track->display_size) extent = FitPagInputExtent(extent, *track->display_size);
    }
    if (const auto* picture = video.Sample(entity, clip.PresentationTime(frame.time), extent, evaluation->stop))
      entity.assign<VideoFrameRef>(picture);
  }
}

void VideoPrerollSystem::update(entityx::EntityManager& entities, entityx::EventManager& events, entityx::TimeDelta) {
  auto root = SceneRoot(entities);
  const auto sources = root.component<const TimelineServices>();
  auto& video = sources->video;
  const auto clips = CollectSources(entities, *sources);
  video.SetSources(clips, events);
  auto request = root.component<VideoPrerollRequest>();
  std::array<const VideoClipSource*, kVideoPrerollLimit> entries{};
  for (const auto& clip : clips) {
    const auto start = clip.visibility.range.start;
    if (!Before(request->lookahead.start, start) || !Before(start, request->lookahead.end)) continue;
    if (request->seek ? !video.HasPrepared(clip.clip) : !CanPreroll(clip, clips)) continue;
    const auto slot = std::ranges::find_if(entries, [&](const auto* entry) {
      return !entry || Before(start, entry->visibility.range.start);
    });
    if (slot == entries.end()) continue;
    std::move_backward(slot, entries.end() - 1, entries.end());
    *slot = &clip;
  }
  std::array<entityx::Entity, kVideoPrerollLimit> selected;
  std::size_t count = 0;
  for (const auto* entry : entries) {
    if (!entry) break;
    selected[count++] = entry->clip;
  }
  const auto eligible = std::span(selected).first(count);
  if (request->seek) video.Reset(request->lookahead.start, eligible, events);
  else request->ready = video.Preroll(request->lookahead.start, eligible, request->stop);
}

} // namespace huxerui::avkit::detail
