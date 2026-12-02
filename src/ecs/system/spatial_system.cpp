#include "spatial_system.h"

#include <algorithm>
#include <cmath>
#include <map>
#include <stdexcept>

#include "ecs/decoded_image_cache.h"
#include "ecs/scene_evaluation.h"
#include "media/timeline_video_source.h"
#include "render/target_layout.h"
#include "support/cancellation.h"
#include "support/geometry.h"
#include "support/media_time.h"

namespace huxerui::avkit::detail {
namespace {

struct OrderedNode {
  std::int32_t order;
  entityx::Entity group;
  std::unique_ptr<const render::RenderNode> node;
  std::vector<TargetLayoutEntry> layouts;
};

struct TransitionSide {
  render::CompositeNode composition;
  std::vector<TargetLayoutEntry> layouts;
};

struct ResolvedLayer {
  Affine2D local_to_target;
  entityx::Entity group;
};

constexpr Rect kUnitRect{0, 0, 1, 1};

struct SpatialResolver {
  entityx::EntityManager& entities;
  std::span<const entityx::Entity> transition_roots;
  std::vector<entityx::Entity> ancestry;

  bool Owns(entityx::Entity entity) {
    return entity != entityx::Entity{} && entities.valid(entity.id()) && entities.get(entity.id()) == entity;
  }

  entityx::Entity Parent(entityx::Entity entity) {
    const auto link = entity.component<SpatialParent>();
    return link && Owns(link->entity) ? link->entity : entityx::Entity{};
  }

  std::optional<ResolvedLayer> Resolve(entityx::Entity entity, PixelSize canvas,
      const RenderPlanRequest& request) {
    ResolvedLayer result;
    auto& transform = result.local_to_target;
    bool apply_delta = false;
    ancestry.clear();
    for (; entity; entity = Parent(entity)) {
      if (std::ranges::find(ancestry, entity) != ancestry.end()) return std::nullopt;
      ancestry.push_back(entity);
      apply_delta |= entity == request.target;
      if (std::ranges::find(transition_roots, entity) != transition_roots.end()) {
        result.group = entity;
        break;
      }
      if (const auto matrix = entity.component<Affine2D>()) {
        transform = Compose(*matrix, transform);
      } else if (const auto fitted = entity.component<FittedTransform2D>()) {
        if (!(fitted->value.scale.width > 0 && fitted->value.scale.height > 0)) return std::nullopt;
        transform = Compose(LocalMatrix(fitted->value, canvas), transform);
      } else if (const auto local = entity.component<Transform2D>()) {
        if (!(local->scale.width > 0 && local->scale.height > 0)) return std::nullopt;
        transform = Compose(LocalMatrix(*local, canvas), transform);
      }
    }
    if (apply_delta) transform = Compose(request.delta, transform);
    const auto determinant = double(transform.m11) * transform.m22 - double(transform.m21) * transform.m12;
    if (!IsFinite(transform) || !std::isfinite(determinant) || determinant == 0) return std::nullopt;
    return result;
  }
};

std::unique_ptr<const render::RenderNode> Drawable(entityx::Entity root, entityx::Entity entity, const LayerCompositing& style,
    SpatialResolver& resolver, PixelSize canvas, const RenderPlanRequest& request, ResolvedLayer& resolved) {
  const auto placement = [&] {
    const auto layout = resolver.Resolve(entity, canvas, request);
    if (!layout) throw std::invalid_argument("Visible instance has a cyclic or invalid spatial transform");
    resolved = *layout;
    return render::NodePlacement{style.blend, resolved.local_to_target, style.opacity};
  };
  const auto make_drawable = [&](const auto& input,
      const std::optional<render::SourceSampling>& uv) -> std::unique_ptr<const render::RenderNode> {
    const auto layout = placement();
    std::unique_ptr<const render::RenderNode> node;
    if constexpr (std::is_same_v<std::decay_t<decltype(input)>, render::Texture>)
      node = std::make_unique<render::TextureNode>(input, layout, uv);
    else
      node = std::make_unique<render::ImageNode>(input, layout, uv);
    if (const auto beauty = entity.component<const render::FaceBeautySample>())
      node = std::make_unique<render::FaceBeautyNode>(std::move(node), *beauty);
    if (const auto coverage = entity.component<const render::BackgroundReplacementSample>())
      return std::make_unique<render::BackgroundReplacementNode>(std::move(node), *coverage);
    return node;
  };
  const bool clip_active = entity.has_component<ClipLocalTime>();
  if (clip_active || entity.has_component<LayerLocalTime>()) {
    const auto mapping = entity.component<const ClipSourceMapping>();
    const auto texture = entity.component<const render::Texture>();
    const auto image = entity.component<const render::ImagePixels>();
    if (texture || image) {
      const auto sampling = entity.component<const render::SourceSampling>();
      const auto source_uv = mapping && mapping->picture_sampling
          ? std::optional{render::SourceSampling{mapping->draw_to_source}} : std::nullopt;
      const auto uv = sampling ? std::optional{*sampling} : source_uv;
      return texture ? make_drawable(*texture, uv) : make_drawable(*image, uv);
    }
    const auto uv = mapping ? mapping->picture_sampling : std::nullopt;
    if (clip_active && entity.has_component<CompositionExtent>()) {
      const auto& context = *root.component<const SceneFrameContext>();
      const auto& timing = *entity.component<const SourceTiming>();
      auto local = SourceTime(*entity.component<const TimeRange>(), timing, context.time);
      if (timing.reverse) {
        auto boundary = FloorOnGrid(local, 1'000'000);
        if (boundary == local) --boundary.ticks;
        local = std::max(boundary, media::MediaTimestamp{}, Before);
      }
      std::vector<render::PagCompositionNode::Slot> slots;
      const std::array scope{entity};
      SpatialResolver inputs{resolver.entities, scope, {}};
      const auto& catalog = SceneCatalog(root);
      resolver.entities.each<PagInputSlot, SpatialParent, ClipLocalTime>([&](entityx::Entity child,
          const PagInputSlot& slot, const SpatialParent& parent, const ClipLocalTime&) {
        if (parent.entity != entity || !IsEnabled(child)) return;
        ResolvedLayer ignored;
        auto picture = Drawable(root, child, LayerCompositing{0, render::Blend::Replace}, inputs, canvas, {}, ignored);
        if (!picture) return;
        const auto still = child.component<const StillImageSource>();
        const auto media = child.component<const MediaSource>();
        const auto asset = catalog.FindMedia(still ? still->resource : media->resource);
        const auto track = std::ranges::find(asset->tracks, still ? asset->tracks.front().id : *media->video_track, &AssetTrack::id);
        const auto extent = track->display_size ? FitPagInputExtent(canvas, *track->display_size) : canvas;
        render::PagCompositionNode::Slot input{slot.name, {}, extent};
        input.picture.children.push_back(std::move(picture));
        slots.push_back(std::move(input));
      });
      const auto& overlay = *entity.component<const PagOverlay>();
      auto node = std::make_unique<render::PagCompositionNode>(overlay.resource,
          InstanceId{entity.component<const ClipId>()->value}, local, std::move(slots), placement());
      if (overlay.replacements != PagReplacements{})
        node->replacements = std::make_shared<const PagReplacements>(overlay.replacements);
      node->sampling = uv;
      return node;
    }
    if (const auto still = entity.component<const StillImageSource>()) {
      CheckCancelled(request.stop);
      auto& resources = *root.component<DecodedImageCache>();
      return make_drawable(resources.LoadImage(SceneCatalog(root), still->resource), uv);
    }
    const auto source = entity.component<const MediaSource>();
    if (const auto timeline = root.component<const TimelineServices>();
        clip_active && source && source->video_track && timeline) {
      const auto& video = timeline->video;
      if (const auto* frame = video.FrameTexture(entity)) return make_drawable(*frame, uv);
      if (const auto* frame = video.FramePixels(entity)) return make_drawable(*frame, uv);
    }
  }
  if (const auto pag = entity.component<PagLayerSample>())
    return std::make_unique<render::PagNode>(std::make_shared<const PagLayerSample>(*pag), placement());
  return {};
}

std::optional<EditTarget> FindEditTarget(entityx::Entity entity) {
  if (const auto id = entity.component<ClipId>()) return EditTarget::ForClip(*id);
  if (const auto id = entity.component<InstanceId>(); id && !entity.has_component<ClipAttachment>() &&
      (entity.has_component<PagOverlay>() || entity.has_component<StillImageSource>())) return EditTarget::ForOverlay(*id);
  return std::nullopt;
}

} // namespace

void SpatialSystem::update(entityx::EntityManager& entities, entityx::EventManager&, entityx::TimeDelta) {
  auto root = SceneRoot(entities);
  auto request = root.component<RenderPlanRequest>();
  if (!request) throw std::logic_error("Missing scene layout request");
  const auto target = root.component<const SceneFrameContext>()->target;
  auto plan = std::make_shared<render::RenderPlan>();
  plan->target = target;
  const auto transitions = entities.entities_with_components<TransitionLocalTime, TransitionLink, LayerCompositing>();
  std::vector<entityx::Entity> side_roots;
  for (auto entity : transitions) {
    const auto& link = *entity.component<const TransitionLink>();
    if (!IsTransitionEnabled(entity, link)) continue;
    side_roots.push_back(link.from_root);
    side_roots.push_back(link.to_root);
  }
  SpatialResolver state{entities, side_roots, {}};
  std::vector<OrderedNode> ordered;
  for (auto entity : entities.entities_with_components<LayerCompositing>()) {
    if (!IsLayerEnabled(entity) || entity.has_component<HiddenLayer>()) continue;
    const auto tracking = entity.component<LandmarkAttachment>();
    if (tracking && (!state.Owns(tracking->anchor) || !IsEnabled(tracking->anchor) ||
                     !tracking->anchor.has_component<Affine2D>())) continue;
    const auto depth = entity.component<DepthOcclusionSample>();
    if (!depth && entity.has_component<OcclusionDepth>()) continue;
    const auto& style = *entity.component<const LayerCompositing>();
    ResolvedLayer resolved;
    auto node = Drawable(root, entity, style, state, target.size, *request, resolved);
    if (!node) continue;
    const auto& matrix = resolved.local_to_target;
    if (depth) {
      if (!state.Owns(depth->source)) continue;
      const auto source = state.Resolve(depth->source, target.size, *request);
      if (!source || source->group != resolved.group) continue;
      const auto& clip_to_target = source->local_to_target;
      node = std::make_unique<render::DepthOcclusionNode>(std::move(node), depth->depth,
          Compose(depth->clip_to_depth_uv, InverseAffine(clip_to_target)), depth->valid_uv,
          TransformBounds(kUnitRect, clip_to_target), depth->layer_depth_meters);
    }
    std::vector<TargetLayoutEntry> layouts;
    if (request->layouts) {
      if (const auto target = FindEditTarget(entity)) layouts.push_back({*target, {matrix}});
    }
    ordered.push_back({style.order, resolved.group, std::move(node), std::move(layouts)});
  }

  const auto order = [](const OrderedNode& node) { return std::pair{node.group.id().id(), node.order}; };
  std::ranges::sort(ordered, {}, order);
  std::map<std::uint64_t, TransitionSide> groups;
  std::vector<OrderedNode> roots;
  roots.reserve(ordered.size());
  for (std::size_t index = 0; index < ordered.size(); ++index) {
    auto& entry = ordered[index];
    if (index && order(ordered[index - 1]) == order(entry))
      throw std::invalid_argument("Visible composite children must have distinct orders");
    if (entry.group) {
      auto& side = groups[entry.group.id().id()];
      side.composition.children.push_back(std::move(entry.node));
      for (auto& item : entry.layouts) side.layouts.push_back(std::move(item));
    } else {
      roots.push_back(std::move(entry));
    }
  }

  for (auto entity : transitions) {
    const auto& link = *entity.component<const TransitionLink>();
    if (!IsTransitionEnabled(entity, link)) continue;
    const auto mask = entity.component<render::MaskTransitionSample>();
    const auto pag = entity.component<render::PagTransitionSample>();
    const auto script = entity.component<const render::ScriptTransitionSample>();
    if (!mask && !pag && !script) continue;
    if (!state.Owns(link.from_root) || !state.Owns(link.to_root) || link.from_root == link.to_root)
      throw std::invalid_argument("A transition needs two distinct live scene roots");
    const auto resolved = state.Resolve(entity, target.size, *request);
    if (!resolved || resolved->group)
      throw std::invalid_argument("A transition requires valid top-level placement");
    const auto& style = *entity.component<const LayerCompositing>();
    const render::NodePlacement placement{style.blend, resolved->local_to_target, style.opacity};
    std::array<render::CompositeNode, 2> sides;
    std::vector<TargetLayoutEntry> layouts;
    const std::array roots_for_transition{link.from_root, link.to_root};
    for (std::size_t index = 0; index < sides.size(); ++index) {
      auto group = groups.extract(roots_for_transition[index].id().id());
      if (group.empty()) continue;
      sides[index] = std::move(group.mapped().composition);
      for (auto& item : group.mapped().layouts) {
        const auto local = script ? Compose(UvRect(script->sides[index]), item.layout.transform)
                                  : item.layout.transform;
        item.layout.transform = Compose(placement.local_to_target, local);
        layouts.push_back(std::move(item));
      }
    }
    if (entity.has_component<HiddenLayer>()) continue;
    std::unique_ptr<const render::RenderNode> node;
    if (mask) node = std::make_unique<render::MaskTransitionNode>(std::move(sides), *mask, placement);
    else if (pag) node = std::make_unique<render::PagTransitionNode>(std::move(sides), *pag, placement);
    else node = std::make_unique<render::ScriptTransitionNode>(std::move(sides), *script, placement);
    roots.push_back({style.order, {}, std::move(node), std::move(layouts)});
  }
  if (!groups.empty()) throw std::invalid_argument("Visible instance references an unevaluated transition side");
  std::ranges::sort(roots, {}, &OrderedNode::order);
  plan->root.children.reserve(roots.size());
  if (request->layouts) request->layouts->clear();
  for (std::size_t index = 0; index < roots.size(); ++index) {
    auto& entry = roots[index];
    if (index && roots[index - 1].order == entry.order)
      throw std::invalid_argument("Visible composite children must have distinct orders");
    plan->root.children.push_back(std::move(entry.node));
    if (request->layouts) {
      for (auto& item : entry.layouts) request->layouts->push_back(std::move(item));
    }
  }
  request->plan = std::move(plan);
}

} // namespace huxerui::avkit::detail
