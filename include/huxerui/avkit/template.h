#pragma once

/// @file
/// @brief Shared scene templates, packaged resources, and editable timeline assembly.
///
/// Link HuxerUI::AVKit. Plan against an empty timeline with imported assets and a matching canvas.
/// Applying a valid plan publishes the assembled editable tracks in a single undoable transaction.

#include <any>
#include <array>
#include <concepts>
#include <memory>
#include <span>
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

  /// @brief Checks whether the definition contains the stable key.
  bool ContainsEntity(std::string_view key) const noexcept;

  /// @brief Returns the label for authoring, or the stable key when no label was supplied.
  std::string_view EntityLabel(std::string_view key) const;

  /// @brief Changes the authoring label without changing any references.
  /// @param key Existing entity.
  /// @param label User-visible label, or an empty value to use the key.
  void SetEntityLabel(std::string_view key, std::string label);

  /// @brief Returns an existing entity's parent key. An empty key denotes the canvas.
  std::string_view ParentKey(std::string_view key) const;

  /// @brief Moves an entity and its descendants to another parent without changing their keys.
  /// @param key Existing entity.
  /// @param parent Existing parent, or empty to move the entity to the canvas.
  /// @throws std::invalid_argument If a key is unknown or the move would create a cycle.
  void ReparentEntity(std::string_view key, std::string parent);

  /// @brief Removes an entity, its descendants, and transitions that refer to them.
  /// @param key Existing entity.
  /// @return Removed keys, including the original key, in declaration order.
  std::vector<std::string> RemoveEntity(std::string_view key);

  /// @brief Connects a transition entity to two source entities in the same definition.
  /// @param key Existing entity holding the transition effect and its TimeRange.
  /// @param from Outgoing media entity.
  /// @param to Incoming media entity.
  /// @param overlap Optional positive duration for adjacent visual sources. Sequential assembly overlaps the two clips.
  /// Beat-cut assembly centers the transition on the cut's beat and may shorten the overlap to fit the media.
  /// Changing an existing automatic overlap proportionally remaps mask feather and script parameter key times.
  /// When absent, the transition entity supplies an explicit project TimeRange.
  void SetTransition(std::string_view key, std::string from, std::string to,
                     std::optional<media::MediaTimestamp> overlap = {});

  /// @brief Returns the outgoing and incoming keys of an authored transition, when linked.
  /// @param key Existing entity. Keys are borrowed until the scene is edited.
  std::optional<std::array<std::string_view, 2>> TransitionSources(std::string_view key) const;

  /// @brief Returns the requested duration for a transition placed automatically during template assembly.
  /// @param key Authored transition entity key. An absent value indicates explicit timing or no transition.
  std::optional<media::MediaTimestamp> TransitionOverlap(std::string_view key) const;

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

  /// @brief Erases the authored component if present.
  /// @param key Key of an existing entity.
  /// @return True when a component was removed.
  template<class T>
  bool Remove(std::string_view key) {
    return std::erase_if(RequireNode(key).components, [](const std::any& value) {
      return std::any_cast<T>(&value) != nullptr;
    }) != 0;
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

  /// @brief Lists the component type names supported by the v1 template format.
  static std::span<const std::string_view> ComponentTypes();

  /// @brief Lists the serializable component types currently assigned to an entity.
  /// @param entity Stable key of the authored entity.
  std::vector<std::string_view> ComponentTypes(std::string_view entity) const;

  /// @brief Reads the component value as JSON. If absent, returns the initial value for its type.
  /// @param entity Existing authored entity key.
  /// @param type Component name from ComponentTypes.
  std::string ComponentJson(std::string_view entity, std::string_view type) const;

  /// @brief Parses and assigns a component value. Parse failure preserves the previous value.
  /// @param entity Existing authored entity key.
  /// @param type Component name from ComponentTypes.
  /// @param json Serialized value for the named type.
  void AssignComponentJson(std::string_view entity, std::string_view type, std::string_view json);

  /// @brief Removes a component by its v1 type name.
  /// @param entity Existing authored entity key.
  /// @param type Component name from ComponentTypes.
  /// @return True when the entity had the component.
  bool RemoveComponent(std::string_view entity, std::string_view type);

  /// Canvas used to create an editable project. Capture uses its configured output extent.
  PixelSize canvas_size{};

private:
  friend struct detail::SceneTemplateAccess;
  friend struct SceneTemplate;

  struct Node {
    std::string key, parent;
    std::vector<std::any> components;
    std::string from, to;
    std::string label;
    std::optional<media::MediaTimestamp> overlap;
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

/// @brief Beat markers bound to one audio track on its source presentation clock.
struct MusicBeats {
  /// Registered media key for this recording.
  ResourceRef source;
  /// Audio track identifier in that media.
  std::uint32_t track{};
  /// Strictly increasing source PTS. The final marker may be the track end.
  std::vector<media::MediaTimestamp> times;
};

/// @brief Authored length of a visual slot in a beat-cut template.
struct BeatLength {
  /// Preferred number of intervals between successive markers.
  std::uint32_t beats{4};
  /// Try shorter beat intervals when the preferred placement cannot fit all shots.
  bool allow_shorten{true};
};

/// @brief Generates editable push and rebound keys from the selected soundtrack's beat markers.
struct BeatMotion {
  /// Magnification reached exactly on each beat.
  float zoom{1.25F};
  /// Magnification after the beat during the return to the base framing.
  float rebound{1.08F};
  /// Scaling center in normalized project canvas coordinates.
  Point anchor{0.5F, 0.5F};
};

/// @brief Assembles one track of BeatLength media entities against a named audio slot.
struct BeatCut {
  /// Name of the media slot bound to the soundtrack.
  std::string music_slot;
  /// Optional authored markers for the slot's packaged default audio track.
  std::optional<MusicBeats> preset;
};

class TemplateInputs;

/// @brief A scene definition, exposed input slots, and declarations for packaged dependencies.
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

  /// @brief One packaged resource. File paths are relative to the template directory.
  struct Resource {
    enum class Kind { File, Pag, Script, MaskSequence, Shader, EffectProgram };

    ResourceRef reference;
    Kind kind{Kind::File};
    /// Relative file path. Mask sequences reference frame resources by key.
    std::string path;
    PagMetadata pag;
    MaskSequenceData sequence;
  };

  /// @brief One analysis model using packaged parameter and weight resources.
  struct Model {
    ResourceRef reference;
    NcnnModelKind kind{NcnnModelKind::YuNetFace};
    ResourceRef parameters, weights;
  };

  /// @brief Parses a UTF-8 v1 template manifest.
  /// @param text Contents of template.json.
  /// @throws std::invalid_argument If the format, paths, or entity references are invalid.
  static SceneTemplate FromJson(std::string_view text);

  /// @brief Serializes the authored scene, slots, and packaged dependencies as UTF-8 v1 JSON.
  /// @throws std::invalid_argument If a value cannot be represented in the manifest.
  std::string ToJson() const;

  /// @brief Resolves packaged dependencies and registers them and this template in the returned inputs.
  /// @param root Directory containing template.json and the declared files.
  /// @param inputs Existing resources to retain in the returned input set.
  /// @return Inputs containing the registered dependencies and this template under reference.
  ResourceInputs Register(const File& root, ResourceInputs inputs = {}) const;

  /// @brief Removes an authored entity and cleans up the slots and transitions that referenced it.
  /// @param key Stable key of the entity to remove, including its descendants.
  bool RemoveEntity(std::string_view key);

  /// @brief Returns the template registered for the given key.
  /// @param resources Input catalog containing the template and its assets.
  /// @param reference Template resource key.
  static SceneTemplate FromResource(const ResourceInputs& resources, const ResourceRef& reference);

  /// @brief Builds an independently editable project from this scene.
  /// @param resources Input catalog containing its referenced assets.
  /// @param inputs Media selections and optional text replacements.
  /// @return A project with the assembled scene in its initial revision.
  Project CreateProject(const ResourceInputs& resources, const TemplateInputs& inputs) const;

  /// @brief Prepares this scene against an empty project with the authored canvas.
  /// @param project Destination project containing any already imported media referenced by inputs.
  /// @param inputs Named replacements and unnamed media in selection order.
  /// @return A candidate usable for preview or Project::CommitEdit. Commit rechecks source availability.
  PreparedEdit PrepareEdit(const Project& project, const TemplateInputs& inputs) const;

  /// Stable resource key of a serialized or registered template.
  ResourceRef reference;
  /// Display name recorded in the template manifest.
  std::string name;
  /// Optional cover image key in the packaged resource declarations.
  std::optional<ResourceRef> cover;
  SceneDefinition scene;
  std::vector<MediaSlot> media_slots;
  std::vector<TextSlot> text_slots;
  TemplatePlacement placement{TemplatePlacement::Explicit};
  /// Optional beat-based placement for one visual track and its soundtrack in an explicit template.
  std::optional<BeatCut> beat_cut;
  /// Resources `Register` resolves relative to the template directory.
  std::vector<Resource> resources;
  /// Model contracts that refer to parameter and weight keys in resources.
  std::vector<Model> models;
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

  /// @brief Supplies analyzed or manually edited beat markers for the bound soundtrack.
  /// @param beats Markers for the selected audio source and track in the project being prepared.
  /// The caller must refresh these markers when replacing or relinking the analyzed source.
  void SetMusicBeats(MusicBeats beats);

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
  std::optional<MusicBeats> music_beats_;
};

} // namespace huxerui::avkit
