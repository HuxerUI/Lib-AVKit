#include "scene_template_internal.h"

#include "project/resource_catalog.h"
#include "project/resource_internal.h"
#include "project/project_internal.h"
#include "render/pag/pag_asset.h"
#include "support/face_beauty.h"
#include "support/media_time.h"

#include <algorithm>
#include <cmath>
#include <map>
#include <set>
#include <stdexcept>

#include <huxerui/avkit/timeline.h>

namespace huxerui::avkit {
namespace {

void RetimeTransitionKeys(std::vector<Keyframe<float>>& keys, media::MediaTimestamp before,
                          media::MediaTimestamp after) {
  for (auto& key : keys) key.time = detail::Retime(key.time, before, after);
}

void RetimeTransitionParameters(std::vector<ScalarParameter>& parameters, media::MediaTimestamp before,
                                media::MediaTimestamp after) {
  for (auto& parameter : parameters)
    RetimeTransitionKeys(parameter.keys, before, after);
}

} // namespace

void SceneDefinition::AddEntity(std::string key, std::string parent) {
  if (key.empty() || key.size() > 80 || key.find('\0') != std::string::npos || FindNode(key))
    throw std::invalid_argument("A scene definition needs unique, nonempty entity keys");
  if (!parent.empty() && !FindNode(parent)) throw std::invalid_argument("Unknown scene parent: " + parent);
  nodes_.push_back({std::move(key), std::move(parent), {}});
}

bool SceneDefinition::ContainsEntity(std::string_view key) const noexcept { return FindNode(key) != nullptr; }

std::string_view SceneDefinition::EntityLabel(std::string_view key) const {
  const auto* node = FindNode(key);
  if (!node) throw std::invalid_argument("Unknown scene entity: " + std::string(key));
  return node->label.empty() ? node->key : node->label;
}

void SceneDefinition::SetEntityLabel(std::string_view key, std::string label) {
  if (label.size() > 256 || label.find('\0') != label.npos)
    throw std::invalid_argument("Invalid scene entity label");
  RequireNode(key).label = std::move(label);
}

std::string_view SceneDefinition::ParentKey(std::string_view key) const {
  const auto* node = FindNode(key);
  if (!node) throw std::invalid_argument("Unknown scene entity: " + std::string(key));
  return node->parent;
}

void SceneDefinition::ReparentEntity(std::string_view key, std::string parent) {
  auto& node = RequireNode(key);
  if (node.parent == parent) return;
  for (auto ancestor = std::string_view(parent); !ancestor.empty(); ancestor = ParentKey(ancestor))
    if (ancestor == key) throw std::invalid_argument("A scene entity cannot contain itself");

  const auto index = static_cast<std::size_t>(&node - nodes_.data());
  const auto target = parent.empty() ? nodes_.begin() : std::ranges::find(nodes_, parent, &Node::key) + 1;
  if (target > nodes_.begin() + index) {
    // A parent must precede its descendants when the definition is written.
    std::set<std::string_view> subtree{node.key};
    for (auto it = nodes_.begin() + index + 1; it != nodes_.end(); ++it)
      if (subtree.contains(it->parent)) subtree.insert(it->key);
    std::vector<Node> ordered;
    ordered.reserve(nodes_.size());
    for (const auto& item : nodes_) if (!subtree.contains(item.key)) ordered.push_back(item);
    auto moved = node;
    moved.parent = std::move(parent);
    ordered.push_back(std::move(moved));
    for (auto it = nodes_.begin() + index + 1; it != nodes_.end(); ++it)
      if (subtree.contains(it->key)) ordered.push_back(*it);
    nodes_.swap(ordered);
  } else {
    node.parent = std::move(parent);
  }
}

std::vector<std::string> SceneDefinition::RemoveEntity(std::string_view key) {
  if (!ContainsEntity(key)) return {};
  std::set<std::string, std::less<>> removed{std::string(key)};
  std::size_t previous_size{};
  do {
    previous_size = removed.size();
    for (const auto& node : nodes_)
      if (removed.contains(node.parent) || removed.contains(node.from) || removed.contains(node.to)) removed.insert(node.key);
  } while (removed.size() != previous_size);
  std::vector<std::string> ordered;
  ordered.reserve(removed.size());
  for (const auto& node : nodes_) if (removed.contains(node.key)) ordered.push_back(node.key);
  std::erase_if(nodes_, [&](const auto& node) { return removed.contains(node.key); });
  return ordered;
}

void SceneDefinition::SetTransition(std::string_view key, std::string from, std::string to,
                                    std::optional<media::MediaTimestamp> overlap) {
  if (from == to || from == key || to == key || !FindNode(from) || !FindNode(to))
    throw std::invalid_argument("A scene transition needs two distinct source entities");
  if (overlap && (!overlap->timescale || overlap->ticks <= 0))
    throw std::invalid_argument("A transition overlap must have a positive duration");
  auto& node = RequireNode(key);
  if (node.overlap && overlap && *node.overlap != *overlap) {
    if (const auto* effect = Find<RenderEffect>(key)) {
      auto retimed = *effect;
      RetimeTransitionParameters(retimed.parameters, *node.overlap, *overlap);
      Assign(key, std::move(retimed));
    }
    if (const auto* script = Find<Script>(key); script && script->kind == ScriptKind::Transition) {
      auto retimed = *script;
      RetimeTransitionParameters(retimed.parameters, *node.overlap, *overlap);
      Assign(key, std::move(retimed));
    } else if (const auto* mask = Find<MaskTransition>(key)) {
      auto retimed = *mask;
      RetimeTransitionKeys(retimed.feather_keys, *node.overlap, *overlap);
      Assign(key, std::move(retimed));
    }
  }
  node.from = std::move(from);
  node.to = std::move(to);
  node.overlap = overlap;
}

std::optional<std::array<std::string_view, 2>> SceneDefinition::TransitionSources(std::string_view key) const {
  const auto* node = FindNode(key);
  if (!node || node->from.empty()) return std::nullopt;
  return std::array<std::string_view, 2>{node->from, node->to};
}

std::optional<media::MediaTimestamp> SceneDefinition::TransitionOverlap(std::string_view key) const {
  const auto* node = FindNode(key);
  return node ? node->overlap : std::nullopt;
}

const SceneDefinition::Node* SceneDefinition::FindNode(std::string_view key) const noexcept {
  const auto node = std::ranges::find(nodes_, key, &Node::key);
  return node == nodes_.end() ? nullptr : &*node;
}

std::vector<std::string_view> SceneDefinition::EntityKeys(std::string_view parent) const {
  std::vector<std::string_view> keys;
  for (const auto& node : nodes_)
    if (node.parent == parent) keys.push_back(node.key);
  return keys;
}

SceneDefinition::Node& SceneDefinition::RequireNode(std::string_view key) {
  const auto node = std::ranges::find(nodes_, key, &Node::key);
  if (node == nodes_.end()) throw std::invalid_argument("Unknown scene entity: " + std::string(key));
  return *node;
}

bool SceneTemplate::RemoveEntity(std::string_view key) {
  const auto removed = scene.RemoveEntity(key);
  if (removed.empty()) return false;
  const auto deleted = [&](std::string_view candidate) { return std::ranges::find(removed, candidate) != removed.end(); };
  for (auto& slot : media_slots) std::erase_if(slot.entity_keys, deleted);
  std::erase_if(media_slots, [](const auto& slot) { return slot.entity_keys.empty(); });
  std::erase_if(text_slots, [&](const auto& slot) { return deleted(slot.entity_key); });
  if (beat_cut && std::ranges::find(media_slots, beat_cut->music_slot, &MediaSlot::name) == media_slots.end()) {
    beat_cut.reset();
    const auto clear = [&](auto&& self, std::string_view parent) -> void {
      for (const auto child : scene.EntityKeys(parent)) {
        scene.Remove<BeatLength>(child);
        self(self, child);
      }
    };
    clear(clear, {});
    placement = TemplatePlacement::Sequence;
  }
  return true;
}

void TemplateInputs::AddOrReplace(Media input) {
  if (!input.slot.empty()) {
    const auto found = std::ranges::find(media_, input.slot, &Media::slot);
    if (found != media_.end()) {
      *found = std::move(input);
      return;
    }
  }
  media_.push_back(std::move(input));
}

void TemplateInputs::SetMedia(std::string slot, AssetSource media) {
  if (slot.empty()) throw std::invalid_argument("A template media input needs a slot name");
  AddOrReplace({std::move(slot), std::move(media), {}});
}

void TemplateInputs::SetMedia(std::string slot, ResourceRef media) {
  if (slot.empty() || media.key.empty()) throw std::invalid_argument("A template media binding needs a slot and resource key");
  AddOrReplace({std::move(slot), {}, std::move(media)});
}

void TemplateInputs::AddMedia(AssetSource media) {
  AddOrReplace({{}, std::move(media), {}});
}

void TemplateInputs::AddMedia(ResourceRef media) {
  if (media.key.empty()) throw std::invalid_argument("A template media input needs a resource key");
  AddOrReplace({{}, {}, std::move(media)});
}

void TemplateInputs::SetText(std::string slot, std::string text) {
  if (slot.empty()) throw std::invalid_argument("A template text input needs a slot name");
  const auto found = std::ranges::find(text_, slot, &std::pair<std::string, std::string>::first);
  if (found != text_.end()) found->second = std::move(text);
  else text_.emplace_back(std::move(slot), std::move(text));
}

void TemplateInputs::SetMusicBeats(MusicBeats beats) {
  if (beats.source.key.empty()) throw std::invalid_argument("Music beats need an audio resource key");
  music_beats_ = std::move(beats);
}

namespace detail {

struct SceneTemplateAccess {
  using Node = SceneDefinition::Node;

  static const auto& Nodes(const SceneDefinition& scene) { return scene.nodes_; }

  static const auto& Media(const TemplateInputs& inputs) { return inputs.media_; }

  static const auto& Text(const TemplateInputs& inputs) { return inputs.text_; }

  static const auto& Beats(const TemplateInputs& inputs) { return inputs.music_beats_; }

  template<class... T>
  static void Remove(SceneDefinition& scene, std::string_view key) {
    std::erase_if(scene.RequireNode(key).components, [](const std::any& value) {
      return ((std::any_cast<T>(&value) != nullptr) || ...);
    });
  }

  static ResourceRef AddComposition(ProjectEdit& edit, CompositionData composition) {
    return edit.AddComposition(std::move(composition));
  }

  static void AppendEffects(ProjectEdit& edit, ClipId clip, const EffectStack& stack) {
    for (const auto& entry : stack.entries) edit.AppendEffect(clip, entry);
  }

  static void RequireAvailableMedia(PreparedEdit& edit) { edit.require_available_media_ = true; }
};

} // namespace detail

namespace {

using namespace detail;
using media::MediaTimestamp;
using media::TrackKind;
using Node = SceneTemplateAccess::Node;

const SceneTemplate::MediaSlot* SlotFor(const SceneTemplate& source, std::string_view key) {
  const auto slot = std::ranges::find_if(source.media_slots, [key](const auto& item) {
    return std::ranges::find(item.entity_keys, key) != item.entity_keys.end();
  });
  return slot == source.media_slots.end() ? nullptr : &*slot;
}

bool IsPagComposition(const SceneDefinition& scene, std::string_view key) {
  return scene.Find<PagOverlay>(key) && std::ranges::any_of(SceneTemplateAccess::Nodes(scene), [&](const auto& node) {
    return node.parent == key && scene.Find<PagInputSlot>(node.key);
  });
}

void ValidateSlots(const SceneTemplate& source, const TemplateInputs& inputs, const ResourceCatalog& catalog) {
  const auto& scene = source.scene;
  const auto& nodes = SceneTemplateAccess::Nodes(scene);
  if (!scene.canvas_size.width || !scene.canvas_size.height ||
      (source.placement != TemplatePlacement::Explicit && source.placement != TemplatePlacement::Sequence &&
       source.placement != TemplatePlacement::Parallel))
    throw std::invalid_argument("A scene template needs a valid canvas and placement");
  if (!source.beat_cut && (SceneTemplateAccess::Beats(inputs) || std::ranges::any_of(nodes, [&](const auto& node) {
        return scene.Find<BeatLength>(node.key) != nullptr;
      }))) throw std::invalid_argument("Beat markers and beat lengths need a beat-cut template");
  for (std::size_t index = 0; index < source.media_slots.size(); ++index) {
    const auto& slot = source.media_slots[index];
    const auto first = std::ranges::find(source.media_slots, slot.name, &SceneTemplate::MediaSlot::name);
    if (slot.name.empty() || slot.entity_keys.empty() || &*first != &slot ||
        (slot.kind != TrackKind::Video && slot.kind != TrackKind::Audio) ||
        (slot.default_resource && slot.default_resource->key.empty()))
      throw std::invalid_argument("Invalid template media slot: " + slot.name);
    for (std::size_t target = 0; target < slot.entity_keys.size(); ++target) {
      const auto& key = slot.entity_keys[target];
      const auto node = std::ranges::find(nodes, key, &Node::key);
      const auto previous = std::span(slot.entity_keys).first(target);
      if (node == nodes.end() || SlotFor(source, key) != &slot ||
          std::ranges::find(previous, key) != previous.end())
        throw std::invalid_argument("Invalid template media entity: " + key);
      const auto* track = scene.Find<TrackKind>(node->parent);
      const bool in_composition = IsPagComposition(scene, node->parent);
      const bool image_slot = scene.Find<PagInputSlot>(key) != nullptr;
      if ((in_composition && (image_slot != (slot.kind == TrackKind::Video) || slot.live)) ||
          (!in_composition && (image_slot || (!node->parent.empty() && (!track || *track != slot.kind)))) ||
          !node->from.empty() ||
          scene.Find<PagOverlay>(key) || scene.Find<StillImageSource>(key) || scene.Find<TrackKind>(key))
        throw std::invalid_argument("A template media entity needs a matching track: " + key);
    }
  }
  for (const auto& input : SceneTemplateAccess::Media(inputs)) {
    if (!input.slot.empty() &&
        std::ranges::find(source.media_slots, input.slot, &SceneTemplate::MediaSlot::name) == source.media_slots.end())
      throw std::invalid_argument("Unknown template media slot: " + input.slot);
  }
  for (std::size_t index = 0; index < source.text_slots.size(); ++index) {
    const auto& slot = source.text_slots[index];
    const auto previous = std::span(source.text_slots).first(index);
    const auto* pag = scene.Find<PagOverlay>(slot.entity_key);
    if (slot.name.empty() || !pag ||
        std::ranges::find(source.media_slots, slot.name, &SceneTemplate::MediaSlot::name) != source.media_slots.end() ||
        std::ranges::any_of(previous, [&](const auto& other) {
          return other.name == slot.name || (other.entity_key == slot.entity_key && other.replacement == slot.replacement);
        })) throw std::invalid_argument("Invalid template text slot: " + slot.name);
    PagEditableIndex(catalog.Get<PagMetadata>(pag->resource).text_slots, slot.replacement);
  }
  for (const auto& input : SceneTemplateAccess::Text(inputs)) {
    if (std::ranges::find(source.text_slots, input.first, &SceneTemplate::TextSlot::name) == source.text_slots.end())
      throw std::invalid_argument("Unknown template text slot: " + input.first);
  }
}

PagOverlay ApplyTextInputs(const SceneTemplate& source, const TemplateInputs& inputs, const ResourceCatalog& catalog,
                           std::string_view key, PagOverlay overlay) {
  const auto& text = SceneTemplateAccess::Text(inputs);
  for (const auto& slot : source.text_slots) {
    if (slot.entity_key != key) continue;
    const auto input = std::ranges::find(text, slot.name, &std::pair<std::string, std::string>::first);
    if (input == text.end()) continue;
    auto& replacements = overlay.replacements.texts;
    const auto target = std::ranges::find(replacements, slot.replacement, &PagTextReplacement::slot);
    if (target == replacements.end()) replacements.push_back({slot.replacement, input->second});
    else target->text = input->second;
  }
  ResolvePagIndices(catalog.Get<PagMetadata>(overlay.resource), overlay.replacements);
  return overlay;
}

template<class Visitor>
void VisitOverlays(const SceneTemplate& source, const TemplateInputs& inputs,
                   const ResourceCatalog& catalog, const Visitor& visit) {
  const auto& scene = source.scene;
  std::vector<std::pair<const Node*, std::int64_t>> ordered;
  for (const auto& node : SceneTemplateAccess::Nodes(scene)) {
    if (SlotFor(source, node.key) || scene.Find<TrackKind>(node.key) || scene.Find<Script>(node.key) ||
        !node.from.empty() || IsPagComposition(scene, node.key)) continue;
    const auto* style = scene.Find<LayerCompositing>(node.key);
    ordered.emplace_back(&node, style ? style->order : static_cast<std::int64_t>(ordered.size()));
  }
  std::ranges::stable_sort(ordered, {}, &decltype(ordered)::value_type::second);
  std::uint64_t next_id = 0;
  for (const auto& item : ordered) {
    const auto& node = *item.first;
    const auto* pag = scene.Find<PagOverlay>(node.key);
    const auto* still = scene.Find<StillImageSource>(node.key);
    const auto* transform = scene.Find<Transform2D>(node.key);
    const auto* style = scene.Find<LayerCompositing>(node.key);
    const auto* range = scene.Find<TimeRange>(node.key);
    const auto* role = scene.Find<OverlayRole>(node.key);
    const auto count = 1 + std::size_t(transform != nullptr) + std::size_t(style != nullptr) +
                       std::size_t(range != nullptr) + std::size_t(role != nullptr);
    if (bool(pag) == bool(still) || node.components.size() != count || (role && !pag) ||
        (transform && !transform->Validate()) ||
        (style && (!style->Validate() || style->blend != render::Blend::PremultipliedOver)) ||
        (range && (Before(range->start, {}) || !Before(range->start, range->end))))
      throw std::invalid_argument("Invalid or unsupported overlay component on: " + node.key);
    OverlayParams params{.name = node.key};
    if (transform) params.transform = *transform;
    if (style) params.opacity = style->opacity;
    if (range) params.range = *range;
    const InstanceId id{++next_id};
    if (pag) {
      auto overlay = ApplyTextInputs(source, inputs, catalog, node.key, *pag);
      visit(node, PagOverlayInstance{id, std::move(params), std::move(overlay), role ? *role : OverlayRole::Sticker});
    } else {
      if (!catalog.Contains(still->resource)) throw std::invalid_argument("Missing template image");
      visit(node, ImageOverlayInstance{id, std::move(params), *still});
    }
  }
}

struct BoundMedia {
  ResourceRef key;
  AssetSource source;
};

std::vector<BoundMedia> BindMedia(ProjectEdit& edit, const ProjectSnapshot& base, const ResourceCatalog& catalog,
                                  const SceneTemplate& source, const TemplateInputs& inputs) {
  const auto& supplied = SceneTemplateAccess::Media(inputs);
  auto ordered = supplied.begin();
  std::vector<BoundMedia> bound;
  bound.reserve(source.media_slots.size());
  for (const auto& slot : source.media_slots) {
    const auto named = std::ranges::find_if(supplied, [&](const auto& item) { return item.slot == slot.name; });
    auto selected = named;
    if (selected == supplied.end() && !slot.default_resource) {
      while (ordered != supplied.end() && !ordered->slot.empty()) ++ordered;
      if (ordered == supplied.end()) throw std::invalid_argument("Missing template media: " + slot.name);
      selected = ordered++;
    }
    const auto bind = [&]() -> BoundMedia {
      if (selected != supplied.end() && selected->source) return {edit.Import(*selected->source), *selected->source};
      const auto key = selected != supplied.end() ? selected->resource : *slot.default_resource;
      if (const auto imported = base.FindAsset(key)) return {key, *imported};
      if (selected != supplied.end()) throw std::invalid_argument("Unknown imported template media: " + key.key);
      const auto file = catalog.FindLocalFile(key);
      if (!file) throw std::invalid_argument("A template media slot needs a local file: " + key.key);
      const auto visual = std::ranges::any_of(source.media_slots, [&](const auto& other) {
        return other.default_resource && *other.default_resource == key && other.kind == TrackKind::Video;
      });
      auto asset = visual ? InspectTimelineVisual(*file) : InspectTimelineAudio(*file);
      edit.Import(asset, key);
      return {key, std::move(asset)};
    };
    auto item = bind();
    if (!item.source.file.IsFile()) throw std::invalid_argument("Unavailable template media: " + slot.name);
    bound.push_back(std::move(item));
  }
  return bound;
}

struct ClipInput {
  const Node* node;
  const BoundMedia* media;
  const AssetTrack* track;
  const AssetTrack* original_audio;
  MediaTimestamp source_start, duration, available_duration;
  bool reverse;
  std::optional<TimeRange> placement;
};

ClipInput PrepareClip(const SceneTemplate& source, const Node& node, const SceneTemplate::MediaSlot& slot,
                      const BoundMedia& media) {
  const auto& scene = source.scene;
  const auto& tracks = media.source.tracks;
  const auto picture = std::ranges::find(tracks, slot.kind, &AssetTrack::kind);
  if (picture == tracks.end()) throw std::invalid_argument("Incompatible template slot: " + slot.name);
  const auto audio = std::ranges::find(tracks, TrackKind::Audio, &AssetTrack::kind);
  const bool requests_audio = slot.kind == TrackKind::Video &&
      (scene.Find<AudioMix>(node.key) || scene.Find<VoiceEffect>(node.key));
  const auto* original = requests_audio && audio != tracks.end() ? &*audio : nullptr;
  const auto* timing = scene.Find<SourceTiming>(node.key);
  const auto* interval = scene.Find<TimeRange>(node.key);
  const bool in_composition = IsPagComposition(scene, node.parent);
  if ((timing && (timing->sampling_range || Before(timing->trim.start, {}) ||
                  !Before(timing->trim.start, timing->trim.end))) ||
      (interval && ((!in_composition && source.placement != TemplatePlacement::Explicit) || Before(interval->start, {}) ||
                    !Before(interval->start, interval->end))))
    throw std::invalid_argument("Invalid authored timing on: " + node.key);
  const auto start = timing ? timing->trim.start : MediaTimestamp{};
  auto limit = Difference(picture->presentation.end, picture->presentation.start);
  if (timing && media.source.still_image) limit = timing->trim.end;
  if (original && !in_composition) limit = std::min(limit, Difference(audio->presentation.end, audio->presentation.start), Before);
  auto end = timing ? timing->trim.end : limit;
  if (!timing && interval) end = Difference(interval->end, interval->start);
  if (!in_composition && source.placement == TemplatePlacement::Explicit && Before(limit, end))
    throw std::invalid_argument("Template trim exceeds the selected source: " + node.key);
  const auto available = Difference(std::min(end, limit, Before), start);
  auto duration = available;
  if (!Before({}, duration)) throw std::invalid_argument("Empty template source trim: " + node.key);
  if (!in_composition && source.placement != TemplatePlacement::Explicit) {
    const auto aligned = FloorOnGrid(duration, 12);
    if (aligned.ticks > 0) duration = aligned;
  }
  return {&node, &media, &*picture, original, start, duration, available, timing && timing->reverse,
          interval ? std::optional{*interval} : std::nullopt};
}

struct BeatShot {
  ClipInput& clip;
  const BeatLength& length;
  bool fixed_trim;
  bool extendable;
  MediaTimestamp lead, tail;
};

using IncomingTransitions = std::map<std::string_view, const Node*>;
using ResolvedTransitions = std::map<std::string_view, TimeRange>;

std::vector<std::size_t> FitBeatShots(std::span<const BeatShot> shots, std::span<const MediaTimestamp> points) {
  struct Step {
    std::size_t beat, previous;
  };
  std::vector<std::vector<Step>> steps{{{0, 0}}};
  std::size_t last = 0;
  for (const auto& shot : shots) {
    const auto& previous = steps.back();
    last += std::min<std::size_t>(shot.length.beats, points.size() - 1 - last);
    std::vector<bool> reached(last + 1);
    std::vector<Step> next;
    // Keep the first path to each beat. Paths are visited in shot order with longer choices first.
    for (std::size_t i = 0; i < previous.size(); ++i) {
      const auto at = previous[i].beat;
      for (auto count = shot.length.beats;; count = count / 2 + count % 2) {
        if (count < points.size() - at && !reached[at + count] &&
            (shot.extendable || !Before(shot.clip.duration, Difference(points[at + count], points[at])))) {
          reached[at + count] = true;
          next.push_back({at + count, i});
        }
        if (count == 1 || !shot.length.allow_shorten) break;
      }
    }
    if (next.empty()) throw std::invalid_argument("No beat interval fits template shot: " + shot.clip.node->key);
    steps.push_back(std::move(next));
  }
  std::vector<std::size_t> ends(shots.size());
  for (std::size_t i = shots.size(), path = 0; i > 0; --i) {
    const auto step = steps[i][path];
    ends[i - 1] = step.beat;
    path = step.previous;
  }
  return ends;
}

void CenterBeatTransitions(std::span<BeatShot> shots, const IncomingTransitions& incoming,
                           ResolvedTransitions& resolved) {
  if (incoming.empty()) return;
  const auto reserve = [](const BeatShot& shot, bool lead, MediaTimestamp requested) {
    if (shot.extendable) return requested;
    // Keep the source boundary chosen for an authored trim on the original beat grid.
    if (shot.fixed_trim && lead != shot.clip.reverse) return MediaTimestamp{};
    const auto spare = Difference(shot.clip.available_duration, shot.clip.duration);
    return std::min(requested, Difference(spare, Add(shot.lead, shot.tail)), Before);
  };
  for (std::size_t index = 1; index < shots.size(); ++index) {
    auto& from = shots[index - 1];
    auto& to = shots[index];
    const auto found = incoming.find(to.clip.node->key);
    if (found == incoming.end()) continue;
    const auto& transition = *found->second;
    if (transition.from != from.clip.node->key)
      throw std::invalid_argument("A beat transition needs adjacent shots on the beat track: " + transition.key);
    const auto beat = to.clip.placement->start;
    auto half = Retime(*transition.overlap, {2, 1}, {1, 1});
    // Leave the previous transition's incoming wing intact when this shot also transitions out.
    half = std::min(half, Difference(from.clip.duration, from.lead), Before);
    half = std::min(half, to.clip.duration, Before);
    half = std::min(reserve(from, false, half), reserve(to, true, half), Before);
    from.tail = to.lead = half;
    resolved.emplace(transition.key, TimeRange{Difference(beat, half), Add(beat, half)});
  }

  for (auto& shot : shots) {
    auto& clip = shot.clip;
    const auto placement = *clip.placement;
    clip.placement = TimeRange{Difference(placement.start, shot.lead), Add(placement.end, shot.tail)};
    clip.duration = Add(clip.duration, Add(shot.lead, shot.tail));
  }
}

TransformAnimation2D MakeBeatMotion(const BeatMotion& motion, TimeRange placement,
                                     std::span<const MediaTimestamp> points) {
  if (!(std::isfinite(motion.zoom) && motion.zoom >= 1 && motion.zoom <= 8 &&
        motion.rebound >= 1 && motion.rebound <= motion.zoom && Rect{0, 0, 1, 1}.Contains(motion.anchor)))
    throw std::invalid_argument("Invalid beat motion framing");
  TransformAnimation2D result{.scale_anchor = motion.anchor, .cover_canvas = true};
  const auto add = [&](MediaTimestamp at, float zoom, Interpolation interpolation) {
    const auto local = Difference(at, placement.start);
    const Keyframe<Transform2D> key{local, Transform2D{{}, {zoom, zoom}}, interpolation};
    if (!result.keys.empty() && result.keys.back().time == local) result.keys.back() = key;
    else result.keys.push_back(key);
  };
  add(placement.start, 1, Interpolation::Hold);
  for (std::size_t i = 0; i + 1 < points.size(); ++i) {
    const auto beat = Difference(points[i], points.front());
    if (Before(beat, placement.start) || !Before(beat, placement.end)) continue;
    const auto following = Difference(points[i + 1], points.front());
    const auto prior = i ? Difference(points[i - 1], points.front()) : placement.start;
    const auto interval = Difference(following, beat);
    const auto lead = Before(prior, beat) ? Retime({1, 6}, {1, 1}, Difference(beat, prior)) : MediaTimestamp{};
    auto entry = std::max(placement.start, Difference(beat, lead), Before);
    if (!result.keys.empty()) entry = std::max(entry, Add(placement.start, result.keys.back().time), Before);
    if (Before(entry, beat)) add(entry, 1, Interpolation::EaseIn);
    add(beat, motion.zoom, Interpolation::EaseOut);
    const auto recovery = Add(beat, Retime({1, 3}, {1, 1}, interval));
    const auto finish = Add(beat, Retime({2, 3}, {1, 1}, interval));
    if (Before(beat, recovery) && Before(recovery, placement.end))
      add(recovery, motion.rebound, Interpolation::EaseInOut);
    if (Before(result.keys.back().time, Difference(std::min(finish, placement.end, Before), placement.start)))
      add(std::min(finish, placement.end, Before), 1, Interpolation::Hold);
  }
  return result;
}

std::span<const MediaTimestamp> PlaceBeatCut(const SceneTemplate& source, const TemplateInputs& inputs, std::span<ClipInput> clips,
                  const IncomingTransitions& incoming, ResolvedTransitions& resolved) {
  const auto& cut = *source.beat_cut;
  const auto& scene = source.scene;
  const auto slot = std::ranges::find(source.media_slots, cut.music_slot, &SceneTemplate::MediaSlot::name);
  if (source.placement != TemplatePlacement::Explicit || slot == source.media_slots.end() ||
      slot->kind != TrackKind::Audio || slot->live || slot->entity_keys.size() != 1 ||
      (cut.preset && slot->default_resource != cut.preset->source))
    throw std::invalid_argument("A beat cut needs one explicit soundtrack slot and matching preset markers");
  const auto music = std::ranges::find_if(clips, [&](const auto& clip) { return clip.node->key == slot->entity_keys[0]; });
  if (music == clips.end() || music->reverse || music->placement || IsPagComposition(scene, music->node->parent))
    throw std::invalid_argument("A beat-cut soundtrack needs a forward audio clip with automatic placement");

  std::vector<BeatShot> shots;
  for (const auto& node : SceneTemplateAccess::Nodes(scene)) {
    const auto* length = scene.Find<BeatLength>(node.key);
    if (!length) continue;
    const auto clip = std::ranges::find(clips, &node, &ClipInput::node);
    const auto* track = scene.Find<TrackKind>(node.parent);
    if (!length->beats || clip == clips.end() || clip->placement || !track || *track != TrackKind::Video ||
        (!shots.empty() && shots.front().clip.node->parent != node.parent))
      throw std::invalid_argument("Invalid beat-cut shot: " + node.key);
    const bool fixed_trim = scene.Find<SourceTiming>(node.key) != nullptr;
    shots.push_back({*clip, *length, fixed_trim, clip->media->source.still_image && !fixed_trim});
  }
  if (shots.empty() || std::ranges::any_of(clips, [&](const auto& clip) {
        return clip.node->parent == shots.front().clip.node->parent && !scene.Find<BeatLength>(clip.node->key);
      })) throw std::invalid_argument("A beat cut needs beat lengths for all clips on its visual track");

  const auto& supplied = SceneTemplateAccess::Beats(inputs);
  const bool replaced = std::ranges::any_of(SceneTemplateAccess::Media(inputs), [&](const auto& input) {
    return input.slot == cut.music_slot;
  });
  const auto* beats = supplied ? &*supplied : cut.preset && !replaced ? &*cut.preset : nullptr;
  if (!beats || beats->source != music->media->key || beats->track != music->track->id)
    throw std::invalid_argument("Beat markers must match the selected soundtrack: " + cut.music_slot);
  const auto& available = music->track->presentation;
  const auto& times = beats->times;
  if (std::ranges::any_of(times, [&](auto at) {
        return !at.timescale || Before(at, available.start) || Before(available.end, at);
      }) || std::adjacent_find(times.begin(), times.end(), [](auto a, auto b) { return !Before(a, b); }) != times.end())
    throw std::invalid_argument("Beat markers must increase within the soundtrack's presentation range");
  const auto trim_start = Add(available.start, music->source_start);
  const auto trim_end = Add(trim_start, music->duration);
  const auto first = std::ranges::lower_bound(times, trim_start, Before);
  const auto end = std::ranges::upper_bound(first, times.end(), trim_end, Before);
  const std::span<const MediaTimestamp> points(first, end);
  if (points.size() <= shots.size())
    throw std::invalid_argument("The soundtrack has too few beat intervals for the template shots");
  const auto ends = FitBeatShots(shots, points);
  MediaTimestamp start;
  for (std::size_t i = 0; i < shots.size(); ++i) {
    auto& clip = shots[i].clip;
    const auto finish = Difference(points[ends[i]], points.front());
    clip.placement = TimeRange{start, finish};
    clip.duration = Difference(finish, start);
    start = finish;
  }
  music->source_start = Difference(points.front(), available.start);
  music->duration = start;
  music->placement = TimeRange{{}, start};
  CenterBeatTransitions(shots, incoming, resolved);
  return points;
}

MediaSource CompositionMedia(const ClipSource& source, const AssetSource& media, const AssetTrack& track,
                             bool original_audio) {
  MediaSource result{source.asset};
  if (track.kind == TrackKind::Video) {
    result.video_track = track.id;
    if (original_audio) {
      const auto audio = std::ranges::find(media.tracks, TrackKind::Audio, &AssetTrack::kind);
      if (audio != media.tracks.end())
        result.audio_track = AudioTrack{audio->id, Difference(audio->presentation.start, track.presentation.start)};
    }
  } else {
    result.audio_track = AudioTrack{track.id};
  }
  return result;
}

void SetCompositionMedia(SceneDefinition& scene, std::string_view key, const ClipSource& source,
                         const AssetSource& media, const AssetTrack& track) {
  SceneTemplateAccess::Remove<StillImageSource, MediaSource, SourceTiming>(scene, key);
  if (media.still_image) {
    scene.Assign(key, StillImageSource{source.asset});
  } else {
    scene.Assign(key, CompositionMedia(source, media, track, scene.Find<AudioMix>(key) != nullptr));
    scene.Assign(key, SourceTiming{source.range, source.reverse});
  }
}

CompositionData BindComposition(const SceneTemplate& source, const TemplateInputs& inputs, const Node& parent,
                                std::span<const ClipInput> clips, const ResourceCatalog& catalog) {
  const auto& scene = source.scene;
  auto overlay = ApplyTextInputs(source, inputs, catalog, parent.key, *scene.Find<PagOverlay>(parent.key));
  const auto pag = LoadPagFile(catalog, overlay.resource);
  if (!pag || pag->duration() <= 0 || pag->width() <= 0 || pag->height() <= 0 ||
      overlay.animation_offset != MediaTimestamp{} || catalog.Get<PagMetadata>(overlay.resource).fit_text_to_canvas)
    throw std::invalid_argument("A template composition needs an authored PAG canvas and clock: " + parent.key);
  overlay.playback = AnimationPlayback::HoldLast;
  const auto* interval = scene.Find<TimeRange>(parent.key);
  if (!parent.from.empty() || parent.components.size() != 1 + std::size_t(interval != nullptr))
    throw std::invalid_argument("Unsupported PAG composition component: " + parent.key);
  CompositionData result;
  result.duration = {pag->duration(), 1'000'000};
  result.scene.canvas_size = {static_cast<std::uint32_t>(pag->width()), static_cast<std::uint32_t>(pag->height())};
  result.scene.AddEntity(parent.key);
  const auto editable = pag->getEditableIndices(pag::LayerType::Image);
  const auto& metadata = catalog.Get<PagMetadata>(overlay.resource);
  for (const auto& node : SceneTemplateAccess::Nodes(scene)) {
    if (node.parent != parent.key) continue;
    const auto clip = std::ranges::find_if(clips, [&](const auto& candidate) { return candidate.node == &node; });
    const auto* slot = scene.Find<PagInputSlot>(node.key);
    const auto* range = scene.Find<TimeRange>(node.key);
    const auto* mix = scene.Find<AudioMix>(node.key);
    const auto* voice = scene.Find<VoiceEffect>(node.key);
    const auto count = std::size_t(slot != nullptr) + std::size_t(range != nullptr) + std::size_t(mix != nullptr) +
                       std::size_t(voice != nullptr) + std::size_t(scene.Find<SourceTiming>(node.key) != nullptr);
    if (!node.from.empty() || clip == clips.end() || node.components.size() != count)
      throw std::invalid_argument("Unsupported PAG input entity: " + node.key);
    const auto active = range ? *range : TimeRange{{}, result.duration};
    const auto start = Add(clip->track->presentation.start, clip->source_start);
    const auto end = Add(start, std::min(clip->duration, Difference(active.end, active.start), Before));
    result.scene.AddEntity(node.key, parent.key);
    result.scene.Assign(node.key, active);
    if (slot) {
      const auto index = PagEditableIndex(metadata.image_slots, slot->name);
      if (std::ranges::find(editable, index) == editable.end())
        throw std::invalid_argument("PAG input is not an editable image: " + slot->name);
      result.scene.Assign(node.key, *slot);
    }
    if (mix || voice || !slot) result.scene.Assign(node.key, mix ? *mix : AudioMix{});
    if (voice) result.scene.Assign(node.key, *voice);
    SetCompositionMedia(result.scene, node.key, {clip->media->key, clip->track->id, {start, end}, clip->reverse},
                        clip->media->source, *clip->track);
  }
  result.scene.Assign(parent.key, std::move(overlay));
  return result;
}

void SetClipEffects(ProjectEdit& edit, ClipId id, const SceneDefinition& scene, const Node& node) {
  const auto& key = node.key;
  const auto* effects = scene.Find<EffectStack>(key);
  const auto* motion = scene.Find<TransformAnimation2D>(key);
  const auto* beat_motion = scene.Find<BeatMotion>(key);
  const auto* beauty = scene.Find<FaceBeauty>(key);
  const auto* crop = scene.Find<SourceCrop>(key);
  const auto* transform = scene.Find<Transform2D>(key);
  const auto* background = scene.Find<BackgroundReplacement>(key);
  const auto* portrait = scene.Find<PortraitSegmentation>(key);
  const auto* still = scene.Find<StaticMask>(key);
  const auto* animated = scene.Find<AnimatedMask>(key);
  const auto masks = std::size_t(bool(portrait)) + std::size_t(bool(still)) + std::size_t(bool(animated));
  const auto count = std::size_t(bool(effects)) + std::size_t(bool(motion)) + std::size_t(bool(beat_motion)) + std::size_t(bool(beauty)) + std::size_t(bool(crop)) + std::size_t(bool(transform)) +
      std::size_t(bool(background)) + masks + std::size_t(bool(scene.Find<SourceTiming>(key))) +
      std::size_t(bool(scene.Find<TimeRange>(key))) + std::size_t(bool(scene.Find<AudioMix>(key))) +
      std::size_t(bool(scene.Find<VoiceEffect>(key))) + std::size_t(bool(scene.Find<BeatLength>(key)));
  if (node.components.size() != count || masks != std::size_t(bool(background)) || (motion && beat_motion) ||
      (transform && (!transform->Validate() || transform->pivot != Point{.5F, .5F})))
    throw std::invalid_argument("Unsupported template media component: " + key);
  if (effects) SceneTemplateAccess::AppendEffects(edit, id, *effects);
  if (motion) edit.SetTransformAnimation(id, *motion);
  if (beauty) edit.SetFaceBeauty(id, *beauty);
  if (crop) edit.SetSourceCrop(id, *crop);
  if (transform) {
    edit.SetLayout(id, {transform->translation.x, transform->translation.y, transform->scale.width, transform->scale.height});
    edit.SetClipRotation(id, transform->rotation_degrees);
  }
  if (background) {
    BackgroundReplacementSpec spec{.color = background->color};
    if (portrait) spec.mask = *portrait;
    if (still) spec.mask = *still;
    if (animated) spec.mask = *animated;
    edit.SetBackground(id, std::move(spec));
  }
}

void AssembleProject(ProjectEdit& edit, const ProjectSnapshot& base, const ResourceCatalog& catalog,
                     const SceneTemplate& source, const TemplateInputs& inputs) {
  const auto& scene = source.scene;
  const auto& nodes = SceneTemplateAccess::Nodes(scene);
  const auto media = BindMedia(edit, base, catalog, source, inputs);
  std::vector<ClipInput> clips;
  std::optional<MediaTimestamp> shared_duration;
  for (const auto& node : nodes) {
    const auto* slot = SlotFor(source, node.key);
    if (!slot) continue;
    auto& clip = clips.emplace_back(PrepareClip(source, node, *slot, media[slot - source.media_slots.data()]));
    if (!IsPagComposition(scene, node.parent) && source.placement == TemplatePlacement::Parallel &&
        (!shared_duration || Before(clip.duration, *shared_duration))) shared_duration = clip.duration;
  }
  struct Track {
    TrackId id;
    std::optional<TrackId> original_audio;
    MediaTimestamp end;
    std::string_view previous;
    MediaTimestamp previous_start;
  };
  using TrackKey = std::pair<std::string_view, TrackKind>;
  std::map<TrackKey, Track> tracks;
  std::map<std::string_view, ClipId> ids;
  IncomingTransitions incoming_transitions;
  ResolvedTransitions resolved_transitions;
  std::vector<EditTarget> targets;
  MediaTimestamp end;
  const Script* frame_script = nullptr;
  for (const auto& node : nodes) {
    if (node.overlap) {
      const auto* script = scene.Find<Script>(node.key);
      const auto valid_effect = (script && script->kind == ScriptKind::Transition) ||
          scene.Find<MaskTransition>(node.key) || scene.Find<PagTransition>(node.key) || scene.Find<RenderEffect>(node.key);
      if (!valid_effect || (source.placement != TemplatePlacement::Sequence && !source.beat_cut) ||
          scene.Find<TimeRange>(node.key) ||
          !incoming_transitions.emplace(node.to, &node).second)
        throw std::invalid_argument("Invalid automatic transition on a sequential or beat-cut track: " + node.key);
    }
    if (const auto* kind = scene.Find<TrackKind>(node.key)) {
      if (!node.parent.empty() || !node.from.empty() || node.components.size() != 1)
        throw std::invalid_argument("Invalid authored track: " + node.key);
      tracks.emplace(TrackKey{node.key, *kind}, Track{edit.AddTrack(*kind)});
    } else if (const auto* script = scene.Find<Script>(node.key); script && node.from.empty()) {
      if (frame_script || script->kind != ScriptKind::Frame || !node.parent.empty() || node.components.size() != 1)
        throw std::invalid_argument("A template may supply one frame script on its own root entity");
      frame_script = script;
    }
  }
  const auto beats = source.beat_cut ? PlaceBeatCut(source, inputs, clips, incoming_transitions, resolved_transitions)
                                   : std::span<const MediaTimestamp>{};
  for (const auto& node : nodes) {
    const auto& key = node.key;
    if (IsPagComposition(scene, node.parent)) continue;
    if (IsPagComposition(scene, key)) {
      if (!node.parent.empty() && (!scene.Find<TrackKind>(node.parent) || *scene.Find<TrackKind>(node.parent) != TrackKind::Video))
        throw std::invalid_argument("A PAG composition needs a visual track: " + key);
      auto composition = BindComposition(source, inputs, node, clips, catalog);
      const auto duration = composition.duration;
      auto track = tracks.find({node.parent, TrackKind::Video});
      if (track == tracks.end()) track = tracks.emplace(TrackKey{node.parent, TrackKind::Video}, Track{edit.AddTrack(TrackKind::Video)}).first;
      const auto* range = scene.Find<TimeRange>(key);
      const auto start = source.placement == TemplatePlacement::Sequence ? track->second.end
                         : range ? range->start : MediaTimestamp{};
      const TimeRange placement{start, Add(start, duration)};
      if (range && *range != placement) throw std::invalid_argument("PAG placement must match the authored duration: " + key);
      const auto resource = SceneTemplateAccess::AddComposition(edit, std::move(composition));
      const auto id = edit.InsertClip(track->second.id, {{resource, {}, {{}, duration}}, placement});
      edit.SetClipName(id, key);
      ids.emplace(key, id);
      targets.push_back(EditTarget::ForClip(id));
      track->second.end = std::max(track->second.end, placement.end, Before);
      track->second.previous = key;
      track->second.previous_start = placement.start;
      end = std::max(end, placement.end, Before);
      continue;
    }
    const auto input = std::ranges::find_if(clips, [&](const auto& candidate) { return candidate.node == &node; });
    if (input == clips.end()) continue;
    const auto& clip = *input;
    const auto kind = clip.track->kind;
    const TrackKey track_key{node.parent, kind};
    auto track = tracks.find(track_key);
    if (track == tracks.end()) track = tracks.emplace(track_key, Track{edit.AddTrack(kind)}).first;
    const auto duration = shared_duration.value_or(clip.duration);
    auto start = source.placement == TemplatePlacement::Sequence ? track->second.end : MediaTimestamp{};
    if (const auto incoming = incoming_transitions.find(key);
        !source.beat_cut && incoming != incoming_transitions.end()) {
      const auto& transition = *incoming->second;
      const auto overlap = *transition.overlap;
      if (kind != TrackKind::Video || track->second.previous != transition.from || !Before(overlap, duration) ||
          !Before(overlap, Difference(track->second.end, track->second.previous_start)))
        throw std::invalid_argument("The transition needs two adjacent visual clips longer than its overlap: " + transition.key);
      start = Difference(start, overlap);
      resolved_transitions.emplace(transition.key, TimeRange{start, track->second.end});
    }
    const auto placed = clip.placement ? *clip.placement : TimeRange{start, Add(start, duration)};
    const auto insert = [&](TrackId destination, const AssetTrack& media_track) {
      const auto trim = Add(media_track.presentation.start, clip.source_start);
      return edit.InsertClip(destination, {{clip.media->key, media_track.id, {trim, Add(trim, duration)}, clip.reverse},
                                           placed});
    };
    const auto id = insert(track->second.id, *clip.track);
    ids.emplace(key, id);
    targets.push_back(EditTarget::ForClip(id));
    edit.SetClipName(id, key);
    SetClipEffects(edit, id, scene, node);
    if (const auto* motion = scene.Find<BeatMotion>(key)) {
      if (beats.empty() || !scene.Find<BeatLength>(key))
        throw std::invalid_argument("Beat motion needs a visual shot on a beat-cut track: " + key);
      edit.SetTransformAnimation(id, MakeBeatMotion(*motion, placed, beats));
    }
    const auto* mix = scene.Find<AudioMix>(key);
    const auto* voice = scene.Find<VoiceEffect>(key);
    if (clip.original_audio) {
      auto& sound_track = track->second.original_audio;
      if (!sound_track) sound_track = edit.AddTrack(TrackKind::Audio);
      const auto audio = insert(*sound_track, *clip.original_audio);
      edit.BindAudio(audio, id);
      if (mix) edit.SetAudioMix(audio, *mix);
      if (voice) edit.SetVoiceEffect(id, *voice);
    } else if (kind == TrackKind::Audio) {
      if (mix) edit.SetAudioMix(id, *mix);
      if (voice) edit.SetVoiceEffect(id, *voice);
    }
    track->second.end = std::max(track->second.end, placed.end, Before);
    track->second.previous = key;
    track->second.previous_start = placed.start;
    end = std::max(end, placed.end, Before);
  }
  for (const auto& node : nodes) {
    if (node.from.empty()) continue;
    const auto from = ids.find(node.from), to = ids.find(node.to);
    const auto* authored_range = scene.Find<TimeRange>(node.key);
    const auto resolved = resolved_transitions.find(node.key);
    const auto* range = resolved == resolved_transitions.end() ? authored_range : &resolved->second;
    const auto* mask = scene.Find<MaskTransition>(node.key);
    const auto* pag = scene.Find<PagTransition>(node.key);
    const auto* script = scene.Find<Script>(node.key);
    const auto* program = scene.Find<RenderEffect>(node.key);
    const auto count = std::size_t(bool(mask)) + std::size_t(bool(pag)) + std::size_t(bool(program));
    if (from == ids.end() || to == ids.end() || !range || !node.parent.empty() ||
        node.components.size() != count + std::size_t(bool(script)) + std::size_t(bool(authored_range)) ||
        count + std::size_t(script && !program) != 1 ||
        (script && script->kind != ScriptKind::Transition))
      throw std::invalid_argument("Invalid template transition: " + node.key);
    if (source.beat_cut && resolved != resolved_transitions.end() && range->start == range->end) continue;
    const auto actual = Difference(range->end, range->start);
    if (mask) {
      auto effect = *mask;
      if (node.overlap && actual != *node.overlap) RetimeTransitionKeys(effect.feather_keys, *node.overlap, actual);
      edit.SetTransition(from->second, to->second, {*range, std::move(effect)});
    }
    if (pag) edit.SetTransition(from->second, to->second, {*range, *pag});
    std::optional<Script> controller;
    if (script) {
      controller = *script;
      if (node.overlap && actual != *node.overlap)
        RetimeTransitionParameters(controller->parameters, *node.overlap, actual);
    }
    if (program || controller) {
      ProgramTransition transition;
      transition.script = std::move(controller);
      if (program) {
        transition.effect = *program;
        if (node.overlap && actual != *node.overlap)
          RetimeTransitionParameters(transition.effect.parameters, *node.overlap, actual);
      }
      edit.SetTransition(from->second, to->second, *range, std::move(transition));
    }
  }
  VisitOverlays(source, inputs, catalog, [&](const Node& node, auto overlay) {
    if (node.parent.empty()) {
      if (overlay.params.range == TimeRange{}) overlay.params.range = {{}, end};
      targets.push_back(EditTarget::ForOverlay(edit.AddOverlay(std::move(overlay))));
    } else {
      const auto clip = ids.find(node.parent);
      if (clip == ids.end()) throw std::invalid_argument("A template overlay needs a media parent: " + node.key);
      targets.push_back(EditTarget::ForOverlay(edit.AddSticker(clip->second, std::move(overlay))));
    }
  });
  if (frame_script) edit.AddScript(*frame_script, std::move(targets));
}

} // namespace

void detail::ValidateComposition(const ProjectSnapshot& project, const CompositionData& composition) {
  const auto& scene = composition.scene;
  const auto roots = scene.EntityKeys();
  if (roots.size() != 1 || !scene.canvas_size.width || !scene.canvas_size.height ||
      !Before({}, composition.duration)) throw std::invalid_argument("Invalid PAG composition canvas or duration");
  const auto root = roots.front();
  const auto* pag = scene.Find<PagOverlay>(root);
  const auto& nodes = SceneTemplateAccess::Nodes(scene);
  if (!pag || nodes.front().components.size() != 1 || !nodes.front().from.empty() ||
      pag->animation_offset != MediaTimestamp{} || pag->playback != AnimationPlayback::HoldLast)
    throw std::invalid_argument("Invalid PAG composition root");
  const auto* metadata = project.FindPagMetadata(pag->resource);
  if (!metadata || metadata->fit_text_to_canvas) throw std::invalid_argument("Missing registered PAG composition");
  const auto defaults = ResolvePagIndices(*metadata, pag->replacements);
  std::vector<int> assigned;
  for (const auto& node : std::span(nodes).subspan(1)) {
    const auto& key = node.key;
    const auto* range = scene.Find<TimeRange>(key);
    const auto* slot = scene.Find<PagInputSlot>(key);
    const auto* still = scene.Find<StillImageSource>(key);
    const auto* media = scene.Find<MediaSource>(key);
    const auto* timing = scene.Find<SourceTiming>(key);
    const auto* mix = scene.Find<AudioMix>(key);
    const auto* voice = scene.Find<VoiceEffect>(key);
    const auto count = 1 + std::size_t(slot != nullptr) + std::size_t(still != nullptr) + std::size_t(media != nullptr) +
                       std::size_t(timing != nullptr) + std::size_t(mix != nullptr) + std::size_t(voice != nullptr);
    if (node.parent != root || !node.from.empty() || node.components.size() != count || !range ||
        Before(range->start, {}) || !Before(range->start, range->end) || Before(composition.duration, range->end) ||
        bool(still) == bool(media) || bool(media) != bool(timing) || (voice && (!mix || *voice != VoiceEffect::Robot)))
      throw std::invalid_argument("Invalid PAG composition input: " + key);
    if (mix && (!(mix->gain >= 0 && mix->gain <= 2) || Before(mix->fade_in, {}) || Before(mix->fade_out, {}) ||
                mix->fade_in_elapsed != MediaTimestamp{} || mix->fade_out_remaining != MediaTimestamp{}))
      throw std::invalid_argument("Invalid PAG input audio mix: " + key);
    if (slot) {
      const auto index = PagEditableIndex(metadata->image_slots, slot->name);
      if (std::ranges::find(assigned, index) != assigned.end() || std::ranges::find(defaults.image, index) != defaults.image.end())
        throw std::invalid_argument("Conflicting PAG input slot: " + slot->name);
      assigned.push_back(index);
    }
    if (still) {
      if (!slot || !detail::FindAsset(project, still->resource).still_image)
        throw std::invalid_argument("PAG image input requires imported still media: " + key);
      continue;
    }
    const auto& asset = detail::FindAsset(project, media->resource);
    if (asset.still_image || bool(media->video_track) != bool(slot) || (!slot && (!media->audio_track || !mix)) ||
        (media->audio_track && (!mix || media->audio_track->sampling_range)) || timing->sampling_range)
      throw std::invalid_argument("Invalid PAG media input tracks: " + key);
    const auto kind = slot ? TrackKind::Video : TrackKind::Audio;
    const auto& track = detail::FindSourceTrack(asset, slot ? *media->video_track : media->audio_track->track);
    if (track.kind != kind || !Before(timing->trim.start, timing->trim.end) ||
        Before(timing->trim.start, track.presentation.start) || Before(track.presentation.end, timing->trim.end) ||
        Before(Difference(range->end, range->start), Difference(timing->trim.end, timing->trim.start)))
      throw std::invalid_argument("PAG media trim exceeds the source or slot interval: " + key);
    if (media->audio_track) {
      const auto& audio = detail::FindSourceTrack(asset, media->audio_track->track);
      if (audio.kind != TrackKind::Audio || media->audio_track->source_offset !=
          Difference(audio.presentation.start, track.presentation.start))
        throw std::invalid_argument("Invalid PAG input audio track: " + key);
    }
  }
  if (assigned.empty()) throw std::invalid_argument("A PAG composition requires an editable image input");
}

void ProjectEdit::SetCompositionSlotSource(ClipId id, std::string_view entity_key, ClipSource source) {
  auto& clip = Clip(id);
  const auto previous = clip.placement.source.asset;
  const auto* composition = draft_.FindComposition(previous);
  if (!composition || !composition->scene.Find<PagInputSlot>(entity_key))
    throw std::invalid_argument("Unknown PAG input on this clip: " + std::string(entity_key));
  auto next = *composition;
  const auto& asset = detail::FindAsset(draft_, source.asset);
  if (!source.track || !asset.file.IsFile()) throw std::invalid_argument("PAG slot needs available imported visual media");
  const auto& track = detail::FindSourceTrack(asset, *source.track);
  const auto range = *next.scene.Find<TimeRange>(entity_key);
  if (track.kind != TrackKind::Video || (!asset.still_image &&
      (!Before(source.range.start, source.range.end) || Before(source.range.start, track.presentation.start) ||
       Before(track.presentation.end, source.range.end)))) throw std::invalid_argument("Invalid replacement trim for PAG input");
  source.range.end = std::min(source.range.end, Add(source.range.start, Difference(range.end, range.start)), Before);
  SetCompositionMedia(next.scene, entity_key, source, asset, track);
  const auto shared = std::ranges::any_of(draft_.tracks, [&](const auto& track) {
    return std::ranges::any_of(track.clips, [&](const auto& other) {
      return other.id != id && other.placement.source.asset == previous;
    });
  });
  clip.placement.source.asset = AddComposition(std::move(next));
  if (!shared) {
    auto resources = std::make_shared<ResourceCatalog>(*draft_.resources_);
    resources->RemoveComposition(previous);
    draft_.resources_ = std::move(resources);
  }
}

detail::CaptureTemplate detail::ResolveCaptureTemplate(const ResourceInputs& resources, const SceneTemplate& source,
                                                        const TemplateInputs& inputs) {
  const ResourceCatalog empty;
  const auto resources_catalog = ResourceAccess::Catalog(resources);
  const auto& catalog = resources_catalog ? *resources_catalog : empty;
  ValidateSlots(source, inputs, catalog);
  if (source.media_slots.size() != 1 || !source.media_slots.front().live ||
      source.media_slots.front().default_resource || source.media_slots.front().kind != TrackKind::Video ||
      source.media_slots.front().entity_keys.size() != 1 || !SceneTemplateAccess::Media(inputs).empty())
    throw std::invalid_argument("Capture requires one live subject slot");
  const auto& subject = source.media_slots.front().entity_keys.front();
  const auto& scene = source.scene;
  const auto& nodes = SceneTemplateAccess::Nodes(scene);
  CaptureTemplate result;
  result.subject_name = subject;
  for (const auto& node : nodes) {
    if (node.key == subject) continue;
    if (scene.Find<TrackKind>(node.key) || scene.Find<Script>(node.key) || !node.from.empty() || IsPagComposition(scene, node.key))
      throw std::invalid_argument("This template needs timeline evaluation");
  }
  const auto& node = *std::ranges::find(nodes, subject, &Node::key);
  const auto* beauty = scene.Find<FaceBeauty>(subject);
  const auto* voice = scene.Find<VoiceEffect>(subject);
  if (node.components.size() != std::size_t(bool(beauty)) + std::size_t(bool(voice)) ||
      (beauty && !ValidFaceBeauty(*beauty)) || (voice && *voice != VoiceEffect::Robot))
    throw std::invalid_argument("Unsupported capture subject component");
  if (beauty) result.beauty = *beauty;
  if (voice) result.voice = *voice;
  VisitOverlays(source, inputs, catalog, [&](const Node& overlay_node, auto overlay) {
    if (!overlay_node.parent.empty()) throw std::invalid_argument("Capture requires a canvas overlay");
    result.overlays.Add(std::move(overlay));
  });
  return result;
}

SceneTemplate SceneTemplate::FromResource(const ResourceInputs& resources, const ResourceRef& reference) {
  const auto catalog = detail::ResourceAccess::Catalog(resources);
  if (!catalog) throw std::invalid_argument("Missing scene template resources: " + reference.key);
  return catalog->Get<SceneTemplate>(reference);
}

PreparedEdit SceneTemplate::PrepareEdit(const Project& project, const TemplateInputs& inputs) const {
  const auto base = project.Snapshot();
  if (base->canvas_size != scene.canvas_size || !base->tracks.empty() || !base->overlays.Empty() ||
      !base->scripts.empty())
    throw std::invalid_argument("Template assembly needs an empty project with the authored canvas");
  const auto& catalog = *detail::ResourceAccess::Catalog(*base);
  ValidateSlots(*this, inputs, catalog);
  auto prepared = project.PrepareEdit([&](ProjectEdit& edit) { AssembleProject(edit, *base, catalog, *this, inputs); });
  detail::SceneTemplateAccess::RequireAvailableMedia(prepared);
  return prepared;
}

Project SceneTemplate::CreateProject(const ResourceInputs& resources, const TemplateInputs& inputs) const {
  Project project(scene.canvas_size, resources);
  const auto revision = project.CommitEdit(PrepareEdit(project, inputs));
  return Project::FromSnapshot(*revision);
}

} // namespace huxerui::avkit
