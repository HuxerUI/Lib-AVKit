#pragma once

#include <huxerui/avkit/component.h>
#include <huxerui/avkit/timeline.h>

#include "analysis/tracking.h"

namespace huxerui::avkit::detail {

struct VideoClipSource {
  /// Scene entity whose video cursor owns the decoded frames.
  entityx::Entity clip;
  /// Imported asset retained by the owning timeline revision.
  const MovieAsset* movie;
  /// Track selected in the source container.
  std::uint32_t track;
  /// Authored project interval used as the origin for source mapping.
  TimeRange project_range;
  /// Source trim and playback direction retained for cursor and preroll work.
  SourceTiming timing;
  /// Derived project interval that includes any transition overlap.
  EffectiveClipRange visibility;

  /// @brief Maps project time to the boundary accepted by this source's decoder cursor.
  /// @param at Project time. A visible hold frame is sampled at the appropriate edge of the trim.
  media::MediaTimestamp PresentationTime(media::MediaTimestamp at) const;
};

inline constexpr std::size_t kVideoPrerollLimit = 2;

/// Owns the video cursors and their preroll workers for a timeline revision.
class TimelineVideoSource {
public:
  /// @brief Creates decoder state for one revision on its sampling sequence.
  /// @param policy Automatic decoder selection or software decoding.
  /// @param report Optional fallback callback. Keep it alive through destruction.
  /// @param device Render device used for hardware import. An empty pointer selects the software decoder.
  TimelineVideoSource(CodecPolicy policy, const OnCodecFallback& report,
                      render::RenderBackend* device);

  ~TimelineVideoSource();

  /// @brief Installs the video sources projected into the current ECS world.
  /// @param sources Clip bindings and stable movie metadata for the revision.
  /// @param events Scene event manager used to notify systems when a source is invalidated.
  void SetSources(std::span<const VideoClipSource> sources, entityx::EventManager& events);

  /// @brief Checks whether a clip already has a reusable entry picture.
  /// @param clip Entity of the video clip.
  bool HasPrepared(entityx::Entity clip);

  /// @brief Retires the previous prepared pictures and releases inactive cursors.
  /// Cursors reserved for preroll remain available.
  /// @param at Current project timestamp.
  /// @param events Receives source invalidation events when a cursor is released.
  void PrepareFrame(media::MediaTimestamp at, entityx::EventManager& events);

  /// @brief Samples and imports a picture, retrying via software at the same PTS when GPU import fails.
  /// @param clip Entity whose decoder state is used.
  /// @param source Timestamp in the original media clock.
  /// @param target Physical composition extent used for frame fitting.
  /// @param stop Cancels synchronous decode work.
  /// @return Borrowed decoded picture, or null when no picture covers the requested time.
  /// The video source retains its prepared GPU texture or CPU pixels for spatial recompilation.
  const media::VideoFrame* Sample(entityx::Entity clip, media::MediaTimestamp source,
                                  PixelSize target, std::stop_token stop);

  /// @brief Maps oriented source coordinates into the prepared video's texture or fitted pixels.
  /// @param clip Entity with a successfully prepared picture for the current sample.
  Affine2D SourceToTextureUv(entityx::Entity clip) const;

  /// @brief Returns the source PTS retained with the prepared picture for paused recomposition.
  /// @param clip Entity whose current picture was sampled.
  std::optional<media::MediaTimestamp> FramePts(entityx::Entity clip) const;

  /// @brief Borrows the prepared hardware texture, if the current picture uses one.
  /// @param clip Entity whose picture was sampled. The pointer remains valid until resampling or invalidation.
  const render::Texture* FrameTexture(entityx::Entity clip) const;

  /// @brief Borrows the prepared software pixels, if the current picture uses them.
  /// @param clip Entity whose picture was sampled. The pointer remains valid until resampling or invalidation.
  const render::ImagePixels* FramePixels(entityx::Entity clip) const;

  /// @brief Provides an independent source-time reader for analysis history and lookahead.
  /// @param clip Entity owning the analysis scope.
  /// @param image Selected picture at the analysis target time. Keep it alive while using the returned input.
  /// @param stop Cancels reads needed to build the analysis input.
  std::optional<SourceTracking::Input> TrackingInput(entityx::Entity clip, const media::VideoFrame& image,
                                                     std::stop_token stop);

  /// @brief Schedules bounded background decoding for upcoming clip entries.
  /// @param start Current position in project time.
  /// @param entries At most kVideoPrerollLimit clip entities selected for preparation.
  /// @param stop Cancellation shared with submitted work.
  /// @return Whether all selected entry pictures are already reusable.
  bool Preroll(media::MediaTimestamp start, std::span<const entityx::Entity> entries, std::stop_token stop);

  /// @brief Cancels queued preroll and discards cursors that cannot be reused across a seek.
  /// @param seek New project time, or empty to release cursors outside the retained entries.
  /// @param entries Clip entities chosen for the next preroll window.
  /// @param events Receives invalidation for each clip so analysis generations can advance.
  void Reset(std::optional<media::MediaTimestamp> seek, std::span<const entityx::Entity> entries,
             entityx::EventManager& events);

private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
};

} // namespace huxerui::avkit::detail
