#pragma once

/// @file
/// @brief Renders one PAG composition with independently replaceable inputs.

#include <memory>
#include <span>
#include <string_view>

#include <huxerui/avkit/render.h>

namespace huxerui::avkit {

/// @brief Renders an authored PAG composition with completed compositor textures.
/// Create, sample, and destroy the instance on its owning sequence.
class PagCompositionRenderer {
public:
  struct Input {
    std::string_view name; ///< Editable image name borrowed for the duration of Sample.
    render::Texture texture; ///< Completed picture leased until PAG finishes rendering.
  };

  /// @brief Opens a composition at a fixed output size.
  /// @param source PAG asset with named editable image slots.
  /// @param resources Catalog containing the asset and slot metadata.
  /// @param size Output extent in physical pixels.
  /// @param backend Compositor that produced the inputs and consumes the result.
  /// @param replacements Optional persistent text and image replacements for this instance.
  PagCompositionRenderer(const ResourceRef& source, const detail::ResourceCatalog& resources, PixelSize size,
                        render::RenderBackend& backend, const PagReplacements* replacements = nullptr);

  ~PagCompositionRenderer();

  PagCompositionRenderer(const PagCompositionRenderer&) = delete;

  PagCompositionRenderer& operator=(const PagCompositionRenderer&) = delete;

  /// @brief Replaces the selected slots and samples one frame. Omitted slots reset to their authored image.
  /// @param offset Position on the authored clock or within the supplied overlap.
  /// @param duration Optional overlap duration used to map its normalized progress to the authored animation.
  /// @param inputs Named slots and their premultiplied RGBA8 or BGRA8 textures from this compositor.
  /// @return Premultiplied result that remains immutable while leased.
  render::Texture Sample(media::MediaTimestamp offset, std::optional<media::MediaTimestamp> duration,
                         std::span<const Input> inputs);

private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
};

} // namespace huxerui::avkit
