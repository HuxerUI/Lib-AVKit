#pragma once

/// @file
/// @brief Resource and model inputs for AVKit projects and scenes.

#include <array>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <huxerui/avkit/component.h>
#include <huxerui/file.h>
#include <huxerui/resource.h>

namespace huxerui::avkit {

struct SceneTemplate;
namespace detail {
class ResourceCatalog;
struct ResourceAccess;
}

/// @brief Maps a logical PAG slot name to the authored editable layer index.
struct PagEditableSlot {
  std::string name;
  int editable_index;
};

/// @brief Editable slots and default settings for a registered PAG composition.
struct PagMetadata {
  /// Editable text slots addressable by name.
  std::vector<PagEditableSlot> text_slots;
  /// Editable image slots addressable by name.
  std::vector<PagEditableSlot> image_slots;
  /// Optional default font key in the same catalog.
  std::optional<ResourceRef> font;
  /// Outgoing and incoming image slots when used as a transition.
  std::optional<std::array<std::string, 2>> transition_slots;
  /// Fit the sole editable text slot to the instance bounds at the output resolution.
  bool fit_text_to_canvas{};
};

/// @brief Base of the immutable records stored in the catalog.
struct ResourceData {
  virtual ~ResourceData() = default;
};

/// @brief Immutable JavaScript module source. AVKit snapshots the UTF-8 text into project documents.
struct ScriptData final : ResourceData {
  explicit ScriptData(std::string text) : source(std::move(text)) {}

  std::string source;
};

/// @brief Ordered coverage frames sampled by a clip effect or transition.
struct MaskSequenceData final : ResourceData {
  MaskSequenceData() = default;

  /// @param images Image references and coverage channels in presentation order.
  /// @param interval Frame interval for clip playback. Use zero for a transition-only sequence.
  explicit MaskSequenceData(std::vector<MaskImage> images, media::MediaTimestamp interval = {});

  /// Image references and channels in presentation order.
  std::vector<MaskImage> frames;
  /// Positive interval for clip playback. A zero interval is valid for transition-only sequences.
  media::MediaTimestamp frame_interval{};
};

/// @brief Model role and input/output contract for a supported ncnn graph.
/// Values are stored in project documents.
enum class NcnnModelKind {
  YuNetFace = 0,
  PersonDetector = 1,
  BodyLandmarks = 2,
  PalmDetector = 3,
  HandLandmarks = 4,
  MediaPipeSelfie = 5,
  PPHumanSegV2Lite = 6,
  MediaPipeFaceMesh = 7,
};

/// @brief Adds source resources before opening a project or scene. AVKit owns all retained data.
/// Copy an input set to reuse it. Additions leave existing consumers on their original snapshot.
/// Build and modify an input set on a single sequence.
class ResourceInputs {
public:
  /// @brief Registers a local file for lookup by its stable key.
  /// @param reference Nonempty, unique resource key.
  /// @param file Local file. Keep its contents stable while a project uses it.
  void RegisterResource(ResourceRef reference, File file);

  /// @brief Registers content supplied by an application bundle or immutable buffer.
  /// @param reference Nonempty, unique resource key.
  /// @param asset Readable payload retained by AVKit.
  void RegisterResource(ResourceRef reference, RawAsset asset);

  /// @brief Registers UTF-8 source as a JavaScript module.
  /// @param reference Unique logical resource key.
  /// @param script Source retained by the resource catalog.
  void RegisterResource(ResourceRef reference, ScriptData script);

  /// @brief Reads and registers a JavaScript module from a file.
  /// @param reference Unique logical resource key.
  /// @param file Source file read once during registration.
  void RegisterScript(ResourceRef reference, File file);

  /// @brief Reads and registers a bundled JavaScript module.
  /// @param reference Unique logical resource key.
  /// @param asset Source asset read once during registration.
  void RegisterScript(ResourceRef reference, RawAsset asset);

  /// @brief Registers PAG content and its editable slots under one key.
  /// @param reference Nonempty, unique resource key.
  /// @param file Local PAG file.
  /// @param metadata Editable slots and default font key.
  void RegisterResource(ResourceRef reference, File file, PagMetadata metadata);

  /// @brief Registers bundled PAG content and its editable slots under one key.
  /// @param reference Nonempty, unique resource key.
  /// @param asset Readable PAG payload.
  /// @param metadata Editable slots and default font key.
  void RegisterResource(ResourceRef reference, RawAsset asset, PagMetadata metadata);

  /// @brief Reads the editable image indices authored in a registered PAG composition.
  /// @param reference Key of a local or bundled PAG resource in this input set.
  /// @return Slots ordered by index, with unique suggested names derived from the authored layer names.
  /// Layers sharing an index are replaced together. An empty list means there are no editable image layers.
  /// @throws std::invalid_argument If the key is not a PAG resource or the composition cannot be loaded.
  /// @note Opens and parses the PAG content synchronously.
  std::vector<PagEditableSlot> InspectPagImageSlots(const ResourceRef& reference) const;

  /// @brief Reads a registered PNG and determines its usable mask channel.
  /// @param reference Key of the readable PNG resource in this input set.
  /// @return The resource key with its alpha channel or its 8-bit grayscale channel.
  /// @throws std::invalid_argument If the PNG has neither a supported grayscale channel nor alpha.
  /// @note Decodes the PNG synchronously. Use a worker for import and authoring tools.
  MaskImage InspectMaskImage(const ResourceRef& reference) const;

  /// @brief Registers a file relative to an extracted pack directory.
  /// @param reference Nonempty, unique resource key.
  /// @param root Directory containing the pack.
  /// @param relative_path Forward-slash relative path that resolves inside the pack.
  void RegisterResource(ResourceRef reference, const File& root, std::string_view relative_path);

  /// @brief Registers a PAG file relative to an extracted pack directory.
  /// @param reference Nonempty, unique resource key.
  /// @param root Directory containing the pack.
  /// @param relative_path Forward-slash relative path that resolves inside the pack.
  /// @param metadata Editable slots and default font key.
  void RegisterResource(ResourceRef reference, const File& root, std::string_view relative_path, PagMetadata metadata);

  /// @brief Registers ordered coverage frames for a clip effect or transition.
  /// @param reference Nonempty, unique resource key.
  /// @param sequence Frame keys, coverage channels, and optional frame interval.
  void RegisterResource(ResourceRef reference, MaskSequenceData sequence);

  /// @brief Registers a shared scene template.
  /// @param reference Unique catalog key, also recorded on the stored template.
  /// @param source Complete template. Register any referenced dependencies separately or use SceneTemplate::Register.
  void RegisterResource(ResourceRef reference, SceneTemplate source);

  /// @brief Registers the analysis contract for a model whose files are in the same input set.
  /// @param reference Logical key used to select the model.
  /// @param kind Supported ncnn input and output contract.
  /// @param parameters Registered key of the model parameter file.
  /// @param weights Registered key of the model weights file.
  void ConfigureModel(ResourceRef reference, NcnnModelKind kind, ResourceRef parameters, ResourceRef weights);

private:
  friend struct detail::ResourceAccess;

  template<class Update> void Add(const Update& update);
  std::shared_ptr<detail::ResourceCatalog> resources_;
};

} // namespace huxerui::avkit
