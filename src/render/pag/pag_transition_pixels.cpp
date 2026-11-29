#include "pag_frame_renderer.h"
#include "render/bgfx/backend.h"

#include <cstring>
#include <stdexcept>

namespace huxerui::avkit::detail {

std::shared_ptr<pag::PAGImage> ImportPagTransitionImage(render::RenderBackend& backend, const render::Texture& texture) {
  auto result = render::ReadBgfxPixels(backend, texture);
  if (!result.Succeeded()) throw std::runtime_error(result.Error().message);
  const auto bytes = result.Value().AsBytes();
  const auto [width, height] = texture.Info().size;
  const auto stride = std::size_t(width) * 4;
  const auto format = texture.Info().format == render::PixelFormat::Bgra8Unorm
      ? pag::ColorType::BGRA_8888 : pag::ColorType::RGBA_8888;
  const auto make_image = [&](const void* pixels) {
    return pag::PAGImage::FromPixels(pixels, static_cast<int>(width), static_cast<int>(height),
                                     stride, format, pag::AlphaType::Premultiplied);
  };
  if (texture.Origin() == render::RowOrigin::TopLeft) return make_image(bytes.data());

  Bytes pixels(bytes.size());
  for (std::size_t row = 0; row < height; ++row)
    std::memcpy(pixels.data() + row * stride, bytes.data() + (height - 1 - row) * stride, stride);
  return make_image(pixels.data());
}

} // namespace huxerui::avkit::detail
