#include "pag_transition_renderer.h"

#include "pag_asset.h"
#include "pag_frame_renderer.h"
#include "project/resource_internal.h"
#include "render/backend.h"
#include "support/media_time.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <stdexcept>

namespace huxerui::avkit {
namespace {

using namespace render;

void ValidateInput(const Texture& texture, PixelSize size) {
  const auto image = texture.Info();
  if (!texture || image.size != size ||
      (image.format != PixelFormat::Rgba8Unorm && image.format != PixelFormat::Bgra8Unorm) ||
      texture.Alpha() != AlphaMode::Premultiplied)
    throw std::invalid_argument("PAG transition requires completed premultiplied RGBA8 or BGRA8 textures");
}

} // namespace

struct PagTransitionRenderer::Impl {
  Impl(const ResourceCatalog& catalog, const ResourceRef& resource, PixelSize size,
       int outgoing, int incoming, RenderBackend& backend)
      : backend(backend), size(size), outgoing_index(outgoing), incoming_index(incoming) {
    if (!size.width || !size.height || size.width > 8192 || size.height > 8192)
      throw std::invalid_argument("Invalid PAG transition output dimensions");
    composition = detail::LoadPagFile(catalog, resource);
    if (!composition) throw std::invalid_argument("Invalid PAG transition composition");
    const auto editable = composition->getEditableIndices(pag::LayerType::Image);
    if (outgoing == incoming || std::ranges::find(editable, outgoing) == editable.end() ||
        std::ranges::find(editable, incoming) == editable.end())
      throw std::invalid_argument("A PAG transition needs two distinct editable image indices");
    const auto count = std::floor(double(composition->duration()) * composition->frameRate() / 1'000'000);
    if (!std::isfinite(count) || count < 1 || count > std::numeric_limits<std::uint32_t>::max())
      throw std::invalid_argument("Invalid PAG transition frame count");
    frames = static_cast<std::uint32_t>(count);
    player.setComposition(composition);
    player.setScaleMode(pag::PAGScaleMode::Stretch);
    player.setMaxFrameRate(composition->frameRate());
  }

  Texture Draw() {
    if (target) return target->Draw(player);
    if (!surface) {
      surface = pag::PAGSurface::MakeOffscreen(static_cast<int>(size.width), static_cast<int>(size.height));
      if (!surface) throw std::runtime_error("Cannot create an offscreen PAG transition surface");
      player.setSurface(surface);
    }
    player.flush();
    const auto stride = std::size_t(size.width) * 4;
    auto pixels = std::make_shared<Bytes>(stride * size.height);
    if (!surface->readPixels(pag::ColorType::RGBA_8888, pag::AlphaType::Premultiplied, pixels->data(), stride))
      throw std::runtime_error("Cannot read the rendered PAG transition");
    auto output = backend.UploadTexture({{size, PixelFormat::Rgba8Unorm}, BufferReference(*pixels, pixels), stride});
    if (!output.Succeeded()) throw std::runtime_error(output.Error().message);
    return std::move(output).Value();
  }

  RenderBackend& backend;
  PixelSize size;
  int outgoing_index, incoming_index;
  std::uint32_t frames;
  bool target_selected{};
  std::unique_ptr<detail::PagGpuTarget> target;
  std::shared_ptr<pag::PAGSurface> surface;
  std::shared_ptr<pag::PAGFile> composition;
  pag::PAGPlayer player;
};

PagTransitionRenderer::PagTransitionRenderer(const ResourceRef& source, const ResourceCatalog& resources, PixelSize size,
                                             RenderBackend& backend) {
  const auto& metadata = resources.Get<PagMetadata>(source);
  if (!metadata.transition_slots) throw std::invalid_argument("A PAG transition needs two named image slots");
  const auto& [outgoing, incoming] = *metadata.transition_slots;
  impl_ = std::make_unique<Impl>(resources, source, size, detail::PagEditableIndex(metadata.image_slots, outgoing),
                                detail::PagEditableIndex(metadata.image_slots, incoming), backend);
}

PagTransitionRenderer::~PagTransitionRenderer() = default;

Texture PagTransitionRenderer::Sample(media::MediaTimestamp offset, media::MediaTimestamp duration,
                                      const Texture& outgoing, const Texture& incoming) {
  auto& state = *impl_;
  const auto index = detail::UniformFrameIndex(offset, duration, state.frames);
  ValidateInput(outgoing, state.size);
  ValidateInput(incoming, state.size);
  if (!state.target_selected) {
    state.target = detail::CreatePagGpuTarget(state.backend, state.size);
    state.target_selected = true;
  }
  const auto from = detail::ImportPagTransitionImage(state.backend, outgoing);
  const auto to = detail::ImportPagTransitionImage(state.backend, incoming);
  if (!from || !to) throw std::runtime_error("Cannot import the PAG transition input textures");
  state.composition->replaceImage(state.outgoing_index, from);
  state.composition->replaceImage(state.incoming_index, to);
  // PAG converts progress to whole microseconds. Sample the interior of the selected authored frame.
  state.player.setProgress((index + 0.5) / state.frames);
  return state.Draw();
}

} // namespace huxerui::avkit
