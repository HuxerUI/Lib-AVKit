#include "render/pag/pag_frame_renderer.h"
#include "render/bgfx/video_texture_internal.h"
#include "render/texture_backing.h"

#import <Metal/Metal.h>

#include <algorithm>
#include <stdexcept>
#include <vector>

namespace huxerui::avkit::detail {
namespace {

pag::BackendTexture PagTexture(render::RenderBackend& backend, const render::Texture& image) {
  const auto handle = render::detail::GetBgfxInteropTexture(backend, image);
  auto texture = (__bridge id<MTLTexture>)(reinterpret_cast<void*>(handle));
  if (!texture) throw std::runtime_error("PAG requires a Metal texture from the macOS compositor");
  return {pag::MtlTextureInfo{(__bridge void*)texture}, static_cast<int>(texture.width),
          static_cast<int>(texture.height)};
}

class PagMetalTarget final : public PagGpuTarget {
public:
  PagMetalTarget(render::RenderBackend& backend, PixelSize size) : backend_(backend), size_(size) {}

  render::Texture Draw(pag::PAGPlayer& player) override {
    auto available = std::ranges::find_if(outputs_, [](const auto& output) {
      return TextureAccess::Backing(output.image).use_count() == 1;
    });
    auto& output = available != outputs_.end() ? *available : AddOutput();
    player.setSurface(output.surface);
    player.flush();
    if (!output.surface->waitUntilCompleted()) throw std::runtime_error("PAG Metal rendering did not complete");
    return output.image;
  }

private:
  struct Output {
    render::Texture image;
    std::shared_ptr<pag::PAGSurface> surface;
  };

  Output& AddOutput() {
    auto image = render::detail::CreateBgfxInteropTexture(backend_, {size_, render::PixelFormat::Bgra8Unorm});
    auto surface = pag::PAGSurface::MakeFrom(PagTexture(backend_, image), pag::ImageOrigin::TopLeft);
    if (!surface) throw std::runtime_error("Cannot wrap the macOS PAG render texture");
    return outputs_.emplace_back(Output{std::move(image), std::move(surface)});
  }

  render::RenderBackend& backend_;
  PixelSize size_;
  std::vector<Output> outputs_;
};

} // namespace

std::unique_ptr<PagGpuTarget> CreatePagGpuTarget(render::RenderBackend& backend, PixelSize size) {
  return std::make_unique<PagMetalTarget>(backend, size);
}

std::shared_ptr<pag::PAGImage> ImportPagTransitionImage(render::RenderBackend& backend, const render::Texture& image) {
  const auto origin = image.Origin() == render::RowOrigin::TopLeft ? pag::ImageOrigin::TopLeft : pag::ImageOrigin::BottomLeft;
  return pag::PAGImage::FromTexture(PagTexture(backend, image), origin);
}

} // namespace huxerui::avkit::detail
