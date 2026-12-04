#include <huxerui/avkit/template.h>

#include "project/resource_internal.h"

#include <algorithm>
#include <set>
#include <tuple>
#include <utility>

#include <nlohmann/json.hpp>

namespace nlohmann {

template<class T>
struct adl_serializer<std::optional<T>> {
  static void to_json(json& out, const std::optional<T>& value) {
    out = value ? json(*value) : json(nullptr);
  }

  static void from_json(const json& input, std::optional<T>& value) {
    if (input.is_null()) value.reset();
    else value = input.get<T>();
  }
};

} // namespace nlohmann

namespace huxerui {

NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT(Color, red, green, blue, alpha)
NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT(Point, x, y)
NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT(Size, width, height)
NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT(Rect, x, y, width, height)

namespace media {

NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE(MediaTimestamp, ticks, timescale)

void to_json(nlohmann::json& out, TrackKind kind) {
  if (kind == TrackKind::Video) out = "video";
  else if (kind == TrackKind::Audio) out = "audio";
  else throw std::invalid_argument("Template tracks must be video or audio");
}

void from_json(const nlohmann::json& input, TrackKind& kind) {
  if (input == "video") kind = TrackKind::Video;
  else if (input == "audio") kind = TrackKind::Audio;
  else throw std::invalid_argument("Unknown template track kind");
}

} // namespace media

namespace avkit {

using nlohmann::json;

void to_json(json& out, const ResourceRef& reference) { out = reference.key; }
void from_json(const json& input, ResourceRef& reference) { reference.key = input.get<std::string>(); }

NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE(PixelSize, width, height)
NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE(TimeRange, start, end)
NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT(Transform2D, translation, scale, rotation_degrees, pivot)
NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT(LayerCompositing, order, blend, opacity)
NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT(SourceTiming, trim, reverse, sampling_range)
NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT(SourceCrop, area, mirrored, rotation_degrees)
NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT(Lipstick, color, strength)
NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT(FaceBeauty, smoothing, v_face, lipstick, brightening, eye_enlargement)
NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE(BackgroundReplacement, color)
NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT(PortraitSegmentation, model_id)
NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT(MaskImage, resource, channel)
NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT(StaticMask, image, inverted)
NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT(AnimatedMask, resource, playback, inverted, animation_offset)
NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT(PagTextReplacement, slot, text, font, size_scale, foreground, background)
NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE(PagImageReplacement, slot, image)
NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT(PagReplacements, texts, images)
NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT(PagOverlay, resource, replacements, playback, animation_offset)
NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE(PagInputSlot, name)
NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE(StillImageSource, resource)
NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT(AudioMix, gain, muted, fade_in, fade_out, fade_in_elapsed, fade_out_remaining)
NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT(Keyframe<float>, time, value, interpolation)
NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT(MaskTransition, resource, feather, inverted, feather_keys)
NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE(PagTransition, resource)
NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT(ScalarParameter, name, value, keys)
NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT(Script, resource, kind, parameters)
NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT(RenderEffect, program, parameters)
NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT(EffectInstance, range, effect, offset)
NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT(EffectStack, entries)
NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT(Keyframe<Transform2D>, time, value, interpolation)
NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT(TransformAnimation2D, keys, offset, scale_anchor, cover_canvas)
NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT(BeatLength, beats, allow_shorten)
NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT(BeatMotion, zoom, rebound, anchor)
NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE(MusicBeats, source, track, times)
NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT(BeatCut, music_slot, preset)
NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT(SceneTemplate::MediaSlot, name, entity_keys, kind, default_resource, live)
NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE(SceneTemplate::TextSlot, name, entity_key, replacement)
NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE(PagEditableSlot, name, editable_index)
NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT(PagMetadata, text_slots, image_slots, font, transition_slots, fit_text_to_canvas)
NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT(MaskSequenceData, frames, frame_interval)
NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE(SceneTemplate::Model, reference, kind, parameters, weights)

namespace {

template<class T> struct AuthoredComponent { const char* label; };

constexpr auto kComponents = std::tuple{
    AuthoredComponent<media::TrackKind>{"TrackKind"}, AuthoredComponent<TimeRange>{"TimeRange"},
    AuthoredComponent<SourceTiming>{"SourceTiming"}, AuthoredComponent<Transform2D>{"Transform2D"},
    AuthoredComponent<LayerCompositing>{"LayerCompositing"}, AuthoredComponent<SourceCrop>{"SourceCrop"},
    AuthoredComponent<FaceBeauty>{"FaceBeauty"}, AuthoredComponent<BackgroundReplacement>{"BackgroundReplacement"},
    AuthoredComponent<PortraitSegmentation>{"PortraitSegmentation"}, AuthoredComponent<StaticMask>{"StaticMask"},
    AuthoredComponent<AnimatedMask>{"AnimatedMask"}, AuthoredComponent<PagOverlay>{"PagOverlay"},
    AuthoredComponent<PagInputSlot>{"PagInputSlot"}, AuthoredComponent<StillImageSource>{"StillImageSource"},
    AuthoredComponent<AudioMix>{"AudioMix"}, AuthoredComponent<VoiceEffect>{"VoiceEffect"},
    AuthoredComponent<OverlayRole>{"OverlayRole"}, AuthoredComponent<MaskTransition>{"MaskTransition"},
    AuthoredComponent<PagTransition>{"PagTransition"}, AuthoredComponent<Script>{"Script"},
    AuthoredComponent<RenderEffect>{"RenderEffect"}, AuthoredComponent<EffectStack>{"EffectStack"},
    AuthoredComponent<TransformAnimation2D>{"TransformAnimation2D"},
    AuthoredComponent<BeatLength>{"BeatLength"}, AuthoredComponent<BeatMotion>{"BeatMotion"},
};

template<class Visitor>
void VisitComponentType(std::string_view name, Visitor&& visit) {
  const bool matched = std::apply([&](auto... type) {
    return ((name == type.label ? (visit(type), true) : false) || ...);
  }, kComponents);
  if (!matched) throw std::invalid_argument("Unknown authored component: " + std::string(name));
}

template<class T>
T DefaultComponent() { return T{}; }

template<>
media::TrackKind DefaultComponent() { return media::TrackKind::Video; }

template<>
VoiceEffect DefaultComponent() { return VoiceEffect::Robot; }

template<>
OverlayRole DefaultComponent() { return OverlayRole::Sticker; }

json PutComponents(const SceneDefinition& scene, std::string_view key, std::size_t count) {
  auto result = json::object();
  const auto add = [&]<class T>(AuthoredComponent<T> type) {
    if (const auto* component = scene.Find<T>(key)) result[type.label] = *component;
  };
  std::apply([&](auto... types) { (add(types), ...); }, kComponents);
  if (result.size() != count) throw std::invalid_argument("Unsupported authored component on " + std::string(key));
  return result;
}

void ReadComponents(SceneDefinition& scene, std::string_view key, const json& components) {
  if (!components.is_object()) throw std::invalid_argument("Template components must be an object");
  std::size_t count{};
  const auto add = [&]<class T>(AuthoredComponent<T> type) {
    const auto found = components.find(type.label);
    if (found == components.end()) return;
    scene.Assign(key, found->template get<T>());
    ++count;
  };
  std::apply([&](auto... types) { (add(types), ...); }, kComponents);
  if (count != components.size()) throw std::invalid_argument("Unknown authored component on " + std::string(key));
}

using Kind = SceneTemplate::Resource::Kind;

const char* KindName(Kind kind) {
  switch (kind) {
    case Kind::File: return "file";
    case Kind::Pag: return "pag";
    case Kind::Script: return "script";
    case Kind::MaskSequence: return "mask-sequence";
    case Kind::Shader: return "shader";
    case Kind::EffectProgram: return "effect-program";
  }
  throw std::invalid_argument("Unknown template resource kind");
}

Kind ReadKind(const json& kind) {
  for (auto value : {Kind::File, Kind::Pag, Kind::Script,
                     Kind::MaskSequence, Kind::Shader, Kind::EffectProgram})
    if (kind == KindName(value)) return value;
  throw std::invalid_argument("Unknown template resource kind");
}

void CheckKey(std::string_view key) {
  if (key.empty() || key.size() > 160 || key.find('\0') != key.npos)
    throw std::invalid_argument("Invalid template or resource key");
}

void CheckTemplate(const SceneTemplate& scene_template) {
  CheckKey(scene_template.reference.key);
  if (scene_template.name.empty() || scene_template.name.size() > 256 ||
      scene_template.scene.canvas_size.width == 0 || scene_template.scene.canvas_size.height == 0)
    throw std::invalid_argument("A template needs a name and canvas");
  std::set<std::string_view> resources{scene_template.reference.key};
  std::set<std::string_view> paths;
  for (const auto& resource : scene_template.resources) {
    CheckKey(resource.reference.key);
    if (!resources.insert(resource.reference.key).second) throw std::invalid_argument("Duplicate package resource");
    if (resource.kind == Kind::MaskSequence) continue;
    detail::ValidatePackPath(resource.path);
    if (resource.path == "template.json" || !paths.insert(resource.path).second)
      throw std::invalid_argument("Duplicate or reserved package path");
  }
  if (scene_template.cover && !resources.contains(scene_template.cover->key))
    throw std::invalid_argument("The template cover must point to a package resource");
  for (const auto& model : scene_template.models) {
    CheckKey(model.reference.key);
    if (!resources.contains(model.parameters.key) || !resources.contains(model.weights.key) ||
        !resources.insert(model.reference.key).second)
      throw std::invalid_argument("Invalid package model resources");
  }
}

} // namespace

std::span<const std::string_view> SceneDefinition::ComponentTypes() {
  static constexpr auto names = std::apply([](auto... type) {
    return std::array{std::string_view(type.label)...};
  }, kComponents);
  return names;
}

std::string SceneDefinition::ComponentJson(std::string_view entity, std::string_view type) const {
  if (!ContainsEntity(entity)) throw std::invalid_argument("Unknown scene entity: " + std::string(entity));
  json result;
  VisitComponentType(type, [&]<class T>(AuthoredComponent<T>) {
    const auto* existing = Find<T>(entity);
    result = existing ? *existing : DefaultComponent<T>();
  });
  return result.dump(2);
}

std::vector<std::string_view> SceneDefinition::ComponentTypes(std::string_view entity) const {
  std::vector<std::string_view> result;
  const auto add = [&]<class T>(AuthoredComponent<T> type) {
    if (Find<T>(entity)) result.emplace_back(type.label);
  };
  std::apply([&](auto... type) { (add(type), ...); }, kComponents);
  return result;
}

void SceneDefinition::AssignComponentJson(std::string_view entity, std::string_view type, std::string_view value) {
  if (value.size() > 4 * 1024 * 1024) throw std::invalid_argument("Component value is too large");
  try {
    auto data = json::parse(value, [](int depth, json::parse_event_t, json&) {
      if (depth > 40) throw std::invalid_argument("Component value nested too deeply");
      return true;
    });
    VisitComponentType(type, [&]<class T>(AuthoredComponent<T>) { Assign(entity, data.get<T>()); });
  } catch (const json::exception& error) {
    throw std::invalid_argument(error.what());
  }
}

bool SceneDefinition::RemoveComponent(std::string_view entity, std::string_view type) {
  bool removed{};
  VisitComponentType(type, [&]<class T>(AuthoredComponent<T>) { removed = Remove<T>(entity); });
  return removed;
}

std::string SceneTemplate::ToJson() const {
  CheckTemplate(*this);
  auto entities = json::array();
  for (const auto& node : scene.nodes_) {
    json entity{{"key", node.key}, {"components", PutComponents(scene, node.key, node.components.size())}};
    if (!node.parent.empty()) entity["parent"] = node.parent;
    if (!node.label.empty()) entity["label"] = node.label;
    if (!node.from.empty()) {
      auto& edge = entity["transition"] = {{"from", node.from}, {"to", node.to}};
      if (node.overlap) edge["overlap"] = *node.overlap;
    }
    entities.push_back(std::move(entity));
  }
  auto entries = json::array();
  for (const auto& resource : resources) {
    json entry{{"key", resource.reference}, {"kind", KindName(resource.kind)}};
    if (resource.kind == Kind::MaskSequence) entry["sequence"] = resource.sequence;
    else entry["path"] = resource.path;
    if (resource.kind == Kind::Pag) entry["pag"] = resource.pag;
    entries.push_back(std::move(entry));
  }
  json manifest{{"version", 1}, {"key", reference}, {"name", name},
      {"scene", {{"canvas_size", scene.canvas_size}, {"entities", std::move(entities)}}},
      {"placement", placement}, {"media_slots", media_slots}, {"text_slots", text_slots},
      {"resources", std::move(entries)}};
  if (cover) manifest["cover"] = *cover;
  if (beat_cut) manifest["beat_cut"] = *beat_cut;
  if (!models.empty()) manifest["models"] = models;
  return manifest.dump(2) + '\n';
}

SceneTemplate SceneTemplate::FromJson(std::string_view text) {
  if (text.empty() || text.size() > 4 * 1024 * 1024) throw std::invalid_argument("Invalid template manifest size");
  try {
    const auto document = json::parse(text, [](int depth, json::parse_event_t, json&) {
      if (depth > 40) throw std::invalid_argument("Template manifest nested too deeply");
      return true;
    });
    if (document.at("version") != 1) throw std::invalid_argument("Unsupported template format version");
    SceneTemplate scene_template;
    document.at("key").get_to(scene_template.reference);
    document.at("name").get_to(scene_template.name);
    scene_template.cover = document.value("cover", std::optional<ResourceRef>{});
    const auto& scene = document.at("scene");
    const auto& entities = scene.at("entities");
    if (!entities.is_array() || entities.size() > 4096) throw std::invalid_argument("Invalid entity list");
    scene.at("canvas_size").get_to(scene_template.scene.canvas_size);
    for (const auto& entity : entities) {
      const auto key = entity.at("key").get<std::string>();
      scene_template.scene.AddEntity(key, entity.value("parent", std::string{}));
      if (entity.contains("label")) scene_template.scene.SetEntityLabel(key, entity.at("label").get<std::string>());
      ReadComponents(scene_template.scene, key, entity.at("components"));
    }
    for (const auto& entity : entities) {
      if (!entity.contains("transition")) continue;
      const auto& edge = entity.at("transition");
      scene_template.scene.SetTransition(entity.at("key").get<std::string>(),
          edge.at("from").get<std::string>(), edge.at("to").get<std::string>(),
          edge.value("overlap", std::optional<media::MediaTimestamp>{}));
    }
    scene_template.placement = document.value("placement", TemplatePlacement::Explicit);
    scene_template.media_slots = document.value("media_slots", std::vector<SceneTemplate::MediaSlot>{});
    scene_template.text_slots = document.value("text_slots", std::vector<SceneTemplate::TextSlot>{});
    scene_template.beat_cut = document.value("beat_cut", std::optional<BeatCut>{});
    scene_template.models = document.value("models", std::vector<Model>{});
    const auto& resources = document.at("resources");
    if (!resources.is_array() || resources.size() > 4096) throw std::invalid_argument("Invalid resource list");
    for (const auto& entry : resources) {
      auto& resource = scene_template.resources.emplace_back();
      entry.at("key").get_to(resource.reference);
      resource.kind = ReadKind(entry.at("kind"));
      if (resource.kind == Kind::MaskSequence) entry.at("sequence").get_to(resource.sequence);
      else entry.at("path").get_to(resource.path);
      if (resource.kind == Kind::Pag) entry.at("pag").get_to(resource.pag);
    }
    CheckTemplate(scene_template);
    return scene_template;
  } catch (const json::exception& failure) {
    throw std::invalid_argument(std::string("Invalid template manifest: ") + failure.what());
  }
}

ResourceInputs SceneTemplate::Register(const File& root, ResourceInputs inputs) const {
  CheckTemplate(*this);
  for (const auto& entry : resources) {
    switch (entry.kind) {
      case Kind::File:
        inputs.RegisterResource(entry.reference, root, entry.path);
        break;
      case Kind::Pag:
        inputs.RegisterResource(entry.reference, root, entry.path, entry.pag);
        break;
      case Kind::Script:
        inputs.RegisterScript(entry.reference, detail::ResolvePackFile(root, entry.path));
        break;
      case Kind::MaskSequence:
        inputs.RegisterResource(entry.reference, entry.sequence);
        break;
      case Kind::Shader:
        inputs.RegisterResource(entry.reference, ShaderData::Load(detail::ResolvePackFile(root, entry.path)));
        break;
      case Kind::EffectProgram:
        inputs.RegisterResource(entry.reference, EffectProgramData::Load(detail::ResolvePackFile(root, entry.path)));
        break;
    }
  }
  for (const auto& model : models) inputs.ConfigureModel(model.reference, model.kind, model.parameters, model.weights);
  inputs.RegisterResource(reference, *this);
  return inputs;
}

} // namespace avkit
} // namespace huxerui
