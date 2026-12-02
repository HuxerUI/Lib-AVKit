#include <huxerui/avkit/timeline.h>
#include <huxerui/bitmap.h>

#include "media/timeline_internal.h"
#include "render/bgfx/backend.h"
#include "render/render_iteration.h"
#include "render/target_layout.h"
#include "support/geometry.h"
#include "support/media_time.h"
#include "support/cancellation.h"

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <exception>
#include <mutex>
#include <stdexcept>
#include <thread>
#include <utility>

#if defined(__APPLE__)
#include <TargetConditionals.h>
#endif

namespace huxerui::avkit {

#if !defined(__APPLE__) || !TARGET_OS_OSX
bool render::detail::RunRenderIteration(const std::function<bool()>& work) { return work(); }
#endif

namespace {

using media::MediaTimestamp;
using namespace std::chrono_literals;
using detail::CompositorAccess;
using detail::kTimelinePreviewRate;

std::optional<MediaTimestamp> LastPreviewTime(TimeRange range) {
  auto last = range.end.Rescale(kTimelinePreviewRate);
  if (!last) return {};
  if (last->Compare(range.end) >= 0) --last->ticks;
  if (last->ticks < 0) return {};
  return last;
}

MediaTimestamp PreviewTime(MediaTimestamp at, MediaTimestamp last) {
  const auto ticks = at.Rescale(kTimelinePreviewRate);
  if (!ticks) throw std::invalid_argument("Invalid preview time");
  return {std::clamp(ticks->ticks, std::int64_t{0}, last.ticks), kTimelinePreviewRate};
}

std::unique_ptr<render::PreviewTexture> OpenTexture(PixelSize size) {
  auto result = render::OpenPreviewTexture(size);
  if (!result.Succeeded()) throw std::runtime_error(result.Error().message);
  return std::move(result).Value();
}

Bitmap ThumbnailBitmap(render::Compositor& compositor, const render::Texture& picture) {
  const auto size = picture.Info().size;
  auto read = render::ReadBgfxPixels(CompositorAccess::Device(compositor), picture);
  if (!read.Succeeded()) throw std::runtime_error(read.Error().message);
  const auto source = read.Value().AsBytes();
  const auto stride = std::size_t(size.width) * 4;
  Bytes pixels(source.size());
  for (std::uint32_t y = 0; y < size.height; ++y) {
    const auto row = picture.Origin() == render::RowOrigin::BottomLeft ? size.height - 1 - y : y;
    for (std::size_t x = 0; x < stride; x += 4) {
      const auto input = row * stride + x;
      const auto output = y * stride + x;
      const auto alpha = std::to_integer<unsigned>(source[input + 3]);
      pixels[output + 3] = source[input + 3];
      for (std::size_t channel = 0; channel < 3; ++channel) {
        const auto value = std::to_integer<unsigned>(source[input + channel]);
        pixels[output + channel] = std::byte(alpha ? std::min(255U, (value * 255 + alpha / 2) / alpha) : 0);
      }
    }
  }
  return Bitmap::FromRgba8(size.width, size.height, std::move(pixels));
}

} // namespace

struct PreviewFrame::Publication {
  std::mutex mutex;
  /// The latest frame owns a single output lease until it is committed or replaced.
  std::uint64_t sequence{};
  render::PreviewFrameCommit commit;
};

bool PreviewFrame::Commit() {
  auto publication = std::exchange(publication_, {});
  if (!publication) return false;
  std::scoped_lock lock(publication->mutex);
  if (sequence != publication->sequence || !publication->commit) return false;
  publication->sequence = 0;
  std::exchange(publication->commit, {})();
  return true;
}

std::optional<EditTarget> PreviewFrame::HitTest(Point point, const std::function<bool(EditTarget)>& accepts) const {
  if (!layouts_ || !Rect{0, 0, 1, 1}.Contains(point)) return std::nullopt;
  for (auto entry = layouts_->rbegin(); entry != layouts_->rend(); ++entry) {
    const auto& layout = entry->layout;
    if (layout.local_bounds.IsEmpty()) continue;
    const auto local = layout.transform.Inverse(point);
    if (local && layout.local_bounds.Contains(*local) && (!accepts || accepts(entry->target))) return entry->target;
  }
  return std::nullopt;
}

std::optional<TargetLayout> PreviewFrame::FindLayout(EditTarget target) const {
  if (!layouts_) return std::nullopt;
  const auto entry = std::ranges::find(*layouts_, target, &detail::TargetLayoutEntry::target);
  if (entry == layouts_->end()) return std::nullopt;
  return entry->layout;
}

struct TimelinePreviewSession::Impl {
  enum class TransformMode { Absolute, Delta };

  struct TransformRequest {
    EditTarget target;
    Affine2D transform;
    TransformMode mode;
    std::uint64_t id;

    std::optional<Affine2D> ResolveDelta(const std::vector<detail::TargetLayoutEntry>& layouts) const {
      if (mode == TransformMode::Delta) return transform;
      const auto base = std::ranges::find(layouts, target, &detail::TargetLayoutEntry::target);
      if (base == layouts.end()) return std::nullopt;
      if (transform == base->layout.transform) return Affine2D{};
      return detail::Compose(transform, detail::InverseAffine(base->layout.transform));
    }
  };

  struct Request {
    std::shared_ptr<const ProjectSnapshot> project;
    MediaTimestamp at{0, 1};
    bool play{};
    std::optional<TransformRequest> transform;
    std::stop_source presentation;
  };

  struct ThumbnailWork {
    std::shared_ptr<const render::RenderPlan> plan;
    std::stop_token stop;
    Bitmap image;
    std::exception_ptr error;
    bool done{};
  };

  Impl(PixelSize size, Present on_frame, TimelinePreviewOptions options)
      : target{size, render::PixelFormat::Rgba8Unorm},
        policy(options.policy),
        module(std::move(options.module)), fallback(std::move(options.on_fallback)),
        present(std::move(on_frame)), preview(OpenTexture(size)), worker([this](std::stop_token stop) { Run(stop); }) {}

  ~Impl() { Close(); }

  void Close() {
    {
      std::scoped_lock lock(mutex);
      if (closed) return;
      closed = true;
      Interrupt();
    }
    worker.request_stop();
    changed.notify_all();
    worker.join();
  }

  void InvalidatePresentation() {
    std::scoped_lock lock(publication->mutex);
    requested.presentation.request_stop();
    publication->sequence = 0;
    publication->commit = {};
  }

  void Interrupt() {
    operation.request_stop();
    InvalidatePresentation();
  }

  void ApplyProject(std::shared_ptr<const ProjectSnapshot> project, std::optional<MediaTimestamp> at) {
    std::scoped_lock lock(mutex);
    if (closed || (requested.project == project && !at)) return;
    const bool coalesce = !requested.play && !clocked && (!at || requested.at == *at);
    requested.project = std::move(project);
    if (at) requested.at = *at;
    requested.transform.reset();
    Schedule(coalesce);
  }

  void Seek(MediaTimestamp at) {
    std::scoped_lock lock(mutex);
    if (closed) return;
    requested.at = at;
    requested.transform.reset();
    Schedule();
  }

  void Play() {
    std::scoped_lock lock(mutex);
    if (closed || requested.play) return;
    if (requested.project) {
      const auto last = LastPreviewTime(requested.project->Range());
      if (last && PreviewTime(requested.at, *last) == *last) requested.at = {0, 1};
    }
    requested.play = true;
    requested.transform.reset();
    Schedule();
  }

  void Pause() {
    std::scoped_lock lock(mutex);
    if (closed || !requested.play) return;
    requested.play = false;
    Schedule();
  }

  std::uint64_t SetTransform(EditTarget target, Affine2D transform, TransformMode mode) {
    if (!detail::IsInvertible(transform))
      throw std::invalid_argument("Preview requires an invertible finite transform");
    std::scoped_lock lock(mutex);
    if (closed || !requested.project || requested.play) return 0;
    const bool coalesce = requested.transform.has_value();
    const auto id = ++next_transform_request;
    requested.transform = TransformRequest{target, transform, mode, id};
    Schedule(coalesce);
    return id;
  }

  void ClearTransform() {
    std::scoped_lock lock(mutex);
    if (closed || !requested.transform) return;
    requested.transform.reset();
    Schedule();
  }

  // Transport methods update the same desired state under the mutex before replacing pending work.
  void Schedule(bool coalesce = false) {
    if (!requested.project) return;
    const bool seeks_in_playback = clocked && requested.play && requested.project == active;
    if ((!seeks_in_playback && !coalesce) || operation.stop_requested()) {
      operation.request_stop();
      operation = std::stop_source{};
    }
    InvalidatePresentation();
    requested.presentation = std::stop_source{};
    pending = requested;
    status = {requested.at, requested.play, false, {}};
    changed.notify_all();
  }

  void Suspend() {
    std::unique_lock lock(mutex);
    if (closed) return;
    ++suspensions;
    Interrupt();
    changed.notify_all();
    changed.wait(lock, [&] { return released || closed; });
  }

  void Resume() {
    std::scoped_lock lock(mutex);
    if (closed || !suspensions || --suspensions) return;
    if (requested.project) Schedule();
    else changed.notify_all();
  }

  Bitmap DrawThumbnail(std::shared_ptr<const render::RenderPlan> plan, std::stop_token stop) {
    auto work = std::make_shared<ThumbnailWork>(ThumbnailWork{std::move(plan), stop});
    std::unique_lock lock(mutex);
    changed.wait(lock, stop, [&] { return closed || !thumbnail; });
    detail::CheckCancelled(stop);
    if (closed) throw std::runtime_error("Thumbnail preview session closed");
    if (!status.error.empty() && !pending) throw std::runtime_error(status.error);
    thumbnail = work;
    changed.notify_all();
    changed.wait(lock, stop, [&] { return closed || work->done || (!status.error.empty() && !pending); });
    if (thumbnail == work) thumbnail.reset();
    changed.notify_all();
    detail::CheckCancelled(stop);
    if (closed) throw std::runtime_error("Thumbnail preview session closed");
    if (!work->done) throw std::runtime_error(status.error);
    if (work->error) std::rethrow_exception(work->error);
    return std::move(work->image);
  }

  bool RenderThumbnail(render::Compositor& renderer, std::unique_ptr<render::Compositor>& compositor,
                       std::optional<render::ImageInfo>& extent, std::optional<std::chrono::milliseconds> slack) {
    const auto now = std::chrono::steady_clock::now();
    std::shared_ptr<ThumbnailWork> work;
    {
      std::scoped_lock lock(mutex);
      if (!thumbnail || pending || suspensions || closed ||
          (slack && (*slack < thumbnail_cost + 6ms || now < next_thumbnail))) return false;
      work = std::exchange(thumbnail, {});
      changed.notify_all();
    }
    Bitmap image;
    std::exception_ptr error;
    try {
      detail::CheckCancelled(work->stop);
      if (!compositor || extent != work->plan->target) {
        compositor = CompositorAccess::ShareDevice(renderer, work->plan->target);
        extent = work->plan->target;
      }
      image = ThumbnailBitmap(*compositor, compositor->Draw(*work->plan));
    } catch (...) {
      error = std::current_exception();
    }
    std::scoped_lock lock(mutex);
    if (!error && !work->stop.stop_requested()) {
      thumbnail_cost = std::max(10ms, std::chrono::ceil<std::chrono::milliseconds>(std::chrono::steady_clock::now() - now));
      next_thumbnail = now + 100ms;
    }
    work->image = std::move(image);
    work->error = std::move(error);
    work->done = true;
    changed.notify_all();
    return true;
  }

  void Run(std::stop_token stop) {
    render::detail::RunRenderIteration([&] {
      std::unique_ptr<render::Compositor> renderer;
      std::unique_ptr<render::Compositor> thumbnail_renderer;
      std::optional<render::ImageInfo> thumbnail_extent;
      std::unique_ptr<TimelineSampler> timeline;
      std::shared_ptr<const ProjectSnapshot> installed;
      std::optional<TimelineFrame> retained;
      std::vector<detail::TargetLayoutEntry> retained_layouts;
      while (render::detail::RunRenderIteration([&] {
        std::unique_lock lock(mutex);
        if (!changed.wait(lock, stop, [&] { return suspensions || pending || (renderer && thumbnail); }) ||
            stop.stop_requested()) return false;
        if (suspensions) {
          lock.unlock();
          retained.reset();
          timeline.reset();
          installed.reset();
          thumbnail_renderer.reset();
          renderer.reset();
          lock.lock();
          released = true;
          changed.notify_all();
          return changed.wait(lock, stop, [&] { return !suspensions; });
        }
        if (!pending) {
          lock.unlock();
          RenderThumbnail(*renderer, thumbnail_renderer, thumbnail_extent, {});
          return true;
        }
        auto request = std::move(*pending);
        pending.reset();
        const auto token = operation.get_token();
        active = request.project;
        clocked = request.play;
        released = false;
        lock.unlock();

        try {
          const auto range = request.project->Range();
          const auto last = LastPreviewTime(range);
          if (!last) throw std::invalid_argument("Preview needs a nonempty project interval");
          detail::CheckCancelled(token);
          const auto at = PreviewTime(request.at, *last);
          if (!renderer) renderer = render::Compositor::Open(target, token);
          detail::CheckCancelled(token);
          if (!renderer) throw std::runtime_error("Cannot open the preview renderer");
          bool refresh_visuals = false;
          if (!timeline) {
            timeline = TimelineSampler::Open(request.project, *renderer,
                {.module = module, .policy = policy, .on_fallback = fallback});
            installed = request.project;
          } else if (installed != request.project) {
            refresh_visuals = timeline->ApplyProject(request.project);
            installed = request.project;
            if (!refresh_visuals) retained.reset();
          }

          const auto sample = [&](MediaTimestamp time, std::vector<detail::TargetLayoutEntry>& layouts,
                                  std::optional<MediaTimestamp> step = {}, bool realtime = false) {
            return timeline->SampleVideo(time, token, 12ms, step, &layouts, realtime);
          };
          std::vector<detail::TargetLayoutEntry> layouts;
          std::optional<MediaTimestamp> previous;
          const auto draw = [&](MediaTimestamp time, bool realtime) {
            const auto step = previous && previous->Compare(time) == -1 ?
                std::optional{detail::Difference(time, *previous)} : std::nullopt;
            previous = time;
            const auto frame = sample(time, layouts, step, realtime);
            return CompositorAccess::Draw(*renderer, *frame.plan, layouts);
          };
          const auto publish = [&](const render::Texture& image, MediaTimestamp time, bool playing) {
            const auto present_stop = request.presentation.get_token();
            if (token.stop_requested() || present_stop.stop_requested()) return;
            auto prepared = CompositorAccess::PreparePreview(*renderer, *preview, image);
            if (!prepared.Succeeded()) throw std::runtime_error(prepared.Error().message);
            auto commit = std::move(prepared).Value();
            if (!commit) throw std::runtime_error("Managed preview requires deferred texture publication");
            PreviewFrame frame;
            {
              std::scoped_lock guard(mutex);
              if (token.stop_requested() || present_stop.stop_requested()) return;
              std::scoped_lock gate(publication->mutex);
              frame.sequence = ++sequence;
              publication->sequence = frame.sequence;
              publication->commit = std::move(commit);
              status = {time, playing, true, {}};
              requested.at = time;
              requested.play = playing;
            }
            frame.texture = preview->Texture();
            frame.project = request.project;
            frame.pts = time;
            frame.playing = playing;
            frame.texture_size = target.size;
            if (request.transform) frame.transform_request = request.transform->id;
            frame.publication_ = publication;
            if (!layouts.empty())
              frame.layouts_ = std::make_shared<const std::vector<detail::TargetLayoutEntry>>(std::move(layouts));
            present(std::move(frame));
          };

          if (request.play && at.Compare(*last) == -1) {
            retained.reset();
            timeline->Seek(at);
            const auto seek = [&]() -> std::optional<MediaTimestamp> {
              std::scoped_lock guard(mutex);
              if (token.stop_requested() || !pending || !pending->play ||
                  pending->project != request.project) return std::nullopt;
              request = std::move(*pending);
              pending.reset();
              previous.reset();
              return PreviewTime(request.at, *last);
            };
            detail::TimelineSamplerAccess::PlayClocked(*timeline, range, at, seek, token,
                [&](MediaTimestamp time) { return draw(time, true); },
                [&](const render::Texture& image, MediaTimestamp time) { publish(image, time, true); },
                render::detail::RunRenderIteration, [&](std::chrono::milliseconds slack) {
                  return RenderThumbnail(*renderer, thumbnail_renderer, thumbnail_extent, slack);
                });
            if (!token.stop_requested()) publish(draw(*last, false), *last, false);
          } else {
            if (!retained || retained->pts != at) {
              timeline->Seek(at);
              retained = sample(at, retained_layouts);
            } else if (refresh_visuals) {
              retained_layouts.clear();
              retained = timeline->RecomposeVideo(*retained, {}, {}, &retained_layouts, token, true);
            }
            auto frame = *retained;
            const auto delta = request.transform ? request.transform->ResolveDelta(retained_layouts) : std::nullopt;
            if (delta) {
              frame = timeline->RecomposeVideo(frame, request.transform->target, *delta, &layouts, token);
            } else {
              request.transform.reset();
              layouts = retained_layouts;
            }
            if (!token.stop_requested()) publish(CompositorAccess::Draw(*renderer, *frame.plan, layouts), at, false);
          }
        } catch (const std::exception& error) {
          retained.reset();
          std::scoped_lock guard(mutex);
          if (!token.stop_requested() && !request.presentation.stop_requested()) {
            requested.play = false;
            status = {request.at, false, false, error.what()};
            changed.notify_all();
          }
        }
        {
          std::scoped_lock guard(mutex);
          clocked = false;
        }
        return true;
      })) {}
      preview->Finish();
      return false;
    });
  }

  render::ImageInfo target;
  CodecPolicy policy;
  SceneModule module;
  OnCodecFallback fallback;
  Present present;
  std::unique_ptr<render::PreviewTexture> preview;
  mutable std::mutex mutex;
  std::condition_variable_any changed;
  Request requested;
  std::optional<Request> pending;
  std::shared_ptr<ThumbnailWork> thumbnail;
  std::chrono::milliseconds thumbnail_cost{20};
  std::chrono::steady_clock::time_point next_thumbnail;
  std::shared_ptr<const ProjectSnapshot> active;
  std::stop_source operation;
  TimelinePreviewStatus status;
  std::shared_ptr<PreviewFrame::Publication> publication = std::make_shared<PreviewFrame::Publication>();
  std::uint64_t sequence{};
  std::uint64_t next_transform_request{};
  unsigned suspensions{};
  bool closed{}, clocked{}, released{};
  std::jthread worker;
};

TimelinePreviewSession::TimelinePreviewSession(std::shared_ptr<const ProjectSnapshot> project, PixelSize texture_size,
                                               Present present, TimelinePreviewOptions options) {
  if (!project || !present) throw std::invalid_argument("Preview needs a project and a frame observer");
  const auto start = options.start;
  if (!start.timescale) throw std::invalid_argument("Invalid initial preview time");
  impl_ = std::make_unique<Impl>(texture_size, std::move(present), std::move(options));
  impl_->ApplyProject(std::move(project), start);
}

TimelinePreviewSession::~TimelinePreviewSession() = default;

Bitmap TimelinePreviewSession::DrawThumbnail(std::shared_ptr<const render::RenderPlan> plan, std::stop_token stop) {
  return impl_->DrawThumbnail(std::move(plan), stop);
}

void TimelinePreviewSession::ApplyProject(std::shared_ptr<const ProjectSnapshot> project, std::optional<MediaTimestamp> at) {
  if (!project) throw std::invalid_argument("Preview needs a project");
  if (at && !at->timescale) throw std::invalid_argument("Invalid initial preview time");
  impl_->ApplyProject(std::move(project), at);
}

void TimelinePreviewSession::Seek(MediaTimestamp at) {
  if (!at.timescale) throw std::invalid_argument("Invalid preview time");
  impl_->Seek(at);
}

void TimelinePreviewSession::Play() { impl_->Play(); }

void TimelinePreviewSession::Pause() { impl_->Pause(); }

std::uint64_t TimelinePreviewSession::SetTransform(EditTarget target, Affine2D transform) {
  return impl_->SetTransform(target, transform, Impl::TransformMode::Absolute);
}

std::uint64_t TimelinePreviewSession::SetTransformDelta(EditTarget target, Affine2D delta) {
  return impl_->SetTransform(target, delta, Impl::TransformMode::Delta);
}

void TimelinePreviewSession::ClearTransform() { impl_->ClearTransform(); }

TimelinePreviewStatus TimelinePreviewSession::Status() const {
  std::scoped_lock lock(impl_->mutex);
  auto status = impl_->status;
  status.closed = impl_->closed;
  return status;
}

void TimelinePreviewSession::Close() { impl_->Close(); }

void TimelinePreviewSession::Suspend() { impl_->Suspend(); }

void TimelinePreviewSession::Resume() { impl_->Resume(); }

} // namespace huxerui::avkit
