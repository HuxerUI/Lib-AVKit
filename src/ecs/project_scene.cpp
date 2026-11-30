#include "project_scene.h"

#include <algorithm>
#include <limits>
#include <stdexcept>
#include <type_traits>

#include "support/media_time.h"
#include "project/project_internal.h"

#include <huxerui/avkit/timeline.h>

namespace huxerui::avkit::detail {
namespace {

class ProjectScene {
public:
  explicit ProjectScene(RenderScene& scene) : scene(scene), entities(scene.Entities()) {}

  void Populate(const ProjectSnapshot& project) {
    bool inset = false;
    for (const auto& track : project.tracks) {
      if (track.kind != media::TrackKind::Video) continue;
      for (const auto& clip : track.clips) {
        const bool match_source = inset && clip.destination != Rect{0, 0, 1, 1};
        AddVideo(clip, detail::FindAsset(project, clip.placement.source.asset), match_source);
      }
      inset = true;
    }
    for (const auto& track : project.tracks) {
      if (track.kind != media::TrackKind::Audio) continue;
      for (const auto& clip : track.clips) AddAudio(clip);
    }
    for (const auto& transition : project.transitions) AddTransition(transition);
    project.overlays.ForEach([&](const auto& overlay) {
      ProjectOverlay(entities.create(), overlay, TakeOrder());
    });
  }

private:
  std::int32_t TakeOrder() {
    if (next_order == std::numeric_limits<std::int32_t>::max()) throw std::length_error("Too many visual layers");
    return next_order++;
  }

  entityx::Entity AddLayer(Rect destination, render::Blend blend, float rotation_degrees = 0) {
    auto layer = entities.create();
    layer.assign<Transform2D>(Transform2D{{destination.x, destination.y},
                                               {destination.width, destination.height}, rotation_degrees});
    layer.assign<LayerCompositing>(TakeOrder(), blend);
    return layer;
  }

  void AddVideo(const TimelineClip& clip, const AssetSource& asset, bool match_source) {
    const auto blend = asset.still_image ? render::Blend::PremultipliedOver : render::Blend::Replace;
    auto layer = AddLayer(clip.destination, blend, clip.rotation_degrees);
    layer.assign<ClipId>(clip.id);
    const auto& source = clip.placement.source;
    layer.assign<TimeRange>(clip.placement.timeline);
    if (clip.voice_effect) layer.assign<VoiceEffect>(*clip.voice_effect);
    layer.assign<ClipFit>(clip.fill, match_source);
    if (asset.still_image) {
      layer.assign<StillImageSource>(source.asset);
    } else {
      layer.assign<MediaSource>(source.asset, source.track);
      layer.assign<SourceTiming>(source.range, source.reverse, clip.sampling_range);
    }
    if (const auto& background = clip.background) {
      layer.assign<BackgroundReplacement>(background->color);
      std::visit([&](const auto& mask) { layer.assign<std::decay_t<decltype(mask)>>(mask); }, background->mask);
    }
    if (clip.source_crop) layer.assign<SourceCrop>(*clip.source_crop);
    clip.stickers.ForEach([&](const auto& instance) {
      auto entity = entities.create();
      ProjectOverlay(entity, instance, TakeOrder());
      entityx::Entity anchor = entityx::Entity{};
      if (instance.params.anchor) {
        anchor = entities.create();
        scene.SetSpatialParent(anchor, layer);
        entity.assign<LandmarkAttachment>(anchor, *instance.params.anchor);
      }
      scene.SetSpatialParent(entity, anchor ? anchor : layer);
      entity.assign<ClipAttachment>(layer);
      if (const auto& depth = instance.params.depth) entity.assign<OcclusionDepth>(*depth);
    });
  }

  entityx::Entity FindClip(ClipId id) {
    for (auto clip : entities.entities_with_components<ClipId>()) {
      if (*clip.component<ClipId>() == id) return clip;
    }
    throw std::logic_error("Missing projected clip entity");
  }

  void AddTransition(const TransitionInstance& transition) {
    auto from = FindClip(transition.from), to = FindClip(transition.to);
    const auto transition_root = [&](entityx::Entity clip) {
      if (const auto parent = clip.component<SpatialParent>()) return parent->entity;
      const auto root = entities.create();
      scene.SetSpatialParent(clip, root);
      return root;
    };
    const auto from_root = transition_root(from), to_root = transition_root(to);
    auto layer = AddLayer({0, 0, 1, 1}, render::Blend::PremultipliedOver);
    layer.assign<TransitionLink>(from, to, from_root, to_root);
    layer.assign<TimeRange>(transition.spec.range);
    std::visit([&](const auto& effect) { layer.assign<std::decay_t<decltype(effect)>>(effect); }, transition.spec.effect);
    layer.assign<InstanceId>(transition.id);
  }

  void AddAudio(const TimelineClip& clip) {
    const auto& source = clip.placement.source;
    entityx::Entity entity;
    media::MediaTimestamp offset;
    if (clip.audio_of) {
      entity = FindClip(*clip.audio_of);
      offset = Difference(source.range.start, entity.component<const SourceTiming>()->trim.start);
    } else {
      entity = entities.create();
      entity.assign<ClipId>(clip.id);
      entity.assign<TimeRange>(clip.placement.timeline);
      entity.assign<MediaSource>(source.asset);
      entity.assign<SourceTiming>(source.range, source.reverse);
      if (clip.voice_effect) entity.assign<VoiceEffect>(*clip.voice_effect);
    }
    entity.component<MediaSource>()->audio_track = AudioTrack{source.track, offset, clip.sampling_range};
    entity.assign<AudioMix>(clip.audio_mix);
  }

  RenderScene& scene;
  entityx::EntityManager& entities;
  std::int32_t next_order{};
};

void SetOverlayComponents(entityx::Entity layer, InstanceId id, const OverlayParams& params, std::int32_t order) {
  layer.assign<Transform2D>(params.transform);
  layer.assign<LayerCompositing>(order, render::Blend::PremultipliedOver, params.opacity);
  if (params.range != TimeRange{}) layer.assign<TimeRange>(params.range);
  layer.assign<InstanceId>(id);
}

} // namespace

void ProjectOverlay(entityx::Entity layer, const ImageOverlayInstance& overlay, std::int32_t order) {
  SetOverlayComponents(layer, overlay.id, overlay.params, order);
  layer.assign<StillImageSource>(overlay.image);
}

void ProjectOverlay(entityx::Entity layer, const PagOverlayInstance& overlay, std::int32_t order) {
  SetOverlayComponents(layer, overlay.id, overlay.params, order);
  layer.assign<PagOverlay>(overlay.pag);
}

void ProjectTimeline(RenderScene& scene, const ProjectSnapshot& project) {
  ProjectScene(scene).Populate(project);
}

} // namespace huxerui::avkit::detail
