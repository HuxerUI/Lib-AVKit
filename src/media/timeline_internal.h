#pragma once

#include <huxerui/avkit/timeline.h>

namespace huxerui::avkit::detail {

inline constexpr std::uint32_t kTimelinePreviewRate = 24;

struct TimelinePlaybackStats {
  std::size_t clocked_frames{};
  std::size_t late_video_frames{};
  double maximum_video_lag_ms{};
  std::uint64_t audio_underruns{};
};

using TimelineSeek = std::function<std::optional<media::MediaTimestamp>()>;
using DrawTimelinePicture = std::function<render::Texture(media::MediaTimestamp)>;
using PublishTimelinePicture = std::function<void(const render::Texture&, media::MediaTimestamp)>;
using TimelineIterationScope = bool (*)(const std::function<bool()>&);
using TimelineIdleWork = std::function<bool(std::chrono::milliseconds)>;

struct TimelineSamplerAccess {
  /// Opens a sampler using the retained device on its owning render sequence.
  static std::unique_ptr<TimelineSampler> Open(std::shared_ptr<const ProjectSnapshot> project,
      TimelineSamplingOptions options, std::shared_ptr<render::RenderBackend> device,
      render::ImageInfo target);

  /// Samples an export frame with the step from the preceding frame on the export grid.
  static TimelineFrame SampleVideo(TimelineSampler& sampler, media::MediaTimestamp at, std::stop_token stop,
      std::optional<media::MediaTimestamp> continuous_step);

  /// Drives preview pictures from consumed PCM and handles seek requests in the same playback loop.
  static TimelinePlaybackStats PlayClocked(TimelineSampler& sampler, TimeRange range, media::MediaTimestamp at,
      const TimelineSeek& seek, std::stop_token stop, const DrawTimelinePicture& draw,
      const PublishTimelinePicture& publish, TimelineIterationScope iteration_scope, const TimelineIdleWork& idle = {});
};

using ComposeTimelineFrame = std::function<media::VideoFrame(
    const TimelineFrame&, const media::VideoEncoderConfig&, media::MediaTimestamp duration)>;

/// @brief Samples video and PCM on the export grids and publishes a finalized MP4.
/// @param project Immutable revision to export.
/// @param destination Local destination for the finalized MP4.
/// @param providers Codec candidates used for decoding and encoding.
/// @param settings Output profile and encoder policy.
/// @param device Render device retained through decoder import and frame composition.
/// @param target Device extent and attachment format.
/// @param compose Composes a sampled frame into a negotiated encoder picture.
/// @param options Scene setup, cancellation, and optional observers.
void ExportTimeline(std::shared_ptr<const ProjectSnapshot> project, const File& destination,
    const FileExportSettings& settings,
    const std::shared_ptr<render::RenderBackend>& device, render::ImageInfo target,
    const ComposeTimelineFrame& compose, const TimelineExportOptions& options);

/// @brief Internal rendering operations used by timeline sampling and presentation.
struct CompositorAccess {
  static const render::Compositor::Impl& GetImpl(const render::Compositor& compositor);

  static render::RenderBackend& Device(render::Compositor& compositor);

  /// Creates a separate cache and target on the existing device and render sequence.
  static std::unique_ptr<render::Compositor> ShareDevice(render::Compositor& compositor, render::ImageInfo target);

  static render::Texture Draw(render::Compositor& compositor, const render::RenderPlan& plan,
                              std::vector<TargetLayoutEntry>& layouts);

  static Result<render::PreviewFrameCommit, render::RenderError> PreparePreview(
      render::Compositor& compositor, render::PreviewTexture& preview, const render::Texture& output);
};

} // namespace huxerui::avkit::detail
