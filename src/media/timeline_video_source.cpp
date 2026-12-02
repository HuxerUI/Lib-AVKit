#include "timeline_video_source.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <condition_variable>
#include <deque>
#include <map>
#include <mutex>
#include <thread>

#include "ecs/scene_events.h"
#include "media/timeline_internal.h"
#include "media/video_texture.h"
#include "support/cancellation.h"
#include "support/geometry.h"
#include "support/media_time.h"
#include "support/video_geometry.h"

namespace huxerui::avkit::detail {
namespace {

using namespace media;

TimeRange RangeOf(const MediaPresentationRange& range) { return {range.start, range.end}; }

bool Contains(TimeRange range, MediaTimestamp time) {
  return !Before(time, range.start) && Before(time, range.end);
}

constexpr std::size_t kVideoCacheByteLimit = 64 * 1024 * 1024;

MediaTimestamp PreviewGridAtOrAfter(MediaTimestamp time) {
  const auto floor = FloorOnGrid(time, kTimelinePreviewRate);
  return Before(floor, time) ? Add(floor, {1, kTimelinePreviewRate}) : floor;
}

#if defined(__ANDROID__)
std::optional<VideoFrame> CopyOpaquePicture(const VideoFrame& picture) {
  auto coded = picture;
  const auto width = coded.format.width, height = coded.format.height;
  coded.format.visible = {0, 0, width, height};
  coded.format.rotation = VideoRotation::None;
  coded.format.aspect_width = coded.format.aspect_height = 1;
  // Lib-Media publishes an independent GLES image, releasing the decoder's image slot.
  auto texture = MakeExternalTexture(coded, {width, height});
  if (!texture.Succeeded()) return std::nullopt;
  auto frame = MakeVideoFrame(std::move(texture).Value(), picture.format, picture.pts, picture.duration);
  if (!frame.Succeeded()) return std::nullopt;
  return std::move(frame).Value();
}
#endif

struct VideoFrameCache {
  struct Entry {
    VideoFrame picture;
    std::size_t bytes;
  };

  bool Append(VideoFrame picture, std::size_t snapshot_bytes = 0) {
    constexpr std::size_t kCpuFrameLimit = 64, kPlatformFrameLimit = 8;
    // Opaque Android pictures hold an acquired image from a four-slot reader.
    // Keep one slot available for the decoder before evicting the oldest picture.
    constexpr std::size_t kOpaqueFrameLimit = 3;
    const auto storage = picture.Storage();
    const bool cpu = storage == VideoStorage::Cpu;
    const auto platform_limit = picture.format.pixel_format == VideoPixelFormat::Opaque
        ? kOpaqueFrameLimit : kPlatformFrameLimit;
    const auto limit = cpu || snapshot_bytes ? kCpuFrameLimit : platform_limit;
    std::size_t bytes = snapshot_bytes;
    for (const auto& plane : picture.planes) {
      const auto size = plane.data.AsBytes().size();
      if (size > kVideoCacheByteLimit - bytes) {
        bytes = kVideoCacheByteLimit + 1;
        break;
      }
      bytes += size;
    }
    const auto previous_size = entries.size();
    while (!entries.empty() && (entries.back().picture.Storage() != storage || entries.size() >= limit ||
                                retained_bytes > kVideoCacheByteLimit || bytes > kVideoCacheByteLimit - retained_bytes)) {
      retained_bytes -= entries.front().bytes;
      entries.pop_front();
    }
    const bool evicted = previous_size != entries.size();
    // Own cached CPU planes so reverse playback cannot exhaust a decoder's output pool.
    // A picture larger than the byte budget is kept alone without copying it.
    if (cpu && bytes <= kVideoCacheByteLimit) {
      for (auto& plane : picture.planes) {
        const auto data = plane.data.AsBytes();
        const auto owned = std::make_shared<Bytes>(data.begin(), data.end());
        plane.data = BufferReference(*owned, owned);
      }
    }
    entries.push_back({std::move(picture), bytes});
    retained_bytes += bytes;
    return evicted;
  }

  std::deque<Entry> entries;
  std::size_t retained_bytes{};
};

struct VideoCursor {
  bool CoversReverse(MediaTimestamp source) const {
    return reverse_window && Before(reverse_window->start, source) && !Before(reverse_window->end, source);
  }

  VideoFrame* CachedReverse(MediaTimestamp source) {
    if (!CoversReverse(source)) return nullptr;
    const auto entry = std::ranges::find_if(reverse.entries, [&](const VideoFrameCache::Entry& entry) {
      const auto& picture = entry.picture;
      return Before(picture.pts, source) && !Before(Add(picture.pts, *picture.duration), source);
    });
    return entry == reverse.entries.end() ? nullptr : &entry->picture;
  }

  VideoFrame* CachedForward(MediaTimestamp source) {
    if (!forward) return nullptr;
    const auto found = std::ranges::find_if(forward->entries, [&](const VideoFrameCache::Entry& entry) {
      return Contains({entry.picture.pts, Add(entry.picture.pts, *entry.picture.duration)}, source);
    });
    return found == forward->entries.end() ? nullptr : &found->picture;
  }

  bool CanSeekForward(MediaTimestamp source) {
    return CachedForward(source) || (forward && reader && last && !Before(source, *last) &&
                                     !Before({1, 1}, Difference(source, *last)));
  }

  void ReadForward(std::stop_token stop) {
    frame = reader->ReadVideo(stop);
    if (forward && frame) forward->Append(*frame);
  }

  std::unique_ptr<MovieReader> reader;
  std::optional<VideoFrame> frame;
  std::optional<MediaTimestamp> last;
  std::optional<TimeRange> reverse_window;
  VideoFrameCache reverse;
  std::optional<VideoFrameCache> forward;
};

#if !defined(__EMSCRIPTEN__) || defined(__EMSCRIPTEN_PTHREADS__)

struct VideoPrerollJob {
  struct Result {
    VideoCursor cursor;
    std::vector<CodecFallback> fallbacks;
  };

  const MovieAsset* movie;
  MediaTimestamp trim;
  MediaTimestamp source;
  MediaTimestamp deadline;
  /// Project time corresponding to source time zero for a reverse preview window.
  std::optional<MediaTimestamp> preview_origin;
  CodecPolicy policy;
  bool reverse;
  std::stop_token caller;
  std::stop_source cancel;
  std::optional<Result> result;
};

#endif

struct VideoPlayback {
  void ClearFrame() {
    texture = {};
    pixels.reset();
    pts.reset();
  }

  VideoClipSource source;
  VideoCursor cursor;
  render::Texture texture;
  std::optional<render::ImagePixels> pixels;
  std::optional<MediaTimestamp> pts;
  Affine2D source_to_texture_uv;
  bool software_video{};
  bool current{};
};

struct VideoPrerollSlot {
  VideoPlayback* clip{};
  bool continuation{};
#if !defined(__EMSCRIPTEN__) || defined(__EMSCRIPTEN_PTHREADS__)
  std::shared_ptr<VideoPrerollJob> job;
#endif
};

} // namespace

MediaTimestamp VideoClipSource::PresentationTime(MediaTimestamp at) const {
  const auto time = SourceTime(project_range, timing, at);
  if (!clip.has_component<PagInputSlot>()) return time;
  const auto& trim = timing.trim;
  const auto timescale = movie->video.timescale.value_or(1'000'000);
  // A forward cursor includes the frame start. A reverse cursor includes its end boundary.
  if (timing.reverse && !Before(trim.start, time)) {
    auto start = FloorOnGrid(trim.start, timescale);
    ++start.ticks;
    return std::min(start, trim.end, Before);
  }
  if (!timing.reverse && !Before(time, trim.end)) {
    auto end = FloorOnGrid(trim.end, timescale);
    if (end == trim.end) --end.ticks;
    return std::max(end, trim.start, Before);
  }
  return std::clamp(time, trim.start, trim.end, Before);
}

struct TimelineVideoSource::Impl {
  Impl(CodecPolicy selection, const OnCodecFallback& fallback, render::RenderBackend* backend)
      : policy(backend ? selection : CodecPolicy::SoftwareOnly), report(fallback), device(backend) {}

  ~Impl() {
#if !defined(__EMSCRIPTEN__) || defined(__EMSCRIPTEN_PTHREADS__)
    for (auto& worker : preroll_workers) worker.request_stop();
#endif
  }

  std::unique_ptr<MovieReader> Open(const MovieAsset& movie, MediaTimestamp at, bool software_video) {
    return std::make_unique<MovieReader>(movie, TrackKind::Video, at,
                                         software_video ? CodecPolicy::SoftwareOnly : policy, report);
  }

  void SetSources(std::span<const VideoClipSource> sources, entityx::EventManager& events) {
    for (const auto& source : sources) {
      auto [entry, inserted] = pictures.try_emplace(source.clip, VideoPlayback{source});
      auto& clip = entry->second;
      if (!inserted) {
        const auto& previous = clip.source;
        const bool changed = previous.movie != source.movie || previous.track != source.track ||
                             previous.timing != source.timing;
        const bool entry_changed = changed || previous.project_range != source.project_range ||
                                   previous.visibility.range.start != source.visibility.range.start;
        if (entry_changed) {
          if (auto slot = FindPreroll(&clip); slot != prerolls.end()) CancelPreroll(*slot);
        }
        if (changed) {
          clip.ClearFrame();
          clip.cursor = {};
          clip.software_video = false;
          events.emit(VideoSourceInvalidatedEvent{source.clip, true});
        }
        clip.source = source;
      }
      clip.current = true;
    }
    for (auto entry = pictures.begin(); entry != pictures.end();) {
      auto& clip = entry->second;
      if (std::exchange(clip.current, false)) { ++entry; continue; }
      if (auto slot = FindPreroll(&clip); slot != prerolls.end()) CancelPreroll(*slot);
      events.emit(VideoSourceInvalidatedEvent{entry->first, true});
      entry = pictures.erase(entry);
    }
    CollectPreroll();
  }

  void PrepareFrame(MediaTimestamp at, entityx::EventManager& events) {
    for (auto& slot : prerolls) {
      if (slot.clip && (slot.continuation ? !NeedsPicture(*slot.clip, at) : !Before(at, PictureStart(*slot.clip))))
        CancelPreroll(slot);
    }
    for (auto& [entity, clip] : pictures) {
      clip.ClearFrame();
      if (!NeedsPicture(clip, at) && (clip.cursor.reader || clip.cursor.reverse_window) &&
          FindPreroll(&clip) == prerolls.end()) {
        clip.cursor = {};
        events.emit(VideoSourceInvalidatedEvent{entity});
      }
    }
  }

  const VideoFrame* Sample(entityx::Entity entity, MediaTimestamp source, PixelSize target, std::stop_token stop) {
    const auto entry = pictures.find(entity);
    if (entry == pictures.end()) return nullptr;
    auto& clip = entry->second;
    auto* picture = Picture(clip, source, stop);
    if (!picture) return nullptr;
    const VideoTextureOptions options{target.width, target.height};
    const auto set_uv = [&](Affine2D uv) {
      if (!IsFinite(uv)) throw std::invalid_argument("Invalid prepared video UV mapping");
      clip.source_to_texture_uv = uv;
    };
    if (picture->Storage() == VideoStorage::Platform) {
      if (!device) throw std::runtime_error("The software decoder must deliver CPU-accessible video frames");
      auto imported = ImportVideoTexture(*device, *picture, options);
      if (imported.Succeeded()) {
        auto prepared = std::move(imported).Value();
        if (!prepared.texture || !prepared.texture.Info().size.width || !prepared.texture.Info().size.height)
          throw std::runtime_error("The imported video texture is empty");
        set_uv(prepared.source_to_texture_uv);
        clip.texture = std::move(prepared.texture);
        clip.pts = picture->pts;
        return picture;
      }
      if (imported.Error().code != render::RenderErrorCode::Unsupported)
        throw std::runtime_error(imported.Error().message);
      picture = RetryPicture(clip, *picture, PlatformVideoImportError(imported.Error().message), stop);
    }
    auto pixels = FitCpuVideoFrame(*picture, options);
    if (!pixels.Succeeded()) throw std::runtime_error(pixels.Error().message);
    set_uv(FitVideoTexture(picture->format, options).SourceToTextureUv(options));
    clip.pixels = std::move(pixels).Value();
    clip.pts = picture->pts;
    return picture;
  }

  MediaTimestamp PictureStart(const VideoPlayback& clip) const { return clip.source.visibility.range.start; }

  MediaTimestamp EntrySource(const VideoPlayback& clip) const {
    return clip.source.PresentationTime(PictureStart(clip));
  }

  VideoFrame* CachedEntry(VideoPlayback& clip) const {
    const auto source = EntrySource(clip);
    return clip.source.timing.reverse ? clip.cursor.CachedReverse(source) : clip.cursor.CachedForward(source);
  }

  bool NeedsPicture(const VideoPlayback& clip, MediaTimestamp at) const {
    return Contains(clip.source.visibility.range, at);
  }

  VideoFrame* Picture(VideoPlayback& clip, MediaTimestamp source, std::stop_token stop) {
    if (clip.source.timing.reverse) return ReversePicture(clip, source, stop);
    auto& cursor = clip.cursor;
    if (auto* cached = cursor.CachedForward(source)) return cached;
    if (!cursor.reader || (cursor.last && Before(source, *cursor.last))) {
      cursor = {};
      cursor.reader = Open(*clip.source.movie, source, clip.software_video);
      cursor.ReadForward(stop);
    }
    cursor.last = source;
    while (cursor.frame && !Before(source, Add(cursor.frame->pts, *cursor.frame->duration)))
      cursor.ReadForward(stop);
    return cursor.frame && !Before(source, cursor.frame->pts) ? &*cursor.frame : nullptr;
  }

  VideoCursor ReadReverseWindow(const MovieAsset& movie, MediaTimestamp trim, MediaTimestamp source,
                                CodecPolicy video_policy, const OnCodecFallback& on_fallback, std::stop_token stop,
                                std::optional<MediaTimestamp> preview_origin = {}) {
    VideoCursor cursor;
    MediaTimestamp window{1, 4};
#if defined(__ANDROID__)
    const auto& description = movie.video.descriptions.front();
    // Enlarge the window only when enough independent GPU images fit in the cache.
    const auto coded_bytes = std::uint64_t(*description.coded_width) * *description.coded_height * 4;
    bool snapshot = video_policy == CodecPolicy::Auto && coded_bytes <= kVideoCacheByteLimit / 8;
    if (snapshot) window = {preview_origin ? 2 : 1, 1};
#endif
    const auto earliest = Difference(source, window);
    auto begin = std::max(trim, earliest, Before);
    // The window retains its frames independently of the decoder that fills it.
    MovieReader reader(movie, TrackKind::Video, begin, video_policy, on_fallback);
    bool evicted = false;
    while (auto picture = reader.ReadVideoInternal(stop, trim)) {
      if (!Before(picture->pts, source)) break;
      const auto end = Add(picture->pts, *picture->duration);
      if (preview_origin) {
        const auto first_sample = PreviewGridAtOrAfter(Difference(*preview_origin, end));
        if (!Before(first_sample, Difference(*preview_origin, picture->pts))) continue;
      }
      std::size_t snapshot_bytes = 0;
#if defined(__ANDROID__)
      if (snapshot && picture->Storage() == VideoStorage::Platform) {
        const auto bytes = std::uint64_t(picture->format.width) * picture->format.height * 4;
        if (auto copied = CopyOpaquePicture(*picture)) {
          picture = std::move(copied);
          snapshot_bytes = static_cast<std::size_t>(bytes);
        } else {
          snapshot = false;
        }
      }
#endif
      if (cursor.reverse.Append(std::move(*picture), snapshot_bytes)) evicted = true;
      if (!Before(end, source)) break;
    }
    if (!cursor.reverse.entries.empty()) {
      const auto first = cursor.reverse.entries.front().picture.pts;
      begin = std::max(trim, evicted ? first : std::min(begin, first, Before), Before);
    }
    cursor.reverse_window = TimeRange{begin, source};
    return cursor;
  }

  VideoFrame* ReversePicture(VideoPlayback& clip, MediaTimestamp source, std::stop_token stop) {
    auto& cursor = clip.cursor;
    if (!cursor.CoversReverse(source)) {
#if !defined(__EMSCRIPTEN__) || defined(__EMSCRIPTEN_PTHREADS__)
      if (auto slot = FindPreroll(&clip); slot != prerolls.end() && slot->continuation) {
        auto ready = TakePreroll(*slot);
        CancelPreroll(*slot);
        if (ready && ready->CachedReverse(source)) {
          cursor = std::move(*ready);
          return cursor.CachedReverse(source);
        }
      }
#endif
      cursor = {};
      cursor = ReadReverseWindow(*clip.source.movie, clip.source.timing.trim.start, source,
                                 clip.software_video ? CodecPolicy::SoftwareOnly : policy, report, stop);
    }
    return cursor.CachedReverse(source);
  }

  std::array<VideoPrerollSlot, kVideoPrerollLimit>::iterator FindPreroll(const VideoPlayback* clip) {
    return std::ranges::find(prerolls, clip, &VideoPrerollSlot::clip);
  }

  void CancelPreroll(VideoPrerollSlot& slot) {
#if !defined(__EMSCRIPTEN__) || defined(__EMSCRIPTEN_PTHREADS__)
    if (const auto job = std::exchange(slot.job, {})) {
      job->cancel.request_stop();
      const std::lock_guard lock(preroll_mutex);
      std::erase(queued_preroll, job);
    }
#endif
    slot.clip = nullptr;
    slot.continuation = false;
  }

#if !defined(__EMSCRIPTEN__) || defined(__EMSCRIPTEN_PTHREADS__)
  std::optional<VideoCursor> TakePreroll(VideoPrerollSlot& slot) {
    std::optional<VideoPrerollJob::Result> result;
    {
      std::lock_guard lock(preroll_mutex);
      result = std::exchange(slot.job->result, std::nullopt);
    }
    if (!result || slot.job->caller.stop_requested()) return std::nullopt;
    if (result->cursor.reader) result->cursor.reader->SetCodecFallbackHandler(report);
    if (report) for (const auto& fallback : result->fallbacks) report(fallback);
    return std::move(result->cursor);
  }
#endif

  void CollectPreroll() {
#if !defined(__EMSCRIPTEN__) || defined(__EMSCRIPTEN_PTHREADS__)
    for (auto& slot : prerolls) {
      if (!slot.job || slot.continuation) continue;
      if (auto ready = TakePreroll(slot)) slot.clip->cursor = std::move(*ready);
    }
#endif
  }

#if !defined(__EMSCRIPTEN__) || defined(__EMSCRIPTEN_PTHREADS__)
  void DecodePreroll(VideoPrerollJob& job, std::stop_token stop) {
    std::stop_callback cancel_worker(stop, [&] { job.cancel.request_stop(); });
    std::stop_callback cancel_caller(job.caller, [&] { job.cancel.request_stop(); });
    const auto token = job.cancel.get_token();
    VideoPrerollJob::Result result;
    try {
      CheckCancelled(token);
      const auto collect_fallback = [&](const auto& fallback) { result.fallbacks.push_back(fallback); };
      auto& cursor = result.cursor;
      if (job.reverse) {
        cursor = ReadReverseWindow(*job.movie, job.trim, job.source, job.policy, collect_fallback, token,
                                   job.preview_origin);
        if (!cursor.CachedReverse(job.source)) return;
      } else {
        cursor.reader = std::make_unique<MovieReader>(*job.movie, TrackKind::Video, job.source,
                                                       job.policy, collect_fallback);
        if (!cursor.reader->AllowsVideoSequenceHandoff()) return;
        cursor.forward.emplace();
        cursor.ReadForward(token);
        cursor.last = job.source;
        if (!cursor.CachedForward(job.source) || !cursor.reader->AllowsVideoSequenceHandoff()) return;
        cursor.reader->SetCodecFallbackHandler({});
      }
    } catch (const std::exception&) {
      // A missed speculative decode is retried by ordinary sampling when the clip becomes visible.
      return;
    }
    std::lock_guard lock(preroll_mutex);
    if (!token.stop_requested()) job.result.emplace(std::move(result));
  }

  void RunPreroll(std::stop_token stop) {
    std::unique_lock lock(preroll_mutex);
    while (preroll_ready.wait(lock, stop, [&] { return !queued_preroll.empty(); }) && !stop.stop_requested()) {
      auto job = std::move(queued_preroll.front());
      queued_preroll.pop_front();
      lock.unlock();
      DecodePreroll(*job, stop);
      job.reset();
      lock.lock();
    }
  }
#endif

  void QueuePreroll(VideoPrerollSlot& slot, MediaTimestamp source, MediaTimestamp deadline, std::stop_token stop,
                    std::optional<MediaTimestamp> preview_origin = {}) {
#if !defined(__EMSCRIPTEN__) || defined(__EMSCRIPTEN_PTHREADS__)
    if (slot.job && !slot.job->caller.stop_requested()) return;
    auto& clip = *slot.clip;
#if defined(__EMSCRIPTEN__)
    // Browser video frame handles belong to the JavaScript worker that produced them.
    const auto video_policy = CodecPolicy::SoftwareOnly;
#else
    const auto video_policy = clip.software_video ? CodecPolicy::SoftwareOnly : policy;
#endif
    if (slot.job) {
      const bool continuation = slot.continuation;
      CancelPreroll(slot);
      slot.continuation = continuation;
    }
    slot.clip = &clip;
    auto& worker = preroll_workers[&slot - prerolls.data()];
    if (!worker.joinable()) worker = std::jthread([this](auto token) { RunPreroll(token); });
    slot.job = std::make_shared<VideoPrerollJob>(VideoPrerollJob{clip.source.movie, clip.source.timing.trim.start,
        source, deadline, preview_origin, video_policy, clip.source.timing.reverse, stop});
    {
      std::lock_guard lock(preroll_mutex);
      const auto position = std::ranges::upper_bound(queued_preroll, slot.job->deadline, Before,
          [](const auto& job) { return job->deadline; });
      queued_preroll.insert(position, slot.job);
    }
    preroll_ready.notify_one();
#endif
  }

  bool Preroll(MediaTimestamp start, std::span<const entityx::Entity> entries, std::stop_token stop) {
    for (auto& slot : prerolls) {
      if (!slot.clip || std::ranges::find(entries, slot.clip->source.clip) != entries.end()) continue;
      if (slot.continuation && NeedsPicture(*slot.clip, start)) continue;
      if (!NeedsPicture(*slot.clip, start)) slot.clip->cursor = {};
      CancelPreroll(slot);
    }
    bool ready = !entries.empty();
    for (const auto entity : entries) {
      auto& clip = pictures.at(entity);
      auto slot = FindPreroll(&clip);
      if (slot == prerolls.end()) slot = FindPreroll(nullptr);
      if (slot == prerolls.end()) {
        slot = std::ranges::find(prerolls, true, &VideoPrerollSlot::continuation);
        CancelPreroll(*slot);
      }
      slot->clip = &clip;
      if (CachedEntry(clip)) continue;
      ready = false;
      QueuePreroll(*slot, EntrySource(clip), PictureStart(clip), stop);
    }
#if !defined(__EMSCRIPTEN__) || defined(__EMSCRIPTEN_PTHREADS__)
    // A continuation uses a spare worker and keeps its result until that source interval is needed.
    for (auto& [entity, clip] : pictures) {
      auto slot = FindPreroll(nullptr);
      if (slot == prerolls.end()) break;
      if (!NeedsPicture(clip, start) || FindPreroll(&clip) != prerolls.end() || !clip.cursor.reverse_window) continue;
      const auto edge = clip.cursor.reverse_window->start;
      if (!Before(clip.source.timing.trim.start, edge)) continue;
      const auto source = clip.source.PresentationTime(start);
      auto deadline = Add(start, Difference(source, edge));
      auto next = edge;
      std::optional<MediaTimestamp> preview_origin;
#if defined(__ANDROID__)
      // Cache only the decoded frames that intersect a preview tick. Seek and export keep exact sampling.
      deadline = PreviewGridAtOrAfter(deadline);
      next = clip.source.PresentationTime(deadline);
      if (!Before(clip.source.timing.trim.start, next) || !NeedsPicture(clip, deadline)) continue;
      preview_origin = Add(start, source);
#endif
      slot->clip = &clip;
      slot->continuation = true;
      QueuePreroll(*slot, next, deadline, stop, preview_origin);
    }
#endif
    return ready;
  }

  VideoFrame* RetryPicture(VideoPlayback& clip, const VideoFrame& rejected, const PlatformVideoImportError& error,
                           std::stop_token stop) {
    auto& cursor = clip.cursor;
    auto replacement = cursor.reader ? cursor.reader->RetryVideoFrame(rejected, error, stop)
        : MovieReader::RetryDetachedVideoFrame(*clip.source.movie, rejected, error, report, stop);
    clip.software_video = true;
    if (clip.source.timing.reverse) {
      if (auto slot = FindPreroll(&clip); slot != prerolls.end()) CancelPreroll(*slot);
      cursor.reverse = {};
      cursor.reverse_window = TimeRange{replacement.pts, Add(replacement.pts, *replacement.duration)};
      cursor.reverse.Append(std::move(replacement));
      return &cursor.reverse.entries.front().picture;
    }
    if (cursor.forward) {
      *cursor.forward = {};
      cursor.forward->Append(replacement);
    }
    cursor.last = replacement.pts;
    cursor.frame = std::move(replacement);
    return &*cursor.frame;
  }

  std::vector<VideoFrame> AnalysisImages(const VideoPlayback& clip, const VideoFrame& target,
                                         const analysis::AnalysisWindow& window, std::stop_token stop) {
    std::vector<VideoFrame> images;
    // Model context can cross the clip trim without moving the preview cursor.
    std::unique_ptr<MovieReader> reader;
    std::optional<VideoFrame> next;
    for (auto offset = -int(window.past_frames); offset <= int(window.future_frames); ++offset) {
      if (offset == 0) {
        images.push_back(target);
        continue;
      }
      const auto step = *window.sample_interval;
      if (step.ticks > std::numeric_limits<std::int64_t>::max() / std::abs(offset))
        throw std::overflow_error("Analysis sample interval exceeds the media clock");
      const auto at = Add(target.pts, {step.ticks * offset, step.timescale});
      if (!Contains(RangeOf(clip.source.movie->video_range), at)) continue;
      if (!reader) {
        reader = Open(*clip.source.movie, at, clip.software_video);
        next = reader->ReadVideo(stop);
      }
      while (next && !Before(at, Add(next->pts, *next->duration))) next = reader->ReadVideo(stop);
      if (!next || Before(at, next->pts) || (offset < 0 ? !Before(next->pts, target.pts) : !Before(target.pts, next->pts)))
        continue;
      if (images.empty() || Before(images.back().pts, next->pts)) images.push_back(*next);
    }
    return images;
  }

  std::optional<SourceTracking::Input> TrackingInput(entityx::Entity entity, const VideoFrame& image,
                                                     std::stop_token stop) {
    const auto binding = pictures.find(entity);
    if (binding == pictures.end()) return std::nullopt;
    auto& clip = binding->second;
    const auto& timing = clip.source.timing;
    const auto reference = timing.sampling_range.value_or(timing.trim);
    return SourceTracking::Input{
      [this, &clip, stop](const auto& target, const auto& window) { return AnalysisImages(clip, target, window, stop); },
      [this, &clip, &image, first = reference.start, stop]() -> std::optional<VideoFrame> {
        if (Contains({image.pts, Add(image.pts, *image.duration)}, first)) return std::nullopt;
        return Open(*clip.source.movie, first, clip.software_video)->ReadVideo(stop);
      },
      [this, &clip, reference] {
        auto reader = std::shared_ptr<MovieReader>(Open(*clip.source.movie, reference.start, clip.software_video));
        return [reader = std::move(reader), end = reference.end](std::stop_token token) mutable -> std::optional<VideoFrame> {
          if (!reader) return std::nullopt;
          auto frame = reader->ReadVideo(token);
          if (!frame || !Before(Add(frame->pts, *frame->duration), end)) reader.reset();
          return frame;
        };
      },
    };
  }

  void Reset(std::optional<MediaTimestamp> seek, std::span<const entityx::Entity> entries, entityx::EventManager& events) {
    for (auto& slot : prerolls) CancelPreroll(slot);
    for (std::size_t i = 0; i < entries.size(); ++i) prerolls[i].clip = &pictures.at(entries[i]);
    for (auto& [entity, clip] : pictures) {
      clip.ClearFrame();
      if (FindPreroll(&clip) != prerolls.end()) {
        if (!CachedEntry(clip)) clip.cursor = {};
      } else if (seek && NeedsPicture(clip, *seek)) {
        const auto source = clip.source.PresentationTime(*seek);
        const auto reuse = clip.source.timing.reverse ? clip.cursor.CachedReverse(source) != nullptr
                                                     : clip.cursor.CanSeekForward(source);
        if (!reuse) clip.cursor = {};
      } else {
        clip.cursor = {};
      }
      events.emit(VideoSourceInvalidatedEvent{entity});
    }
  }

  CodecPolicy policy;
  const OnCodecFallback& report;
  render::RenderBackend* device;
  std::map<entityx::Entity, VideoPlayback> pictures;
  std::array<VideoPrerollSlot, kVideoPrerollLimit> prerolls;
#if !defined(__EMSCRIPTEN__) || defined(__EMSCRIPTEN_PTHREADS__)
  std::deque<std::shared_ptr<VideoPrerollJob>> queued_preroll;
  std::mutex preroll_mutex;
  std::condition_variable_any preroll_ready;
  std::array<std::jthread, kVideoPrerollLimit> preroll_workers;
#endif
};

TimelineVideoSource::TimelineVideoSource(CodecPolicy policy,
                                         const OnCodecFallback& report, render::RenderBackend* device)
    : impl_(std::make_unique<Impl>(policy, report, device)) {}

TimelineVideoSource::~TimelineVideoSource() = default;

void TimelineVideoSource::SetSources(std::span<const VideoClipSource> sources, entityx::EventManager& events) {
  impl_->SetSources(sources, events);
}

bool TimelineVideoSource::HasPrepared(entityx::Entity clip) {
  const auto entry = impl_->pictures.find(clip);
  return entry != impl_->pictures.end() && impl_->CachedEntry(entry->second);
}

void TimelineVideoSource::PrepareFrame(MediaTimestamp at, entityx::EventManager& events) {
  impl_->PrepareFrame(at, events);
}

const VideoFrame* TimelineVideoSource::Sample(entityx::Entity clip, MediaTimestamp source,
                                              PixelSize target, std::stop_token stop) {
  return impl_->Sample(clip, source, target, stop);
}

Affine2D TimelineVideoSource::SourceToTextureUv(entityx::Entity clip) const {
  return impl_->pictures.at(clip).source_to_texture_uv;
}

std::optional<MediaTimestamp> TimelineVideoSource::FramePts(entityx::Entity clip) const {
  const auto entry = impl_->pictures.find(clip);
  return entry == impl_->pictures.end() ? std::nullopt : entry->second.pts;
}

const render::Texture* TimelineVideoSource::FrameTexture(entityx::Entity clip) const {
  const auto entry = impl_->pictures.find(clip);
  if (entry == impl_->pictures.end() || !entry->second.texture) return nullptr;
  return &entry->second.texture;
}

const render::ImagePixels* TimelineVideoSource::FramePixels(entityx::Entity clip) const {
  const auto entry = impl_->pictures.find(clip);
  if (entry == impl_->pictures.end() || !entry->second.pixels) return nullptr;
  return &*entry->second.pixels;
}

std::optional<SourceTracking::Input> TimelineVideoSource::TrackingInput(entityx::Entity clip, const VideoFrame& image,
                                                                        std::stop_token stop) {
  return impl_->TrackingInput(clip, image, stop);
}

bool TimelineVideoSource::Preroll(MediaTimestamp start, std::span<const entityx::Entity> entries, std::stop_token stop) {
  return impl_->Preroll(start, entries, stop);
}

void TimelineVideoSource::Reset(std::optional<MediaTimestamp> seek, std::span<const entityx::Entity> entries,
                                entityx::EventManager& events) {
  impl_->Reset(seek, entries, events);
}

} // namespace huxerui::avkit::detail
