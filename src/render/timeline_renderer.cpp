#include "render/pag/pag_overlay_renderer.h"
#include "render/pag/pag_composition_renderer.h"
#include "render/render_passes.h"
#include "render/render_iteration.h"
#include "media/timeline_internal.h"

#include "project/resource_catalog.h"
#include <huxerui/avkit/timeline.h>
#include "render/bgfx/backend.h"

#include "render/bgfx/render_lease.h"
#include "render/bgfx/video_texture_internal.h"
#include "support/cancellation.h"
#include "ecs/decoded_image_cache.h"

#include <algorithm>
#include <list>
#include <span>
#include <stdexcept>
#include <unordered_map>
#include <utility>

namespace huxerui::avkit::render {
namespace {

using namespace media;
using detail::PassImageSlot;
using detail::PassRequest;
using detail::RenderPasses;

void Check(bool condition, const char* message) {
  if (!condition) throw std::runtime_error(message);
}

template<class T, class E> T Require(Result<T, E> result) {
  if (!result.Succeeded()) throw std::runtime_error(result.Error().message);
  return std::move(result).Value();
}

} // namespace

struct Compositor::Impl {
  Impl(ImageInfo target, std::shared_ptr<RenderBackend> backend)
      : target_(target), backend_(std::move(backend)) {}

  Texture Draw(const RenderPlan& plan, std::span<avkit::detail::TargetLayoutEntry> layouts) {
    if (plan.target != target_) throw std::invalid_argument("The render plan target does not match the compositor");
    UpdateResources(plan.resources_);
    effect_images_.BeginFrame();
    auto compiled = detail::CompileRenderPasses(plan, resources_,
        [this](const ResourceRef& key, std::optional<std::uint32_t> frame) {
          return frame ? effect_images_.LoadMaskFrame(Catalog(), key, *frame) : effect_images_.LoadImage(Catalog(), key);
        }, [this](const auto& shader) { return detail::PrepareBgfxEffectShader(*backend_, shader); });
    const bool pag_composition = std::ranges::any_of(compiled.passes.offscreen_passes, [](const auto& pass) {
      return pass.pag.has_value();
    });
    if (!overlays_) overlays_ = std::make_unique<avkit::detail::PagOverlayRenderer>(*backend_, resources_.get());
    std::vector<Texture> images(compiled.images.size());
    for (std::size_t index = 0; index < compiled.images.size(); ++index) {
      if (const auto* image = dynamic_cast<const ImageNode*>(compiled.images[index]))
        images[index] = PrepareTexture(image->pixels);
      else if (const auto* texture = dynamic_cast<const TextureNode*>(compiled.images[index]))
        images[index] = texture->texture;
    }
    std::vector<Texture> data;
    data.reserve(compiled.data.size());
    for (const auto& input : compiled.data) {
      if (const auto* pixels = std::get_if<ImagePixels>(&input)) data.push_back(PrepareTexture(*pixels));
      else data.push_back(std::get<Texture>(input));
    }
    auto request = overlays_->Prepare(std::move(compiled.passes), compiled.images,
                                      std::move(images), std::move(data), layouts);
    if (pag_composition) return DrawPagCompositions(std::move(request));
    pag_compositions_.clear();
    return RenderPassRequest(CompactImageInputs(std::move(request)));
  }

private:
  Texture PrepareTexture(const ImagePixels& pixels) {
    const auto found = std::ranges::find(uploaded_, pixels, &std::pair<ImagePixels, Texture>::first);
    if (found != uploaded_.end()) {
      uploaded_.splice(uploaded_.begin(), uploaded_, found);
      return uploaded_.front().second;
    }
    // Keep recent upload leases by retained pixel identity, including a single oversized input.
    constexpr std::size_t kUploadCacheBytes = 64 * 1024 * 1024;
    const auto bytes = pixels.bytes.AsBytes().size();
    const auto remaining = kUploadCacheBytes - std::min(bytes, kUploadCacheBytes);
    while (!uploaded_.empty() && (uploaded_.size() >= 32 || uploaded_bytes_ > remaining)) {
      uploaded_bytes_ -= uploaded_.back().first.bytes.AsBytes().size();
      uploaded_.pop_back();
    }
    auto texture = Require(backend_->UploadTexture(pixels));
    uploaded_.emplace_front(pixels, texture);
    uploaded_bytes_ += bytes;
    return texture;
  }

  static PassRequest CompactImageInputs(PassRequest request) {
    std::vector<bool> used(request.image_inputs.size());
    detail::VisitDrawLists(*request.plan, [&](auto draws) {
      detail::VisitImageSlots(draws, [&](PassImageSlot slot) {
        if (slot.IsInput()) used.at(slot.index) = true;
      });
    });
    if (std::ranges::all_of(used, [](bool present) { return present; })) return request;
    std::vector<std::uint32_t> slots(used.size());
    std::vector<Texture> retained;
    for (std::size_t index = 0; index < used.size(); ++index) {
      if (!used[index]) continue;
      slots[index] = static_cast<std::uint32_t>(retained.size());
      retained.push_back(std::move(request.image_inputs[index]));
    }
    auto plan = std::make_shared<RenderPasses>(*request.plan);
    detail::VisitDrawLists(*plan, [&](auto draws) {
      detail::VisitImageSlots(draws, [&](PassImageSlot& slot) {
        if (slot.IsInput()) slot.index = slots[slot.index];
      });
    });
    return {std::move(plan), std::move(retained), std::move(request.data_inputs)};
  }

  static PassRequest SelectPasses(const PassRequest& request, std::span<const detail::Draw> draws,
                                  std::span<const std::optional<PassImageSlot>> replacements,
                                  std::optional<PixelSize> extent = {}) {
    const auto& source = *request.plan;
    auto plan = std::make_shared<RenderPasses>();
    plan->target = source.target;
    if (extent) plan->target.size = *extent;
    std::vector<std::optional<PassImageSlot>> selected(source.offscreen_passes.size());
    const auto remap = [&](const auto& self, PassImageSlot& slot) -> void {
      if (slot.IsInput()) return;
      if (const auto& replacement = replacements[slot.index]) {
        slot = *replacement;
        return;
      }
      auto& moved = selected[slot.index];
      if (!moved) {
        auto pass = source.offscreen_passes.at(slot.index);
        Check(!pass.pag, "A referenced PAG composition has not been evaluated");
        detail::VisitImageSlots(std::span(pass.draws), [&](PassImageSlot& child) { self(self, child); });
        moved = PassImageSlot::PassOutput(static_cast<std::uint32_t>(plan->offscreen_passes.size()));
        plan->offscreen_passes.push_back(std::move(pass));
      }
      slot = *moved;
    };
    plan->final_draws.assign(draws.begin(), draws.end());
    detail::VisitImageSlots(std::span(plan->final_draws), [&](PassImageSlot& slot) { remap(remap, slot); });
    return CompactImageInputs({std::move(plan), request.image_inputs, request.data_inputs});
  }

  Texture DrawPagCompositions(PassRequest request) {
    const auto& source = *request.plan;
    std::vector<std::optional<PassImageSlot>> slots(source.offscreen_passes.size());
    std::vector<PagCompositionRenderer::Input> inputs;
    const auto frame = ++pag_frame_;
    for (std::size_t index = 0; index < source.offscreen_passes.size(); ++index) {
      const auto& pass = source.offscreen_passes[index];
      if (!pass.pag) continue;
      const auto& sample = *pass.pag;
      auto& composition = pag_compositions_[sample.instance.value];
      Check(composition.frame != frame, "A PAG instance can appear only once in a render plan");
      const bool same_replacements = composition.replacements == sample.replacements ||
          (composition.replacements && sample.replacements && *composition.replacements == *sample.replacements);
      if (!composition.animation || composition.resource != sample.resource || !same_replacements) {
        composition = {sample.resource,
                       std::make_unique<PagCompositionRenderer>(sample.resource, Catalog(), target_.size, *backend_,
                                                                sample.replacements.get()), sample.replacements};
      }
      composition.frame = frame;
      const auto read_image = [&](PassImageSlot image) {
        if (image.IsInput()) return request.image_inputs.at(image.index);
        if (const auto& output = slots.at(image.index)) return request.image_inputs.at(output->index);
        const auto& input = source.offscreen_passes.at(image.index);
        return RenderPassRequest(SelectPasses(request, input.draws, slots, input.extent));
      };
      const auto offscreen = std::ranges::count_if(sample.inputs, [&](const auto& input) {
        if (input.image.IsInput() || slots.at(input.image.index)) return false;
        const auto extent = source.offscreen_passes.at(input.image.index).extent;
        return !extent || *extent == target_.size;
      });
      // Keep composed inputs leased until libpag finishes consuming them.
      if (offscreen) detail::ReserveBgfxOutputSlots(*backend_, target_.size, static_cast<std::size_t>(offscreen) + 1);
      const auto names = sample.duration ? Catalog().Get<PagMetadata>(sample.resource).transition_slots : std::nullopt;
      Check(!sample.duration || (names && sample.inputs.size() == names->size()),
            "A PAG transition needs two named slots");
      inputs.reserve(sample.inputs.size());
      for (std::size_t input = 0; input < sample.inputs.size(); ++input) {
        const auto& item = sample.inputs[input];
        inputs.push_back({names ? (*names)[input] : item.name, read_image(item.image)});
      }
      slots[index] = PassImageSlot::Input(static_cast<std::uint32_t>(request.image_inputs.size()));
      request.image_inputs.push_back(composition.animation->Sample(sample.time, sample.duration, inputs));
      inputs.clear();
    }
    std::erase_if(pag_compositions_, [frame](const auto& entry) { return entry.second.frame != frame; });
    return RenderPassRequest(SelectPasses(request, source.final_draws, slots));
  }

  const ResourceCatalog& Catalog() const {
    if (!resources_) throw std::invalid_argument("A packaged input needs the frame resource catalog");
    return *resources_;
  }

  void UpdateResources(const std::shared_ptr<const ResourceCatalog>& resources) {
    if (resources_ == resources) return;
    overlays_.reset();
    pag_compositions_.clear();
    effect_images_ = {};
    resources_ = resources;
  }

  Texture RenderPassRequest(const PassRequest& request) {
    auto ticket = Require(detail::SubmitBgfxPasses(*backend_, request));
    Check(ticket.has_value(), "The composition target is busy");
    backend_->Pump();
    auto output = Require(backend_->TryTake(*ticket));
    Check(output.has_value(), "The composition target did not finish");
    return std::move(*output);
  }

public:
  VideoFrame EncoderFrame(const Texture& output, const VideoEncoderConfig& config, MediaTimestamp pts,
                          std::optional<MediaTimestamp> duration) {
    auto picture = MakeBgfxEncoderFrame(*backend_, output, config, pts, duration);
    if (!picture.Succeeded() && config.input_storage == VideoStorage::Platform &&
        picture.Error().code == RenderErrorCode::Unsupported) {
      throw PlatformEncoderInputError(picture.Error().message);
    }
    return Require(std::move(picture));
  }

  ImageInfo target_;
  std::shared_ptr<RenderBackend> backend_;

private:
  struct Composition {
    ResourceRef resource;
    std::unique_ptr<PagCompositionRenderer> animation;
    std::shared_ptr<const PagReplacements> replacements;
    std::uint64_t frame{};
  };

  std::shared_ptr<const ResourceCatalog> resources_;
  std::unique_ptr<avkit::detail::PagOverlayRenderer> overlays_;
  std::list<std::pair<ImagePixels, Texture>> uploaded_;
  std::size_t uploaded_bytes_{};
  std::unordered_map<std::uint64_t, Composition> pag_compositions_;
  avkit::detail::DecodedImageCache effect_images_;
  std::uint64_t pag_frame_{};
};

void RenderPlan::SetResources(const ResourceInputs& resources) {
  resources_ = avkit::detail::ResourceAccess::Catalog(resources);
}

std::unique_ptr<Compositor> Compositor::Open(ImageInfo target, std::stop_token stop, RenderPlatformHandles platform) {
  auto backend = detail::OpenBgfxBackend(target, platform, stop);
  if (!backend) return {};
  auto impl = std::make_unique<Impl>(target, std::move(backend));
  if (stop.stop_requested()) return {};
  return std::unique_ptr<Compositor>(new Compositor(std::move(impl)));
}

Compositor::Compositor(std::unique_ptr<Impl> impl) : impl_(std::move(impl)) {}

Compositor::~Compositor() = default;

Texture Compositor::ImportTexture(const ExternalTexture& texture) {
  return Require(impl_->backend_->ImportTexture(texture));
}

Texture Compositor::UploadTexture(const ImagePixels& pixels) {
  return Require(impl_->backend_->UploadTexture(pixels));
}

Texture Compositor::Draw(const RenderPlan& plan) {
  return impl_->Draw(plan, {});
}

Result<void, RenderError> Compositor::PublishPreview(PreviewTexture& preview, const Texture& output) {
  return preview.Publish(*impl_->backend_, output);
}

VideoFrame Compositor::EncoderFrame(const Texture& output, const VideoEncoderConfig& config,
                                          MediaTimestamp pts, std::optional<MediaTimestamp> duration) {
  return impl_->EncoderFrame(output, config, pts, duration);
}

} // namespace huxerui::avkit::render

namespace huxerui::avkit {

void ExportProject(std::shared_ptr<const ProjectSnapshot> project, const File& destination,
                   const FileExportSettings& settings, const TimelineExportOptions& options) {
  if (!project) throw std::invalid_argument("Export needs a project snapshot");
  detail::CheckCancelled(options.stop);
  auto* preview = options.preview;
  if (preview) preview->Suspend();
  struct ResumePreview {
    TimelinePreviewSession* preview;

    ~ResumePreview() { if (preview) preview->Resume(); }
  } resume{preview};
  render::detail::RunRenderIteration([&] {
    const auto& visible = settings.video.input.visible;
    const auto size = visible.width && visible.height ? PixelSize{visible.width, visible.height} : project->canvas_size;
    auto renderer = render::Compositor::Open({size, render::PixelFormat::Rgba8Unorm}, options.stop);
    detail::CheckCancelled(options.stop);
    if (!renderer) throw std::runtime_error("Cannot open the export compositor");
    const auto compose = [&](const TimelineFrame& frame, const media::VideoEncoderConfig& config,
                             media::MediaTimestamp duration) {
      detail::CheckCancelled(options.stop);
      media::VideoFrame output;
      render::detail::RunRenderIteration([&] {
        output = renderer->EncoderFrame(renderer->Draw(*frame.plan), config, frame.pts, duration);
        return false;
      });
      detail::CheckCancelled(options.stop);
      return output;
    };
    const auto& compositor = detail::CompositorAccess::GetImpl(*renderer);
    detail::ExportTimeline(std::move(project), destination, settings,
        compositor.backend_, compositor.target_, compose, options);
    return false;
  });
}

const render::Compositor::Impl& detail::CompositorAccess::GetImpl(const render::Compositor& compositor) {
  return *compositor.impl_;
}

render::RenderBackend& detail::CompositorAccess::Device(render::Compositor& compositor) {
  return *compositor.impl_->backend_;
}

render::Texture detail::CompositorAccess::Draw(render::Compositor& compositor, const render::RenderPlan& plan,
                                               std::vector<TargetLayoutEntry>& layouts) {
  return compositor.impl_->Draw(plan, layouts);
}

std::unique_ptr<render::Compositor> detail::CompositorAccess::ShareDevice(
    render::Compositor& compositor, render::ImageInfo target) {
  return std::unique_ptr<render::Compositor>(new render::Compositor(
      std::make_unique<render::Compositor::Impl>(target, compositor.impl_->backend_)));
}

Result<render::PreviewFrameCommit, render::RenderError> detail::CompositorAccess::PreparePreview(
    render::Compositor& compositor, render::PreviewTexture& preview, const render::Texture& output) {
  return preview.Prepare(*compositor.impl_->backend_, output);
}

std::unique_ptr<TimelineSampler> TimelineSampler::Open(std::shared_ptr<const ProjectSnapshot> project,
    const render::Compositor& compositor, TimelineSamplingOptions options) {
  const auto& impl = detail::CompositorAccess::GetImpl(compositor);
  return detail::TimelineSamplerAccess::Open(std::move(project), std::move(options), impl.backend_, impl.target_);
}

} // namespace huxerui::avkit
