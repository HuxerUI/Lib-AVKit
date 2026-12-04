#include <huxerui/avkit/asset_analysis.h>

#include <algorithm>
#include <stdexcept>
#include <utility>

#include <huxerui/avkit/file_movie.h>

#include "analysis/ncnn_provider.h"
#include "analysis/tracking.h"
#include "media/asset_cache.h"
#include "media/audio_beats.h"
#include "project/resource_catalog.h"
#include "support/media_time.h"
#include "support/video_geometry.h"

namespace huxerui::avkit {
namespace {

using namespace detail;
using namespace media;
using ModelVersion = std::vector<std::pair<std::shared_ptr<const ResourceData>, std::optional<AssetFileStamp>>>;

struct LandmarkKey {
  AssetVersion source;
  ResourceRef asset;
  std::uint32_t track;
  TimeRange range;
  std::vector<analysis::TrackedPart> parts;
  ModelVersion models;

  bool operator==(const LandmarkKey&) const = default;
};

ModelVersion ResolveModels(const ResourceCatalog& resources, const std::vector<analysis::TrackedPart>& parts) {
  using enum analysis::TrackedPart;
  ModelVersion version;
  const auto add = [&](NcnnModelKind kind) {
    const auto* model = resources.FindModel(kind);
    if (!model) throw std::runtime_error("The requested landmarks require a configured ncnn model pack");
    for (const auto& key : {model->parameters, model->weights}) {
      const auto file = resources.FindLocalFile(key);
      version.emplace_back(resources.FindRecord(key), file ? std::optional{InspectFile(*file)} : std::nullopt);
    }
  };
  if (std::ranges::find(parts, Face) != parts.end()) add(NcnnModelKind::YuNetFace);
  if (std::ranges::any_of(parts, [](auto part) { return part != Face; })) {
    add(NcnnModelKind::PersonDetector);
    add(NcnnModelKind::BodyLandmarks);
    add(NcnnModelKind::PalmDetector);
    add(NcnnModelKind::HandLandmarks);
  }
  return version;
}

std::vector<analysis::Landmark> ReadPart(const std::optional<analysis::TrackedPartSample>& part,
                                         const analysis::FrameKey& target) {
  return part && part->observed == target ? part->points->points : std::vector<analysis::Landmark>{};
}

std::shared_ptr<const LandmarkTrack> AnalyzeVideo(const LandmarkKey& key, std::shared_ptr<const ResourceCatalog> resources,
                                                   std::stop_token stop) {
  auto provider = analysis::detail::CreateNcnnAnalysisProvider(std::move(resources));
  const auto movie = ImportMovie(key.source.media->file);
  if (movie.video.id != key.track) throw std::invalid_argument("Video track changed after import");
  MovieReader reader(movie, TrackKind::Video, key.range.start, CodecPolicy::SoftwareOnly);
  SourceTracking tracking(std::move(provider), key.track, key.parts);
  const bool include_body = std::ranges::find(key.parts, analysis::TrackedPart::Body) != key.parts.end();
  auto result = std::make_shared<LandmarkTrack>(LandmarkTrack{key.asset, key.track, key.range});
  while (auto image = reader.ReadVideo(stop)) {
    if (!Before(image->pts, key.range.end)) break;
    if (!image->duration || image->duration->ticks <= 0)
      throw std::runtime_error("Landmark analysis requires a positive video frame duration");
    const auto start = std::max(image->pts, key.range.start, Before);
    const auto end = std::min(Add(image->pts, *image->duration), key.range.end, Before);
    if (!Before(start, end)) continue;
    if (result->frames.empty()) {
      const auto [width, height] = VideoDisplaySize(image->format);
      result->display_size = {float(width), float(height)};
    }
    const auto& sample = tracking.Advance(*image, stop);
    auto& frame = result->frames.emplace_back(LandmarkFrame{image->pts, {start, end}, {}});
    frame.people.reserve(sample.people.size());
    for (const auto& person : sample.people) {
      frame.people.push_back({person.person,
          include_body ? ReadPart(person.body, person.target) : std::vector<analysis::Landmark>{},
          ReadPart(person.face, person.target), ReadPart(person.left_hand, person.target),
          ReadPart(person.right_hand, person.target)});
    }
  }
  CheckCancelled(stop);
  if (result->frames.empty()) throw std::runtime_error("No decoded video covers the landmark analysis interval");
  return result;
}

} // namespace

const LandmarkFrame* LandmarkTrack::Sample(MediaTimestamp source_time) const {
  if (!source_time.timescale || frames.empty() ||
      Before(source_time, source_range.start) || !Before(source_time, source_range.end)) return nullptr;
  const auto after = std::ranges::upper_bound(frames, source_time, Before,
      [](const LandmarkFrame& frame) { return frame.source_range.start; });
  if (after == frames.begin() || !Before(source_time, (after - 1)->source_range.end)) return nullptr;
  return &*(after - 1);
}

struct AssetAnalyzer::Impl {
  explicit Impl(CodecPolicy policy) : policy(policy) {}

  CodecPolicy policy;
  Cache<LandmarkKey, std::shared_ptr<const LandmarkTrack>, 2> landmarks;
  Cache<std::pair<AssetVersion, std::uint32_t>, std::vector<MediaTimestamp>, 8> beats;
};

AssetAnalyzer::AssetAnalyzer(CodecPolicy policy) : impl_(std::make_unique<Impl>(policy)) {}

AssetAnalyzer::~AssetAnalyzer() = default;

std::shared_ptr<const LandmarkTrack> AssetAnalyzer::AnalyzeLandmarks(const ProjectSnapshot& project,
    const LandmarkRequest& request, std::stop_token stop) {
  CheckCancelled(stop);
  const auto source = ResolveAssetVersion(project, request.asset, request.track, TrackKind::Video);
  const auto& range = request.source_range;
  const auto& available = FindSourceTrack(*source.media, request.track).presentation;
  if (source.media->still_image || !range.start.timescale || !range.end.timescale || !Before(range.start, range.end) ||
      Before(range.start, available.start) || Before(available.end, range.end))
    throw std::invalid_argument("Landmark analysis requires an interval within an imported video track");
  auto parts = request.parts;
  if (parts.empty() || std::ranges::any_of(parts, [](auto part) {
        using enum analysis::TrackedPart;
        return part != Body && part != Face && part != LeftHand && part != RightHand;
      })) throw std::invalid_argument("Landmark analysis needs supported landmark parts");
  std::ranges::sort(parts);
  parts.erase(std::ranges::unique(parts).begin(), parts.end());
  const auto& resources = ResourceAccess::Catalog(project);
  auto models = ResolveModels(*resources, parts);
  LandmarkKey key{source, request.asset, request.track, range, std::move(parts), std::move(models)};
  if (const auto cached = impl_->landmarks.Find(key)) return *cached;
  auto result = AnalyzeVideo(key, resources, stop);
  CheckVersion(key.source, stop);
  if (ResolveModels(*resources, key.parts) != key.models)
    throw std::runtime_error("Model inputs changed during landmark analysis");
  CheckCancelled(stop);
  impl_->landmarks.Put(std::move(key), result);
  return result;
}

std::vector<MediaTimestamp> AssetAnalyzer::AnalyzeBeats(const ProjectSnapshot& project, const ResourceRef& asset,
                                                       std::uint32_t track, std::stop_token stop) {
  CheckCancelled(stop);
  const auto version = ResolveAssetVersion(project, asset, track, TrackKind::Audio);
  auto key = std::pair{version, track};
  if (auto cached = impl_->beats.Find(key)) return std::move(*cached);
  const auto movie = ImportMovieAudio(version.media->file);
  if (movie.audio.id != track) throw std::invalid_argument("Audio track changed after import");
  auto result = detail::AnalyzeBeats(movie, impl_->policy, stop);
  CheckVersion(version, stop);
  impl_->beats.Put(std::move(key), result);
  return result;
}

} // namespace huxerui::avkit
