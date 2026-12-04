#include "project_scene.h"

#include <algorithm>
#include <limits>
#include <stdexcept>
#include <type_traits>

#include "support/media_time.h"
#include "project/project_internal.h"

#include <huxerui/avkit/timeline.h>
#include <huxerui/avkit/template.h>

namespace huxerui::avkit::detail {
namespace {

void ProjectFaceBeauty(entityx::Entity layer, const FaceBeauty& beauty) {
  if (beauty != FaceBeauty{}) layer.replace<FaceBeauty>(beauty);
  else if (layer.has_component<FaceBeauty>()) layer.remove<FaceBeauty>();
}

class ProjectScene {
public:
  explicit ProjectScene(RenderScene& scene) : scene(scene), entities(scene.Entities()) {}

  void Populate(const ProjectSnapshot& project) {
    bool inset = false;
    for (const auto& track : project.tracks) {
      if (track.kind != media::TrackKind::Video) continue;
      for (const auto& clip : track.clips) {
        const bool match_source = inset && clip.destination != Rect{0, 0, 1, 1};
        AddVideo(project, clip, match_source);
      }
      inset = true;
    }
    for (const auto& track : project.tracks) {
      if (track.kind != media::TrackKind::Audio) continue;
      for (const auto& clip : track.clips) AddAudio(clip);
    }
    for (const auto& transition : project.transitions) AddTransition(transition);
    project.overlays.ForEach([&](const auto& overlay) {
      ProjectOverlay(scene.CreateEntity(), overlay, TakeOrder());
    });
    for (const auto& instance : project.scripts) {
      auto owner = scene.CreateEntity();
      owner.assign<InstanceId>(instance.id);
      owner.assign<Script>(instance.script);
      owner.assign<ScriptScope>(owner);
      for (const auto& target : instance.targets) {
        entityx::Entity entity;
        if (const auto clip = target.AsClip()) {
          for (auto candidate : entities.entities_with_components<ClipId>()) {
            if (*candidate.component<const ClipId>() == *clip) {
              entity = candidate;
              break;
            }
          }
        } else if (const auto overlay = target.AsOverlay()) {
          for (auto candidate : entities.entities_with_components<InstanceId, LayerCompositing>()) {
            if (!candidate.has_component<TransitionLink>() && *candidate.component<const InstanceId>() == *overlay) {
              entity = candidate;
              break;
            }
          }
        }
        if (entity) entity.assign<ScriptScope>(owner);
      }
    }
  }

private:
  std::int32_t TakeOrder() {
    if (next_order == std::numeric_limits<std::int32_t>::max()) throw std::length_error("Too many visual layers");
    return next_order++;
  }

  entityx::Entity AddLayer(Rect destination, render::Blend blend, float rotation_degrees = 0, std::string name = {}) {
    auto layer = scene.CreateEntity({.name = std::move(name)});
    layer.assign<Transform2D>(Transform2D{{destination.x, destination.y},
                                               {destination.width, destination.height}, rotation_degrees});
    layer.assign<LayerCompositing>(TakeOrder(), blend);
    return layer;
  }

  void AddVideo(const ProjectSnapshot& project, const TimelineClip& clip, bool match_source) {
    const auto& source = clip.placement.source;
    const auto* composition = project.FindComposition(source.asset);
    const bool still = !composition && detail::FindAsset(project, source.asset).still_image;
    const auto blend = composition || still ? render::Blend::PremultipliedOver : render::Blend::Replace;
    auto layer = AddLayer(clip.destination, blend, clip.rotation_degrees, clip.name);
    layer.assign<ClipId>(clip.id);
    layer.assign<TimeRange>(clip.placement.timeline);
    if (!clip.motion.keys.empty()) layer.assign<TransformAnimation2D>(clip.motion);
    if (!clip.effects.entries.empty()) layer.assign<EffectStack>(clip.effects);
    if (clip.voice_effect) layer.assign<VoiceEffect>(*clip.voice_effect);
    layer.assign<ClipFit>(clip.fill, match_source);
    if (composition) {
      AddComposition(layer, clip.placement, *composition);
    } else if (still) {
      layer.assign<StillImageSource>(source.asset);
    } else {
      layer.assign<MediaSource>(source.asset, *source.track);
      layer.assign<SourceTiming>(source.range, source.reverse, clip.sampling_range);
    }
    if (const auto& background = clip.background) {
      layer.assign<BackgroundReplacement>(background->color);
      std::visit([&](const auto& mask) { layer.assign<std::decay_t<decltype(mask)>>(mask); }, background->mask);
    }
    ProjectFaceBeauty(layer, clip.beauty);
    if (clip.source_crop) layer.assign<SourceCrop>(*clip.source_crop);
    clip.stickers.ForEach([&](const auto& instance) {
      auto entity = scene.CreateEntity();
      ProjectOverlay(entity, instance, TakeOrder());
      entityx::Entity anchor = entityx::Entity{};
      if (instance.params.anchor) {
        anchor = scene.CreateEntity();
        scene.SetSpatialParent(anchor, layer);
        entity.assign<FollowLandmarks>(anchor, *instance.params.anchor);
      }
      scene.SetSpatialParent(entity, anchor ? anchor : layer);
      entity.assign<ClipAttachment>(layer);
      if (const auto& depth = instance.params.depth) entity.assign<OcclusionDepth>(*depth);
    });
  }

  void AddComposition(entityx::Entity layer, const ClipTiming& placement, const CompositionData& composition) {
    const auto& definition = composition.scene;
    const auto root = definition.EntityKeys().front();
    layer.assign<CompositionExtent>(definition.canvas_size);
    layer.assign<PagOverlay>(*definition.Find<PagOverlay>(root));
    layer.assign<SourceTiming>(placement.source.range, placement.source.reverse);
    const auto project_interval = [&](TimeRange local) {
      const auto& trim = placement.source.range;
      const auto offset = placement.source.reverse
          ? TimeRange{Difference(trim.end, local.end), Difference(trim.end, local.start)}
          : TimeRange{Difference(local.start, trim.start), Difference(local.end, trim.start)};
      return TimeRange{Add(placement.timeline.start, offset.start), Add(placement.timeline.start, offset.end)};
    };
    for (const auto key : definition.EntityKeys(root)) {
      auto input = scene.CreateEntity({.name = std::string(key)});
      scene.SetSpatialParent(input, layer);
      const auto local = *definition.Find<TimeRange>(key);
      const auto visibility = project_interval(local);
      input.assign<CompositionMember>(visibility);
      if (const auto* slot = definition.Find<PagInputSlot>(key)) input.assign<PagInputSlot>(*slot);
      if (const auto* still = definition.Find<StillImageSource>(key)) {
        input.assign<StillImageSource>(*still);
        input.assign<TimeRange>(visibility);
      } else {
        auto timing = *definition.Find<SourceTiming>(key);
        const auto duration = Difference(timing.trim.end, timing.trim.start);
        input.assign<TimeRange>(project_interval({local.start, Add(local.start, duration)}));
        timing.reverse ^= placement.source.reverse;
        input.assign<SourceTiming>(timing);
        input.assign<MediaSource>(*definition.Find<MediaSource>(key));
      }
      if (const auto* mix = definition.Find<AudioMix>(key)) {
        auto oriented = *mix;
        if (placement.source.reverse) std::swap(oriented.fade_in, oriented.fade_out);
        input.assign<AudioMix>(oriented);
      }
      if (const auto* voice = definition.Find<VoiceEffect>(key)) input.assign<VoiceEffect>(*voice);
    }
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
      const auto root = scene.CreateEntity();
      scene.SetSpatialParent(clip, root);
      return root;
    };
    const auto from_root = transition_root(from), to_root = transition_root(to);
    auto layer = AddLayer({0, 0, 1, 1}, render::Blend::PremultipliedOver);
    layer.assign<TransitionLink>(from, to, from_root, to_root);
    layer.assign<TimeRange>(transition.spec.range);
    if (const auto* program = std::get_if<ProgramTransition>(&transition.spec.effect)) {
      layer.assign<RenderEffect>(program->effect);
      if (program->script) layer.assign<Script>(*program->script);
    } else if (const auto* mask = std::get_if<MaskTransition>(&transition.spec.effect)) {
      layer.assign<MaskTransition>(*mask);
    } else {
      layer.assign<PagTransition>(std::get<PagTransition>(transition.spec.effect));
    }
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
      entity = scene.CreateEntity({.name = clip.name});
      entity.assign<ClipId>(clip.id);
      entity.assign<TimeRange>(clip.placement.timeline);
      entity.assign<MediaSource>(source.asset);
      entity.assign<SourceTiming>(source.range, source.reverse);
      if (clip.voice_effect) entity.assign<VoiceEffect>(*clip.voice_effect);
    }
    entity.component<MediaSource>()->audio_track = AudioTrack{*source.track, offset, clip.sampling_range};
    entity.assign<AudioMix>(clip.audio_mix);
  }

  RenderScene& scene;
  entityx::EntityManager& entities;
  std::int32_t next_order{};
};

void ProjectOverlayAppearance(entityx::Entity layer, const OverlayParams& params, std::int32_t order) {
  layer.replace<Transform2D>(params.transform);
  layer.replace<LayerCompositing>(order, render::Blend::PremultipliedOver, params.opacity);
}

void SetOverlayComponents(entityx::Entity layer, InstanceId id, const OverlayParams& params, std::int32_t order) {
  ProjectOverlayAppearance(layer, params, order);
  if (params.range != TimeRange{}) layer.assign<TimeRange>(params.range);
  layer.assign<InstanceId>(id);
  layer.component<EntityProperties>()->name = params.name;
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

bool UpdateTimelineVisuals(RenderScene& scene, const ProjectSnapshot& previous, const ProjectSnapshot& next) {
  if (previous.canvas_size != next.canvas_size || previous.transitions != next.transitions ||
      previous.scripts != next.scripts ||
      previous.tracks.size() != next.tracks.size() || previous.overlays.Size() != next.overlays.Size()) return false;

  auto& entities = scene.Entities();
  std::vector<std::pair<entityx::Entity, const FaceBeauty*>> beauty_updates;
  for (std::size_t i = 0; i < next.tracks.size(); ++i) {
    const auto& before = previous.tracks[i];
    const auto& after = next.tracks[i];
    if (before == after) continue;
    if (before.id != after.id || before.kind != after.kind || after.kind != media::TrackKind::Video ||
        before.clips.size() != after.clips.size()) return false;
    for (std::size_t j = 0; j < after.clips.size(); ++j) {
      const auto& old_clip = before.clips[j];
      const auto& new_clip = after.clips[j];
      if (old_clip == new_clip) continue;
      auto comparison = old_clip;
      comparison.beauty = new_clip.beauty;
      if (comparison != new_clip) return false;
      entityx::Entity layer;
      for (auto entity : entities.entities_with_components<ClipId, LayerCompositing>()) {
        if (*entity.component<ClipId>() == new_clip.id) {
          layer = entity;
          break;
        }
      }
      if (!layer) return false;
      beauty_updates.emplace_back(layer, &new_clip.beauty);
    }
  }

  std::vector<std::pair<entityx::Entity, const PagOverlayInstance*>> overlay_updates;
  if (previous.overlays != next.overlays) {
    std::vector<InstanceId> order;
    order.reserve(previous.overlays.Size());
    previous.overlays.ForEach([&](const auto& overlay) { order.push_back(overlay.id); });
    std::size_t index = 0;
    bool compatible = true;
    next.overlays.ForEach([&](const auto& overlay) {
      if (!compatible) return;
      compatible = overlay.id == order[index++];
      if (!compatible) return;
      if constexpr (std::is_same_v<std::decay_t<decltype(overlay)>, PagOverlayInstance>) {
        const auto* old = previous.overlays.FindPag(overlay.id);
        if (!old) {
          compatible = false;
          return;
        }
        if (*old == overlay) return;
        auto comparison = *old;
        comparison.pag.replacements = overlay.pag.replacements;
        comparison.params.transform = overlay.params.transform;
        comparison.params.opacity = overlay.params.opacity;
        if (comparison == overlay) {
          for (auto entity : entities.entities_with_components<InstanceId, PagOverlay, LayerCompositing>()) {
            if (*entity.component<InstanceId>() == overlay.id && !entity.has_component<ClipAttachment>()) {
              overlay_updates.emplace_back(entity, &overlay);
              return;
            }
          }
        }
        compatible = false;
      } else {
        const auto* old = previous.overlays.FindImage(overlay.id);
        compatible = old && *old == overlay;
      }
    });
    if (!compatible) return false;
  }

  for (const auto& [layer, beauty] : beauty_updates) ProjectFaceBeauty(layer, *beauty);
  for (auto [layer, overlay] : overlay_updates) {
    ProjectOverlayAppearance(layer, overlay->params, layer.component<LayerCompositing>()->order);
    layer.replace<PagOverlay>(overlay->pag);
  }
  return true;
}

} // namespace huxerui::avkit::detail
