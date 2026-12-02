#include "clip_sampling_system.h"

#include "ecs/scene_evaluation.h"

#include <huxerui/avkit/component.h>

#include <limits>
#include <set>

#include "media/timeline_video_source.h"
#include "support/geometry.h"
#include "support/video_geometry.h"

namespace huxerui::avkit::detail {
namespace {

using media::VideoTextureOptions;

Affine2D FitCrop(entityx::Entity entity, const SourceCrop& crop, Size source, PixelSize canvas,
                 const ClipFit& layout, Transform2D transform) {
  auto draw_to_source = crop.DrawToSource(source);
  const auto extent = crop.RotatedSize(source);
  const Size aperture{extent.width * crop.area.width, extent.height * crop.area.height};
  const Rect bounds{transform.translation.x, transform.translation.y, transform.scale.width, transform.scale.height};
  if (!layout.fill || layout.match_source_aspect) {
    const auto fitted = FitCanvasAspect(bounds, canvas, aperture);
    transform.translation = {fitted.x, fitted.y};
    transform.scale = {fitted.width, fitted.height};
    entity.assign<FittedTransform2D>(transform);
  } else {
    const auto destination_aspect = (canvas.width * bounds.width) / (canvas.height * bounds.height);
    const auto aperture_aspect = aperture.width / aperture.height;
    const auto width = std::min(1.0F, destination_aspect / aperture_aspect);
    const auto height = std::min(1.0F, aperture_aspect / destination_aspect);
    draw_to_source = Compose(draw_to_source, UvRect({(1 - width) / 2, (1 - height) / 2, width, height}));
  }
  return draw_to_source;
}

} // namespace

void ClipSamplingSystem::update(entityx::EntityManager& entities, entityx::EventManager&, entityx::TimeDelta) {
  const auto root = SceneRoot(entities);
  const auto canvas = root.component<const SceneFrameContext>()->target.size;
  const auto& catalog = SceneCatalog(root);
  const auto& video = root.component<const TimelineServices>()->video;
  ClearComponents<ClipSourceMapping>(entities);
  ClearComponents<FittedTransform2D>(entities);
  std::set<entityx::Entity> analysis_sources;
  for (auto entity : entities.entities_with_components<ClipAttachment>()) {
    if (!IsLayerEnabled(entity)) continue;
    if (entity.has_component<LandmarkAttachment>() || entity.has_component<OcclusionDepth>())
      analysis_sources.insert(entity.component<ClipAttachment>()->clip);
  }
  entities.each<ClipLocalTime, CompositionExtent, ClipFit, Transform2D>([&](entityx::Entity entity,
      const ClipLocalTime&, const CompositionExtent& extent, const ClipFit& layout, const Transform2D& transform) {
    const auto crop = entity.component<const SourceCrop>();
    const auto uv = FitCrop(entity, crop ? *crop : SourceCrop{}, {float(extent.size.width), float(extent.size.height)},
                            canvas, layout, transform);
    entity.assign<ClipSourceMapping>(uv, InverseAffine(uv), render::SourceSampling{uv});
  });
  entities.each<ClipLocalTime, StillImageSource, ClipFit, Transform2D>([&](entityx::Entity entity,
      const ClipLocalTime&, const StillImageSource& input, const ClipFit& layout, const Transform2D& transform) {
    if (!IsEnabled(entity)) return;
    const auto image = catalog.FindMedia(input.resource);
    if (!image || !image->still_image || image->tracks.empty() || !image->tracks.front().display_size)
      throw std::invalid_argument("A still-image clip needs imported display dimensions: " + input.resource.key);
    const auto size = *image->tracks.front().display_size;
    const auto crop = entity.component<SourceCrop>();
    const auto draw_to_source = FitCrop(entity, crop ? *crop : SourceCrop{}, {float(size.width), float(size.height)},
                                       canvas, layout, transform);
    entity.assign<ClipSourceMapping>(draw_to_source, InverseAffine(draw_to_source),
                                     render::SourceSampling{draw_to_source});
  });
  for (auto slot : entities.entities_with_components<PagInputSlot, VideoFrameRef>()) {
    const auto uv = video.SourceToTextureUv(slot);
    slot.assign<ClipSourceMapping>(Affine2D{}, Affine2D{}, render::SourceSampling{uv});
  }
  const auto dimension = [](std::uint32_t canvas_size, float fraction) {
    return static_cast<std::uint32_t>(std::clamp(double(canvas_size) * fraction, 1.0,
        double(std::numeric_limits<std::uint32_t>::max())));
  };
  for (auto entity : entities.entities_with_components<VideoFrameRef, ClipFit, Transform2D>()) {
    if (!IsEnabled(entity)) continue;
    const auto& picture = *entity.component<VideoFrameRef>();
    if (!picture.picture) continue;
    const auto& layout = *entity.component<ClipFit>();
    auto bounds = *entity.component<Transform2D>();
    if (const auto crop = entity.component<SourceCrop>()) {
      const auto [width, height] = VideoDisplaySize(picture.picture->format);
      const auto draw_to_source = FitCrop(entity, *crop, {float(width), float(height)}, canvas, layout, bounds);
      entity.assign<ClipSourceMapping>(draw_to_source, InverseAffine(draw_to_source),
          render::SourceSampling{Compose(video.SourceToTextureUv(entity), draw_to_source)});
      continue;
    }
    if (layout.match_source_aspect) {
      const auto [width, height] = VideoDisplaySize(picture.picture->format);
      const auto fit = FitCanvasAspect({bounds.translation.x, bounds.translation.y, bounds.scale.width, bounds.scale.height},
                                       canvas, {static_cast<float>(width), static_cast<float>(height)});
      bounds.translation = {fit.x, fit.y};
      bounds.scale = {fit.width, fit.height};
      entity.assign<FittedTransform2D>(bounds);
    }
    const bool fill = layout.fill || layout.match_source_aspect;
    const bool samples_draw = fill || entity.has_component<BackgroundReplacement>();
    if (!samples_draw) {
      if (entity.has_component<SourceGeometryRequired>() || analysis_sources.contains(entity)) {
        const auto uv = video.SourceToTextureUv(entity);
        entity.assign<ClipSourceMapping>(InverseAffine(uv), uv);
      }
      continue;
    }
    Affine2D draw_to_source;
    if (fill) {
      const VideoTextureOptions cover{dimension(canvas.width, bounds.scale.width),
                                      dimension(canvas.height, bounds.scale.height), ImageFit::Cover};
      draw_to_source = InverseAffine(FitVideoTexture(picture.picture->format, cover).SourceToTextureUv(cover));
    }
    entity.assign<ClipSourceMapping>(draw_to_source, InverseAffine(draw_to_source),
        render::SourceSampling{Compose(video.SourceToTextureUv(entity), draw_to_source)});
  }
}

} // namespace huxerui::avkit::detail
