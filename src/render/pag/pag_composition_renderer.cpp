#include "pag_composition_renderer.h"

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

void ValidateInput(const Texture& texture) {
  const auto image = texture.Info();
  if (!texture || !image.size.width || !image.size.height ||
      (image.format != PixelFormat::Rgba8Unorm && image.format != PixelFormat::Bgra8Unorm) ||
      texture.Alpha() != AlphaMode::Premultiplied)
    throw std::invalid_argument("PAG slots require completed premultiplied RGBA8 or BGRA8 textures");
}

} // namespace

struct PagCompositionRenderer::Impl {
  Impl(const ResourceCatalog& catalog, const ResourceRef& resource, PixelSize size,
       RenderBackend& backend, const PagReplacements* replacements)
      : backend(backend), size(size), slots(catalog.Get<PagMetadata>(resource).image_slots) {
    if (!size.width || !size.height || size.width > 8192 || size.height > 8192)
      throw std::invalid_argument("Invalid PAG composition output dimensions");
    detail::PagFontCache fonts;
    this->asset = detail::ResolvePagAsset(PagOverlay{resource, replacements ? *replacements : PagReplacements{}}, catalog, fonts);
    composition = detail::OpenPagAnimation(catalog, asset);
    editable = composition->getEditableIndices(pag::LayerType::Image);
    duration = {composition->duration(), 1'000'000};
    const auto count = std::round(double(duration.ticks) * composition->frameRate() / duration.timescale);
    if (!std::isfinite(count) || count < 1 || count > std::numeric_limits<std::uint32_t>::max())
      throw std::invalid_argument("Invalid PAG composition frame count");
    frames = static_cast<std::uint32_t>(count);
    player.setComposition(composition);
    player.setScaleMode(pag::PAGScaleMode::Stretch);
    player.setMaxFrameRate(composition->frameRate());
  }

  Texture Draw() {
    if (target) return target->Draw(player);
    if (!surface) {
      surface = pag::PAGSurface::MakeOffscreen(static_cast<int>(size.width), static_cast<int>(size.height));
      if (!surface) throw std::runtime_error("Cannot create an offscreen PAG composition surface");
      player.setSurface(surface);
    }
    player.flush();
    const auto stride = std::size_t(size.width) * 4;
    auto pixels = std::make_shared<Bytes>(stride * size.height);
    if (!surface->readPixels(pag::ColorType::RGBA_8888, pag::AlphaType::Premultiplied, pixels->data(), stride))
      throw std::runtime_error("Cannot read the rendered PAG composition");
    auto output = backend.UploadTexture({{size, PixelFormat::Rgba8Unorm}, BufferReference(*pixels, pixels), stride});
    if (!output.Succeeded()) throw std::runtime_error(output.Error().message);
    return std::move(output).Value();
  }

  RenderBackend& backend;
  PixelSize size;
  std::vector<PagEditableSlot> slots;
  std::vector<int> editable, active_slots;
  media::MediaTimestamp duration;
  std::uint32_t frames;
  bool target_selected{};
  std::unique_ptr<detail::PagGpuTarget> target;
  std::shared_ptr<pag::PAGSurface> surface;
  detail::ResolvedPagAsset asset;
  std::shared_ptr<pag::PAGFile> composition;
  pag::PAGPlayer player;
};

PagCompositionRenderer::PagCompositionRenderer(const ResourceRef& source, const ResourceCatalog& resources, PixelSize size,
                                               RenderBackend& backend, const PagReplacements* replacements)
    : impl_(std::make_unique<Impl>(resources, source, size, backend, replacements)) {}

PagCompositionRenderer::~PagCompositionRenderer() = default;

Texture PagCompositionRenderer::Sample(media::MediaTimestamp offset, std::optional<media::MediaTimestamp> duration,
                                       std::span<const Input> inputs) {
  auto& state = *impl_;
  const auto index = detail::UniformFrameIndex(offset, duration.value_or(state.duration), state.frames);
  std::vector<int> selected;
  std::vector<std::shared_ptr<pag::PAGImage>> images;
  selected.reserve(inputs.size());
  images.reserve(inputs.size());
  for (const auto& input : inputs) {
    const auto slot = detail::PagEditableIndex(state.slots, input.name);
    if (std::ranges::find(state.editable, slot) == state.editable.end() ||
        std::ranges::find(selected, slot) != selected.end())
      throw std::invalid_argument("Each PAG input needs a distinct editable image slot");
    ValidateInput(input.texture);
    auto image = detail::ImportPagImage(state.backend, input.texture);
    if (!image) throw std::runtime_error("Cannot import the PAG slot texture");
    selected.push_back(slot);
    images.push_back(std::move(image));
  }
  if (!state.target_selected) {
    state.target = detail::CreatePagGpuTarget(state.backend, state.size);
    state.target_selected = true;
  }
  for (const auto slot : state.active_slots) {
    if (std::ranges::find(selected, slot) == selected.end()) state.composition->replaceImage(slot, {});
  }
  for (std::size_t input = 0; input < selected.size(); ++input)
    state.composition->replaceImage(selected[input], std::move(images[input]));
  state.active_slots = std::move(selected);
  // PAG converts progress to whole microseconds. Sample the interior of the selected authored frame.
  state.player.setProgress((index + 0.5) / state.frames);
  return state.Draw();
}

} // namespace huxerui::avkit
