#include "face_beauty_system.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <condition_variable>
#include <future>
#include <map>
#include <mutex>
#include <thread>
#include <utility>

#include "analysis/ncnn_provider.h"
#include "ecs/decoded_image_cache.h"
#include "ecs/scene_evaluation.h"
#include "media/timeline_video_source.h"
#include "render/bgfx/backend.h"
#include "render/face_beauty_reference.h"
#include "support/cancellation.h"
#include "support/face_beauty.h"
#include "support/geometry.h"
#include "support/media_time.h"

namespace huxerui::avkit::detail {
namespace {

using namespace std::chrono_literals;
using analysis::detail::FaceMeshPoints;
using media::MediaTimestamp;
using render::FaceBeautySample;
using SourceReference = FaceBeautySample::SourceReference;
using render::ImagePixels;
using render::Texture;

constexpr Rect kImageBounds{0, 0, 1, 1};
constexpr MediaTimestamp kMaxResultAge{1, 8};
constexpr MediaTimestamp kMaxLipRecoveryAge{3, 20};

Rect ContourBounds(const FaceMeshPoints& points, std::span<const int> indices, const Affine2D& map) {
  const auto first = map.Apply(points[indices.front()]);
  auto left = first.x, right = first.x, top = first.y, bottom = first.y;
  for (const auto index : indices) {
    const auto point = map.Apply(points[index]);
    left = std::min(left, point.x);
    right = std::max(right, point.x);
    top = std::min(top, point.y);
    bottom = std::max(bottom, point.y);
  }
  return {left, top, right - left, bottom - top};
}

FaceBeautySample::SourceProbe ReadProbe(const ImagePixels& image, Point at, const Affine2D& analysis_to_texture) {
  const auto [width, height] = image.info.size;
  const auto x = std::min(width - 1, std::uint32_t(std::clamp(at.x, 0.0F, 1.0F) * width));
  const auto y = std::min(height - 1, std::uint32_t(std::clamp(at.y, 0.0F, 1.0F) * height));
  const auto stored_y = image.origin == render::RowOrigin::TopLeft ? y : height - 1 - y;
  const auto* pixel = image.bytes.AsBytes().data() + stored_y * image.row_bytes + 4 * x;
  const bool rgba = image.info.format == render::PixelFormat::Rgba8Unorm;
  const auto r = std::to_integer<unsigned char>(pixel[rgba ? 0 : 2]) / 255.0F;
  const auto g = std::to_integer<unsigned char>(pixel[1]) / 255.0F;
  const auto b = std::to_integer<unsigned char>(pixel[rgba ? 2 : 0]) / 255.0F;
  return {analysis_to_texture.Apply({(x + 0.5F) / width, (y + 0.5F) / height}),
          .2126F * r + .7152F * g + .0722F * b, r - b};
}

float SmoothConfidence(float value, float low, float high) {
  const auto t = std::clamp((value - low) / (high - low), 0.0F, 1.0F);
  return t * t * (3.0F - 2.0F * t);
}

std::optional<FaceBeautySample::Lips> LipGeometry(const FaceMeshPoints& points, const ImagePixels& image,
    const Affine2D& analysis_to_face, const Affine2D& analysis_to_texture, bool realtime) {
  // MediaPipe Face Landmarker defines an outer vermilion contour and a separate mouth opening.
  constexpr std::array outer{61, 185, 40, 39, 37, 0, 267, 269, 270, 409, 291, 375, 321, 405, 314, 17, 84, 181, 91, 146};
  constexpr std::array inner{78, 191, 80, 81, 82, 13, 312, 311, 310, 415, 308, 324, 318, 402, 317, 14, 87, 178, 88, 95};
  FaceBeautySample::Lips result{};
  result.bounds = ContourBounds(points, outer, analysis_to_face);
  const auto visible = [&](int index) { return kImageBounds.Contains(points[index]); };
  if (result.bounds.width < .075F || result.bounds.height < .025F ||
      !std::ranges::all_of(outer, visible) || !std::ranges::all_of(inner, visible)) return {};
  const auto aspect = result.bounds.height / result.bounds.width;
  const auto shape_weight = std::clamp((.84F - aspect) / .12F, 0.0F, 1.0F);
  if (shape_weight == 0) return {};
  for (std::size_t i = 0; i < outer.size(); ++i) {
    result.outer[i] = analysis_to_face.Apply(points[outer[i]]);
    result.inner[i] = analysis_to_face.Apply(points[inner[i]]);
  }
  const auto middle = analysis_to_face.Apply(points[0]);
  const auto left = std::abs(middle.x - result.outer.front().x);
  const auto right = std::abs(result.outer[10].x - middle.x);
  const auto balance = std::min(left, right) / std::max({left, right, .001F});
  // Foreshortening compresses one side of the mouth. Keep the visible contour at reduced strength.
  if (balance < .04F) return {};
  result.strength = shape_weight * (.24F + .76F * std::clamp((balance - .04F) / .315F, 0.0F, 1.0F));
  const auto face_to_analysis = InverseAffine(analysis_to_face);
  const auto& bounds = result.bounds;
  std::array<FaceBeautySample::SourceProbe, 9> reference;
  constexpr std::array columns{.20F, .50F, .80F};
  constexpr std::array rows{.12F, .48F, .91F};
  std::size_t index = 0;
  for (const auto y : rows) {
    for (const auto x : columns) {
      const auto at = face_to_analysis.Apply({bounds.x + x * bounds.width, bounds.y + y * bounds.height});
      reference[index++] = ReadProbe(image, at, analysis_to_texture);
    }
  }
  // A mesh can infer hidden landmarks. A featureless mouth region cannot confirm them.
  const auto low = std::min({reference[1].luma, reference[4].luma, reference[7].luma});
  const auto high = std::max({reference[1].luma, reference[4].luma, reference[7].luma});
  const auto low_chroma = std::min({reference[1].chroma, reference[4].chroma, reference[7].chroma});
  const auto high_chroma = std::max({reference[1].chroma, reference[4].chroma, reference[7].chroma});
  if (high - low + .42F * (high_chroma - low_chroma) < .016F) return {};
  if (realtime) result.reference = reference;
  return result;
}

std::optional<FaceBeautySample> FaceGeometry(const FaceMeshPoints& points, const ImagePixels& pixels,
                                             const Affine2D& analysis_to_texture, bool realtime) {
  const auto image = pixels.info.size;
  constexpr std::array oval{10, 338, 297, 332, 284, 251, 389, 356, 454, 323, 361, 288, 397, 365,
      379, 378, 400, 377, 152, 148, 176, 149, 150, 136, 172, 58, 132, 93, 234, 127, 162, 21, 54, 103, 67, 109};
  constexpr std::array right_eye{33, 133, 159, 145, 70, 105, 107};
  constexpr std::array left_eye{263, 362, 386, 374, 300, 334, 336};
  constexpr std::array lips{61, 291, 0, 17, 13, 14};
  const auto eye_axis = points[263] - points[33];
  const float dx = eye_axis.x * image.width, dy = eye_axis.y * image.height;
  const float span = std::hypot(dx, dy);
  if (!(span >= 8) || !kImageBounds.Contains(points[1])) return {};
  const float c = dx / span, s = dy / span;
  const Affine2D unroll{c * image.width, -s * image.width, s * image.height, c * image.height};
  const auto bounds = ContourBounds(points, oval, unroll);
  if (!(bounds.width >= span && bounds.height >= span && bounds.width <= image.width * 1.5F &&
        bounds.height <= image.height * 1.5F)) return {};
  const auto analysis_to_face = Compose(InverseAffine(UvRect(bounds)), unroll);
  auto sample = FaceBeautySample{Compose(analysis_to_face, InverseAffine(analysis_to_texture))};
  const auto expand = [](Rect region) {
    const auto x = std::max(0.03F, region.width * .16F);
    const auto y = std::max(0.02F, region.height * .2F);
    return Rect{region.x - x, region.y - y, region.width + 2 * x, region.height + 2 * y};
  };
  sample.detail_regions = {expand(ContourBounds(points, right_eye, analysis_to_face)),
                           expand(ContourBounds(points, left_eye, analysis_to_face)),
                           expand(ContourBounds(points, lips, analysis_to_face))};
  const auto face_to_analysis = InverseAffine(analysis_to_face);
  // Each eyelid pair runs from the outer corner toward the nose.
  constexpr std::array corners{std::array{33, 133}, std::array{263, 362}};
  constexpr std::array upper{std::array{160, 159, 158}, std::array{387, 386, 385}};
  constexpr std::array lower{std::array{144, 145, 153}, std::array{373, 374, 380}};
  std::array<float, 2> widths;
  for (std::size_t i = 0; i != widths.size(); ++i) {
    const auto outer = analysis_to_face.Apply(points[corners[i][0]]);
    const auto inner = analysis_to_face.Apply(points[corners[i][1]]);
    widths[i] = std::abs(inner.x - outer.x);
  }
  const auto widest = std::max(widths[0], widths[1]);
  for (std::size_t i = 0; i != sample.eyes.size(); ++i) {
    const auto visible = [&](int index) { return kImageBounds.Contains(points[index]); };
    const auto width = widths[i];
    if (width * bounds.width < 6 || !std::ranges::all_of(corners[i], visible) ||
        !std::ranges::all_of(upper[i], visible) || !std::ranges::all_of(lower[i], visible)) continue;
    float opening = 0;
    for (std::size_t j = 0; j != upper[i].size(); ++j) {
      const auto top = unroll.Apply(points[upper[i][j]]);
      const auto bottom = unroll.Apply(points[lower[i][j]]);
      opening += std::max(0.0F, bottom.y - top.y);
    }
    const auto aperture = opening / (upper[i].size() * width * bounds.width);
    const auto pose_weight = SmoothConfidence(width / widest, .40F, .80F);
    // The mesh can still report a narrow opening between fully closed lids.
    const auto open_weight = SmoothConfidence(aperture, .135F, .245F);
    if (pose_weight * open_weight == 0) continue;

    const auto top = analysis_to_face.Apply(points[upper[i][1]]);
    const auto bottom = analysis_to_face.Apply(points[lower[i][1]]);
    const auto center = (top + bottom) * .5F;
    const auto outer = analysis_to_face.Apply(points[corners[i][0]]);
    const auto inner = analysis_to_face.Apply(points[corners[i][1]]);
    const std::array positions{center, center + (outer - center) * .55F, center + (inner - center) * .55F,
                               top + (top - bottom) * .28F, bottom + (bottom - top) * .28F};
    std::array<FaceBeautySample::SourceProbe, 5> reference;
    for (std::size_t j = 0; j != reference.size(); ++j)
      reference[j] = ReadProbe(pixels, face_to_analysis.Apply(positions[j]), analysis_to_texture);
    // A reflection on an occluder can create a bright edge on just one side of the eye.
    const auto middle = reference[0].luma;
    const auto interior_low = std::min({middle, reference[1].luma, reference[2].luma});
    const auto interior_high = std::max({middle, reference[1].luma, reference[2].luma});
    const auto lid_contrast = std::min(std::abs(middle - reference[3].luma), std::abs(middle - reference[4].luma));
    const auto contrast = std::max(interior_high - interior_low, lid_contrast);
    auto& eye = sample.eyes[i];
    eye.center = center;
    eye.radius = {width * .82F, width * bounds.width / bounds.height * .58F};
    eye.strength = open_weight * pose_weight * SmoothConfidence(contrast, .060F, .105F);
    if (realtime && eye.strength > 0) eye.reference = reference;
  }
  const auto eye_gap = std::abs(sample.eyes[0].center.x - sample.eyes[1].center.x);
  if (sample.eyes[0].strength > 0 && sample.eyes[1].strength > 0) {
    if (eye_gap < .025F) {
      sample.eyes = {};
    } else {
      for (auto& eye : sample.eyes) eye.radius.x = std::min(eye.radius.x, eye_gap * .49F);
    }
  }
  sample.lips = LipGeometry(points, pixels, analysis_to_face, analysis_to_texture, realtime);
  auto& skin = sample.skin.emplace();
  static_assert(oval.size() == 3 * std::tuple_size_v<decltype(skin.outline)>);
  for (std::size_t i = 0; i != skin.outline.size(); ++i)
    skin.outline[i] = analysis_to_face.Apply(points[oval[3 * i]]);
  std::array cheek_probes{
      ReadProbe(pixels, face_to_analysis.Apply({.32F, .57F}), analysis_to_texture),
      ReadProbe(pixels, points[1], analysis_to_texture),
      ReadProbe(pixels, face_to_analysis.Apply({.68F, .57F}), analysis_to_texture),
  };
  // The median rejects a cheek that falls into shadow or outside the visible cheek on a profile.
  std::ranges::sort(cheek_probes, {}, &FaceBeautySample::SourceProbe::luma);
  skin.luma = cheek_probes[1].luma;
  skin.chroma = cheek_probes[1].chroma;
  return sample;
}

PixelSize AnalysisSize(PixelSize source, const Affine2D& uv) {
  constexpr float limit = 320;
  const auto width = std::hypot(uv.m11 * source.width, uv.m12 * source.height);
  const auto height = std::hypot(uv.m21 * source.width, uv.m22 * source.height);
  const auto scale = limit / std::max(width, height);
  return {static_cast<std::uint32_t>(std::clamp(std::round(width * scale), 1.0F, limit)),
          static_cast<std::uint32_t>(std::clamp(std::round(height * scale), 1.0F, limit))};
}

ImagePixels SampleCpu(const ImagePixels& input, const Affine2D& uv, PixelSize size) {
  const auto extent = input.info.size;
  auto pixels = std::make_shared<Bytes>(std::size_t(size.width) * size.height * 4);
  const auto source = input.bytes.AsBytes();
  for (std::uint32_t y = 0; y < size.height; ++y) {
    for (std::uint32_t x = 0; x < size.width; ++x) {
      const auto at = uv.Apply({(x + .5F) / size.width, (y + .5F) / size.height});
      const auto sx = std::min(extent.width - 1, std::uint32_t(std::clamp(at.x, 0.F, 1.F) * extent.width));
      auto sy = std::min(extent.height - 1, std::uint32_t(std::clamp(at.y, 0.F, 1.F) * extent.height));
      if (input.origin == render::RowOrigin::BottomLeft) sy = extent.height - 1 - sy;
      std::copy_n(source.data() + sy * input.row_bytes + sx * 4, 4, pixels->data() + (y * size.width + x) * 4);
    }
  }
  return {{size, input.info.format}, BufferReference(*pixels, pixels), std::size_t(size.width) * 4,
          render::RowOrigin::TopLeft, input.alpha};
}

std::optional<SourceReference> ReadSourceReference(const ImagePixels& image, const Affine2D& uv) {
  using enum render::PixelFormat;
  if ((image.info.format != Rgba8Unorm && image.info.format != Bgra8Unorm) || !image.Validate()) return {};
  const auto [width, height] = image.info.size;
  SourceReference result{};
  constexpr std::size_t columns = 4, rows = 3;
  static_assert(columns * rows == std::tuple_size_v<SourceReference>);
  for (std::size_t row = 0; row < rows; ++row) {
    const auto y = (2 * row + 1) * height / (2 * rows);
    for (std::size_t col = 0; col < columns; ++col) {
      const auto x = (2 * col + 1) * width / (2 * columns);
      result[row * columns + col] = ReadProbe(image, {(x + 0.5F) / width, (y + 0.5F) / height}, uv);
    }
  }
  return result;
}

struct Work {
  std::shared_ptr<const ResourceCatalog> catalog;
  ImagePixels pixels;
  Affine2D analysis_to_texture;
  std::optional<SourceReference> reference;
  std::promise<std::optional<FaceBeautySample>> result;
};

class MeshWorker {
public:
  bool Busy() {
    const std::lock_guard lock(mutex_);
    return busy_;
  }

  std::future<std::optional<FaceBeautySample>> Submit(Work work) {
    auto result = work.result.get_future();
#if !defined(__EMSCRIPTEN__) || defined(__EMSCRIPTEN_PTHREADS__)
    const std::lock_guard lock(mutex_);
    if (!thread_.joinable()) thread_ = std::jthread([this](std::stop_token stop) { Run(stop); });
    if (busy_) return {};
    busy_ = true;
    pending_.emplace(std::move(work));
    ready_.notify_one();
#else
    Process(work, {});
#endif
    return result;
  }

private:
  void Process(Work& work, std::stop_token stop) {
    std::optional<FaceBeautySample> sample;
    try {
      if (catalog_ != work.catalog) {
        model_ = {};
        catalog_ = work.catalog;
        model_ = analysis::detail::LoadFaceMesh(*catalog_);
      }
      if (model_) {
        if (auto points = analysis::detail::DetectFaceMesh(*model_, work.pixels, stop))
          sample = FaceGeometry(*points, work.pixels, work.analysis_to_texture, work.reference.has_value());
        if (sample) sample->source_reference = std::move(work.reference);
      }
    } catch (const std::exception&) {
      // Beauty is optional and must never interrupt source playback or recording.
    }
    work.result.set_value(sample);
  }

#if !defined(__EMSCRIPTEN__) || defined(__EMSCRIPTEN_PTHREADS__)
  void Run(std::stop_token stop) {
    std::unique_lock lock(mutex_);
    while (ready_.wait(lock, stop, [&] { return pending_.has_value(); }) && !stop.stop_requested()) {
      auto work = std::exchange(pending_, {});
      lock.unlock();
      Process(*work, stop);
      lock.lock();
      busy_ = false;
    }
  }
#endif

  std::shared_ptr<const ResourceCatalog> catalog_;
  std::shared_ptr<const analysis::detail::FaceMesh> model_;
  std::mutex mutex_;
  bool busy_{};
#if !defined(__EMSCRIPTEN__) || defined(__EMSCRIPTEN_PTHREADS__)
  std::condition_variable_any ready_;
  std::optional<Work> pending_;
  std::jthread thread_;
#endif
};

struct SourceFrame {
  MediaTimestamp pts;
  Affine2D analysis_to_texture;
  const Texture* texture{};
  std::optional<ImagePixels> pixels;

  PixelSize Size() const { return texture ? texture->Info().size : pixels->info.size; }
};

std::optional<SourceFrame> GetSourceFrame(entityx::Entity entity, entityx::Entity root, const TimelineServices* timeline,
                                          MediaTimestamp time) {
  if (entity.has_component<CameraFrameGeometry>()) {
    const auto texture = entity.component<const Texture>();
    const auto sampling = entity.component<const render::SourceSampling>();
    if (texture && sampling) return SourceFrame{time, sampling->draw_to_source_uv, &*texture};
  }
  if (!entity.has_component<ClipLocalTime>()) return {};
  if (const auto still = entity.component<const StillImageSource>()) {
    auto& images = *root.component<DecodedImageCache>();
    return SourceFrame{{}, {}, nullptr, images.LoadImage(SceneCatalog(root), still->resource)};
  }
  if (timeline) {
    const auto& video = timeline->video;
    if (const auto pts = video.FramePts(entity)) {
      const auto* pixels = video.FramePixels(entity);
      return SourceFrame{*pts, video.SourceToTextureUv(entity),
                         video.FrameTexture(entity), pixels ? std::optional{*pixels} : std::nullopt};
    }
  }
  return {};
}

struct SourceState {
  struct Readback {
    MediaTimestamp pts;
    std::shared_ptr<render::detail::PendingAnalysisImage> result;
    std::optional<SourceReference> reference;
  };

  struct MouthPosition {
    MediaTimestamp pts;
    Point center_uv;
  };

  Affine2D sampling;
  std::future<std::optional<FaceBeautySample>> pending;
  std::optional<MediaTimestamp> requested;
  std::optional<MediaTimestamp> resolved;
  std::optional<FaceBeautySample> sample;
  std::optional<FaceBeautySample> lip_recovery;
  std::optional<MouthPosition> mouth, previous_mouth;
  std::optional<SourceReference> latest_reference;
  std::optional<Readback> readback;
  std::uint64_t readback_order{};
};

void ObserveSourceReference(SourceState& state, const SourceReference& current) {
  if (state.latest_reference) {
    using namespace render::detail;
    float difference = 0;
    for (std::size_t i = 0; i != current.size(); ++i) {
      const auto& previous = (*state.latest_reference)[i];
      difference += std::abs(current[i].luma - previous.luma) +
                    kFaceReferenceChromaWeight * std::abs(current[i].chroma - previous.chroma);
    }
    if (difference >= current.size() * kFaceReferenceCutThreshold) {
      // A pending inference may still finish, but it no longer belongs to this source picture sequence.
      state.pending = {};
      state.sample.reset();
      state.lip_recovery.reset();
      state.mouth.reset();
      state.previous_mouth.reset();
      state.requested.reset();
      state.resolved.reset();
    }
  }
  state.latest_reference = current;
}

MediaTimestamp SampleAge(MediaTimestamp current, MediaTimestamp sample) {
  return Before(current, sample) ? Difference(sample, current) : Difference(current, sample);
}

bool IsRecent(MediaTimestamp current, MediaTimestamp sample) {
  return !Before(kMaxResultAge, SampleAge(current, sample));
}

Point LipMotionHint(const SourceState& state, const Affine2D& texture_to_face, MediaTimestamp current) {
  if (!state.mouth || !state.previous_mouth) return {};
  const auto& mouth = *state.mouth;
  const auto& previous = *state.previous_mouth;
  const auto interval = SampleAge(mouth.pts, previous.pts);
  if (interval.ticks == 0 || Before(kMaxResultAge, interval)) return {};
  const auto age = SampleAge(current, mouth.pts);
  const auto ratio = std::min(2.5F, float(age.ticks) / age.timescale * interval.timescale / interval.ticks);
  const auto drift = texture_to_face.Apply(mouth.center_uv) - texture_to_face.Apply(previous.center_uv);
  return {std::clamp(drift.x * ratio, -.125F, .125F), std::clamp(drift.y * ratio, -.07F, .07F)};
}

void Collect(SourceState& state, bool wait, std::stop_token stop) {
  if (!state.pending.valid()) return;
  for (;;) {
    if (state.pending.wait_for(wait ? 2ms : 0ms) == std::future_status::ready) {
      auto sample = state.pending.get();
      state.lip_recovery.reset();
      if (sample && sample->lips && sample->lips->reference) {
        const auto& bounds = sample->lips->bounds;
        const auto uv = InverseAffine(sample->texture_to_face_uv).Apply(
            {bounds.x + bounds.width / 2, bounds.y + bounds.height / 2});
        state.previous_mouth = state.mouth;
        state.mouth = SourceState::MouthPosition{*state.requested, uv};
      } else if (!wait && !sample && state.sample && state.sample->lips && state.sample->lips->reference) {
        // Bridge one missed inference only. A second miss drops the retained contour.
        state.lip_recovery = std::move(state.sample);
      } else {
        state.mouth.reset();
        state.previous_mouth.reset();
      }
      state.sample = std::move(sample);
      state.resolved = state.requested;
      return;
    }
    if (!wait) return;
    CheckCancelled(stop);
  }
}

} // namespace

struct FaceBeautySystem::Impl {
  std::map<entityx::Entity, SourceState> sources;
  MeshWorker worker;
  std::uint64_t readback_order{};
};

FaceBeautySystem::FaceBeautySystem() : impl_(std::make_unique<Impl>()) {}

FaceBeautySystem::~FaceBeautySystem() = default;

void FaceBeautySystem::configure(entityx::EntityManager&, entityx::EventManager& events) {
  events.subscribe<VideoSourceInvalidatedEvent>(*this);
}

void FaceBeautySystem::receive(const VideoSourceInvalidatedEvent& event) {
  impl_->sources.erase(event.clip);
}

void FaceBeautySystem::update(entityx::EntityManager& entities, entityx::EventManager&, entityx::TimeDelta) {
  ClearComponents<FaceBeautySample>(entities);
  const auto root = SceneRoot(entities);
  const auto catalog = *root.component<const std::shared_ptr<const ResourceCatalog>>();
  const auto timeline = root.component<const TimelineServices>();
  const auto options = root.component<const VideoEvaluationOptions>();
  const auto& context = *root.component<const SceneFrameContext>();
  const auto device = root.component<const SceneRenderDevice>();
  const auto stop = options ? options->stop : std::stop_token{};
  const bool realtime = !timeline || (options && options->realtime);
  if (!timeline && !context.continuous_step) impl_->sources.clear();
  if (device) render::detail::PollBgfxAnalysis(device->device);

  // Select the least recently submitted source if several clips share the analysis transfer.
  std::optional<SourceFrame> next_readback;
  SourceState* next_state = nullptr;
  entities.each<FaceBeauty>([&](entityx::Entity entity, const FaceBeauty& effect) {
    if (!IsLayerEnabled(entity)) {
      impl_->sources.erase(entity);
      return;
    }
    if (!HasFaceBeauty(effect)) {
      if (realtime) impl_->sources.erase(entity);
      return;
    }
    if (!ValidFaceBeauty(effect) ||
        !catalog->FindModel(NcnnModelKind::YuNetFace) || !catalog->FindModel(NcnnModelKind::MediaPipeFaceMesh)) {
      impl_->sources.erase(entity);
      return;
    }
    const auto source = GetSourceFrame(entity, root, timeline ? &*timeline : nullptr, context.time);
    if (!source || (!source->texture && !source->pixels) || !IsInvertible(source->analysis_to_texture)) {
      impl_->sources.erase(entity);
      return;
    }
    auto& state = impl_->sources[entity];
    if (state.sampling != source->analysis_to_texture) {
      state = {};
      state.sampling = source->analysis_to_texture;
    }
    Collect(state, !realtime, stop);
    const auto analyze = [&](ImagePixels pixels, MediaTimestamp pts, std::optional<SourceReference> reference) {
      state.pending = impl_->worker.Submit({catalog, std::move(pixels), source->analysis_to_texture, std::move(reference)});
      if (!state.pending.valid()) return;
      state.requested = pts;
      Collect(state, !realtime, stop);
    };
    if (realtime && source->texture && device) {
      if (state.readback && state.readback->result->finished) {
        auto& [pts, result, reference] = *state.readback;
        if (!result->pixels || !IsRecent(source->pts, pts)) {
          state.readback.reset();
        } else {
          if (!reference) {
            reference = ReadSourceReference(*result->pixels, source->analysis_to_texture);
            if (reference) ObserveSourceReference(state, *reference);
          }
          if (!impl_->worker.Busy()) {
            analyze(std::move(*result->pixels), pts, std::move(reference));
            state.readback.reset();
          }
        }
      }
      if (!state.readback && state.requested != source->pts &&
          (!next_state || state.readback_order < next_state->readback_order)) {
        next_readback = source;
        next_state = &state;
      }
    } else {
      state.readback.reset();
      if (state.resolved != source->pts && !state.pending.valid()) {
        while (!realtime && impl_->worker.Busy()) {
          CheckCancelled(stop);
          std::this_thread::sleep_for(1ms);
        }
        if (!impl_->worker.Busy()) {
          const auto size = AnalysisSize(source->Size(), source->analysis_to_texture);
          auto pixels = source->texture && device
              ? render::detail::ReadBgfxAnalysis(device->device, *source->texture, {source->analysis_to_texture}, size)
              : source->pixels ? std::optional{SampleCpu(*source->pixels, source->analysis_to_texture, size)} : std::nullopt;
          if (pixels) {
            auto reference = realtime ? ReadSourceReference(*pixels, source->analysis_to_texture) : std::nullopt;
            if (reference) ObserveSourceReference(state, *reference);
            analyze(std::move(*pixels), source->pts, std::move(reference));
          }
        }
      }
    }
    const bool recover_lips = realtime && state.lip_recovery && state.mouth &&
        !Before(kMaxLipRecoveryAge, SampleAge(source->pts, state.mouth->pts));
    const auto& resolved = recover_lips ? state.mouth->pts : state.resolved.value_or(MediaTimestamp{});
    if (!recover_lips && (!state.sample || !state.resolved ||
        (realtime ? !IsRecent(source->pts, resolved) : resolved != source->pts))) return;
    auto sample = recover_lips ? *state.lip_recovery : *state.sample;
    sample.smoothing = recover_lips ? 0 : effect.smoothing;
    sample.v_face = recover_lips ? 0 : effect.v_face;
    const bool exact = resolved == source->pts;
    if (exact) sample.source_reference.reset();
    const auto elapsed = SampleAge(source->pts, resolved);
    const auto age = float(elapsed.ticks) / elapsed.timescale;
    const auto age_weight = exact ? 1.0F : SmoothConfidence(.125F - age, 0, 1.0F / 24);
    for (auto& eye : sample.eyes) {
      eye.strength *= !recover_lips && (exact || eye.reference) ? effect.eye_enlargement * age_weight : 0.0F;
      if (exact || eye.strength == 0) eye.reference.reset();
    }
    if (sample.skin) {
      auto& skin = *sample.skin;
      skin.strength = recover_lips ? 0 : effect.brightening;
      if (!exact) skin.strength *= std::clamp((.125F - age) * 24.0F, 0.0F, 1.0F);
      if (skin.strength == 0) sample.skin.reset();
    }
    if (sample.lips && effect.lipstick.strength > 0 && effect.lipstick.color.alpha > 0) {
      auto& lips = *sample.lips;
      lips.color = effect.lipstick.color;
      lips.strength *= effect.lipstick.strength * lips.color.alpha;
      if (exact) {
        lips.reference.reset();
      } else if (lips.reference) {
        lips.motion_hint = LipMotionHint(state, sample.texture_to_face_uv, source->pts);
        lips.after_miss = recover_lips;
        lips.strength *= std::clamp((.16F - age) * 14.0F, 0.0F, 1.0F);
      } else {
        lips.strength = 0;
      }
    }
    if (sample.lips && (effect.lipstick.strength == 0 || effect.lipstick.color.alpha == 0 || sample.lips->strength == 0))
      sample.lips.reset();
    if (sample.smoothing == 0 && sample.v_face == 0 && !sample.lips && !sample.skin &&
        std::ranges::none_of(sample.eyes, [](const auto& eye) { return eye.strength > 0; })) return;
    entity.assign<FaceBeautySample>(sample);
  });
  std::erase_if(impl_->sources, [&](const auto& entry) {
    return !entry.first || (realtime && !entry.first.template has_component<FaceBeauty>());
  });
  if (next_readback) {
    auto& source = *next_readback;
    const auto size = AnalysisSize(source.Size(), source.analysis_to_texture);
    auto result = render::detail::QueueBgfxAnalysis(device->device, *source.texture, {source.analysis_to_texture}, size);
    if (result) {
      next_state->readback = SourceState::Readback{source.pts, std::move(result)};
      next_state->readback_order = ++impl_->readback_order;
    }
  }
}

} // namespace huxerui::avkit::detail
