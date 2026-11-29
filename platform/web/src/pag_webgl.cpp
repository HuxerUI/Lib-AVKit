#include "render/pag/pag_frame_renderer.h"
#include "render/bgfx/video_texture_internal.h"
#include "render/texture_backing.h"

#include <GLES3/gl3.h>
#include <emscripten/html5.h>

#include <algorithm>
#include <stdexcept>
#include <vector>

namespace huxerui::avkit::detail {

void ConfigurePagVideoDecoder();

namespace {

pag::BackendTexture PagTexture(render::RenderBackend& backend, const render::Texture& image) {
  const auto handle = render::detail::GetBgfxInteropTexture(backend, image);
  if (!handle || image.Info().format != render::PixelFormat::Rgba8Unorm)
    throw std::runtime_error("PAG requires an RGBA8 texture from the WebGL compositor");
  const auto [width, height] = image.Info().size;
  return {pag::GLTextureInfo{static_cast<GLuint>(handle), GL_TEXTURE_2D, GL_RGBA8},
          static_cast<int>(width), static_cast<int>(height)};
}

pag::ImageOrigin PagOrigin(const render::Texture& image) {
  return image.Origin() == render::RowOrigin::TopLeft ? pag::ImageOrigin::TopLeft : pag::ImageOrigin::BottomLeft;
}

class PagWebGlTarget final : public PagGpuTarget {
public:
  PagWebGlTarget(render::RenderBackend& backend, PixelSize size) : backend_(backend), size_(size) {}

  render::Texture Draw(pag::PAGPlayer& player) override {
    auto available = std::ranges::find_if(outputs_, [](const auto& output) {
      return TextureAccess::Backing(output.image).use_count() == 1;
    });
    auto& output = available != outputs_.end() ? *available : AddOutput();
    player.setSurface(output.surface);
    player.flush();
    if (!output.surface->waitUntilCompleted()) throw std::runtime_error("PAG WebGL rendering did not complete");
    return output.image;
  }

private:
  struct Output {
    render::Texture image;
    std::shared_ptr<pag::PAGSurface> surface;
  };

  Output& AddOutput() {
    auto image = render::detail::CreateBgfxInteropTexture(backend_, {size_, render::PixelFormat::Rgba8Unorm});
    auto surface = pag::PAGSurface::MakeFrom(PagTexture(backend_, image), PagOrigin(image));
    if (!surface) throw std::runtime_error("Cannot wrap the WebGL PAG render texture");
    return outputs_.emplace_back(Output{std::move(image), std::move(surface)});
  }

  render::RenderBackend& backend_;
  PixelSize size_;
  std::vector<Output> outputs_;
};

} // namespace

void InitializePagRuntime() {
  static const bool initialized = [] {
    pag::PAGFont::SetFallbackFontNames({"Arial", "sans-serif", "Apple Color Emoji", "Segoe UI Emoji", "Noto Color Emoji"});
    ConfigurePagVideoDecoder();
    return true;
  }();
  (void)initialized;
}

std::unique_ptr<PagGpuTarget> CreatePagGpuTarget(render::RenderBackend& backend, PixelSize size) {
  if (!emscripten_webgl_get_current_context()) throw std::runtime_error("PAG requires a current WebGL context");
  return std::make_unique<PagWebGlTarget>(backend, size);
}

std::shared_ptr<pag::PAGImage> ImportPagTransitionImage(render::RenderBackend& backend, const render::Texture& image) {
  return pag::PAGImage::FromTexture(PagTexture(backend, image), PagOrigin(image));
}

} // namespace huxerui::avkit::detail
