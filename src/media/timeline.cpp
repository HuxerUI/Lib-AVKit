#include <huxerui/avkit/timeline.h>
#include <huxerui/avkit/scene.h>
#include <huxerui/avkit/component.h>
#include "project/resource_catalog.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <map>
#include <stdexcept>
#include <system_error>

#include "ecs/project_scene.h"
#include "ecs/scene_evaluation.h"
#include "ecs/system/audio_system.h"
#include "ecs/system/scene_systems.h"
#include "media/timeline_audio_source.h"
#include "media/timeline_internal.h"
#include "media/timeline_video_source.h"
#include "project/project_internal.h"
#include "support/cancellation.h"
#include "support/geometry.h"
#include "support/media_time.h"

namespace huxerui::avkit {
namespace {

using namespace media;
using detail::Add;
using detail::Before;
using detail::CheckCancelled;
using detail::ExactTicks;

TimeRange RangeOf(const MediaPresentationRange& range) { return {range.start, range.end}; }

bool Contains(TimeRange range, MediaTimestamp time) {
  return !Before(time, range.start) && Before(time, range.end);
}

} // namespace

AssetSource InspectTimelineMovie(const File& file) {
  const auto movie = ImportMovie(file);
  const auto& desc = movie.video.descriptions.front();
  auto width = desc.visible ? desc.visible->width : desc.coded_width.value_or(0);
  auto height = desc.visible ? desc.visible->height : desc.coded_height.value_or(0);
  if (const auto& aspect = desc.pixel_aspect_ratio; aspect && aspect->height) {
    const auto oriented = std::llround(double(width) * aspect->width / aspect->height);
    if (oriented > 0 && oriented <= std::numeric_limits<std::uint32_t>::max()) width = static_cast<std::uint32_t>(oriented);
  }
  if (movie.video.rotation == VideoRotation::Clockwise90 || movie.video.rotation == VideoRotation::Clockwise270)
    std::swap(width, height);
  const auto size = width && height ? std::optional{PixelSize{width, height}} : std::nullopt;
  AssetSource result{movie.file, {{movie.video.id, TrackKind::Video, RangeOf(movie.video_range), size}}};
  if (movie.HasAudio()) result.tracks.push_back({movie.audio.id, TrackKind::Audio, RangeOf(movie.audio_range)});
  return result;
}

AssetSource InspectTimelineAudio(const File& file) {
  const auto movie = ImportMovieAudio(file);
  return {movie.file, {{movie.audio.id, TrackKind::Audio, RangeOf(movie.audio_range)}}};
}

ResourceRef ProjectEdit::Import(const File& file, TrackKind kind, ResourceRef resource, MediaTimestamp image_duration) {
  if (kind == TrackKind::Video) return Import(InspectTimelineVisual(file, image_duration), std::move(resource));
  if (kind == TrackKind::Audio) return Import(InspectTimelineAudio(file), std::move(resource));
  throw std::invalid_argument("Media import requires a video or audio track kind");
}

Project CreateTemplateProject(const ResourceInputs& resources, const ResourceRef& reference,
                              std::vector<AssetSource> assets) {
  const auto recipe = OpenEditTemplate(resources, reference);
  const auto& catalog = *detail::ResourceAccess::Catalog(resources);
  Project project(recipe.canvas_size, resources);
  EditTemplateInputs inputs;
  project.Edit([&](ProjectEdit& edit) {
    for (auto& asset : assets) inputs.ordered_assets.push_back(edit.Import(std::move(asset)));
    for (const auto& slot : recipe.resource_slots) {
      if (const auto registered = catalog.FindMedia(slot.resource)) {
        inputs.bindings.push_back({slot.slot, edit.Import(*registered, slot.resource)});
        continue;
      }
      const auto file = catalog.FindLocalFile(slot.resource);
      if (!file) throw std::invalid_argument("A template media slot needs a local file: " + slot.resource.key);
      const auto visual = std::ranges::any_of(recipe.resource_slots, [&](const TemplateResourceSlot& other) {
        return other.resource == slot.resource && other.kind == TrackKind::Video;
      });
      auto asset = visual ? InspectTimelineVisual(*file) : InspectTimelineAudio(*file);
      inputs.bindings.push_back({slot.slot, edit.Import(std::move(asset), slot.resource)});
    }
  });
  const auto plan = PlanEditTemplate(project, recipe, inputs);
  return Project::FromSnapshot(*ApplyEditTemplate(project, plan));
}

void detail::ValidateMediaTrack(std::uint32_t track_id, TimeRange trim, const MovieAsset& movie, TrackKind kind) {
  const auto& track = kind == TrackKind::Video ? movie.video : movie.audio;
  const auto& available = kind == TrackKind::Video ? movie.video_range : movie.audio_range;
  if (track_id != track.id || Before(trim.start, available.start) || Before(available.end, trim.end))
    throw std::runtime_error("Relink timeline source with changed tracks or duration: " + movie.file.Path());
}

struct TimelineSampler::Impl {
  Impl(std::shared_ptr<const ProjectSnapshot> snapshot, CodecPolicy selection,
       OnCodecFallback fallback, std::optional<render::ImageInfo> target,
       std::shared_ptr<render::RenderBackend> backend)
      : project(std::move(snapshot)), policy(selection), report(std::move(fallback)),
        device(std::move(backend)),
        scene(project ? detail::ResourceAccess::Catalog(*project) : nullptr),
        output(target) {
    if (!project) throw std::invalid_argument("Timeline sampling requires a project revision");
    detail::ValidateProject(*project);
    if (device) scene.Root().assign<detail::SceneRenderDevice>(*device);
    scene.Root().assign<detail::TimelineServices>(video, audio,
        [this](const ResourceRef& asset) -> const MovieAsset& { return Movie(asset); });
    detail::InstallTimelineSystems(scene);
    range = project->Range();
    bool has_audio = false;
    for (const auto& track : project->tracks) {
      for (const auto& clip : track.clips) {
        const auto& source = clip.placement.source;
        const auto& asset = detail::FindAsset(*project, source.asset);
        if (asset.still_image) {
          if (!asset.file.IsFile()) throw std::runtime_error("Missing timeline asset: " + asset.file.Path());
          continue;
        }
        const auto& movie = Movie(source.asset);
        detail::ValidateMediaTrack(source.track, source.range, movie, track.kind);
        if (track.kind != TrackKind::Audio) continue;
        if (!has_audio) {
          pcm = movie.pcm;
          has_audio = true;
        }
        pcm.sample_rate = std::max(pcm.sample_rate, movie.pcm.sample_rate);
        if (movie.pcm.ChannelCount() > pcm.ChannelCount()) pcm.channel_layout = movie.pcm.channel_layout;
      }
    }
    detail::ProjectTimeline(scene, *project);
  }

  const MovieAsset& Movie(const ResourceRef& resource) {
    const auto found = movies.find(resource);
    if (found != movies.end()) return found->second;
    const auto asset = detail::SceneCatalog(scene.Root()).FindMedia(resource);
    if (!asset) throw std::invalid_argument("Unknown media resource: " + resource.key);
    const auto& file = asset->file;
    if (!file.IsFile()) throw std::runtime_error("Missing timeline asset: " + file.Path());
    const bool video = std::ranges::any_of(asset->tracks, [](const auto& track) { return track.kind == TrackKind::Video; });
    return movies.emplace(resource, video ? ImportMovie(file) : ImportMovieAudio(file)).first->second;
  }

  TimelineFrame SampleVideo(MediaTimestamp at, std::stop_token stop,
                            std::optional<std::chrono::milliseconds> analysis_wait,
                            std::optional<MediaTimestamp> continuous_step,
                            std::vector<detail::TargetLayoutEntry>* layouts, bool realtime) {
    last_video_plan.reset();
    CheckCancelled(stop);
    if (!Contains(range, at)) throw std::out_of_range("Sample time is outside the project interval");
    const auto target = output.value_or(render::ImageInfo{project->canvas_size, render::PixelFormat::Bgra8Unorm});
    TimelineFrame frame{.pts = at};
    auto root = scene.Root();
    root.assign<detail::VideoEvaluationOptions>(stop, analysis_wait, realtime);
    struct ReleaseSamples {
      entityx::EntityManager& entities;
      entityx::Entity root;

      ~ReleaseSamples() {
        root.remove<detail::VideoEvaluationOptions>();
        detail::ClearComponents<detail::VideoFrameRef, detail::PrimaryTrackedPerson>(entities);
      }
    } release{entities, root};
    frame.plan = scene.Evaluate({at, target, continuous_step},
        stop, layouts);
    last_video_plan = frame.plan;
    last_video_time = at;
    return frame;
  }

  TimelineFrame RecomposeVideo(const TimelineFrame& frame, std::optional<EditTarget> target, Affine2D delta,
                               std::vector<detail::TargetLayoutEntry>* layouts, std::stop_token stop,
                               bool refresh_visuals) {
    if (!frame.plan || frame.plan != last_video_plan.lock() || frame.pts != last_video_time)
      throw std::invalid_argument("Recomposition requires the most recently sampled video frame");
    if (!detail::IsInvertible(delta))
      throw std::invalid_argument("Recomposition requires an invertible finite transform");
    entityx::Entity entity;
    if (target && !delta.IsIdentity()) {
      const auto find_entity = [&]<class Id>(Id id) {
        for (auto layer : entities.entities_with_components<Id>()) {
          if (*layer.template component<Id>() == id) return layer;
        }
        return entityx::Entity{};
      };
      const auto clip = target->AsClip();
      entity = clip ? find_entity(*clip) : find_entity(*target->AsOverlay());
    }
    if (refresh_visuals) {
      auto root = scene.Root();
      root.assign<detail::VideoEvaluationOptions>(stop);
      struct Release {
        entityx::Entity root;

        ~Release() { root.remove<detail::VideoEvaluationOptions>(); }
      } release{root};
      scene.RunPhase(SceneSystemPhase::ResolveVisuals, stop);
      auto plan = scene.Compile(entity, delta, layouts, stop);
      last_video_plan = plan;
      return {frame.pts, std::move(plan)};
    }
    if (!entity && !layouts) return frame;
    return {frame.pts, scene.Compile(entity, delta, layouts, stop)};
  }

  AudioFrame SampleAudio(MediaTimestamp at, std::uint32_t count, std::stop_token stop) {
    if (!count || !Contains(range, at) || Before(range.end, Add(at, {count, pcm.sample_rate})))
      throw std::out_of_range("Sample interval is outside the project audio range");
    try {
      return detail::EvaluateAudioBlock(scene, at, count, pcm, stop);
    } catch (...) {
      audio.Reset();
      throw;
    }
  }

  bool PrepareVideo(TimeRange lookahead, bool seek, std::stop_token stop = {}) {
    auto root = scene.Root();
    struct Release {
      entityx::Entity root;

      ~Release() { root.remove<detail::VideoPrerollRequest>(); }
    };
    const auto request = root.assign<detail::VideoPrerollRequest>(lookahead, seek, false, stop);
    const Release release{root};
    scene.RunPhase(SceneSystemPhase::ResolveTiming, stop);
    scene.RunPhase(SceneSystemPhase::Preroll, stop);
    return request->ready;
  }

  void Reset(std::optional<MediaTimestamp> seek, std::optional<MediaTimestamp> preroll_end = {}) {
    last_video_plan.reset();
    detail::ClearComponents<render::BackgroundReplacementSample, detail::DepthOcclusionSample,
                            render::MaskTransitionSample>(entities);
    if (seek) PrepareVideo({*seek, preroll_end.value_or(*seek)}, true);
    else video.Reset({}, {}, scene.Events());
    audio.Reset();
  }

  std::shared_ptr<const ProjectSnapshot> project;
  CodecPolicy policy;
  OnCodecFallback report;
  TimeRange range;
  AudioFormat pcm{48000, AudioSampleFormat::S16, AudioPacking::Interleaved, AudioChannelLayout::Mono};
  std::map<ResourceRef, MovieAsset> movies;
  std::shared_ptr<render::RenderBackend> device;
  detail::TimelineVideoSource video{policy, report, device.get()};
  detail::TimelineAudioSource audio{policy, report};
  RenderScene scene;
  entityx::EntityManager& entities = scene.Entities();
  SceneModule module;
  std::optional<render::ImageInfo> output;
  std::weak_ptr<const render::RenderPlan> last_video_plan;
  MediaTimestamp last_video_time;
};

TimelineSampler::TimelineSampler(std::shared_ptr<const ProjectSnapshot> project,
                                 TimelineSamplingOptions options, std::optional<render::ImageInfo> target)
    : TimelineSampler(std::move(project), std::move(options), target, {}) {}

TimelineSampler::TimelineSampler(std::shared_ptr<const ProjectSnapshot> project,
    TimelineSamplingOptions options, std::optional<render::ImageInfo> target, std::shared_ptr<render::RenderBackend> device)
    : impl_(std::make_unique<Impl>(std::move(project), options.policy,
          std::move(options.on_fallback), target, std::move(device))) {
  impl_->module = std::move(options.module);
  if (impl_->module) impl_->module(impl_->scene);
}

TimelineSampler::~TimelineSampler() = default;

std::unique_ptr<TimelineSampler> detail::TimelineSamplerAccess::Open(std::shared_ptr<const ProjectSnapshot> project,
    TimelineSamplingOptions options, std::shared_ptr<render::RenderBackend> device,
    render::ImageInfo target) {
  return std::unique_ptr<TimelineSampler>(new TimelineSampler(std::move(project),
      std::move(options), target, std::move(device)));
}

bool TimelineSampler::ApplyProject(std::shared_ptr<const ProjectSnapshot> project) {
  if (!impl_->module && detail::ResourceAccess::Catalog(*impl_->project) == detail::ResourceAccess::Catalog(*project)) {
    detail::ValidateProject(*project);
    if (detail::UpdateTimelineVisuals(impl_->scene, *impl_->project, *project)) {
      impl_->project = std::move(project);
      return true;
    }
  }
  auto replacement = std::make_unique<Impl>(std::move(project), impl_->policy, impl_->report, impl_->output, impl_->device);
  replacement->module = impl_->module;
  if (replacement->module) replacement->module(replacement->scene);
  replacement->scene.ReuseResourceCaches(impl_->scene);
  impl_ = std::move(replacement);
  return false;
}

TimelineFrame TimelineSampler::SampleVideo(MediaTimestamp at, std::stop_token stop) {
  return SampleVideo(at, stop, {}, {});
}

TimelineFrame TimelineSampler::SampleVideo(MediaTimestamp at, std::stop_token stop,
    std::optional<std::chrono::milliseconds> analysis_wait, std::optional<MediaTimestamp> continuous_step,
    std::vector<detail::TargetLayoutEntry>* layouts, bool realtime) {
  try {
    return impl_->SampleVideo(at, stop, analysis_wait, continuous_step, layouts, realtime);
  } catch (const std::system_error& error) {
    if (error.code() == std::errc::operation_canceled) impl_->Reset(std::nullopt);
    throw;
  }
}

TimelineFrame detail::TimelineSamplerAccess::SampleVideo(TimelineSampler& sampler, MediaTimestamp at,
    std::stop_token stop, std::optional<MediaTimestamp> continuous_step) {
  return sampler.SampleVideo(at, stop, {}, continuous_step);
}

TimelineFrame TimelineSampler::RecomposeVideo(const TimelineFrame& frame, std::optional<EditTarget> target, Affine2D delta,
    std::vector<detail::TargetLayoutEntry>* layouts, std::stop_token stop, bool refresh_visuals) {
  return impl_->RecomposeVideo(frame, target, delta, layouts, stop, refresh_visuals);
}

void TimelineSampler::PrerollVideoEntries(TimeRange lookahead, std::stop_token stop) {
  CheckCancelled(stop);
  const auto range = impl_->range;
  if (!Contains(range, lookahead.start) || !Before(lookahead.start, lookahead.end) || Before(range.end, lookahead.end))
    throw std::out_of_range("Video preroll interval is outside the project interval");
  impl_->PrepareVideo(lookahead, false, stop);
}

AudioFormat TimelineSampler::PcmFormat() const { return impl_->pcm; }

AudioFrame TimelineSampler::SampleAudio(MediaTimestamp start, std::uint32_t samples, std::stop_token stop) {
  return impl_->SampleAudio(start, samples, stop);
}

void TimelineSampler::Seek(MediaTimestamp at) { Seek(at, {}); }

void TimelineSampler::Seek(MediaTimestamp at, std::optional<MediaTimestamp> preroll_end) {
  if (!Contains(impl_->range, at)) throw std::out_of_range("Seek time is outside the project interval");
  if (preroll_end && (!Before(at, *preroll_end) || Before(impl_->range.end, *preroll_end)))
    throw std::out_of_range("Seek lookahead end is outside the remaining project interval");
  impl_->Reset(at, preroll_end);
}

} // namespace huxerui::avkit
