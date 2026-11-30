#include "ncnn_model.h"

#include "project/resource_internal.h"

#include <limits>
#include <map>
#include <utility>

namespace huxerui::avkit::analysis {
namespace {

using namespace media;
using namespace detail;
using avkit::detail::NcnnModelResource;

class NcnnProvider final : public AnalysisProvider {
public:
  explicit NcnnProvider(std::shared_ptr<const avkit::detail::ResourceCatalog> resources)
      : resources_(std::move(resources)) {}

  Result<AnalysisWindow, std::string> Probe(const AnalysisConfig& config) const override {
    using ProbeResult = Result<AnalysisWindow, std::string>;
    if (config.capability != AnalysisCapability::PortraitMask && !config.model_id.empty())
      return ProbeResult::Failure("The ncnn landmark capability uses its default model pack");
    switch (config.capability) {
      case AnalysisCapability::FaceLandmarks:
        if (!resources_->FindModel(NcnnModelKind::YuNetFace)) return ProbeResult::Failure("YuNet model pack is missing");
        break;
      case AnalysisCapability::BodyLandmarks:
        if (!HasBodyHand() || config.uses_roi) return ProbeResult::Failure("Body landmarks require a full picture and a body pack");
        break;
      case AnalysisCapability::HandLandmarks:
        if (!HasBodyHand() || !config.uses_roi) return ProbeResult::Failure("Hand landmarks require body regions and a hand pack");
        break;
      case AnalysisCapability::PortraitMask:
        if (config.uses_roi) return ProbeResult::Failure("Portrait coverage requires a full picture");
        if (!PortraitModelFor(config.model_id)) {
          const auto id = config.model_id.empty() ? "MediaPipe Selfie Segmentation" : config.model_id;
          return ProbeResult::Failure("Unavailable ncnn portrait model: " + std::string(id));
        }
        break;
      case AnalysisCapability::DepthMap:
        return ProbeResult::Failure("The ncnn provider has no metric depth model");
    }
    const auto& format = config.format;
    if (config.storage != VideoStorage::Cpu || format.pixel_format != VideoPixelFormat::I420 ||
        format.rotation != VideoRotation::None || format.matrix == ColorMatrix::BT2020 ||
        format.transfer == ColorTransfer::PQ || format.transfer == ColorTransfer::HLG ||
        format.transfer == ColorTransfer::Linear || !format.Validate())
      return ProbeResult::Failure("ncnn requires unrotated SDR I420 CPU pictures");
    const auto& visible = format.visible;
    if (visible.width > std::numeric_limits<int>::max() / 3 || visible.height > std::numeric_limits<int>::max() ||
        std::size_t(visible.width) > std::numeric_limits<std::size_t>::max() / 3 / visible.height)
      return ProbeResult::Failure("ncnn input dimensions exceed the addressable image size");
    return ProbeResult::Success(AnalysisWindow{.stateful = config.capability == AnalysisCapability::BodyLandmarks});
  }

  std::unique_ptr<AnalysisSession> Open(const AnalysisConfig& config) override {
    if (!Probe(config).Succeeded()) return {};
    if (config.capability == AnalysisCapability::FaceLandmarks) {
      if (!face_) face_ = LoadFace(Read(*resources_->FindModel(NcnnModelKind::YuNetFace)));
      return OpenFace(face_, config);
    }
    if (config.capability == AnalysisCapability::PortraitMask) {
      const auto& model = *PortraitModelFor(config.model_id);
      auto& network = portraits_[&model];
      if (!network) {
        const auto* name = model.kind == NcnnModelKind::MediaPipeSelfie ? "MediaPipe Selfie Segmentation" : "PP-HumanSegV2-Lite";
        network = LoadPortrait(Read(model), name);
      }
      return OpenPortrait(network, config);
    }
    if (!body_hand_) {
      body_hand_ = LoadBodyHand({
          Read(*resources_->FindModel(NcnnModelKind::PersonDetector)),
          Read(*resources_->FindModel(NcnnModelKind::BodyLandmarks)),
          Read(*resources_->FindModel(NcnnModelKind::PalmDetector)),
          Read(*resources_->FindModel(NcnnModelKind::HandLandmarks)),
      });
    }
    return OpenBodyHand(body_hand_, config);
  }

private:
  NcnnModelAssets Read(const NcnnModelResource& model) const {
    return {avkit::detail::ReadResourceBytes(*resources_, model.parameters),
            avkit::detail::ReadResourceBytes(*resources_, model.weights)};
  }

  bool HasBodyHand() const {
    return resources_->FindModel(NcnnModelKind::PersonDetector) && resources_->FindModel(NcnnModelKind::BodyLandmarks) &&
        resources_->FindModel(NcnnModelKind::PalmDetector) && resources_->FindModel(NcnnModelKind::HandLandmarks);
  }

  const NcnnModelResource* PortraitModelFor(const std::string& id) const {
    if (id.empty()) return resources_->FindModel(NcnnModelKind::MediaPipeSelfie);
    const auto* model = resources_->Find<NcnnModelResource>(ResourceRef{id});
    if (model && (model->kind == NcnnModelKind::MediaPipeSelfie || model->kind == NcnnModelKind::PPHumanSegV2Lite))
      return model;
    return nullptr;
  }

  std::shared_ptr<const avkit::detail::ResourceCatalog> resources_;
  std::shared_ptr<const YuNet> face_;
  std::shared_ptr<const BodyHandModels> body_hand_;
  std::map<const NcnnModelResource*, std::shared_ptr<PortraitModel>> portraits_;
};

} // namespace

std::shared_ptr<AnalysisProvider> detail::CreateNcnnAnalysisProvider(
    std::shared_ptr<const avkit::detail::ResourceCatalog> resources) {
  for (const auto& [key, resource] : resources->Entries())
    if (dynamic_cast<const NcnnModelResource*>(resource.get())) return std::make_shared<NcnnProvider>(std::move(resources));
  return {};
}

} // namespace huxerui::avkit::analysis
