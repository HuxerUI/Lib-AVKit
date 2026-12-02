#pragma once

/// @file
/// @brief Timeline sampling, playback, GPU composition, and MP4 export.
///
/// Link HuxerUI::AVKit to sample immutable project revisions on the project clock,
/// compose with bgfx, or use managed preview and export.
/// Timeline APIs live in huxerui::avkit and use the drawing primitives from huxerui::avkit::render.

#include <chrono>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <stop_token>
#include <string>
#include <vector>

#include <huxerui/avkit/component.h>
#include <huxerui/avkit/file_movie.h>
#include <huxerui/avkit/project.h>
#include <huxerui/avkit/render.h>

namespace huxerui { class Bitmap; }

namespace huxerui::avkit {

namespace detail { struct TimelineSamplerAccess; }

class RenderScene;
class TimelinePreviewSession;

/// @brief Evaluated layout of an editable target at one project time.
struct TargetLayout {
  /// Maps the target's local coordinates to normalized project canvas coordinates.
  Affine2D transform;
  /// Content bounds in the target's local coordinates. The unit rectangle is the default.
  Rect local_bounds{0, 0, 1, 1};

  bool operator==(const TargetLayout&) const = default;
};

/// @brief Registers components and systems on a new EntityX scene.
/// AVKit calls it on the scene's owning sequence before evaluating the scene.
using SceneModule = std::function<void(RenderScene&)>;

/// @brief Inspects a supported movie and returns its importable source tracks and ranges.
/// @param file Local video file to inspect.
/// @return Import metadata with available source intervals and oriented video dimensions.
AssetSource InspectTimelineMovie(const File& file);

/// @brief Inspects an image for native placement on a visual track.
/// @param file Local PNG or JPEG file.
/// @param default_duration Positive insertion duration. Each instance can override it.
/// @return Visual asset pointing to the original image.
AssetSource InspectTimelineImage(const File& file, media::MediaTimestamp default_duration = {3, 1});

/// @brief Inspects a local still image or movie using the same visual import entry.
/// @param file Selected visual file.
/// @param image_duration Default insertion duration when the file is an image.
AssetSource InspectTimelineVisual(const File& file, media::MediaTimestamp image_duration = {3, 1});

/// @brief Inspects a local audio file for use as an independent audio clip.
/// @param file Local prepared PCM WAVE file.
/// @return Import metadata for a single audio track.
AssetSource InspectTimelineAudio(const File& file);

/// @brief Sampled render plan and its presentation time on the project clock.
struct TimelineFrame {
  /// Exact presentation time on the project clock.
  media::MediaTimestamp pts;
  /// Tree retaining the evaluated draw inputs.
  std::shared_ptr<const render::RenderPlan> plan;
};

/// @brief Scene and codec policy for independent timeline sampling.
struct TimelineSamplingOptions {
  /// Optional ECS extension applied when opening the sampler or replacing its project.
  SceneModule module;
  /// Decoder selection for supported storage types.
  CodecPolicy policy{CodecPolicy::Auto};
  /// Optional observer called on the sampling sequence when a codec changes.
  OnCodecFallback on_fallback;
};

/// @brief Samples one immutable revision on the caller's sequence.
/// Each instance owns its codec cursors, analysis generations, and ECS world.
class TimelineSampler {
public:
  /// @brief Opens a sampler using software video decode and CPU image storage.
  /// @param project Immutable project revision to sample.
  /// @param options Scene setup and codec policy.
  /// @param target Optional physical composition extent and format. The default uses the project canvas and BGRA8.
  explicit TimelineSampler(std::shared_ptr<const ProjectSnapshot> project,
                  TimelineSamplingOptions options = {}, std::optional<render::ImageInfo> target = {});

  /// @brief Opens a sampler using an existing compositor's output extent, format, and GPU device.
  /// Sample and draw on the same sequence. The sampler retains the render device for its lifetime.
  /// @param project Immutable project revision to sample.
  /// @param compositor Device used to import platform decoder textures.
  /// @param options Scene setup and codec policy.
  /// @return A sampler that retries unshareable platform pictures in software at the same source PTS.
  static std::unique_ptr<TimelineSampler> Open(std::shared_ptr<const ProjectSnapshot> project,
      const render::Compositor& compositor, TimelineSamplingOptions options = {});

  ~TimelineSampler();

  TimelineSampler(const TimelineSampler&) = delete;

  TimelineSampler& operator=(const TimelineSampler&) = delete;

  /// @brief Samples a picture at an exact project time without quantizing to the preview rate.
  /// @param at Time inside the half-open project interval. Call Seek before sampling a new position discontinuously.
  /// @param stop Cancels decode and analysis waits and retires cancelled sampling state.
  /// @return Immutable plan with retained inputs and the requested project PTS.
  TimelineFrame SampleVideo(media::MediaTimestamp at, std::stop_token stop = {});

  /// @brief Returns the PCM mix format selected from the imported audio tracks.
  media::AudioFormat PcmFormat() const;

  /// @brief Mixes an interval on the project PCM sample grid, filling gaps with silence.
  /// @param start In-range interval start aligned to the sample rate.
  /// @param samples Positive number of sample frames that fit in the project interval.
  /// @param stop Cancels decoder waits and block evaluation.
  /// @return Mixed PCM beginning at start and containing exactly samples sample frames.
  media::AudioFrame SampleAudio(media::MediaTimestamp start, std::uint32_t samples, std::stop_token stop = {});

  /// @brief Starts a new sampling epoch and retains video cursors that can reach the target.
  /// @param at Destination time inside the project interval.
  void Seek(media::MediaTimestamp at);

private:
  friend class TimelinePreviewSession;
  friend struct detail::TimelineSamplerAccess;

  TimelineSampler(std::shared_ptr<const ProjectSnapshot> project,
      TimelineSamplingOptions options, std::optional<render::ImageInfo> target,
      std::shared_ptr<render::RenderBackend> device);

  bool ApplyProject(std::shared_ptr<const ProjectSnapshot> project);

  TimelineFrame SampleVideo(media::MediaTimestamp at, std::stop_token stop,
      std::optional<std::chrono::milliseconds> analysis_wait, std::optional<media::MediaTimestamp> continuous_step,
      std::vector<detail::TargetLayoutEntry>* layouts = nullptr, bool realtime = false);

  TimelineFrame RecomposeVideo(const TimelineFrame& frame, std::optional<EditTarget> target, Affine2D delta,
      std::vector<detail::TargetLayoutEntry>* layouts, std::stop_token stop, bool refresh_visuals = false);

  void PrerollVideoEntries(TimeRange lookahead, std::stop_token stop);

  void Seek(media::MediaTimestamp at, std::optional<media::MediaTimestamp> preroll_end);

  struct Impl;
  std::unique_ptr<Impl> impl_;
};

struct TimelineExportOptions;

/// @brief One renderable publication from a managed preview session.
struct PreviewFrame {
  std::shared_ptr<ExternalTexture> texture;
  std::shared_ptr<const ProjectSnapshot> project;
  media::MediaTimestamp pts{};
  /// Monotonic publication identity, including edits at an unchanged PTS.
  std::uint64_t sequence{};
  bool playing{};
  /// Published texture dimensions in pixels.
  PixelSize texture_size{};
  /// Request ID returned by SetTransform or SetTransformDelta when this frame includes a temporary edit.
  std::optional<std::uint64_t> transform_request;

  /// @brief Publishes this frame on the presentation sequence at most once.
  /// @return True when the matching texture revision can be presented with this frame's layout.
  /// Returns false after transport invalidates the frame, a newer frame replaces it, or it is committed.
  bool Commit();

  /// @brief Finds the topmost editable target whose transformed content bounds contain the point.
  /// @param point Position in normalized project canvas coordinates. Points outside the canvas return no hit.
  /// @param accepts Optional filter for application selection rules. Empty accepts every editable target.
  /// @return The first matching target in front-to-back draw order, or empty if none match.
  std::optional<EditTarget> HitTest(Point point, const std::function<bool(EditTarget)>& accepts = {}) const;

  /// @brief Finds a target's layout in this exact frame, including measured content bounds.
  /// @param target Stable project clip or overlay identifier.
  /// @return Layout for the drawn target, or empty if it has no editable layout in this frame.
  std::optional<TargetLayout> FindLayout(EditTarget target) const;

private:
  friend class TimelinePreviewSession;

  struct Publication;
  std::shared_ptr<Publication> publication_;
  std::shared_ptr<const std::vector<detail::TargetLayoutEntry>> layouts_;
};

/// @brief The latest completed transport state and any worker error.
struct TimelinePreviewStatus {
  media::MediaTimestamp pts;
  bool playing{}, ready{};
  std::string error;
  bool closed{};

  bool operator==(const TimelinePreviewStatus&) const = default;
};

/// @brief Optional setup for a managed preview session.
struct TimelinePreviewOptions {
  /// Initial position on the project clock.
  media::MediaTimestamp start{0, 1};
  /// Optional ECS extension applied whenever the preview opens a new scene.
  SceneModule module;
  /// Decoder selection for the preview. Auto prefers platform codecs when available.
  CodecPolicy policy{CodecPolicy::Auto};
  /// Optional decoder fallback observer called on the preview worker.
  OnCodecFallback on_fallback;
};

/// @brief Owns preview decoding, audio clock, rendering and transport requests on a worker.
class TimelinePreviewSession {
public:
  using Present = std::function<void(PreviewFrame)>;

  /// @brief Opens a paused preview and schedules the first frame of the supplied project.
  /// @param project Initial immutable revision to display.
  /// @param texture_size Physical extent of the preview texture in pixels.
  /// @param present Worker callback that receives each prepared frame for UI submission. It may run during construction.
  /// @param options Initial position, scene setup, and codec policy.
  TimelinePreviewSession(std::shared_ptr<const ProjectSnapshot> project, PixelSize texture_size, Present present,
                         TimelinePreviewOptions options = {});

  ~TimelinePreviewSession();

  /// @brief Displays a snapshot while preserving the requested play state.
  /// @param project Immutable committed or prepared snapshot. The position is clamped to its range.
  /// @param at Optional position on the incoming project's clock. Empty retains the current position.
  void ApplyProject(std::shared_ptr<const ProjectSnapshot> project, std::optional<media::MediaTimestamp> at = {});

  /// @brief Moves the playhead while preserving the requested play state.
  /// Clears the temporary transform from the previous position.
  /// @param at Project time, clamped to the available preview range when a project is installed.
  void Seek(media::MediaTimestamp at);

  /// @brief Starts or resumes playback and clears the temporary transform. At the final frame, starts from the beginning.
  void Play();

  /// @brief Stops playback and refreshes the current preview position as a paused frame.
  void Pause();

  /// @brief Previews an absolute transform on the paused frame, reusing its media sample.
  /// Replaces the previous temporary transform. A target without a layout in this frame keeps its original placement.
  /// @param target Stable project clip or overlay identifier.
  /// @param transform Finite and invertible mapping from the target's local coordinates to normalized project canvas coordinates.
  /// @return Session-local request ID for matching the presented frame, or zero if no paused project is active.
  /// @throws std::invalid_argument If the transform is nonfinite or singular.
  std::uint64_t SetTransform(EditTarget target, Affine2D transform);

  /// @brief Previews a temporary delta on the paused frame, reusing its media sample.
  /// Replaces the previous temporary transform. The original layout at the paused position is the base for each request.
  /// @param target Stable project clip or overlay identifier.
  /// @param delta Finite and invertible transform in normalized project canvas coordinates.
  /// @return Session-local request ID for matching the presented frame, or zero if no paused project is active.
  /// @throws std::invalid_argument If the delta is nonfinite or singular.
  std::uint64_t SetTransformDelta(EditTarget target, Affine2D delta);

  /// @brief Restores the authored layout at the current paused position.
  void ClearTransform();

  TimelinePreviewStatus Status() const;

  /// @brief Cancels and joins the worker. Call from outside the presentation callback.
  void Close();

private:
  friend class AssetSampler;
  friend void ExportProject(std::shared_ptr<const ProjectSnapshot>, const File&, const FileExportSettings&,
                            const TimelineExportOptions&);

  Bitmap DrawThumbnail(std::shared_ptr<const render::RenderPlan> plan, std::stop_token stop);

  void Suspend();

  void Resume();

  struct Impl;
  std::unique_ptr<Impl> impl_;
};

/// @brief Scene setup and observations for one rendered export.
struct TimelineExportOptions {
  /// Optional ECS extension applied to the scene for each export attempt.
  SceneModule module;
  /// Receives provider switch diagnostics on the export sequence.
  OnCodecFallback on_fallback;
  /// Reports progress in [0, 1]. A retry restarts at zero. One indicates the file has been published.
  std::function<void(double)> on_progress;
  /// Cancellation shared by frame evaluation and codecs.
  std::stop_token stop;
  /// Associated preview that yields the renderer during export. Keep it alive until the call returns.
  TimelinePreviewSession* preview{};
};

/// @brief Renders an immutable project revision and publishes a finalized MP4 on the calling worker.
/// @param project Revision to evaluate on the export clock.
/// @param destination Output MP4 path separate from the source files.
/// @param settings Requested output dimensions, rate, and codec policy.
/// @param options Scene setup, reporting, cancellation, and optional preview handoff.
void ExportProject(std::shared_ptr<const ProjectSnapshot> project, const File& destination,
                   const FileExportSettings& settings, const TimelineExportOptions& options = {});

} // namespace huxerui::avkit
