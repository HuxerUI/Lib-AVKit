#include <huxerui/avkit/asset_sampling.h>

#include <algorithm>
#include <filesystem>
#include <cstring>
#include <list>
#include <numeric>
#include <stdexcept>
#include <type_traits>

#include <huxerui/external_texture.h>
#include <huxerui/avkit/timeline.h>

#include "project/project_internal.h"
#include "project/resource_catalog.h"
#include "media/audio_beats.h"
#include "media/image_asset.h"
#include "support/cancellation.h"
#include "support/media_time.h"

namespace huxerui::avkit {
namespace {

using namespace media;
using detail::Add;
using detail::AtScale;
using detail::Before;
using detail::CheckCancelled;
using detail::Difference;
using detail::ExactTicks;

struct AssetFileStamp {
  std::uint64_t size;
  std::optional<std::filesystem::file_time_type> modified;

  bool operator==(const AssetFileStamp&) const = default;
};

AssetFileStamp InspectFile(const File& file) {
  const auto info = file.Stat();
  if (!info.Succeeded() || info.Value().type != FileType::File)
    throw std::runtime_error("Cannot sample unavailable timeline asset: " + file.Path());
  const auto path = file.Path();
  std::error_code error;
  // Compare file-clock timestamps without repeatedly converting them to the system clock.
  const auto modified = std::filesystem::last_write_time(
      std::filesystem::path(std::u8string_view(reinterpret_cast<const char8_t*>(path.data()), path.size())), error);
  return {info.Value().size, error ? std::nullopt : std::optional{modified}};
}

struct AssetVersion {
  std::shared_ptr<const AssetSource> media;
  AssetFileStamp stamp;

  bool operator==(const AssetVersion&) const = default;
};

AssetVersion Resolve(const ProjectSnapshot& project, const ResourceRef& resource, std::uint32_t track, TrackKind kind) {
  const auto media = project.FindAsset(resource);
  if (!media) throw std::invalid_argument("Unknown media resource: " + resource.key);
  if (detail::FindSourceTrack(*media, track).kind != kind) throw std::invalid_argument("Incorrect sampling track kind");
  return {media, InspectFile(media->file)};
}

void CheckVersion(const AssetVersion& version, std::stop_token stop) {
  CheckCancelled(stop);
  if (InspectFile(version.media->file) != version.stamp) throw std::runtime_error("Asset changed during timeline sampling");
}

struct ThumbnailKey {
  AssetVersion version;
  std::uint32_t track;
  PixelSize size;
  MediaTimestamp time;

  bool operator==(const ThumbnailKey&) const = default;
};

std::vector<ResourceRef> CompositionDependencies(const ResourceCatalog& catalog, const ResourceRef& source,
                                                 const CompositionData& composition) {
  const auto& scene = composition.scene;
  const auto root = scene.EntityKeys().front();
  const auto& pag = *scene.Find<PagOverlay>(root);
  std::vector<ResourceRef> keys{source, pag.resource};
  const auto& metadata = catalog.Get<PagMetadata>(pag.resource);
  if (metadata.font) keys.push_back(*metadata.font);
  for (const auto& replacement : pag.replacements.texts)
    if (replacement.font) keys.push_back(*replacement.font);
  for (const auto& replacement : pag.replacements.images) keys.push_back(replacement.image);
  for (const auto key : scene.EntityKeys(root)) {
    if (!scene.Find<PagInputSlot>(key)) continue;
    if (const auto* still = scene.Find<StillImageSource>(key)) keys.push_back(still->resource);
    else keys.push_back(scene.Find<MediaSource>(key)->resource);
  }
  std::ranges::sort(keys);
  keys.erase(std::unique(keys.begin(), keys.end()), keys.end());
  return keys;
}

struct CompositionVersion {
  struct Dependency {
    std::shared_ptr<const ResourceData> record;
    std::optional<AssetFileStamp> stamp;

    bool operator==(const Dependency&) const = default;
  };
  std::vector<Dependency> dependencies;

  bool operator==(const CompositionVersion&) const = default;
};

CompositionVersion ResolveComposition(const ResourceCatalog& catalog, std::span<const ResourceRef> keys) {
  CompositionVersion version;
  for (const auto& key : keys) {
    const auto file = catalog.FindLocalFile(key);
    version.dependencies.push_back({catalog.FindRecord(key), file ? std::optional{InspectFile(*file)} : std::nullopt});
  }
  return version;
}

std::shared_ptr<const ProjectSnapshot> CompositionSource(const ResourceCatalog& catalog, const ResourceRef& resource,
                                                         const CompositionData& composition) {
  const auto& original = composition.scene;
  const auto root = original.EntityKeys().front();
  CompositionData visual;
  visual.duration = composition.duration;
  visual.scene.canvas_size = original.canvas_size;
  visual.scene.AddEntity(std::string(root));
  visual.scene.Assign(root, *original.Find<PagOverlay>(root));
  for (const auto key : original.EntityKeys(root)) {
    const auto* slot = original.Find<PagInputSlot>(key);
    if (!slot) continue;
    visual.scene.AddEntity(std::string(key), std::string(root));
    visual.scene.Assign(key, *slot);
    visual.scene.Assign(key, *original.Find<TimeRange>(key));
    if (const auto* still = original.Find<StillImageSource>(key)) {
      visual.scene.Assign(key, *still);
    } else {
      auto media = *original.Find<MediaSource>(key);
      media.audio_track.reset();
      visual.scene.Assign(key, std::move(media));
      visual.scene.Assign(key, *original.Find<SourceTiming>(key));
    }
  }
  auto assets = std::make_shared<ResourceCatalog>(catalog);
  assets->RemoveComposition(resource);
  assets->Register(resource, std::move(visual));
  auto source = std::make_shared<ProjectSnapshot>();
  detail::ResourceAccess::SetCatalog(*source, std::move(assets));
  source->canvas_size = original.canvas_size;
  const TimeRange range{{}, composition.duration};
  TimelineClip clip{{2}, {{resource, {}, range}, range}};
  clip.fill = true;
  source->tracks.push_back({{1}, TrackKind::Video, {std::move(clip)}});
  return source;
}

struct CompositionThumbnailKey {
  CompositionVersion version;
  PixelSize size;
  MediaTimestamp time;

  bool operator==(const CompositionThumbnailKey&) const = default;
};

struct BucketKey {
  AssetVersion version;
  std::uint32_t track;
  std::int64_t start, samples;

  bool operator==(const BucketKey&) const = default;
};

template<class Key, class Value, std::size_t Limit>
class Cache {
public:
  std::optional<Value> Find(const Key& key) {
    const auto entry = std::ranges::find_if(entries_, [&](const auto& item) { return item.first == key; });
    if (entry == entries_.end()) return std::nullopt;
    entries_.splice(entries_.begin(), entries_, entry);
    return entries_.front().second;
  }

  void Put(Key key, Value value) {
    entries_.emplace_front(std::move(key), std::move(value));
    if (entries_.size() > Limit) entries_.pop_back();
  }

private:
  std::list<std::pair<Key, Value>> entries_;
};

void Include(WaveformPeak& peak, float sample) {
  peak.minimum = std::min(peak.minimum, sample);
  peak.maximum = std::max(peak.maximum, sample);
}

} // namespace

struct AssetSampler::Impl {
  ThumbnailStrip ReadComposition(const ProjectSnapshot& project, const ThumbnailRequest& request,
                                 TimelinePreviewSession* preview, std::stop_token stop, const OnThumbnail& ready) {
    const auto* composition = project.FindComposition(request.asset);
    if (!composition || !request.size.width || !request.size.height)
      throw std::invalid_argument("Thumbnail needs a composition and size");
    const auto& catalog = *detail::ResourceAccess::Catalog(project);
    const auto keys = CompositionDependencies(catalog, request.asset, *composition);
    const auto version = ResolveComposition(catalog, keys);
    for (const auto at : request.source_times)
      if (Before(at, {}) || !Before(at, composition->duration)) throw std::out_of_range("Thumbnail time is outside the composition");
    std::vector<std::size_t> order(request.source_times.size());
    std::iota(order.begin(), order.end(), 0);
    std::ranges::sort(order, [&](auto a, auto b) { return Before(request.source_times[a], request.source_times[b]); });
    ThumbnailStrip result(order.size());
    std::unique_ptr<TimelineSampler> timeline;
    std::optional<MediaTimestamp> previous;
    for (const auto index : order) {
      CheckCancelled(stop);
      const auto at = request.source_times[index];
      const CompositionThumbnailKey key{version, request.size, at};
      result[index] = composition_thumbnails.Find(key);
      if (!result[index] && preview) {
        if (!timeline) timeline = std::make_unique<TimelineSampler>(CompositionSource(catalog, request.asset, *composition),
            TimelineSamplingOptions{.policy = CodecPolicy::SoftwareOnly},
            render::ImageInfo{request.size, render::PixelFormat::Rgba8Unorm});
        if (previous && Before(Add(*previous, {1, 1}), at)) timeline->Seek(at);
        auto frame = timeline->SampleVideo(at, stop);
        previous = at;
        auto image = preview->DrawThumbnail(std::move(frame.plan), stop);
        CheckCancelled(stop);
        if (ResolveComposition(catalog, keys) != version) throw std::runtime_error("Composition source changed during sampling");
        result[index] = Thumbnail{frame.pts, std::move(image), request.size};
        composition_thumbnails.Put(key, *result[index]);
      }
      CheckCancelled(stop);
      if (ready) ready(index, result[index]);
    }
    return result;
  }

  ThumbnailStrip ReadThumbnails(const ProjectSnapshot& project, const ThumbnailRequest& request,
                                std::stop_token stop, const OnThumbnail& ready, TimelinePreviewSession* preview) {
    CheckCancelled(stop);
    if (!request.track) return ReadComposition(project, request, preview, stop, ready);
    if (!make_thumbnail || !request.size.width || !request.size.height)
      throw std::invalid_argument("Thumbnail needs an image adapter and size");
    const auto track = *request.track;
    const auto version = Resolve(project, request.asset, track, TrackKind::Video);
    if (version.media->still_image) {
      ThumbnailStrip result(request.source_times.size());
      if (result.empty()) return result;
      const auto key = ThumbnailKey{version, track, request.size, {}};
      auto image = thumbnails.Find(key);
      if (!image) {
        const auto decoded = render::detail::DecodeResourceImage(version.media->file);
        const auto size = decoded.info.size;
        const auto& pixels = decoded;
        auto bitmap = Bitmap::CopyPixels(size.width, size.height, pixels.bytes.AsBytes(), pixels.row_bytes,
                                         Bitmap::PixelFormat::Rgba8888);
        const auto aspect = double(request.size.width) / request.size.height;
        const auto width = std::min(size.width, static_cast<std::uint32_t>(std::clamp(size.height * aspect, 1.0, double(size.width))));
        const auto height = std::min(size.height, static_cast<std::uint32_t>(std::clamp(size.width / aspect, 1.0, double(size.height))));
        bitmap = bitmap.Crop((size.width - width) / 2, (size.height - height) / 2, width, height)
                       .Resize(request.size.width, request.size.height);
        image = Thumbnail{{}, std::move(bitmap), request.size};
        CheckVersion(version, stop);
        thumbnails.Put(key, *image);
      }
      for (std::size_t index = 0; index < result.size(); ++index) {
        CheckCancelled(stop);
        result[index] = *image;
        result[index]->pts = request.source_times[index];
        if (ready) ready(index, result[index]);
      }
      return result;
    }
    const auto movie = ImportMovie(version.media->file);
    if (movie.video.id != track) throw std::invalid_argument("Video track changed after import");
    for (const auto at : request.source_times) {
      if (Before(at, movie.video_range.start) || !Before(at, movie.video_range.end))
        throw std::out_of_range("Thumbnail source time is outside the video track");
    }

    std::vector<std::size_t> order(request.source_times.size());
    std::iota(order.begin(), order.end(), 0);
    std::ranges::sort(order, [&](std::size_t a, std::size_t b) { return Before(request.source_times[a], request.source_times[b]); });
    ThumbnailStrip result(order.size());
    std::vector<bool> cached(result.size());
    std::vector<std::size_t> decoded;
    const auto publish = [&](std::size_t index) {
      CheckCancelled(stop);
      if (ready) ready(index, result[index]);
    };
    for (std::size_t index = 0; index < result.size(); ++index) {
      const auto hit = thumbnails.Find({version, track, request.size, request.source_times[index]});
      if (!hit) continue;
      cached[index] = true;
      result[index] = *hit;
      publish(index);
    }
    std::unique_ptr<MovieReader> reader;
    std::optional<VideoFrame> picture;
    std::optional<MediaTimestamp> previous;
    for (const auto index : order) {
      CheckCancelled(stop);
      const auto time = request.source_times[index];
      if (cached[index]) continue;
      if (previous && *previous == time) {
        result[index] = result[decoded.back()];
        publish(index);
        continue;
      }
      if (!reader || Before(Add(*previous, {1, 1}), time)) {
        picture.reset();
        reader.reset();
        reader = std::make_unique<MovieReader>(movie, TrackKind::Video, time, policy);
        picture = reader->ReadVideo(stop);
      }
      while (picture && !Before(time, Add(picture->pts, *picture->duration))) picture = reader->ReadVideo(stop);
      if (picture && !Before(time, picture->pts)) {
        auto image = [&] {
          try { return make_thumbnail(*picture, request.size); }
          catch (const PlatformVideoImportError& error) {
            picture = reader->RetryVideoFrame(*picture, error, stop);
            return make_thumbnail(*picture, request.size);
          }
        }();
        const auto matches = std::visit([size = request.size](const auto& value) {
          if constexpr (std::is_same_v<std::remove_cvref_t<decltype(value)>, std::shared_ptr<ExternalTexture>>)
            return value && value->IntrinsicSize() == Size{float(size.width), float(size.height)};
          else return value.PixelWidth() == size.width && value.PixelHeight() == size.height;
        }, image);
        if (!matches)
          throw std::runtime_error("Thumbnail adapter returned an unexpected image size");
        result[index] = Thumbnail{picture->pts, std::move(image), request.size};
      }
      previous = time;
      decoded.push_back(index);
      publish(index);
    }
    CheckVersion(version, stop);
    for (const auto index : decoded) thumbnails.Put({version, track, request.size, request.source_times[index]}, result[index]);
    return result;
  }

  Waveform ReadWaveform(const ProjectSnapshot& project, const WaveformRequest& request, std::stop_token stop) {
    CheckCancelled(stop);
    const auto version = Resolve(project, request.asset, request.track, TrackKind::Audio);
    const auto movie = ImportMovieAudio(version.media->file);
    const auto rate = movie.pcm.sample_rate, channels = movie.pcm.ChannelCount();
    if (movie.audio.id != request.track || Before(request.source_range.start, movie.audio_range.start) ||
        Before(movie.audio_range.end, request.source_range.end) || !Before(request.source_range.start, request.source_range.end))
      throw std::invalid_argument("Waveform interval or audio track is unavailable");
    const auto bucket = AtScale(request.bucket_interval, rate).ticks;
    if (bucket <= 0) throw std::invalid_argument("Waveform needs a positive bucket interval");
    const auto origin = AtScale(movie.audio_range.start, rate).ticks;
    const auto start = Difference(request.source_range.start, movie.audio_range.start);
    const auto stop_at = Difference(request.source_range.end, movie.audio_range.start);
    const auto start_tick = AtScale(start, rate), stop_tick = AtScale(stop_at, rate);
    const auto floor_start = start_tick.ticks - Before(start, start_tick);
    const auto ceil_end = stop_tick.ticks + Before(stop_tick, stop_at);
    const auto first = floor_start / bucket, last = ceil_end / bucket + (ceil_end % bucket != 0);
    if (last > (std::numeric_limits<std::int64_t>::max() - origin) / bucket)
      throw std::overflow_error("Waveform bucket boundary is outside the sample clock");

    Waveform waveform{{origin + first * bucket, rate}, {bucket, rate}, channels, {}};
    std::vector<BucketKey> computed;
    std::unique_ptr<MovieReader> reader;
    std::optional<AudioFrame> frame;
    std::int64_t position = -1;
    bool exhausted = false;
    for (auto index = first; index < last; ++index) {
      CheckCancelled(stop);
      const auto at = origin + index * bucket;
      BucketKey key{version, request.track, at, bucket};
      auto peaks = CachedBucket(key);
      if (!peaks) {
        if (position != at) {
          frame.reset();
          reader.reset();
          reader = std::make_unique<MovieReader>(movie, TrackKind::Audio, MediaTimestamp{at, rate}, policy);
          position = at;
          exhausted = false;
        }
        peaks.emplace(channels, WaveformPeak{1, -1});
        while (position < at + bucket) {
          if (!exhausted && (!frame || frame->pts.ticks + frame->sample_count <= position)) {
            frame = reader->ReadAudio(stop);
            exhausted = !frame;
          }
          if (!frame || frame->pts.ticks > position) {
            for (auto& peak : *peaks) Include(peak, 0);
            position = frame ? std::min(at + bucket, frame->pts.ticks) : at + bucket;
            continue;
          }
          const auto bytes = frame->planes.front().AsBytes();
          const auto end = std::min(at + bucket, frame->pts.ticks + frame->sample_count);
          for (; position < end; ++position) {
            const auto sample = std::size_t(position - frame->pts.ticks) * channels;
            for (std::size_t channel = 0; channel < channels; ++channel) {
              std::int16_t value;
              std::memcpy(&value, bytes.data() + (sample + channel) * sizeof(value), sizeof(value));
              Include((*peaks)[channel], value / 32768.0F);
            }
          }
        }
        computed.push_back(key);
      }
      waveform.peaks.insert(waveform.peaks.end(), peaks->begin(), peaks->end());
    }
    CheckVersion(version, stop);
    for (auto& key : computed) {
      const auto offset = std::size_t((key.start - waveform.start.ticks) / bucket) * channels;
      buckets.Put(std::move(key), {waveform.peaks.begin() + offset, waveform.peaks.begin() + offset + channels});
    }
    return waveform;
  }

  std::optional<std::vector<WaveformPeak>> CachedBucket(const BucketKey& key) {
    if (auto hit = buckets.Find(key)) return hit;
    if (key.samples % 2) return std::nullopt;
    auto half = key;
    half.samples /= 2;
    auto left = buckets.Find(half);
    if (!left) return std::nullopt;
    half.start += half.samples;
    const auto right = buckets.Find(half);
    if (!right) return std::nullopt;
    for (std::size_t channel = 0; channel < left->size(); ++channel) {
      Include((*left)[channel], (*right)[channel].minimum);
      Include((*left)[channel], (*right)[channel].maximum);
    }
    buckets.Put(key, *left);
    return left;
  }

  std::vector<MediaTimestamp> ReadBeats(const ProjectSnapshot& project, const ResourceRef& asset,
                                       std::uint32_t track, std::stop_token stop) {
    CheckCancelled(stop);
    const auto version = Resolve(project, asset, track, TrackKind::Audio);
    const auto key = std::pair{version, track};
    if (auto cached = beats.Find(key)) return std::move(*cached);
    const auto movie = ImportMovieAudio(version.media->file);
    if (movie.audio.id != track) throw std::invalid_argument("Audio track changed after import");
    auto result = detail::AnalyzeBeats(movie, policy, stop);
    CheckVersion(version, stop);
    beats.Put(key, result);
    return result;
  }

  MakeThumbnail make_thumbnail;
  CodecPolicy policy;
  Cache<ThumbnailKey, std::optional<Thumbnail>, 96> thumbnails;
  Cache<CompositionThumbnailKey, Thumbnail, 96> composition_thumbnails;
  Cache<BucketKey, std::vector<WaveformPeak>, 4096> buckets;
  Cache<std::pair<AssetVersion, std::uint32_t>, std::vector<MediaTimestamp>, 8> beats;
};

AssetSampler::AssetSampler(MakeThumbnail make_thumbnail, CodecPolicy policy)
    : impl_(std::make_unique<Impl>(std::move(make_thumbnail), policy)) {}

AssetSampler::~AssetSampler() = default;

ThumbnailStrip AssetSampler::ReadThumbnails(const ProjectSnapshot& project, const ThumbnailRequest& request,
                                            std::stop_token stop, const OnThumbnail& ready, TimelinePreviewSession* preview) {
  return impl_->ReadThumbnails(project, request, stop, ready, preview);
}

bool AssetSampler::SameThumbnailSource(const ProjectSnapshot& before, const ProjectSnapshot& after, const ResourceRef& source) {
  if (const auto asset = before.FindAsset(source)) return asset == after.FindAsset(source);
  const auto* composition = before.FindComposition(source);
  if (!composition || composition != after.FindComposition(source)) return false;
  const auto& old = *detail::ResourceAccess::Catalog(before);
  const auto& current = *detail::ResourceAccess::Catalog(after);
  if (&old == &current) return true;
  return std::ranges::all_of(CompositionDependencies(old, source, *composition), [&](const auto& key) {
    return old.FindRecord(key) == current.FindRecord(key);
  });
}

Waveform AssetSampler::ReadWaveform(const ProjectSnapshot& project, const WaveformRequest& request, std::stop_token stop) {
  return impl_->ReadWaveform(project, request, stop);
}

std::vector<MediaTimestamp> AssetSampler::ReadBeats(const ProjectSnapshot& project, const ResourceRef& asset,
                                                   std::uint32_t track, std::stop_token stop) {
  return impl_->ReadBeats(project, asset, track, stop);
}

} // namespace huxerui::avkit
