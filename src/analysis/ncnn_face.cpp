#include "ncnn_model.h"

#include "project/resource_internal.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <numeric>
#include <stdexcept>
#include <utility>

namespace huxerui::avkit::analysis::detail {
namespace {

using namespace media;
using Detections = std::vector<LandmarkDetection>;
using DetectionResult = Result<std::optional<Detections>, std::string>;

constexpr int kInputSize = 640;
constexpr float kDetectionThreshold = 0.70F;
constexpr float kOverlapThreshold = 0.30F;
constexpr std::array kOutputNames{"out0", "out1", "out2", "out3", "out4", "out5", "out6", "out7", "out8", "out9",
                                   "out10", "out11"};
constexpr std::array kPointNames{"right_eye", "left_eye", "nose_tip", "right_mouth_corner", "left_mouth_corner"};

struct Face {
  Rect bounds;
  float score;
  std::array<Point, kPointNames.size()> points;
};

float Overlap(const Rect& a, const Rect& b) {
  const auto width = std::max(0.F, std::min(a.x + a.width, b.x + b.width) - std::max(a.x, b.x));
  const auto height = std::max(0.F, std::min(a.y + a.height, b.y + b.height) - std::max(a.y, b.y));
  const auto area = width * height;
  return area / (a.width * a.height + b.width * b.height - area);
}

bool HasOutputShape(const ncnn::Mat& output, int cells, int values) {
  return output.dims == 2 && output.h == cells && output.w == values && output.elempack == 1 &&
         output.elemsize == sizeof(float);
}

void DecodeFaces(std::vector<Face>& faces, const ncnn::Mat& classes, const ncnn::Mat& objects,
                 const ncnn::Mat& boxes, const ncnn::Mat& landmarks, int stride) {
  const auto side = kInputSize / stride;
  const auto cells = side * side;
  if (!HasOutputShape(classes, cells, 1) || !HasOutputShape(objects, cells, 1) ||
      !HasOutputShape(boxes, cells, 4) || !HasOutputShape(landmarks, cells, 10))
    throw std::runtime_error("Unexpected YuNet output shape");

  const float step = float(stride) / kInputSize;
  for (int index = 0; index < cells; ++index) {
    const auto score = std::sqrt(std::clamp(classes.row(index)[0], 0.F, 1.F) *
                                 std::clamp(objects.row(index)[0], 0.F, 1.F));
    if (!(score >= kDetectionThreshold)) continue;
    const int column = index % side, row = index / side;
    const auto* box = boxes.row(index);
    const auto width = std::exp(box[2]) * step, height = std::exp(box[3]) * step;
    const auto x = (column + box[0]) * step - width / 2;
    const auto y = (row + box[1]) * step - height / 2;
    if (!(width > 0 && height > 0 && std::isfinite(width * height) && std::isfinite(x) && std::isfinite(y))) continue;
    Face face{{x, y, width, height}, score, {}};
    const auto* points = landmarks.row(index);
    for (std::size_t i = 0; i < face.points.size(); ++i)
      face.points[i] = {(column + points[2 * i]) * step, (row + points[2 * i + 1]) * step};
    faces.push_back(face);
  }
}

} // namespace

class YuNet {
public:
  explicit YuNet(const NcnnModelAssets& assets) : model_(assets, kOutputNames, "YuNet") {}

  std::optional<Face> Detect(const ncnn::Mat& input) const {
    auto extractor = model_.Extract(input);
    std::array<ncnn::Mat, kOutputNames.size()> outputs;
    for (std::size_t i = 0; i < outputs.size(); ++i) {
      if (extractor.extract(kOutputNames[i], outputs[i])) throw std::runtime_error("Cannot extract YuNet landmarks");
    }
    std::vector<Face> faces;
    constexpr std::array strides{8, 16, 32};
    for (std::size_t i = 0; i < strides.size(); ++i)
      DecodeFaces(faces, outputs[i], outputs[i + 3], outputs[i + 6], outputs[i + 9], strides[i]);
    if (faces.empty()) return std::nullopt;
    const auto best = std::ranges::max_element(faces, {}, &Face::score);
    if (std::ranges::any_of(faces, [&](const Face& face) {
          return &face != &*best && Overlap(face.bounds, best->bounds) <= kOverlapThreshold;
        })) return std::nullopt;
    return *best;
  }

private:
  Network model_;
};

class FaceMesh {
public:
  FaceMesh(const NcnnModelAssets& detector, const NcnnModelAssets& landmarks)
      : detector_(detector), landmarks_(landmarks, kOutputs, "MediaPipe face mesh") {}

  std::optional<FaceMeshPoints> Detect(const render::ImagePixels& input, std::stop_token stop) const {
    using enum render::PixelFormat;
    if (!input.Validate() || (input.info.format != Rgba8Unorm && input.info.format != Bgra8Unorm)) return {};
    const auto width = int(input.info.size.width), height = int(input.info.size.height);
    CpuImage picture{width, height, std::vector<unsigned char>(std::size_t(width) * height * 3)};
    const auto bytes = input.bytes.AsBytes();
    const bool rgba = input.info.format == Rgba8Unorm;
    for (int y = 0; y < height; ++y) {
      if (stop.stop_requested()) return {};
      const auto row = input.origin == render::RowOrigin::TopLeft ? y : height - 1 - y;
      const auto* from = bytes.data() + row * input.row_bytes;
      auto* to = picture.bgr.data() + std::size_t(y) * width * 3;
      for (int x = 0; x < width; ++x, from += 4, to += 3) {
        to[0] = std::to_integer<unsigned char>(from[rgba ? 2 : 0]);
        to[1] = std::to_integer<unsigned char>(from[1]);
        to[2] = std::to_integer<unsigned char>(from[rgba ? 0 : 2]);
      }
    }
    const auto detector_input = ncnn::Mat::from_pixels_resize(picture.bgr.data(), ncnn::Mat::PIXEL_BGR,
                                                               width, height, kInputSize, kInputSize);
    const auto face = detector_.Detect(detector_input);
    if (!face || stop.stop_requested()) return {};
    const auto& bounds = face->bounds;
    const auto size = 1.45F * std::max(bounds.width * width, bounds.height * height);
    const Point eyes{(face->points[1].x - face->points[0].x) * width,
                     (face->points[1].y - face->points[0].y) * height};
    const auto eye_width = std::hypot(eyes.x, eyes.y);
    if (!(size >= 32 && eye_width >= 4)) return {};
    const Point right{eyes.x / eye_width, eyes.y / eye_width};
    const ModelCrop crop{{(bounds.x + bounds.width / 2) * width, (bounds.y + bounds.height / 2) * height},
                         right, {-right.y, right.x}, size, size};
    auto extractor = landmarks_.Extract(Warp(picture, crop, kMeshSize));
    ncnn::Mat points, presence;
    if (extractor.extract("out0", points) || extractor.extract("out1", presence) ||
        points.w != 478 * 3 || points.h != 1 || points.c != 1 || points.elempack != 1 ||
        points.elemsize != sizeof(float) || presence.empty() || presence.elemsize != sizeof(float))
      throw std::runtime_error("Unexpected MediaPipe face mesh output");
    // The presence output carries a logit. Zero is the threshold for 50 percent presence.
    if (!(static_cast<const float*>(presence)[0] > 0) || stop.stop_requested()) return {};
    FaceMeshPoints mesh;
    const auto* coordinates = static_cast<const float*>(points);
    for (std::size_t i = 0; i < mesh.size(); ++i) {
      const auto point = crop.ToSource({coordinates[3 * i] / kMeshSize, coordinates[3 * i + 1] / kMeshSize});
      if (!std::isfinite(point.x) || !std::isfinite(point.y)) return {};
      mesh[i] = {point.x / width, point.y / height};
    }
    return mesh;
  }

private:
  static constexpr int kMeshSize = 256;
  static constexpr std::array kOutputs{"out0", "out1", "out2"};
  YuNet detector_;
  Network landmarks_;
};

std::shared_ptr<const FaceMesh> LoadFaceMesh(const avkit::detail::ResourceCatalog& catalog) {
  const auto* detector = catalog.FindModel(NcnnModelKind::YuNetFace);
  const auto* landmarks = catalog.FindModel(NcnnModelKind::MediaPipeFaceMesh);
  if (!detector || !landmarks) return {};
  const auto read = [&](const auto& model) {
    return NcnnModelAssets{avkit::detail::ReadResourceBytes(catalog, model.parameters),
                           avkit::detail::ReadResourceBytes(catalog, model.weights)};
  };
  return std::make_shared<FaceMesh>(read(*detector), read(*landmarks));
}

std::optional<FaceMeshPoints> DetectFaceMesh(const FaceMesh& model, const render::ImagePixels& image,
                                           std::stop_token stop) {
  return model.Detect(image, stop);
}

namespace {

constexpr int kPatchSize = 8;
constexpr float kReferenceSimilarity = 0.78F;
using FacePatch = std::array<float, kPatchSize * kPatchSize>;

std::optional<FacePatch> Describe(const VideoFrame& frame, const Face& face) {
  const auto& area = frame.format.visible;
  const float width = float(area.width), height = float(area.height);
  const auto& right = face.points[0];
  const auto& left = face.points[1];
  const Point origin{(left.x + right.x) * width / 2, (left.y + right.y) * height / 2};
  const Point axis{(left.x - right.x) * width, (left.y - right.y) * height};
  if (!(std::hypot(axis.x, axis.y) >= 2.F)) return std::nullopt;

  // Normalize the luma patch by eye position, scale, roll, and brightness before comparing it.
  const Plane y(frame.planes[0]);
  FacePatch patch;
  constexpr std::array offsets{-0.5F, 0.F, 0.5F};
  for (int row = 0; row < kPatchSize; ++row) {
    for (int col = 0; col < kPatchSize; ++col) {
      float luma = 0;
      for (const auto vertical : offsets) {
        const float v = (row + 0.5F + vertical) / kPatchSize * 1.85F - 0.65F;
        for (const auto horizontal : offsets) {
          const float u = (col + 0.5F + horizontal) / kPatchSize * 1.65F - 0.825F;
          const auto sx = origin.x + u * axis.x - v * axis.y;
          const auto sy = origin.y + u * axis.y + v * axis.x;
          if (!(sx >= 0 && sy >= 0 && sx < width && sy < height)) return std::nullopt;
          luma += y.At(area.x + std::uint32_t(sx), area.y + std::uint32_t(sy));
        }
      }
      patch[row * kPatchSize + col] = luma / (offsets.size() * offsets.size());
    }
  }
  const float mean = std::accumulate(patch.begin(), patch.end(), 0.F) / patch.size();
  for (auto& value : patch) value -= mean;
  const auto energy = std::inner_product(patch.begin(), patch.end(), patch.begin(), 0.F);
  if (energy < 16.F * patch.size()) return std::nullopt;
  const auto length = std::sqrt(energy);
  for (auto& value : patch) value /= length;
  return patch;
}

LandmarkDetection Landmarks(const Face& face) {
  LandmarkDetection result{{1, {}}, {}};
  result.landmarks.points.reserve(face.points.size() + 1);
  result.landmarks.points.push_back({"face_center", {face.bounds.x + face.bounds.width / 2,
                                                    face.bounds.y + face.bounds.height / 2}, {}});
  for (std::size_t i = 0; i < face.points.size(); ++i)
    result.landmarks.points.push_back({kPointNames[i], face.points[i], {}});
  return result;
}

class FaceSession final : public AnalysisSession {
public:
  FaceSession(std::shared_ptr<const YuNet> model, AnalysisConfig config) : model_(std::move(model)), config_(config) {}

  void Submit(AnalysisJob job, std::stop_token stop, Completion complete) override {
    auto result = Detect(job, stop);
    job.frames.clear();
    complete({job.id, job.target, std::move(result)});
  }

private:
  DetectionResult Detect(const AnalysisJob& job, std::stop_token stop) {
    if (stop.stop_requested()) return DetectionResult::Success(std::nullopt);
    if (job.frames.size() != 1 || job.frames.front().key != job.target || (!config_.uses_roi && !job.regions.empty()))
      return DetectionResult::Failure("YuNet needs exactly one target picture");
    const auto& frame = job.frames.front().image;
    if (frame.format != config_.format || frame.Storage() != config_.storage || frame.pts != job.target.pts ||
        !frame.Validate()) return DetectionResult::Failure("YuNet picture does not match the opened input format or PTS");
    if (referenced_ && !reference_) return DetectionResult::Success(Detections{});

    try {
      const auto picture = ConvertPicture(frame, stop);
      if (stop.stop_requested()) return DetectionResult::Success(std::nullopt);
      if (config_.uses_roi) {
        auto detections = DetectRegions(picture, job.regions, stop);
        if (stop.stop_requested()) return DetectionResult::Success(std::nullopt);
        return DetectionResult::Success(std::move(detections));
      }
      const auto input = ncnn::Mat::from_pixels_resize(picture.bgr.data(), ncnn::Mat::PIXEL_BGR, picture.width,
                                                       picture.height, kInputSize, kInputSize);
      const auto face = model_->Detect(input);
      const auto appearance = face ? Describe(frame, *face) : std::nullopt;
      if (stop.stop_requested()) return DetectionResult::Success(std::nullopt);
      if (!referenced_) {
        reference_ = appearance;
        referenced_ = true;
      }
      if (!appearance ||
          std::inner_product(appearance->begin(), appearance->end(), reference_->begin(), 0.F) < kReferenceSimilarity)
        return DetectionResult::Success(Detections{});
      return DetectionResult::Success(Detections{Landmarks(*face)});
    } catch (const std::exception& error) {
      return DetectionResult::Failure(error.what());
    }
  }

  Detections DetectRegions(const CpuImage& image, const std::vector<AnalysisRegion>& regions,
                           std::stop_token stop) const {
    Detections detections;
    for (std::size_t i = 0; i < regions.size() && !stop.stop_requested(); ++i) {
      const auto& region = regions[i];
      const auto& bounds = region.bounds;
      if (region.part != TrackedPart::Face || !(bounds.width > 0 && bounds.height > 0)) continue;
      const ModelCrop crop{{(bounds.x + bounds.width / 2) * image.width, (bounds.y + bounds.height / 2) * image.height},
                           {1, 0}, {0, 1}, bounds.width * image.width, bounds.height * image.height};
      const auto input = Warp(image, crop, kInputSize, 0, 255, true);
      auto face = model_->Detect(input);
      if (!face) continue;
      auto detection = Landmarks(*face);
      detection.region = i;
      detection.landmarks.subject_id = region.person.value;
      for (auto& landmark : detection.landmarks.points) {
        landmark.position = {bounds.x + landmark.position.x * bounds.width, bounds.y + landmark.position.y * bounds.height};
      }
      detections.push_back(std::move(detection));
    }
    return detections;
  }

  std::shared_ptr<const YuNet> model_;
  AnalysisConfig config_;
  std::optional<FacePatch> reference_;
  bool referenced_{};
};

} // namespace

std::shared_ptr<const YuNet> LoadFace(const NcnnModelAssets& assets) {
  return std::make_shared<YuNet>(assets);
}

std::unique_ptr<AnalysisSession> OpenFace(std::shared_ptr<const YuNet> model, const AnalysisConfig& config) {
  return std::make_unique<FaceSession>(std::move(model), config);
}

} // namespace huxerui::avkit::analysis::detail
