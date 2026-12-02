#pragma once

/// @file
/// @brief Shared scene templates and editable timeline assembly.
///
/// Link HuxerUI::AVKit. Plan against an empty timeline with imported assets and a matching canvas.
/// Applying a valid plan publishes the assembled editable tracks in a single undoable transaction.

#include <any>
#include <concepts>
#include <memory>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

#include <huxerui/avkit/project.h>

namespace huxerui::avkit {

namespace detail { struct SceneTemplateAccess; }

/// @brief Authored entities and components retained independently of any running ECS world.
class SceneDefinition {
public:
  /// @brief Adds an entity with a stable key. Add its parent before adding the child.
  /// @param key Unique nonempty key in this definition.
  /// @param parent Key of an existing entity. Empty places the entity on the canvas.
  void AddEntity(std::string key, std::string parent = {});

  /// @brief Connects a transition entity to two source entities in the same definition.
  /// @param key Existing entity holding the transition effect and its TimeRange.
  /// @param from Outgoing media entity.
  /// @param to Incoming media entity.
  void SetTransition(std::string_view key, std::string from, std::string to);

  /// @brief Stores an authored component, replacing an existing value of the same type.
  /// @param key Key of the entity receiving the component.
  /// @param value Component value retained by the definition.
  /// @throws std::invalid_argument If the key does not identify an entity.
  template<std::copy_constructible T>
  void Assign(std::string_view key, T value) {
    auto& components = RequireNode(key).components;
    std::any next(std::in_place_type<T>, std::move(value));
    for (auto& component : components) {
      if (std::any_cast<T>(&component)) {
        component = std::move(next);
        return;
      }
    }
    components.push_back(std::move(next));
  }

  /// @brief Reads a component from the definition.
  /// @param key Key of the entity holding the component.
  /// @return A borrowed value, or null if the entity or component is absent.
  template<class T>
  const T* Find(std::string_view key) const noexcept {
    const auto* node = FindNode(key);
    if (!node) return nullptr;
    for (const auto& component : node->components) {
      if (const auto* match = std::any_cast<T>(&component)) return match;
    }
    return nullptr;
  }

  /// @brief Lists the immediate children of a scene entity in declaration order.
  /// @param parent Existing entity key. Empty selects the top-level entities.
  /// @return Borrowed entity keys, valid until the definition changes.
  std::vector<std::string_view> EntityKeys(std::string_view parent = {}) const;

  /// Canvas used to create an editable project. Capture uses its configured output extent.
  PixelSize canvas_size{};

private:
  friend struct detail::SceneTemplateAccess;

  struct Node {
    std::string key, parent;
    std::vector<std::any> components;
    std::string from, to;
  };

  const Node* FindNode(std::string_view key) const noexcept;
  Node& RequireNode(std::string_view key);
  std::vector<Node> nodes_;
};

/// @brief Bound child scene referenced by an ordinary visual clip.
/// The PAG entity owns the image slots and optional audio children. Media references resolve in the project catalog.
struct CompositionData final : ResourceData {
  SceneDefinition scene;
  /// Natural duration inspected from the original PAG file when assembling the template.
  media::MediaTimestamp duration;
};

/// @brief How media entities without fixed placement are arranged on their tracks.
enum class TemplatePlacement { Explicit, Sequence, Parallel };

/// @brief A scene definition and the inputs its author exposes.
/// Mark a track entity with media::TrackKind and parent its media entities to it. A media entity can
/// supply SourceTiming as a trim relative to the input track's presentation start. Visual entities with
/// AudioMix or VoiceEffect request the available original audio. Parent PagInputSlot children to a
/// PagOverlay to assemble one editable composition. A child TimeRange then uses the original PAG clock.
struct SceneTemplate {
  struct MediaSlot {
    /// Public input name. Unnamed selections fill unresolved slots in declaration order.
    std::string name;
    /// Stable keys of the authored media entities that use this source.
    std::vector<std::string> entity_keys;
    /// Track kind required from the supplied file or default resource.
    media::TrackKind kind{media::TrackKind::Video};
    /// When present, supply this registered media if no explicit replacement was provided.
    std::optional<ResourceRef> default_resource;
    /// Allows capture to supply the subject from the session's camera and microphone.
    bool live{};
  };

  struct TextSlot {
    /// Public input name, unique across the text slots.
    std::string name;
    /// Stable key of the authored PAG entity.
    std::string entity_key;
    /// Named text replacement in the PAG asset's metadata.
    std::string replacement;
  };

  SceneDefinition scene;
  std::vector<MediaSlot> media_slots;
  std::vector<TextSlot> text_slots;
  TemplatePlacement placement{TemplatePlacement::Explicit};
};

/// @brief Values supplied to a template at instantiation.
class TemplateInputs {
public:
  /// @brief Binds inspected media to a named visual or audio slot.
  /// @param slot Name declared by the template.
  /// @param media Local source file with inspected tracks.
  void SetMedia(std::string slot, AssetSource media);

  /// @brief Binds already imported media to a named slot.
  /// @param slot Name declared by the template.
  /// @param media Resource key in the destination project.
  void SetMedia(std::string slot, ResourceRef media);

  /// @brief Adds inspected media for the next unfilled slot without a default.
  /// @param media Local source file and its inspected tracks.
  void AddMedia(AssetSource media);

  /// @brief Adds imported media for the next unfilled slot without a default.
  /// @param media Resource key in the destination project.
  void AddMedia(ResourceRef media);

  /// @brief Sets a text replacement. An empty value clears the selected text.
  /// @param slot Name declared by the template.
  /// @param text Replacement as UTF-8 text.
  void SetText(std::string slot, std::string text);

private:
  friend struct detail::SceneTemplateAccess;

  struct Media {
    std::string slot;
    std::optional<AssetSource> source;
    ResourceRef resource;
  };

  void AddOrReplace(Media input);

  std::vector<Media> media_;
  std::vector<std::pair<std::string, std::string>> text_;
};

/// @brief Returns the registered definition for the requested template.
/// @param resources Catalog containing the template and its assets.
/// @param reference Template resource key.
SceneTemplate OpenSceneTemplate(const ResourceInputs& resources, const ResourceRef& reference);

/// @brief Instantiates an independently editable project from a shared scene template.
/// @param resources Catalog containing the packaged asset references used by the template.
/// @param source Template defining the canvas, tracks, effects, and input slots.
/// @param inputs Media selections and optional text replacements.
/// @return A project whose first revision contains the assembled entities and resources.
Project CreateTemplateProject(const ResourceInputs& resources, const SceneTemplate& source, const TemplateInputs& inputs);

/// @brief Prepares an editable template assembly against an empty project with the same canvas.
/// @param project Project containing any imported media referenced by the inputs.
/// @param source Authored scene and exposed slots.
/// @param inputs Named replacements and remaining media in selection order.
/// @return Candidate usable for preview or Project::CommitEdit. Commit rechecks referenced source files.
PreparedEdit PrepareTemplateEdit(const Project& project, const SceneTemplate& source, const TemplateInputs& inputs);

} // namespace huxerui::avkit
