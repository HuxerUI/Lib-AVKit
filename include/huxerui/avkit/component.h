#pragma once

/// @file
/// @brief Built-in components for AVKit scene and timeline systems.
/// Public groups distinguish caller-supplied inputs from scene state that extensions can read.
/// AVKit's internal components are declared under huxerui::avkit::detail.

#include <array>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <stop_token>
#include <string>
#include <variant>
#include <vector>

#include <entityx/Entity.h>

#include <huxerui/avkit/render.h>
#include <huxerui/avkit/tracking_anchor.h>
#include <huxerui/avkit/types.h>
#include <huxerui/color.h>
#include <huxerui/file.h>
#include <huxerui/geometry.h>

namespace huxerui::avkit {

namespace analysis {
struct TrackedPersonSample;
}

struct MovieAsset;

/// @name Shared effect values
/// Used by project and render APIs and by component fields.
/// @{

/// @brief Action at the end of an animation or mask sequence.
enum class AnimationPlayback {
  HoldLast, ///< Keeps the final frame for the remaining clip duration.
  Loop,     ///< Restarts on the next animation frame boundary.
};

/// @brief Overrides for a named PAG text slot. Omitted fields keep the asset defaults.
struct PagTextReplacement {
  /// Name declared by the PAG asset.
  std::string slot;
  std::optional<std::string> text; ///< An empty string clears the slot.
  /// Packaged font face. An empty value keeps the asset's font.
  std::optional<ResourceRef> font;
  std::optional<float> size_scale; ///< Multiplier applied to the slot's default font size.
  /// Text fill color and opacity in RGBA.
  std::optional<Color> foreground;
  /// Text background color and opacity in RGBA.
  std::optional<Color> background;

  bool operator==(const PagTextReplacement&) const = default;
};

/// @brief Versioned image resource for a named slot in an animation resource.
struct PagImageReplacement {
  /// Name of the editable image slot.
  std::string slot;
  /// Versioned replacement image resolved when the composition is opened.
  ResourceRef image;

  bool operator==(const PagImageReplacement&) const = default;
};

/// @brief Per-instance values for named animation slots. Omitted slots use their authored content.
struct PagReplacements {
  /// Text overrides keyed by editable slot name.
  std::vector<PagTextReplacement> texts;
  /// Image overrides keyed by editable slot name.
  std::vector<PagImageReplacement> images;

  /// @brief Reports whether the instance uses only authored slot values.
  bool Empty() const { return texts.empty() && images.empty(); }

  bool operator==(const PagReplacements&) const = default;
};

/// @brief Channel decoded as R8Unorm coverage from a packaged image.
enum class MaskChannel { Grayscale, Alpha };

/// @brief A packaged image and the channel supplying its coverage.
struct MaskImage {
  /// Key of the image in the active catalog.
  ResourceRef resource;
  MaskChannel channel{MaskChannel::Grayscale};

  bool operator==(const MaskImage&) const = default;
};

/// @brief Selects the portrait model that supplies foreground coverage.
struct PortraitSegmentation {
  /// Empty selects the analysis provider's default portrait model.
  std::string model_id;

  bool operator==(const PortraitSegmentation&) const = default;
};

/// @brief A static coverage mask in oriented, pre-mirror source space.
struct StaticMask {
  MaskImage image;
  /// Inverts coverage inside the valid mask region.
  bool inverted{};

  bool operator==(const StaticMask&) const = default;
};

/// @brief A coverage sequence sampled from the clip's project-time start.
struct AnimatedMask {
  /// Versioned sequence descriptor and its R8Unorm frames.
  ResourceRef resource;
  /// Hold the final frame or wrap at the sequence boundary.
  AnimationPlayback playback{AnimationPlayback::HoldLast};
  /// Inverts coverage inside the valid mask region.
  bool inverted{};
  /// Elapsed animation time at the start of the clip.
  media::MediaTimestamp animation_offset{};

  bool operator==(const AnimatedMask&) const = default;
};

/// @brief How a key approaches the next value.
enum class Interpolation {
  Hold,      ///< Keeps the current key value until the next key.
  Linear,    ///< Changes at a constant rate between keys.
  EaseIn,    ///< Starts slowly and accelerates.
  EaseOut,   ///< Starts quickly and decelerates.
  EaseInOut, ///< Starts and ends slowly.
};

/// @brief Parameter value and interpolation at a local media time.
template<class T> struct Keyframe {
  /// Exact time relative to the start of the effect.
  media::MediaTimestamp time;
  /// Parameter value at this exact time.
  T value;
  /// Interpolation from this key to the next key.
  Interpolation interpolation{Interpolation::Linear};

  bool operator==(const Keyframe&) const = default;
};

/// @brief A mask wipe and its optional transition-local feather curve.
struct MaskTransition {
  /// Mask sequence sampled by transition progress.
  ResourceRef resource;
  float feather{0.5F}; ///< Base feather in [0, 1], used when the curve is empty.
  /// Inverts the sampled coverage before crossfading.
  bool inverted{};
  /// Feather curve in strictly increasing local time. A final key can sit at the exclusive end.
  std::vector<Keyframe<float>> feather_keys;

  bool operator==(const MaskTransition&) const = default;
};

/// @brief A PAG asset with outgoing and incoming image slots.
struct PagTransition {
  /// PAG asset with two distinct named image slots.
  ResourceRef resource;

  bool operator==(const PagTransition&) const = default;
};

/// @brief Selects the JavaScript entry point and its output contract.
enum class ScriptKind { Frame, Transition };

/// @brief One scalar parameter for a script or GPU effect.
struct ScalarParameter {
  /// Script input name or scalar control declared by the effect program.
  std::string name;
  /// Finite constant value used when keys is empty.
  float value{};
  /// Optional curve in strictly increasing local time. The first and last values hold outside the curve.
  std::vector<Keyframe<float>> keys;

  bool operator==(const ScalarParameter&) const = default;
};

/// @brief Caller-authored component referencing a registered JavaScript module.
struct Script {
  /// Immutable source registered through ResourceInputs.
  ResourceRef resource;
  /// Frame calls onInit before delivering events and then calls onUpdate. Both exports are optional.
  /// Transition calls onTransition on an active TransitionLink.
  ScriptKind kind{ScriptKind::Frame};
  /// Values exposed under ctx.params after sampling their local curves.
  std::vector<ScalarParameter> parameters;

  bool operator==(const Script&) const = default;
};

/// @brief Caller-authored reference to a GPU effect program with per-instance scalar overrides.
/// Use it in an EffectStack for a drawable or with TransitionLink for a two-picture transition.
struct RenderEffect {
  /// Built-in program key such as builtin/color, or a key registered with EffectProgramData.
  /// See "Built-in programs and passes" in docs/architecture.md for inputs and defaults.
  ResourceRef program;
  /// Overrides by program parameter name. Omitted parameters keep the program defaults.
  /// Keyframe time is measured from the effect interval or transition overlap start.
  std::vector<ScalarParameter> parameters;

  bool operator==(const RenderEffect&) const = default;
};

/// @brief A single-input effect instance within its owning drawable's effect stack.
struct EffectInstance {
  /// Stable project identity. Leave zero for direct scene use or in reusable templates.
  InstanceId id{};
  /// Half-open interval on the owning drawable's local clock. Empty follows its authored interval.
  TimeRange range{};
  /// Program reference and per-instance parameter values or keyframes.
  RenderEffect effect;
  /// Added to the elapsed effect time before sampling parameters, preserving curve phase after a split.
  media::MediaTimestamp offset{};

  bool operator==(const EffectInstance&) const = default;
};

/// @brief Caller-authored single-input effects on a drawable entity or the scene root.
struct EffectStack {
  /// Effects run in list order. Each effect receives the preceding output as its source.
  std::vector<EffectInstance> entries;

  bool operator==(const EffectStack&) const = default;
};

/// @brief GPU transition with an optional script controller.
struct ProgramTransition {
  /// The built-in crossfade also serves as the default for a script-only transition.
  RenderEffect effect{{"builtin/crossfade"}};
  /// Runs onTransition to adjust sampled progress, side placement, opacity and shader parameters.
  std::optional<Script> script;

  bool operator==(const ProgramTransition&) const = default;
};

/// @brief Authored transition over a project-time overlap.
struct TransitionSpec {
  /// Half-open overlap on the project clock.
  TimeRange range;
  /// Chooses one transition implementation for the full overlap.
  std::variant<MaskTransition, PagTransition, ProgramTransition> effect;

  bool operator==(const TransitionSpec&) const = default;
};

/// @}

/// @name Public layer inputs
/// Applications and scene modules can set these on their layers. Project projection sets them for project-owned entities.
/// ClipId and InstanceId are shared identifiers also attached directly for entity lookup.
/// Attach TimeRange directly to authored clips and transitions. A drawable overlay can omit it
/// to follow its selected clock. With ClipAttachment, its range is relative to the owning clip.
/// A layer can use Affine2D directly as an explicit local matrix. The tracking system sets it on its own anchors.
/// @{

/// @brief Base properties installed when RenderScene creates an entity.
struct EntityProperties {
  /// Optional lookup name within the owning script scope. An empty string makes the entity anonymous.
  std::string name;
  /// Whether built-in systems evaluate this entity. Update before the next full frame or audio block.
  bool enabled{true};
};

/// @brief Reports whether an AVKit entity is enabled for evaluation.
/// @param entity Entity to check. Invalid entities and entities without scene properties do not participate.
inline bool IsEnabled(entityx::Entity entity) {
  if (!entity) return false;
  const auto properties = entity.component<const EntityProperties>();
  return properties && properties->enabled;
}

/// @brief Editable placement of a unit layer in its parent's normalized coordinates.
struct Transform2D {
  /// Translation of the unit layer before pivot rotation, in parent coordinates.
  Point translation;
  /// Layer width and height in normalized parent coordinates.
  Size scale{1, 1};
  /// Clockwise angle in degrees. The resolver accounts for the physical canvas aspect ratio.
  float rotation_degrees{};
  Point pivot{0.5F, 0.5F}; ///< Rotation center in unit-layer coordinates.

  /// @brief Checks positive scale and finite placement values with magnitude at most 1,000,000.
  bool Validate() const noexcept {
    const auto in_range = [](float value) { return std::isfinite(value) && std::abs(value) <= 1.0e6F; };
    return scale.width > 0 && scale.height > 0 && in_range(scale.width) && in_range(scale.height) &&
           in_range(translation.x) && in_range(translation.y) && in_range(rotation_degrees) &&
           in_range(pivot.x) && in_range(pivot.y);
  }

  bool operator==(const Transform2D&) const = default;
};

/// @brief Animated placement applied after the base layout, on the entity's local project clock.
struct TransformAnimation2D {
  /// Increasing local key times. The first and last values hold outside the keyed interval.
  std::vector<Keyframe<Transform2D>> keys;
  /// Retains the original curve phase on the right side of a split.
  media::MediaTimestamp offset{};
  /// Scaling anchor in normalized canvas coordinates. The origin preserves top-left scaling.
  Point scale_anchor{};
  /// Adjusts the affine result as needed to keep the canvas covered by this picture.
  bool cover_canvas{};

  /// @brief Samples the animated transform before applying its scaling anchor and canvas coverage.
  /// @param local Time on the clip's local project clock. The curve offset is applied internally.
  /// @return Interpolated transform, or the identity when there are no keys.
  Transform2D Sample(media::MediaTimestamp local) const;

  bool operator==(const TransformAnimation2D&) const = default;
};

/// @brief Editable 3D placement in parent coordinates, with an XYZW unit quaternion.
struct Transform3D {
  /// XYZ position in parent coordinates.
  std::array<float, 3> translation{};
  /// Unit quaternion in XYZW order. The default is identity.
  std::array<float, 4> rotation{0, 0, 0, 1};
  /// Scale along the local X, Y, and Z axes.
  std::array<float, 3> scale{1, 1, 1};

  bool operator==(const Transform3D&) const = default;
};

/// @brief Compositing attributes, with a distinct order within the destination pass.
struct LayerCompositing {
  /// Back-to-front draw order. Each visible draw in a pass needs a distinct order.
  std::int32_t order;
  /// Composite operation applied to the destination.
  render::Blend blend{render::Blend::PremultipliedOver};
  /// Multiplier in [0, 1] applied after sampling.
  float opacity{1.0F};

  /// @brief Checks whether the opacity multiplier is in its supported range.
  bool Validate() const noexcept { return opacity >= 0 && opacity <= 1; }
};

/// @brief Excludes a layer from final composition for this sample.
struct HiddenLayer {};

/// @brief Maps a timed media entity's project interval to its selected source trim at unit speed.
/// Attach with a project-clock TimeRange and a MediaSource that selects a video or audio track.
/// A video and its linked original audio share this mapping. The audio track can offset the source trim.
/// A still image uses its project TimeRange for visibility and local time.
struct SourceTiming {
  /// Half-open trim [start, end) on the source presentation clock, stored in ascending order.
  /// The trim and the entity's project interval have the same duration.
  TimeRange trim;
  /// Traverses the trim from its exclusive end toward its start as project time advances.
  bool reverse{};
  /// Original source window retained after splitting for continuous analysis.
  std::optional<TimeRange> sampling_range;

  bool operator==(const SourceTiming&) const = default;
};

/// @brief Fit options for a video or still-image clip within its layer bounds.
struct ClipFit {
  /// Keeps the layer bounds and center-crops the picture to cover them.
  bool fill{};
  /// Fits the layer bounds to the sample's display aspect ratio before composition.
  bool match_source_aspect{};
};

/// @brief Selects a rectangular aperture in the oriented source after an optional rotation.
struct SourceCrop {
  /// Aperture normalized to the bounding rectangle of the rotated source, before mirroring.
  Rect area{0, 0, 1, 1};
  /// Reflects sampling horizontally within the crop.
  bool mirrored{};
  /// Clockwise rotation around the display center, in degrees, after applying source orientation.
  float rotation_degrees{};

  /// @brief Computes the bounding extent of the rotated source in display units.
  /// @param source Positive media display size after applying source orientation and pixel aspect ratio.
  Size RotatedSize(Size source) const;

  /// @brief Maps the unit crop aperture to oriented source UVs in [0, 1] for a covered aperture.
  /// @param source Positive media display size, using the same coordinate basis as RotatedSize.
  Affine2D DrawToSource(Size source) const;

  bool operator==(const SourceCrop&) const = default;
};

/// @brief Color and strength of lip makeup applied within the detected contours.
struct Lipstick {
  /// Tint in normalized RGB channels. Alpha scales the selected strength.
  Color color = Color::Rgb(182, 46, 74);
  /// Amount of the tint in [0, 1].
  float strength{};

  bool operator==(const Lipstick&) const = default;
};

/// @brief Settings for the single-face effects applied to a visual source.
struct FaceBeauty {
  /// Amount of skin texture smoothing in [0, 1].
  float smoothing{};
  /// Amount of lower-face contour narrowing in [0, 1].
  float v_face{};
  /// Color and strength of lip makeup.
  Lipstick lipstick;
  /// Amount of face-skin brightening in [0, 1]. Zero bypasses the effect.
  float brightening{};
  /// Amount of local eye enlargement in [0, 1]. Each eye uses its own tracking confidence.
  float eye_enlargement{};

  bool operator==(const FaceBeauty&) const = default;
};

/// @brief Background fill on a visual entity with exactly one mask source component.
struct BackgroundReplacement {
  /// Straight RGBA fill behind the covered foreground.
  Color color;

  bool operator==(const BackgroundReplacement&) const = default;
};

/// @brief Requests ClipSourceMapping on an active video clip even if it has no crop or mask.
struct SourceGeometryRequired {};

/// @brief A PAG resource and the authored bindings for one instance.
struct PagOverlay {
  /// Versioned composition resolved on the render sequence.
  ResourceRef resource;
  /// Instance-specific values for named editable slots.
  PagReplacements replacements;
  /// How local sample time behaves past the composition's duration.
  AnimationPlayback playback{AnimationPlayback::Loop};
  /// Elapsed animation time at the start of this instance.
  media::MediaTimestamp animation_offset{};

  bool operator==(const PagOverlay&) const = default;
};

/// @brief Selects the editable PAG image supplied by this child entity.
/// Attach to a video or image directly below the PAG entity in a scene template.
struct PagInputSlot {
  /// Image slot name in the parent's registered PAG metadata.
  std::string name;
};

/// @brief A resource supplying a drawable static image.
/// On a clip, TimeRange controls its project duration. On an overlay, the layer clock controls visibility.
struct StillImageSource {
  /// Image key in the scene catalog. Imported clip images also carry display dimensions in the catalog.
  ResourceRef resource;

  bool operator==(const StillImageSource&) const = default;
};

/// @brief Owning clip clock for an attached layer, independent of its spatial parent.
struct ClipAttachment {
  /// Owning clip. Its active range gates visibility for this overlay.
  entityx::Entity clip;
};

/// @brief Places a drawable layer relative to landmarks tracked on its source clip.
/// Attach to a layer with ClipAttachment. The layer's local transform is relative to the resolved anchor.
struct FollowLandmarks {
  /// Spatial entity whose transform is resolved from the current observation.
  entityx::Entity anchor;
  /// Body part and landmarks used to place the anchor.
  analysis::TrackingAnchor binding;
};

/// @brief Camera-space depth of a layer for occlusion, in meters.
struct OcclusionDepth {
  /// Positive distance along the camera optical axis.
  float meters;

  bool operator==(const OcclusionDepth&) const = default;
};

/// @brief Audio track selection within a MediaSource.
struct AudioTrack {
  /// Track identifier in the source container.
  std::uint32_t track;
  /// Signed offset from SourceTiming::trim to the audio trim. Zero for independent audio clips.
  media::MediaTimestamp source_offset{};
  /// Original audio trim retained after splitting for continuous PCM resampling.
  std::optional<TimeRange> sampling_range;

  bool operator==(const AudioTrack&) const = default;
};

/// @brief One timed media resource and the tracks the entity consumes from it.
/// Attach with a project-clock TimeRange and SourceTiming. Select at least one track.
struct MediaSource {
  /// Catalog key shared by the selected tracks.
  ResourceRef resource;
  /// Video track identifier. Empty for audio-only clips.
  std::optional<std::uint32_t> video_track;
  /// Audio track and source offset. Empty when the entity has no original or independent audio.
  std::optional<AudioTrack> audio_track;
};

/// @brief Clip audio gain and linear fades in project time.
struct AudioMix {
  /// Nonnegative linear sample gain. One preserves the source level.
  float gain{1.0F};
  /// Contributes silence for this clip while its timing remains active.
  bool muted{};
  /// Durations of the linear fades at the clip start and end.
  media::MediaTimestamp fade_in, fade_out;
  /// Portion of the fade-in clock before the visible clip.
  media::MediaTimestamp fade_in_elapsed{};
  /// Portion of the fade-out clock after the visible clip.
  media::MediaTimestamp fade_out_remaining{};

  bool operator==(const AudioMix&) const = default;
};

/// @brief Duration-preserving voice processing on a file audio source or live PCM input.
enum class VoiceEffect { Robot = 1 };

/// @}

/// @name Public source adapter inputs
/// Producers attach source data to their own entities before the corresponding evaluation stage.
/// Attach render::Texture or render::ImagePixels to supply a layer's picture or override its authored picture.
/// If both are present, the texture takes precedence. An optional render::SourceSampling maps the supplied input.
/// @{

/// @brief Source geometry paired with the camera entity's render::Texture component.
struct CameraFrameGeometry {
  /// Normalized camera crop in input image coordinates.
  Rect crop;
  /// Orientation applied when fitting the camera image to the target.
  media::VideoRotation rotation;
  /// Horizontally reflects the oriented camera image.
  bool mirrored{};
};

/// @brief PCM supplied by an external producer for timeline mixing.
/// Set this component in BeforeAudio using the scene root's AudioBlockEvaluation. Replace or remove it
/// for each block so the mixer reads only input for the current audio evaluation.
struct LivePcmInput {
  /// Retained PCM whose PTS, sample count, and format match the current AudioBlockEvaluation.
  media::AudioFrame frame;
};

/// @}

/// @name Public scene state
/// AVKit maintains this state. Extension systems can read it on the scene's owning sequence.
/// @{

/// @brief A spatial relationship with independent entity lifetimes.
/// Configure it through RenderScene::SetSpatialParent so the hierarchy remains acyclic.
struct SpatialParent {
  /// Live parent entity whose transform is inherited.
  entityx::Entity entity;
};

/// @brief Exact media time and output geometry on the scene's root entity.
/// Pass this value to RenderScene::Evaluate. RenderScene updates the root component before running video systems.
struct SceneFrameContext {
  /// Exact time on the active timeline or capture clock.
  media::MediaTimestamp time;
  /// Physical size and pixel format of this evaluation's render target.
  render::ImageInfo target;
  /// Positive media duration for a caller-declared continuous update. Leave empty for random-access evaluation.
  std::optional<media::MediaTimestamp> continuous_step;
};

/// @brief One audio evaluation on the scene's root, independent of the video clock.
/// AVKit installs it for BeforeAudio and Audio. Extensions can read the request, and the built-in audio system writes
/// the mixed output. AVKit removes the component after evaluating the block.
struct AudioBlockEvaluation {
  /// Start of the block, aligned to the PCM sample grid.
  media::MediaTimestamp start;
  /// Number of sample frames requested per channel.
  std::uint32_t samples;
  /// PCM format shared by the inputs and the mix.
  media::AudioFormat format;
  /// Retained result assigned by the audio system.
  media::AudioFrame output;
  /// Cancels decoder waits for this block.
  std::stop_token stop{};
};

/// @}

/// @name Public layer results
/// Built-in systems write these results during evaluation. Extension systems can read them for the current frame.
/// @{

/// @brief Local project time of a visible clip, including a still image.
struct ClipLocalTime {
  /// Time relative to the authored project start. Can be negative during an incoming transition.
  media::MediaTimestamp elapsed;
};

/// @brief Elapsed playback time of an active overlay. The layer timing system computes it for the current frame.
struct LayerLocalTime {
  /// Local evaluation time from the layer's time origin.
  media::MediaTimestamp elapsed;
};

/// @brief Frame-local source geometry used by picture sampling, tracking, and coverage.
/// The clip sampling system writes this result. Attach SourceGeometryRequired to request it for an active video clip.
struct ClipSourceMapping {
  /// Maps normalized draw coordinates, including authored mirroring, to the oriented source.
  Affine2D draw_to_source;
  /// Inverse mapping used to place tracking results within the clip.
  Affine2D source_to_clip;
  /// Maps the draw into the prepared picture, including any padding or import mapping.
  /// Empty uses the prepared picture's full extent.
  std::optional<render::SourceSampling> picture_sampling;
};

/// @}

/// @name Public PAG rendering values
/// The PAG system publishes samples on evaluated layers. Callers can also construct samples for render::PagNode.
/// @{

/// @brief Editable indices in the order of the authored text and image replacements.
struct PagEditableIndices {
  std::vector<int> text, image;
};

/// @brief An owned PAG input for one layer at its evaluated time.
struct PagLayerSample {
  /// Stable authored instance ID for resource caching, when available.
  std::optional<InstanceId> instance;
  /// Exact time elapsed on the layer's local clock.
  media::MediaTimestamp elapsed;
  /// Owned composition and replacements for this sample.
  PagOverlay source;
  std::optional<Size> layout_extent; ///< Original normalized extent for canvas-fitted point text.
  /// Editable indices resolved by scene evaluation. An independent caller may leave them empty.
  std::optional<PagEditableIndices> slots;
};

/// @}

namespace detail {

struct TargetLayoutEntry;

class TimelineAudioSource;
class TimelineVideoSource;

/// @name Internal layer components
/// Project projection and AVKit systems maintain these components for evaluation and render tree compilation.
/// @{

/// @brief Frame-local GPU effect parameters in the owning stack's execution order.
struct SampledEffectStack {
  /// Active entries sampled after frame scripts have run.
  std::vector<render::EffectSample> entries;
};

/// @brief Restricts name and component queries to the entities created by one template application.
struct ScriptScope {
  /// Entity that owns the template's frame script.
  entityx::Entity owner;
};

/// @brief Two clip entities and the roots of their offscreen transition passes.
struct TransitionLink {
  /// Outgoing and incoming clip entities, respectively.
  entityx::Entity from, to;
  /// Spatial roots for both clip passes, including each clip's attached layers.
  entityx::Entity from_root, to_root;
};

/// @brief Effective visual clip interval after the timeline resolves transition overlaps.
struct EffectiveClipRange {
  /// Effective project interval after applying transition overlaps.
  TimeRange range;
  /// Indicates that transition sampling owns the clip's initial pictures.
  bool starts_in_transition{};
};

/// @brief Inspected extent of the PAG file used as a timeline source.
struct CompositionExtent {
  PixelSize size;
};

/// @brief Projects a child of a composite clip onto the project clock.
/// The child's TimeRange is the actual media interval. A visual slot can remain visible past it.
struct CompositionMember {
  TimeRange visibility;
};

/// @brief Local clock of a visible transition.
struct TransitionLocalTime {
  /// Local overlap time and full overlap duration.
  media::MediaTimestamp elapsed, duration;
};

/// @brief Decoded video picture borrowed for clip fitting and analysis during one frame evaluation.
/// Its PTS can differ from the requested source time when the picture covers that time.
struct VideoFrameRef {
  /// Owned by the clip's video cursor. AVKit removes this component when evaluation ends.
  const media::VideoFrame* picture;
};

/// @brief Placement derived by the clip sampling system from a still or video picture and the render target.
struct FittedTransform2D {
  /// Resolved transform after fitting the source display aspect.
  Transform2D value;
};

/// @brief Current subject selected by the tracking system for this clip.
struct PrimaryTrackedPerson {
  /// Borrowed for the current evaluation.
  const analysis::TrackedPersonSample* person;
};

/// @brief Sampled depth for an occluded sticker, before the source clip is positioned.
struct DepthOcclusionSample {
  /// Clip supplying the camera-space depth image and its geometry.
  entityx::Entity source;
  /// Retained R32Float image registered to the source clip.
  render::PixelInput depth;
  /// Maps clip-local draw coordinates into logical depth texture UVs.
  Affine2D clip_to_depth_uv;
  /// Valid depth coverage before row-origin handling.
  Rect valid_uv{0, 0, 1, 1};
  /// Positive optical-axis depth at which to place the layer.
  float layer_depth_meters;
};

/// @}

/// @name Internal root components
/// AVKit owns these components. Their references remain valid for the lifetimes stated below.
/// @{

/// @brief GPU device borrowed from the active compositor on the scene's owning sequence.
/// Offline CPU-only scene evaluation leaves this component absent.
struct SceneRenderDevice {
  render::RenderBackend& device;
};

/// @brief Borrowed services attached for the lifetime of a timeline scene.
struct TimelineServices {
  /// Session-owned video cursors and preroll worker.
  TimelineVideoSource& video;
  /// Session-owned PCM source cursors.
  TimelineAudioSource& audio;
  /// Resolves inspected media for the current revision.
  std::function<const MovieAsset&(const ResourceRef&)> movie;
};

/// @brief Request and readiness result attached while the video preroll systems execute.
struct VideoPrerollRequest {
  /// Project interval used to select upcoming source entries.
  TimeRange lookahead;
  /// Retires or reuses prepared entries from the previous playback position.
  bool seek{};
  /// Filled by the preroll system when the selected entries are cached.
  bool ready{};
  /// Cancels work associated with this request.
  std::stop_token stop;
};

/// @brief Sampling options attached for one timeline video evaluation.
struct VideoEvaluationOptions {
  /// Token for decode, analysis, and scene evaluation.
  std::stop_token stop;
  /// Per-job analysis deadline. Empty waits for the matching result.
  std::optional<std::chrono::milliseconds> analysis_budget;
  /// Live playback may display a recent result while the source-frame analysis is in flight.
  bool realtime{};
};

/// @brief Options and result attached for one spatial compilation.
struct RenderPlanRequest {
  /// Entity and project-space transform delta for a paused recompose. Empty entity means authored layout.
  entityx::Entity target;
  Affine2D delta;
  /// Optional layout output in draw order. PAG fills in measured content bounds during rendering.
  std::vector<TargetLayoutEntry>* layouts{};
  /// Cancels spatial compilation, including resolution of still image resources.
  std::stop_token stop;
  /// Tree written by the spatial system. RenderScene finalizes its resource retention before publication.
  std::shared_ptr<render::RenderPlan> plan;
};

/// @}

} // namespace detail
} // namespace huxerui::avkit
