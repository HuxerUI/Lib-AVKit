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

/// @brief Platform and graphics backend targeted by an offline-compiled shader binary.
enum class ShaderTarget { MetalMacOS, MetalIOS, GLESAndroid, WebGL, D3D11, Vulkan, OpenGL };

/// @brief Offline-compiled shader stages implementing one effect pass.
/// All profiles must expose the same ordered texture slots and scalar uniforms.
/// Built-in passes use AVKit's registered keys and can be referenced directly from an effect program.
/// See "Built-in programs and passes" in docs/architecture.md for their slots, parameters, and input formats.
struct ShaderData final : ResourceData {
  /// @brief Compiled stages for one platform and graphics backend.
  struct Binary {
    /// Target selected by the compositor when preparing the pass.
    ShaderTarget profile;
    /// Optional vertex shader. An empty payload selects the AVKit effect vertex shader.
    Bytes vertex;
    /// Required fragment shader that writes the pass output in premultiplied RGBA.
    Bytes fragment;
  };

  /// One to four unique texture slot names in sampler order, starting at slot zero.
  std::vector<std::string> inputs;
  /// Up to sixteen unique scalar uniform names in packed uniform order.
  std::vector<std::string> parameters;
  /// At least one binary, with a single entry per profile.
  std::vector<Binary> binaries;

  /// @brief Loads an ABI v1 shader asset and retains its compiled stages.
  /// @param manifest Local JSON file with embedded stages or stage paths relative to its directory.
  /// @return Shader interface and retained binaries for registration through ResourceInputs.
  /// @throws std::invalid_argument If the manifest, profile, or shader binary is invalid.
  /// @throws std::runtime_error If a required file cannot be read.
  static ShaderData Load(const File& manifest);
};

/// @brief Reusable recipe for processing one picture or compositing a transition pair.
/// A pass runs one GPU operation and writes one picture at the composition extent. Later passes
/// can read that picture by the producing pass's name. The output field selects the program's result.
/// The pass graph uses normalized UV coordinates and premultiplied RGBA picture outputs.
/// See "Built-in programs and passes" in docs/architecture.md for built-in program keys and defaults.
struct EffectProgramData final : ResourceData {
  /// @brief One named scalar control exposed to effect instances.
  struct Parameter {
    /// Unique program parameter name used by RenderEffect::parameters and pass mappings.
    std::string name;
    /// Finite default value used when the instance has no override for this parameter.
    float default_value{};
  };

  /// @brief Named mapping from a shader slot to a source in the program.
  struct SlotMapping {
    /// Texture slot in Pass::inputs or scalar uniform name in Pass::uniforms.
    std::string slot;
    /// In Pass::inputs, a program picture input, declared resource alias, or preceding pass name.
    /// In Pass::uniforms, the name of a program parameter whose sampled value supplies the uniform.
    std::string source;
  };

  /// @brief One GPU operation and the named inputs that supply it.
  struct Pass {
    /// Unique output name in this program. Referenced by later passes and serialized as id.
    std::string name;
    /// Built-in pass key such as builtin/shader/blur, or the key of registered ShaderData.
    ResourceRef shader;
    /// Texture mappings. Bind each declared shader slot exactly once, with up to four slots.
    std::vector<SlotMapping> inputs;
    /// Maps shader uniforms to program parameters. Serialized as parameters. Unmapped uniforms receive zero.
    /// For example, {"radius", "blurRadius"} reads the program control blurRadius into the shader's radius uniform.
    std::vector<SlotMapping> uniforms;
  };

  /// Scene picture inputs. Use source for a filter or from and to for a transition.
  std::vector<std::string> inputs;
  /// Up to thirty-two unique scalar controls shared by all passes in this program.
  std::vector<Parameter> parameters;
  /// Program-local aliases for registered images or mask sequences. Mask sequences follow effect progress.
  std::vector<std::pair<std::string, ResourceRef>> resources;
  /// One to eight passes in execution order. Each pass can reference only earlier pass outputs.
  std::vector<Pass> passes;
  /// Name of the pass whose picture is returned to the compositor.
  std::string output;

  /// @brief Lists the reserved keys for ready-to-use effect programs.
  /// @return Built-in keys in lexical order.
  static std::vector<ResourceRef> BuiltinKeys();

  /// @brief Looks up a built-in graph and its declared parameters.
  /// @param key Reserved program key, such as builtin/page-turn.
  /// @return Immutable graph with process lifetime, or null for an unknown key.
  static const EffectProgramData* FindBuiltin(const ResourceRef& key);

  /// @brief Loads an effect program graph from a local JSON file.
  /// @param manifest File containing the program inputs, parameters, passes, and output.
  /// @return Graph ready for registration through ResourceInputs.
  /// @throws std::invalid_argument If the graph or JSON is invalid.
  /// @throws std::runtime_error If the file cannot be read.
  static EffectProgramData Load(const File& manifest);

  /// @brief Parses and checks the graph's structure and references within the graph.
  /// The compositor resolves shader and texture resource keys and checks shader slots when preparing the frame.
  /// @param json UTF-8 program definition with named passes and an output pass.
  /// @return Validated graph ready for registration.
  /// @throws std::invalid_argument If the graph or JSON is invalid.
  static EffectProgramData FromJson(std::string_view json);

  /// @brief Validates and serializes this graph using resource keys.
  /// @return UTF-8 JSON accepted by FromJson and Load.
  /// @throws std::invalid_argument If this graph is invalid.
  std::string ToJson() const;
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

  /// @brief Registers a backend-independent shader key and its compiled targets.
  /// @param reference Unique shader key used by effect passes. AVKit reserves its built-in pass keys.
  /// @param shader Shader interface and offline-compiled payloads retained by the catalog.
  void RegisterResource(ResourceRef reference, ShaderData shader);

  /// @brief Registers an effect program that can be shared by multiple instances.
  /// @param reference Unique program key used by RenderEffect components. AVKit reserves its built-in program keys.
  /// @param program Ordered graph whose referenced resources share this catalog.
  void RegisterResource(ResourceRef reference, EffectProgramData program);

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
