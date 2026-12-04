# Lib-AVKit Architecture

The [repository overview](../README.md) lists the current targets and build options. This document describes the design, integration, and runtime contracts.

The Lib-AVKit design separates a headless C++ production engine, embeddable HuxerUI components, and a full editor. A project stores editable data, and EntityX evaluates each session's runtime state at the requested time. The primary image pipeline takes GPU textures as input and produces a composited texture. bgfx is the first rendering backend. Audio processing operates on PCM. Preview, recording, and offline export share effect definitions, media-time mappings, and render plans.

## Capture, preview, and project export

The workbench applies live visual effects through Lib-Camera's frame processor and live voice effects through Lib-AudioCapture's PCM processor. Camera synchronizes those outputs and records them to MP4. The current composed preview can also be saved as a JPEG.

`TimelinePreviewSession` owns playback, seek, frame sampling and renderer lifetime. Supply the initial project, physical preview size, and frame callback when creating the session. Use `ApplyProject` to install a later revision, `Seek` to move the playhead without changing the requested play state, and `Play` and `Pause` to control transport. `SetTransform` and `SetTransformDelta` change the layout of a paused frame using its retained media sample. The session combines pending commands and cancels superseded presentations. Each presentation carries the project revision, frame sequence, PTS, and the request ID of any applied temporary transform. Use `PreviewFrame::FindLayout` to query a target or `PreviewFrame::HitTest` to find the topmost editable target at a canvas position. Call `PreviewFrame::Commit()` on the presentation sequence. A successful commit publishes the frame and lets the host present its matching layout in the same UI update. A stale or previously committed frame returns false. An in-playback seek resets the PCM epoch and reuses valid prepared decode windows.

`ExportProject` uses the selected project revision, resource catalog and scene module throughout sampling and encoder retry. AVKit selects Lib-Media and FFmpeg for managed preview and export according to `CodecPolicy`. Export can suspend the supplied preview session while it owns the renderer and resume that session afterward. `ProbeVideoExport` checks the same platform and software encoder candidates that the MP4 writer negotiates. The low-level `RenderScene`, `TimelineSampler` and `Compositor` are independently callable.

A still-image asset retains its file and oriented dimensions. The clip owns its presentation interval. Insertion defaults to three seconds, accepts a per-clip duration, and supports later trims. The v1 project document stores the still-image flag and the same clip interval used by playback and export.

Register a `SceneTemplate` through `ResourceInputs` and load it with `SceneTemplate::FromResource`. `SceneTemplate::CreateProject` fills named slots and imports any selected source files or packaged defaults. Templates preview and export through the same entry points as manually authored projects.


## Modules and dependencies

Link `HuxerUI::AVKit` for the full library. Its APIs can be called independently, and a project or scene evaluation can run without opening a decoder or creating a GPU device.

| Module | Responsibilities |
| --- | --- |
| Project and ECS | Resource packs, edit transactions, project snapshots, template assembly, scene evaluation, and render tree compilation. |
| Timeline and codecs | File import, time mapping, decode cursors, audio processing, MP4 output, and codec negotiation through Lib-Media and FFmpeg. |
| Rendering | Executes render plans with bgfx and PAG and owns GPU programs, textures, attachments, and synchronization. |
| Analysis | CPU tracking and portrait segmentation with the ncnn provider and versioned model resources. |
| Capture | Adapts camera frames and microphone PCM to scene evaluation and voice effects. The preview application supplies permissions and the workbench UI. |

Core reuses the HuxerUI SDK's `File`, `FileReference`, `RawAsset`, `ImageAsset`, `Result`, and stream types. Media interfaces use Lib-Media's `MediaTimestamp`, `VideoFrame`, `AudioFrame`, `EncodedPacket`, and container types. The UI uses `Task` for device integration and asynchronous I/O, and `ExternalTexture` to publish composited frames. `Rect` describes layout, and `PixelSize` represents dimensions in whole physical pixels. The main application headers are separate from EntityX extensions and the PAG and bgfx implementations. [Lib-Media shared formats](../../Lib-Media/include/huxerui/media_format.h) · [Camera API](https://github.com/HuxerUI/Lib-Camera/blob/e20e2fa7a26fdc59ff31f1c50fce641427cbc233/include/huxerui/camera.h) · [AudioCapture API](https://github.com/HuxerUI/Lib-AudioCapture/blob/94a5962c56ba1adbb6bebb1ab4bceb1e090627bc/include/huxerui/audiocapture.h)

## Production workflows

### Capture, voice effects, and recording

1. **Start capture.** Use `camera::UseCamera` and `audio::UseAudioCapture` in a HuxerUI composition. The host requests device permissions and registers the visual and PCM processors in the respective options.
2. **Apply effects.** Register scene assets with `ResourceInputs` and pass the inputs to `CaptureEffects`. Its processors evaluate each camera frame and process each microphone block. Update stickers, face beauty, and voice effects through the same capture handle.
3. **Record.** Call `CameraSession::RecordVideoAsync` with the destination and microphone session once the PCM format is available. The Camera session uses the processed frames for preview and recording.
4. **Stop and import.** Use `PauseRecording`, `ResumeRecording`, and `StopRecording` on the Camera session. Await the original recording task before importing the MP4 into an edit.

The workbench saves a snapshot of the latest composed preview as a JPEG. Camera also exposes a still-photo API for native camera capture. [Camera photo capture contract](https://github.com/HuxerUI/Lib-Camera/blob/e20e2fa7a26fdc59ff31f1c50fce641427cbc233/include/huxerui/camera.h#L481-L506)

### One-click assembly and manual editing

1. **Import assets.** Inspect user video, still images, and audio in AVKit, then register the media with `ProjectEdit::Import`. Its returned `ResourceRef` selects the same catalog entry from a main-track clip, a picture-in-picture clip, or an audio clip. Each clip selects its own source track and trim. A template can bind those same keys or import a local pack file under its catalog key.
2. **Fill a template or arrange tracks directly.** Read the canvas and exposed slots from `SceneTemplate` and supply replacements in `TemplateInputs`. Use `SceneTemplate::CreateProject` for a fresh document. For an existing empty project, preview the candidate from `SceneTemplate::PrepareEdit` and commit it with `Project::CommitEdit`. Manual editing uses `Project::Edit`. Both paths produce the same project snapshot.
3. **Continue editing.** The main image and picture-in-picture can use separate `LayerLayout` values. One commit can swap their positions and stacking order. Pack assets can be added as stickers to the target image. Each instance owns its style, anchor, and animation timing. Apply beauty and visual effects to the relevant image, and voice effects to the original audio clip or voice track. Adjust background music gain and envelopes on its own track. The timeline requests thumbnails and waveforms in source time and edits transition ranges and parameter curves in project time.
4. **Preview and export.** `OpenEditorPreview` or `ApplyProject` uses the current project snapshot. `ExportAsync` selects the same revision and its current export interval. Export owns its runtime EntityX world and resources, samples video and PCM in project time, and sends them to the encoders. The user can keep editing the next revision.

For interactive visual edits, the workbench calls `Project::PrepareEdit` with the same `ProjectEdit` operations used for ordinary edits. It sends the validated immutable candidate to `TimelinePreviewSession::ApplyProject`. Changes limited to clip beauty or eligible canvas PAG properties update the projected components and reuse the paused source pictures, layer clocks, and valid face analysis. Only the latest requested frame can publish its texture and layout, together with the snapshot that produced them. Finishing the panel, saving, or starting export commits the candidate through `Project::CommitEdit`. Canceling restores the current committed snapshot. [Project API](../include/huxerui/avkit/project.h) · [Timeline API](../include/huxerui/avkit/timeline.h)

### Face beauty

Attach `FaceBeauty` to the camera or visual clip entity. Use `CaptureEffects::SetFaceBeauty` for live processing and `ProjectEdit::SetFaceBeauty` for undoable clip edits stored in project v1. All strengths default to zero. Each clip owns its own settings, including clips that share a media resource.

`FaceBeauty::brightening` lifts skin luminance with a uniform RGB gain and fades near highlights. The face oval, protected brow, eye and mouth regions, and a local skin color reference restrict coverage. The lift runs in the same image pass as smoothing and V-face. During continuous input, its strength fades as landmarks age. Paused and exported frames use geometry from the requested source picture.

`FaceBeauty::eye_enlargement` changes the source coordinates inside a small ellipse around each eye in the same draw as the jaw warp. Each eye has its own geometry and fades according to eyelid opening, foreshortening, and contrast inside the opening or across both lids. For a recent result, the vertex shader checks each eye's appearance against the current texture and reduces its warp independently. Playback and capture also fade the warp as the landmark sample expires. An eye-only edit uses the original source sampling outside the warp.

`Lipstick` adds an RGB tint and strength to the same settings. MediaPipe's outer and inner lip contours bound a feathered tint that preserves the mouth opening and the source luminance. The compositor samples the tint in the same face coordinates as the jaw warp. When using recent landmarks during playback or recording, mouth-local probes on the current texture correct a small translation and reduce coverage when the match is unreliable. This check uses the existing texture and adds no readback. Paused and exported frames use the exact contour from that source picture.

Register YuNet and MediaPipe Face Mesh model files with `ResourceInputs::ConfigureModel`. YuNet selects a single face and the dense mesh estimates its contour, eyes, and lips. The analysis system samples a small, oriented source image for ncnn. For a shared GPU input AVKit downsamples on the GPU and reads back only that analysis image. The video frame itself stays on the GPU. Software-decoded video and still images provide the analysis sample from their existing CPU pixels.

The ECS system returns per-source geometry and sampled strengths. The compositor applies the jaw warp and edge-aware skin smoothing while drawing the image. It preserves eye and lip detail and uses the warped source coordinates for an attached background replacement mask. The resulting image is then placed into the canvas and composed with overlays.

During continuous playback and capture, the compositor draws the analysis image in the same GPU submission as the picture. It starts one native transfer per compositor and checks completion on later frames. Metal uses a blit to a shared buffer, OpenGL uses a pixel-pack buffer and a fence, and D3D11 uses a staging texture and an event query. Only an available analysis image goes to the inference worker. Each result retains the source PTS and belongs to one clip or camera entity. Seek and source invalidation discard outstanding results. Geometry older than 125 ms in source time expires.

When applying older geometry, the compositor compares the current texture against color probes retained from the analyzed picture. A large difference suppresses beauty for the current draw before composition. The system also discards old geometry and pending inference when successive analysis images show a cut. This check shares the existing GPU submission and asynchronous readback. Small changes in appearance can still retain an older pose until the next analysis result.

A paused seek or export waits for the exact source picture. Missing models, an unavailable readback path, or no reliable single-face detection yield the original picture. A renderer without a native asynchronous readback still supports exact-frame evaluation and CPU source images where available.

## Resources, instances, and projects

`ResourceRef{key}` identifies one resource in the active catalog. Give pack entries unique keys at registration. Project imports allocate keys under `project/media/` or retain a registered pack-media key. The immutable media record stores the local path and source track metadata. Every clip that uses the media stores the same resource key and its own clip ID, source track, trim, and placement. `InstanceId` identifies an editable overlay or effect instance.

Use `ResourceInputs::RegisterResource` to register a local `File`, bundled `RawAsset`, PAG composition and its editable slots, mask sequence, or template recipe. Extracted pack paths must resolve inside the supplied directory. Keys are unique across resource types. Use `ProjectEdit::Import(file, kind)` for user media or supply already inspected metadata when the editor needs it before the transaction. [Resource input API](../include/huxerui/avkit/resources.h) · [Project API](../include/huxerui/avkit/project.h)

Supply the input set when creating or opening a project, assembling a template, or creating a standalone scene or capture processor. A project edit can add new resource registrations in the same transaction as the clip or effect that uses them. AVKit shares the immutable catalog snapshot between the scene root and its render plans. Preview and export use the selected project revision. A directly authored render plan can retain its inputs through `SetResources`.

Project v1 stores imported media and local resource paths, including local model files, along with PAG slot metadata, mask sequences, and model declarations. Supply bundled assets and template recipes by their original keys on reopen. Media relinking changes the stored path under the existing key and invalidates caches keyed by the old media record. Undo and redo restore the corresponding snapshots. Camera, decode, analysis, and compositor outputs remain frame data with their own texture leases.

### Shared declarations

The following C++20 declarations sketch the broader editing model. See [GPU effect programs](#gpu-effect-programs) for the implemented picture effect API. Identifiers are scoped to their project, session, or pack. A `TimeRange` is half-open, and time conversion uses `MediaTimestamp`. Validate specifications, coordinates, and parameters before committing a transaction.

```cpp
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <stop_token>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

#include <huxerui/data.h>
#include <huxerui/file.h>
#include <huxerui/geometry.h>
#include <huxerui/media_codec.h>
#include <huxerui/media_container.h>
#include <huxerui/paint.h>
#include <huxerui/resource.h>
#include <huxerui/stream.h>

namespace huxerui::avkit {

enum class ErrorCode { InvalidRequest, Unsupported, Busy, StaleRevision,
                       Interrupted, Canceled, Processing, Io };
struct Error { ErrorCode code; std::string message; };
template<class T> using AvKitResult = huxerui::Result<T, Error>;
template<class T> class ResultJob {
public:
    virtual ~ResultJob() = default;
    virtual AvKitResult<std::optional<T>> TryTakeResult() = 0;
    virtual void Cancel() = 0;
};
struct PixelSize { std::uint32_t width, height; };
struct TimeRange { media::MediaTimestamp start, end; };

struct TrackId { std::uint64_t value; bool operator==(const TrackId&) const = default; };
struct ClipId { std::uint64_t value; bool operator==(const ClipId&) const = default; };
struct InstanceId { std::uint64_t value; bool operator==(const InstanceId&) const = default; };
struct ResourceRef {
    std::string key;
    bool operator==(const ResourceRef&) const = default;
};
enum class ResourceKind { SceneTemplate, EffectPreset, TransitionPreset, Image,
                          Animation, Audio, Mask, Lut, Model, Font, Script, Shader };

enum class EffectDomain { Visual, Audio, Transition };
using ParameterValue = std::variant<bool, std::int64_t, double, std::string, Rect,
                                    media::MediaTimestamp, ResourceRef>;
struct Parameter { std::string name; ParameterValue value; };
struct ParameterDescriptor {
    Parameter default_value;
    std::optional<double> minimum, maximum;
    std::string unit;
    bool animatable{};
    std::optional<ResourceKind> resource_kind;
};
struct EffectDescriptor {
    std::string type, title;
    std::uint32_t schema_version;
    EffectDomain domain;
    std::vector<ParameterDescriptor> parameters;
};
struct EffectSpec {
    std::variant<std::string, ResourceRef> type_or_preset;
    std::vector<Parameter> parameters;
};
enum class Interpolation { Hold, Linear };
template<class T> struct Keyframe {
    media::MediaTimestamp time;
    T value;
    Interpolation interpolation{Interpolation::Linear};
};
struct ParameterCurve { std::string name; std::vector<Keyframe<ParameterValue>> keys; };
struct EffectInstance {
    InstanceId id;
    std::string type;
    std::uint32_t schema_version;
    std::vector<Parameter> parameters;
    std::vector<ParameterCurve> curves;
    std::optional<std::string> template_node;
    bool enabled{true};
};

struct LayerLayout {
    Rect rect{0.0F, 0.0F, 1.0F, 1.0F};
    std::optional<Rect> crop;
    ImageFit fit{ImageFit::Contain};
    std::int32_t order{};
    float rotation_radians{};
    float opacity{1.0F};
};
enum class TrackedPart { Face = 0, LeftHand = 1, RightHand = 2, Body = 3 };
struct TrackingAnchor {
    TrackedPart part;
    std::string point;
    std::optional<std::string> axis_point;
};
struct VisualState {
    std::optional<ResourceRef> scene_template;
    LayerLayout layout;
    std::vector<Keyframe<LayerLayout>> layout_keys;
    std::vector<EffectInstance> effects;
    Overlays overlays;
};
struct AudioState {
    double gain_db{};
    bool muted{};
    std::vector<Keyframe<double>> gain_keys;
    std::vector<EffectInstance> effects;
};
struct Ducking {
    double reduction_db;
    media::MediaTimestamp attack, release;
};

class EffectParameterEdit {
public:
    void SetParameter(Parameter parameter);
    void SetCurve(ParameterCurve curve);
};
class EffectChainEdit {
public:
    InstanceId Add(EffectSpec effect, std::optional<std::size_t> index = {});
    EffectParameterEdit& Parameters(InstanceId id);
    void SetEnabled(InstanceId id, bool enabled);
    void Move(InstanceId id, std::size_t index);
    void Remove(InstanceId id);
};
class VisualEdit {
public:
    void SetTemplate(std::optional<ResourceRef> scene);
    void SetLayout(LayerLayout layout, std::vector<Keyframe<LayerLayout>> keys = {});
    EffectChainEdit& Effects();
    InstanceId AddOverlay(ImageOverlayInstance overlay);
    InstanceId AddOverlay(PagOverlayInstance overlay);
    void SetOverlayParams(InstanceId id, OverlayParams params);
    void RemoveOverlay(InstanceId id);
};
class AudioEdit {
public:
    EffectChainEdit& Effects();
    void SetGain(double gain_db, std::vector<Keyframe<double>> keys = {});
    void SetMuted(bool muted);
};

}
```

`VisualEdit` serves both capture scenes and edited images. `AudioEdit` applies to the microphone, background music, audio clips, and tracks. `EffectChainEdit` validates the effect domain and the instance's owner. A template supplies defaults, and users can override parameters on exposed nodes or add, move, and remove their own instances. Template nodes have stable local names. Each template controls which parameters it exposes, and the pack manifest maps PAG replacement slots. Regular stickers use canvas coordinates. With a `TrackingAnchor`, layout is evaluated in the anchor's local coordinates. Source `crop` uses normalized source-image coordinates with a top-left origin. [Vision analysis and tracking anchors](#vision-analysis-and-tracking-anchors)

A `ResourceRef` parameter can declare its required `resource_kind`. The editor uses it to filter choices, and template assembly and edit commits validate the kind of the resolved pack entry. Visual, audio, and transition effects share `EffectParameterEdit` for parameter and curve changes. An empty curve removes that parameter's keyframes and restores evaluation from the base value. Edit views are valid within the transaction callback. All paths validate parameter types, interpolation, and instance ownership. Use `SetParameter` to replace a mask. The project stores the version of the replacement resource.

### Project editing and timing

`ClipTiming::timeline` specifies a clip's position and duration in the project. A media source track has its own presentation interval, `ClipSource::range`, which maps into the project after container edits and audio trimming. Constant playback speed is the ratio of source duration to project duration, and `reverse` selects direction. Sampleable animation assets provide a video track represented by `ClipSource`. Still images and inline subtitles use the project interval directly. Clip animation is evaluated from the clip start. Track envelopes and transition ranges use project time, and transition parameter curves are evaluated from the transition start.

Reverse playback maps from the end of the source range. Video sampling uses the presentation sample immediately to the left of the mapped time and clips it to the source range. As a result, the first clip frame is the last image within that range. Sample thumbnails at an interior time in the source interval mapped from each visible cell. Query waveform data over the source range in ascending order, then draw it in the clip's playback direction.

```cpp
namespace huxerui::avkit {

enum class AssetKind { Video, Image, Audio, Subtitle, Animation };
enum class TrackKind { Visual, Audio, Subtitle };
enum class ImportMode { Reference, Copy };
using ImportSource = std::variant<File, FileReference, ImageAsset, ResourceRef>;
using ProjectSource = std::variant<File, FileReference>;
struct AssetTrack {
    std::uint32_t id;
    media::TrackKind kind;
    std::optional<TimeRange> presentation;
};
struct AssetSource {
    File file;
    std::vector<AssetTrack> tracks;
    bool still_image{};
};
struct ClipSource { ResourceRef asset; std::uint32_t track; TimeRange range; bool reverse{}; };
struct StillSource { ResourceRef asset; };
struct SubtitleCue { std::string text; };
struct ClipTiming {
    std::variant<ClipSource, StillSource, SubtitleCue> source;
    TimeRange timeline;
};
struct TimelineClip {
    ClipId id;
    ClipTiming placement;
    std::optional<VisualState> visual;
    std::optional<AudioState> audio;
    std::optional<ClipId> linked_clip;
};
struct TimelineTrack {
    TrackId id;
    TrackKind kind;
    std::vector<TimelineClip> clips;
    std::optional<AudioState> audio;
};
struct TransitionSpec { TimeRange range; EffectSpec effect; };
struct TransitionInstance { ClipId from, to; TimeRange range; EffectInstance effect; };
struct TrackDucking { TrackId voice, music; Ducking settings; };

class ProjectSnapshot {
public:
    std::uint64_t Revision() const;
    PixelSize canvas_size;
    TimeRange Range() const;
    std::span<const TimelineTrack> Tracks() const;
    std::span<const TransitionInstance> Transitions() const;
    std::span<const TrackDucking> DuckingRules() const;
};
class ProjectEdit {
public:
    TrackId AddTrack(TrackKind kind);
    void MoveTrack(TrackId track, std::size_t index);
    ClipId InsertClip(TrackId track, ClipTiming placement);
    void SetClip(ClipId clip, TrackId track, ClipTiming placement);
    EditTarget Split(EditTarget target, media::MediaTimestamp at);
    void LinkAudioVideo(ClipId video, ClipId audio);
    void Unlink(ClipId clip);
    VisualEdit& Visual(ClipId clip);
    AudioEdit& Audio(ClipId clip);
    AudioEdit& Audio(TrackId track);
    void SetTransition(ClipId from, ClipId to, std::optional<TransitionSpec> transition);
    void SetTransitionRange(ClipId from, ClipId to, TimeRange range);
    EffectParameterEdit& TransitionParameters(ClipId from, ClipId to);
    void SetDucking(TrackId voice, TrackId music, std::optional<Ducking> ducking);
    void RemoveClip(ClipId clip);
    void RemoveTrack(TrackId track);
    void Relink(const ResourceRef& asset, File file);
};
class Project {
public:
    std::shared_ptr<const ProjectSnapshot> Snapshot() const;
    AvKitResult<std::shared_ptr<const ProjectSnapshot>> Edit(
        const std::function<void(ProjectEdit&)>& changes);
    AvKitResult<void> Undo();
    AvKitResult<void> Redo();
};

}
```

A visual track can contain video, still images, and sampleable animations. The timeline track order and `LayerLayout::order` are stored separately. A single transaction can change the layout and order of the main image and picture-in-picture. A transition's entire range must be covered by both adjacent clips. An explicit transition accounts for visual overlap on the same track. Linked video and audio clips move, trim, or split at shared project boundaries while retaining each track's own source timing. Unlink the clips to edit them independently. Trimming, clip deletion, and asset relinking validate all affected transitions, source tracks, effects, and links.

`SetTransition` creates, replaces, or removes the transition between two adjacent clips. `TransitionParameters` edits its existing `EffectInstance`, and `SetTransitionRange` changes that instance's range. Parameters, ranges, and clip positions can change in one transaction. At commit time, validate the overlap against the resulting clip positions. A template can set parameter keyframes in the same transaction that creates the transition. Undo and redo restore ranges, curves, and resource references by project revision.

Transition curves use a local `MediaTimestamp` measured from the transition start. The final keyframe can be placed at the range end. Frame sampling uses the half-open interval. Moving a transition moves its curve with the start time. Changing the duration retimes keyframes by the ratio of the new duration to the old one. A feathering keyframe at `0.5s` in a one-second transition moves to `1s` when the transition is extended to two seconds. Retiming uses media-time precision and validates the converted times and keyframe order. Preview and export derive local time and normalized progress from the same transition range to evaluate parameter curves and animated masks, respectively.

Edit operations allocate IDs inside the callback and take effect at commit time. A failed transaction rolls back in full. The returned immutable snapshot provides a read model for tracks and instances for timeline reconstruction, autosave, and export. A saved project records asset references that can be reopened or managed copies. If access is lost, relink the original file by resource key. Each project snapshot owns its media catalog, and reopening restores its media keys and recorded paths. Specify a project revision and range when exporting an excerpt. [Lib-Media presentation intervals and trimming](../../Lib-Media/docs/media-container.md#track-presentation-intervals)

## Template assembly

`SceneTemplate` contains one authored `SceneDefinition`, named media and text slots, a placement rule, and declarations for packaged resources and models. The definition holds nodes with stable keys, ordinary component values, and relationships. Track nodes carry `media::TrackKind`. Media nodes can be children of a track and refer to it for order. A media slot lists the stable `entity_keys` of the nodes that read the same input. Within an authored media node, `SourceTiming::trim` is relative to the selected track's presentation start. Assembly converts it to source PTS. `TimeRange` gives explicit placement on the containing clock. Sequence and parallel placement calculate ordinary clip intervals from the selected source lengths. A visual node with `AudioMix` or `VoiceEffect` includes original audio when the file has a compatible track.

A `PagOverlay` entity with `PagInputSlot` children becomes one visual `TimelineClip`. Each child key identifies an editable input in the template and editor. Its `PagInputSlot::name` identifies the editable image declared in `PagMetadata`. Bind a video or still to each visual child through the existing media slots. An audio-only child can supply music. The parent takes its native size and duration from the PAG file. A child's optional `TimeRange` uses the original PAG clock and defaults to the entire composition. Short video holds its last authored sample until the end of that slot's interval. PCM contributes only during its own available interval.

The clip's `ResourceRef` resolves to a `CompositionData` containing the bound child scene and inspected PAG duration. The clip selects its range on that clock with an empty file track ID. Projection creates one ECS parent per clip instance and maps its children to the project clock. Video and audio reuse the existing cursor and mixer systems. Spatial compilation emits a `PagCompositionNode`; each slot's GPU input preserves its source aspect ratio. `Split` shares the immutable resource. `SetCompositionSlotSource` publishes a new definition for the selected clip while leaving earlier revisions available through history. `Relink` updates the imported file for every occurrence of its key. The v1 document stores the PAG resource reference, its editable inputs, and their source intervals. [Template API](../include/huxerui/avkit/template.h) [Project API](../include/huxerui/avkit/project.h)

Named media inputs take precedence over defaults. The remaining slots consume selections in declaration order. Inputs can supply inspected sources or refer to media already imported by the project. A packaged music file is the default resource of an audio slot. A PAG text slot identifies a node by its stable `entity_key` and names the replacement, so separate instances can use different values. A compatible live template marks one visual slot as a camera and microphone input. Capture supplies that slot, resolves the same canvas overlays and text, and reads its subject's beauty and voice effects.

```cpp
auto scene = SceneTemplate::FromResource(resources, template_key);
TemplateInputs inputs;
inputs.SetMedia("subject", inspected_movie);
inputs.SetText("headline", "On stage");
auto project = scene.CreateProject(resources, inputs);
```

`SceneTemplate::PrepareEdit` operates on an empty project with the authored canvas size and returns a `PreparedEdit`. Preview can inspect its candidate snapshot. Commit verifies the base revision and the availability of referenced media before publishing the assembled revision. The project stores resolved clips, overlays, and transitions in format v1. [Template API](../include/huxerui/avkit/template.h) · [Project API](../include/huxerui/avkit/project.h)

### Template packages

A distributable package is a directory containing `template.json` and the relative files named by its resource entries. The v1 manifest stores the scene in entity declaration order, including parent keys, component values, transition endpoints, slots, and optional beat markers. Resource entries use the same keys referenced by authored components. PAG entries carry editable slot and font metadata. Animated masks reference ordered frame resources, and model entries reference the parameter and weight files. Package paths are relative to the selected directory and resolve within it.

`SceneTemplate::FromJson` reads the v1 manifest into a template, and `SceneTemplate::ToJson` writes it. `SceneTemplate::Register` resolves the declared files under the package directory and registers the resources, models, and full template through `ResourceInputs`. Built-in templates can be registered directly against resources already supplied by the app. Timeline assembly calls `SceneTemplate::PrepareEdit`, while recording passes the template and registered resources to `CaptureEffects`. Designer edits `SceneTemplate::scene` directly. Its component inspector uses the same type registry as the v1 manifest, with typed controls for frequently used fields. Entity labels are authoring metadata. Stable keys identify slot targets, parent links, and transition endpoints across edits. [Template API](../include/huxerui/avkit/template.h) · [Designer](../examples/designer/README.md)

Author a transition as one node with `TimeRange`, a mask, PAG, or effect program component, and an outgoing and incoming entity key assigned through `SceneDefinition::SetTransition`. Place both clips over the authored overlap. For example, a 12-second project with cuts centered at seconds 4 and 8 and 0.4-second overlaps uses clip ranges `[0, 4.2)`, `[3.8, 8.2)`, and `[7.8, 12)`. A frame script on its own root node receives the scope of the assembled template entities.

### Beat-cut templates

Add `BeatCut` to an explicit `SceneTemplate` and set `music_slot` to a named slot bound to one forward audio clip. Add `BeatLength` to the media entities on one visual track. The track's declaration order is the shot order. Each length gives a preferred count of beat intervals and whether assembly can shorten it. The soundtrack and these shots get their placement from the beat markers. Their optional `SourceTiming` constrains the available source trim.

`MusicBeats` pairs strictly increasing source presentation timestamps with the soundtrack's resource key and audio track ID. A preset applies to the slot's packaged default. To replace the song, import its audio into the project before assembling tracks, call `AssetAnalyzer::AnalyzeBeats` on that resource, and pass the selection and markers through `TemplateInputs::SetMedia` and `SetMusicBeats`. Reuse markers only with the matching source version. The same marker representation can carry manual corrections.

Assembly starts the soundtrack at the first marker in the available trim. It tries the longest allowed beat count for each shot, reducing the count by half rounded up when shortening is allowed. It keeps alternate endings so a later fixed or short shot can require a shorter earlier slot. Stills without an authored source trim may fill the assigned interval. A shot with no feasible placement rejects the candidate. The soundtrack ends at the final shot boundary. Placements use exact media timestamps, and the resulting clips store those times in the project document. Preview, undo, save, and export work with the ordinary project revision. [Template API](../include/huxerui/avkit/template.h)

A beat-cut mask, PAG, or JS transition uses the optional v1 `overlap` field. Assembly first places the shots and soundtrack on the beat grid, then extends the neighboring shots equally around the existing cut. Available source handles and neighboring transitions bound the extension. If either side has no available handle, the project keeps the hard cut. The soundtrack trim and later cut beats retain their assigned times. Each effect samples the resolved interval, and mask feather and JS parameter keyframes are remapped when the overlap changes.

### Template masks

Pack both static and animated masks as `ResourceKind::Mask`. Effects and transitions refer to them through `ResourceRef`, and multiple instances can share one resource entry. For an exposed mask parameter, select a replacement of kind `Mask`. Replacement and undo are part of project editing.

| Manifest or binding field | Meaning |
| --- | --- |
| Files and channel | A static resource contains one PNG. An animated resource contains a presentation-ordered sequence of PNGs with matching dimensions. The manifest selects grayscale or alpha, and decoded values represent coverage. `0` means uncovered and `1` means fully covered. An effect parameter controls inversion. |
| Sampling time | A sequence declares a positive `MediaTimestamp` frame interval. Regular effects sample from the time their instance becomes active and hold the final frame at the end. Looping resources take time modulo the sequence duration. Transitions map progress within the half-open overlap to the full sequence and select a frame by its interval. Preview, seek, and export use the same mapping. |
| Binding coordinates | The effect declares canvas, clip, or tracking anchor space and uses the corresponding layer layout and local transform. Template coverage is zero outside the image bounds. |

Applying a template validates mask versions, resource kinds, channels, and timing. The timeline binds the sampled pack mask by resource reference and frame index. The renderer caches the retained data image using that identity. A template can also declare a portrait segmentation dependency. Core retrieves that analysis mask by source frame. A circular window effect can multiply a circular mask resource by portrait coverage. Both inputs use the same sampler binding mechanism. [Data textures](#data-textures)

A template node declares a `BackgroundReplacement` component and one source component. Assembly stores these values in `TimelineClip::background` as a `BackgroundReplacementSpec`. Project projection attaches the corresponding components to the clip entity. Select the source with `PortraitSegmentation`, `StaticMask`, or `AnimatedMask`. The coverage system validates that each background effect has one source and publishes a frame-local `BackgroundReplacementSample` with its sampling and blend mode. A static mask's `MaskImage` selects grayscale or alpha coverage from the referenced PNG. Color and coverage use the same oriented source coordinates under `SourceCrop` and mirroring. Static and animated replacements use source-over blending. The portrait path uses the clip's blend mode. `ProjectEdit::SetBackgroundMaskResource` changes a packaged source reference while preserving the other mask settings. [Project API](../include/huxerui/avkit/project.h)

`TimelineFrame::data_inputs` includes unique static resource references for the requested frame. The compositor supplies analysis masks, depth maps, static masks, clip animations, and transition masks in slot order. The example registers 8-bit grayscale PNGs for its masks. Each renderer validates the mask format and caches the decoded R8Unorm image by catalog key. Preview and export use matching references and UV mappings. [Timeline API](../include/huxerui/avkit/timeline.h)

Assign an `AnimatedMask` to `BackgroundReplacementSpec::mask` to select a mask sequence and a per-clip `AnimationPlayback` policy. The coverage system divides the clip-local project time by the exact sequence interval and rounds down. Input preparation resolves the selected frame in the active catalog. The render plan retains the resulting coverage pixels or a GPU texture. The renderer reuses the uploaded mask when the same pixels appear again. Each frame declares its own `MaskImage` and channel. Color decodes are cached separately from coverage, and the coverage cache is scoped by catalog, resource key, and channel. The hold policy stops at the last frame and the loop policy wraps at the sequence duration. Seeking and descending project-time sampling evaluate the requested time directly. Changing a clip's source direction changes which video frame is sampled at that project time. [Timeline API](../include/huxerui/avkit/timeline.h)

## Thumbnails and waveforms

Core resolves assets and tracks from the project snapshot and samples on the source clock. The timeline maps visible intervals through each clip's trim and direction, then draws the results over the corresponding project intervals. Playback has its own `TimelineSampler`. Asset jobs use separate cursors. File thumbnails report the decoded picture PTS, and composition thumbnails report the requested local PTS on the PAG clock.

```cpp
namespace huxerui::avkit {

struct ThumbnailRequest {
    ResourceRef asset;
    std::optional<std::uint32_t> track;
    std::vector<media::MediaTimestamp> source_times;
    PixelSize size;
};
using ThumbnailImage = std::variant<Bitmap, std::shared_ptr<ExternalTexture>>;
struct Thumbnail {
    media::MediaTimestamp pts;
    ThumbnailImage image;
    PixelSize size;
};
using ThumbnailStrip = std::vector<std::optional<Thumbnail>>;

struct WaveformRequest {
    ResourceRef asset;
    std::uint32_t track;
    TimeRange source_range;
    media::MediaTimestamp bucket_interval;
};
struct WaveformPeak { float minimum, maximum; };
struct Waveform {
    media::MediaTimestamp start, bucket_interval;
    std::uint32_t channels;
    std::vector<WaveformPeak> peaks;
};

}
```

Specify the imported visual track. The sampler can group nearby video requests and return an oriented `Bitmap` or `ExternalTexture` with the frame's actual presentation PTS. Results follow request order. Empty presentation intervals in the container yield empty entries. A still image uses the same resized bitmap for each requested position. [Asset sampling API](../include/huxerui/avkit/asset_sampling.h)

Waveform buckets align to the start of the source track's presentation interval. Return complete buckets covering the requested range and clip the drawing to the clip interval. Take the minimum and maximum PCM value per channel in each bucket. `peaks` interleaves channels within each bucket. Empty presentation intervals count as silence. When zooming out, merge adjacent buckets at compatible resolutions to preserve peaks.

Cache keys include the retained catalog media record, local file metadata, track, and sampling settings. Multiple clips using the same asset can reuse images and waveform buckets. A job captures the media record at launch. The UI accepts results by request generation for each visible item and replaces affected requests after asset relinking. Scrolling or zooming can cancel requests that leave the visible area. Shared sampling continues while other consumers still need it.

## Production sessions and output

Project export uses container, video, and delivery settings. `ExportRequest::audio` controls whether to encode the evaluated project audio. The media adapter determines the pixel layout, memory location, and negotiated format for encoding.

```cpp
namespace huxerui::avkit {

enum class CodecPolicy { Auto, SoftwareOnly };
enum class StreamDelivery { AfterFinish, Direct };
struct VideoColor {
    media::ColorPrimaries primaries{media::ColorPrimaries::BT709};
    media::ColorTransfer transfer{media::ColorTransfer::BT709};
    media::ColorMatrix matrix{media::ColorMatrix::BT709};
    media::ColorRange range{media::ColorRange::Limited};
    std::uint8_t bit_depth{8};
};
struct VideoOutput {
    media::CodecId codec{media::CodecId::H264};
    std::optional<PixelSize> size;
    std::optional<media::MediaTimestamp> frame_interval;
    std::optional<std::uint32_t> bitrate;
    std::optional<media::H264Profile> h264_profile;
    std::optional<VideoColor> color;
};
struct AudioOutput {
    media::CodecId codec{media::CodecId::Aac};
    std::optional<std::uint32_t> sample_rate, bitrate;
    std::optional<media::AudioChannelLayout> channel_layout;
};
struct MovieOutput {
    media::ContainerFormat container{media::ContainerFormat::Mp4};
    media::ContainerLayout layout{media::ContainerLayout::Default};
    VideoOutput video;
    StreamDelivery delivery{StreamDelivery::AfterFinish};
    CodecPolicy codec_policy{CodecPolicy::Auto};
};
struct ExportRequest { MovieOutput output; TimeRange range; std::optional<AudioOutput> audio; };
using MovieDestination = std::variant<File, RandomAccessStream, OutputStream>;
struct StreamReceipt { std::uint64_t bytes_written; };
struct MoviePart {
    std::variant<File, FileReference, StreamReceipt> artifact;
    media::MediaTimestamp timeline_start, duration;
};
struct MovieResult { std::vector<MoviePart> parts; std::optional<Error> interruption; };
enum class WorkPhase { Preparing, Running, Paused, Draining, Publishing, Completed, Failed, Canceled };
struct WorkProgress {
    WorkPhase phase;
    media::MediaTimestamp position;
    std::optional<media::MediaTimestamp> total;
    std::uint32_t attempt;
};
using OnProgress = std::function<void(WorkProgress)>;

class MovieJob : public ResultJob<MovieResult> {
public:
    virtual WorkProgress Progress() const = 0;
};

namespace render { class RenderBackend; }

class Engine {
public:
    std::vector<EffectDescriptor> EffectTypes() const;
    AvKitResult<std::shared_ptr<Project>> CreateProject(PixelSize canvas, File asset_directory);
    AvKitResult<std::shared_ptr<Project>> OpenProject(ProjectSource source);
    AvKitResult<void> SaveProject(std::shared_ptr<const ProjectSnapshot> project, ProjectSource target);
    AvKitResult<ResourceRef> Import(Project& project, ImportSource source, ImportMode mode);
    AvKitResult<std::shared_ptr<ResultJob<ThumbnailStrip>>> StartThumbnails(
        std::shared_ptr<const ProjectSnapshot> project, ThumbnailRequest request,
        std::function<void()> wakeup = {});
    AvKitResult<std::shared_ptr<ResultJob<Waveform>>> StartWaveform(
        std::shared_ptr<const ProjectSnapshot> project, WaveformRequest request,
        std::function<void()> wakeup = {});
    AvKitResult<std::shared_ptr<MovieJob>> StartExport(std::shared_ptr<const ProjectSnapshot> project,
                                                     MovieDestination target, ExportRequest request,
                                                     std::function<void()> wakeup = {});
};
AvKitResult<std::shared_ptr<Engine>> CreateEngine(
    std::shared_ptr<render::RenderBackend> renderer);

}
```

`ResultJob` returns an empty value from `TryTakeResult` while work is pending and delivers a result or failure once. `Cancel` requests termination. Export jobs also expose progress through `MovieJob`. For regular files, stage the successfully muxed output before delivering it according to the destination's commit semantics. `AfterFinish` can also copy a muxed file to a provider or stream. `Direct` requires compatible write capabilities, and the receiver retains any prefix already written. Export requires a target frame interval or preset.

### HuxerUI entry points

The UI suite uses `Task` to bridge Core jobs and asynchronous file providers. Codec and GPU work runs on its designated execution sequence. Edit callbacks run on the caller's side. Asynchronous results from earlier project revisions retire by generation.

```cpp
#include <huxerui/media_playback.h>
#include <huxerui/task.h>

namespace huxerui::avkit {

using UiMovieDestination = std::variant<File, FileReference, RandomAccessStream, OutputStream, AsyncOutputStream>;

class EditSession {
public:
    AvKitResult<void> ApplyProject(std::shared_ptr<const ProjectSnapshot> project);
    AvKitResult<void> Play();
    AvKitResult<void> Pause();
    AvKitResult<void> Seek(media::MediaTimestamp position);
    media::PlaybackSnapshot Playback() const;
    std::shared_ptr<ExternalTexture> PreviewTexture() const;
};

AvKitResult<std::shared_ptr<EditSession>> OpenEditorPreview(Engine& engine,
                                                          std::shared_ptr<const ProjectSnapshot> project);
Task<AvKitResult<ResourceRef>> ImportAsync(Engine& engine, std::shared_ptr<Project> project,
                                      ImportSource source, ImportMode mode);
Task<AvKitResult<std::shared_ptr<Project>>> OpenProjectAsync(Engine& engine, ProjectSource source);
Task<AvKitResult<void>> SaveProjectAsync(Engine& engine, std::shared_ptr<const ProjectSnapshot> project,
                                       ProjectSource target);
Task<AvKitResult<ThumbnailStrip>> LoadThumbnailsAsync(
    Engine& engine, std::shared_ptr<const ProjectSnapshot> project, ThumbnailRequest request);
Task<AvKitResult<Waveform>> LoadWaveformAsync(
    Engine& engine, std::shared_ptr<const ProjectSnapshot> project, WaveformRequest request);
Task<AvKitResult<MovieResult>> ExportAsync(Engine& engine, std::shared_ptr<const ProjectSnapshot> project,
                                         UiMovieDestination target, ExportRequest request, OnProgress progress = {});

}
```

## Media timing, DSP, and finalization

### Recording clock and audio

Camera owns the microphone reader and the recording clock. It writes H.264 video and, when a microphone is supplied, AAC-LC audio to MP4. The synchronous frame callback supplies the processed picture. The PCM processor preserves `PcmTiming::CaptureTime` and the sample count so Camera can match audio to video. Changing the AudioCapture processor factory restarts capture. Live parameter changes use the current processor instance at block boundaries. [Camera recording contract](https://github.com/HuxerUI/Lib-Camera/blob/e20e2fa7a26fdc59ff31f1c50fce641427cbc233/include/huxerui/camera.h#L508-L542) · [AudioCapture PCM contract](https://github.com/HuxerUI/Lib-AudioCapture/blob/94a5962c56ba1adbb6bebb1ab4bceb1e090627bc/include/huxerui/audiocapture.h#L112-L148)

In project editing, sample audio clips and music at project time before applying voice effects, gain, and envelopes. The sidechain feeds the voice envelope into background music attenuation, with the connection stored explicitly in the project. Speed changes and reverse playback use the project-time mapping. Offline loudness processing can analyze audio before applying gain. Audio blocks advance continuously by output sample count, with drift correction where supported.

Camera handles pause, resume, and the shared audio and video cutoff at stop. The UI awaits the recording task while Camera finalizes the file and propagates any recording error. [Camera recording contract](https://github.com/HuxerUI/Lib-Camera/blob/e20e2fa7a26fdc59ff31f1c50fce641427cbc233/include/huxerui/camera.h#L508-L542)

### File decoding, preview, and export

Map each asset to source time using the track's presentation interval. `MediaDemuxer` supplies compressed packets by sample description. Seeking selects an independently decodable point, decodes through preroll, and selects frames by PTS. Clips reading different positions in the same asset concurrently use separate cursors. An edit or seek advances the generation, and display and playback discard stale results. Audio DSP and temporal visual effects preroll from a fixed interval or a verifiable state. [Lib-Media demuxing and seeking](../../Lib-Media/docs/media-container.md#read-and-seek)

Preview selects the due image using the PCM position confirmed by the playback device. Use a monotonic clock when there is no audio track. Publish successive frames to an `ExternalTexture` of a fixed logical size. Offline export uses its own world and samples at a controlled frame rate and sample count. The job scheduler handles backpressure. Hand off render output according to the encoder's capabilities. For Lib-Media's `MakeVideoFrame`, serialize publication and snapshot acquisition to pair the correct frame with its time. [Lib-Media playback](../../Lib-Media/include/huxerui/media_playback.h#L220-L266) · [Texture to encoder frame](../../Lib-Media/include/huxerui/media_codec.h#L1074-L1095)

The muxer gets track descriptions and parameter sets from encoder format events. Use `ValidateOutput` to check destination capabilities. When `TryWrite` asks for a packet on a specific track, retain the original packet, advance that track, and retry. A regular MP4 can supply audio priming and padding in `EndTrack`. Choose fMP4 according to the edit intervals known at open time and the available capabilities. Encoded packets carry PTS, DTS, and duration. Publish the output after `Finish`. [Lib-Media muxing and finalization](../../Lib-Media/docs/media-container.md#write-and-finish)

## EntityX runtime and extensions

The project snapshot owns its media catalog, `TimelineTrack` entries, and `TimelineClip` entries. Clips carry stable IDs, authored ranges, resource keys, and edit parameters. The timeline projects each new revision into an EntityX scene. The workbench frame processor uses the same overlay projection as the editor. Components can be ordinary C++ structs, including types defined by an application. The entity manager and its entities belong to one execution sequence. ECS entities are session-local and project I/O continues to use stable project identifiers. [Scene API](../include/huxerui/avkit/scene.h) · [Scene components](../include/huxerui/avkit/component.h) · [EntityX 1.3.0](https://github.com/alecthomas/entityx/tree/1.3.0)

Create scene entities with `RenderScene::CreateEntity()`. It attaches `EntityProperties` with an optional name and an enabled state that defaults to true. A native EntityX clone of an AVKit entity retains its `EntityProperties` when copying components. A disabled entity remains available for lookup and editing. Change `EntityProperties::enabled` before evaluating the next full video frame or audio block. Built-in systems skip its content, including attached overlays and its linked audio. A disabled transition makes a hard cut at the end of its overlap. If one side is disabled, the other side plays on its own interval. These properties belong to the running scene. [Scene API](../include/huxerui/avkit/scene.h)

`avkit/component.h` groups AVKit's ECS declarations by ownership. Applications can attach public layer and source inputs to their entities. Extension systems can read public scene state and layer results on the owning sequence. These include `SceneFrameContext`, `SpatialParent`, and the evaluated clip and overlay clocks. Use `RenderScene::SetSpatialParent` to edit the parent relationship. Implementation components such as transition links, prepared depth, and evaluation requests live in `huxerui::avkit::detail`. Rendering values such as `PagLayerSample` remain public for callers that build render nodes directly.

Project, timeline, and PAG headers share the component declarations. A drawable overlay attaches its content as `StillImageSource` or `PagOverlay`. Static clips use the same `StillImageSource` and take their display dimensions from the catalog's imported media metadata. An optional `TimeRange` gates it on the scene clock, or on the owning clip's local project clock when the layer has `ClipAttachment`. A layer without a range follows its selected clock from zero. Spatial parenting, tracking, and depth are independent components. `avkit/types.h` supplies the stable IDs, intervals, and affine mapping shared with the render API.

`Transform2D` places a unit layer in its parent's coordinates using position, scale, rotation, and pivot. The tracking system writes the computed local `Affine2D` on its anchor entities. The spatial system resolves the same parent chain for the picture and its depth registration. When preview requests editor geometry, it measures the instance layout separately in output canvas pixels. A paused gesture supplies a stable project ID. The timeline resolves it to an entity and runs spatial compilation with a temporary entity transform against retained inputs. `Transform3D` describes a parent-relative placement using an XYZW unit quaternion.

Project projection attaches `TimeRange` to each clip on the project clock. A static clip uses `StillImageSource` and its project interval. A timed file clip attaches `SourceTiming` for the source trim and playback direction, and `MediaSource` for the resource and selected tracks. The timing stage derives `EffectiveClipRange` from the project interval and current transition links. It publishes the active clip's local time in `ClipLocalTime`. The video source system maps the project timestamp to a source boundary through `SourceTiming`, resolves the selected asset and track, and invalidates the cursor and analysis state when its source changes. The preroll stage uses the same ranges to choose the next two useful entries.

The decoder service owns the bounded workers, cursor handoff, and per-clip fallback. Main-track and picture-in-picture clips borrow their decoded `VideoFrame` through the internal `VideoFrameRef` component during evaluation. The picture's PTS can precede the requested source time when it covers that time. If the render device cannot share the hardware picture, the decoder retries through the software provider at the rejected picture's PTS. The decoder service retains the prepared texture or fitted pixels for paused spatial recompilation until the next sample or seek. It removes the borrowed frame component when evaluation ends. Spatial compilation resolves static pictures directly from the scene's decoded resource cache, and each published node retains the storage it draws.

The clip sampling system derives the read-only `ClipSourceMapping` from crop, fit, and the prepared picture's UV mapping. Extensions can attach `SourceGeometryRequired` to request that mapping on an active video clip without a crop or mask. Applications can opt into source-aspect fitting for picture-in-picture, which uses the same frame geometry in preview and export. The tracking system resolves sticker anchors. The coverage system writes sampled mask and depth components after submitting all visible jobs on their respective sessions. The bound device validates GPU analysis results before they enter the render tree. Preview omits an incompatible result on the affected clip, while offline export reports a diagnostic.

The camera adapter attaches the current imported `render::Texture` to one camera entity. `CameraFrameGeometry` carries crop, orientation, and mirroring, and the camera layout system fits the frame to the target. Each timeline video or still image clip has its own entity and uses `ClipLocalTime` to determine participation. Capture and editing share overlay timing, the decoded image cache, and PAG sampling. The timing system writes `LayerLocalTime` on active overlays, and the PAG system retains an evaluated `PagLayerSample` with the authored extent for canvas-fitted text. Attached artwork is skipped if its owning clip or required tracking anchor has retired.

An external producer can attach `render::Texture` or `render::ImagePixels` to supply the visible picture at the layer's resolved time and placement. Texture takes precedence when both components are present. An explicit `render::SourceSampling` maps the supplied input. By default a clip's crop and mirror operate in its oriented source coordinates. Audio and analysis continue to use the clip's media source. Built-in timeline sampling leaves external picture components in place across evaluation and seek. Removing both overrides restores the authored video or still picture on the next spatial compilation.

`RenderScene` schedules built-in and application systems together. The built-in registration functions live in `src/ecs/system`. Timeline and capture sessions supply frame inputs and evaluate their scenes through the same entry point. The timeline video source owns decode cursors and preroll workers. Seeking or retiring a cursor publishes a clip-scoped `VideoSourceInvalidatedEvent`, which the tracking and coverage systems use to retire analysis state. Those systems derive their requirements from the clip's background and sticker components. AVKit event types use the `Event` suffix. [Scene events](../src/ecs/scene_events.h) · [Timeline video source](../src/media/timeline_video_source.cpp) · [Built-in system registration](../src/ecs/system/scene_systems.cpp)

Source sampling runs before the default extension stage. Layer geometry, analysis, and overlay sampling then consume changes such as crop and PAG replacements on that same frame. Use `RegisterSystemAt` with `BeforeSampling` to change clip timing before sources are selected, or with `BeforeCompile` to consume or adjust resolved layer data. Each stage runs in registration order. [RenderScene API](../include/huxerui/avkit/scene.h)

Each EntityX world has one scene-owned root entity. Its `SceneFrameContext` supplies the exact media timestamp and target geometry. Built-in systems borrow the scene’s read-only catalog on its owning sequence. AVKit installs a private provider component when the inputs contain model declarations. The timeline adapter attaches its decode and analysis options for the duration of the update. The capture adapter supplies its camera frame directly on the camera entity. Timeline services share the root for the lifetime of that scene. Built-in systems query these components in their updates and own only their persistent state. [Scene evaluation](../src/ecs/scene_evaluation.h)

Timeline audio publishes an `AudioBlockEvaluation` on the root. A third-party system can read it in `BeforeAudio` and attach a `LivePcmInput` to its own entity for mixing. Match the current block's timestamp, sample count, and format. Replace the input for each block or remove it when the producer has no PCM to contribute. The recording adapter processes microphone PCM through AudioCapture's `PcmProcessor` and preserves capture timing. [Audio system](../src/ecs/system/audio_system.cpp)

The spatial system borrows the current picture from the timeline video source and resolves still pixels from the scene resource cache. It combines those inputs and external pictures with `LayerCompositing` to build a full-canvas `CompositeNode` in `RenderPlan`. Camera and shared decoder textures use `TextureNode`. Decoded still images and fitted software video frames use `ImageNode` with retained `ImagePixels`. PAG compositions use `PagNode`. Background replacement and depth occlusion are separate operations on their corresponding inputs. `TransitionLink` supplies the scene relationships for the two sides. Each transition node owns two canvas-sized composites, including their attached artwork, and its evaluated mask or PAG sample. The renderer lowers the typed tree to GPU passes, uploads retained CPU inputs, and batches compatible adjacent PAG nodes at the target size in compositing order. [Render API](../include/huxerui/avkit/render.h) · [Timeline API](../include/huxerui/avkit/timeline.h)

Pass a `SceneModule` in the `module` field of the timeline sampling, preview, or export options. AVKit calls it for each new projected scene before evaluation. Register one EntityX system per concrete type. Query `SceneFrameContext` for exact media time during an update. An explicitly supplied positive `continuous_step` is passed to video systems in seconds as EntityX `TimeDelta`. Random-access evaluations, spatial recompilation, and separate audio or preroll stages receive zero delta. `RenderScene::Root()` exposes the root for scene-wide extension components, and `RenderScene::Frame()` reads its frame context. Components share EntityX's pool of 64 registered types across scenes in a process. Each scene owns its data on one execution sequence. AVKit makes upstream family ID allocation atomic so preview, capture, and export can register types on different sequences. [EntityX build integration](../cmake/AVKitEntityX.cmake)

### JavaScript evaluation

Register an ES module with `ResourceInputs::RegisterScript` from a file or bundled raw asset, or register `ScriptData` directly. In a live scene, attach a `Script` of kind `Frame` to an entity. A template declares a frame script on a root node. Authored node keys initialize `EntityProperties::name` during projection. A template script can query the entities assembled by its own application, using stable edit targets to restore that scope on project reopen. Project documents keep format `v1` and retain the source of registered scripts. [Resources](../include/huxerui/avkit/resources.h) · [Edit templates](../include/huxerui/avkit/template.h)

`ScriptSystem` runs before spatial compilation, including paused recomposition. A frame module can export `onInit(ctx)` to register event callbacks and `onUpdate(ctx)` for frame logic. AVKit calls `onInit` once for each fresh script context. Matching events are delivered in emission order before `onUpdate`. Callbacks for the same event run in registration order. The built-in `TransitionSampleEvent` exposes `transitionEntity`, the two clip entities (`from` and `to`), `sceneTime`, and normalized `progress`. Seeking directly into the overlap samples the event at that time.

`ctx.scriptEntity` is the entity that owns the `Script` component. `ctx.sceneTime` carries the exact project or capture time as `{ ticks, timescale }`, with decimal string ticks. `ctx.localSeconds` uses the script owner's local clock when it has one and the scene clock otherwise. `ctx.params` contains scalar parameters sampled on that local clock.

`ctx.ecs.find(name)` resolves a nonempty `EntityProperties.name` within the scope. `findById({clipId})` and `findById({instanceId})` accept decimal ID strings. `query({all: [...]})` filters actual entities by the named components. `get` returns a component's readable data, `patch` changes an existing component, and `assign` attaches a supported missing component. The built-in bindings include `Transform2D`, `LayerCompositing.opacity`, writable `EntityProperties.enabled`, and read-only `EntityProperties.name`. Frame writes affect the ECS values that spatial compilation reads and are restored after the render tree is built. An `onUpdate` write to `enabled` controls composition of the current frame after source sampling. Audio mixing uses the enabled state in its audio evaluation. Each invocation uses a fresh, bounded QuickJS context with no host file or network APIs. A failed invocation restores its own writes. [Script component](../include/huxerui/avkit/component.h)

Each scene owns a `JsBindingRegistry` for its ECS, event, and utility bindings. Include `js_binding.h` in an extension that registers a component, event, or utility. Exposed component fields are read-write by default. Pass `ScriptAccess::ReadOnly` for a field that only supports reading. The generated binding calls the component's `bool Validate() const` when present, after converting the fields and before writing the completed value. Assignment requires an explicit opt-in and uses the component's default values for omitted fields. Event bindings use the same member declarations to copy payloads for JavaScript callbacks. [JS binding API](../include/huxerui/avkit/js_binding.h)

```cpp
struct Glow {
    float amount{};

    bool Validate() const noexcept {
        return amount >= 0.0F && amount <= 1.0F;
    }
};

void InstallGlow(huxerui::avkit::RenderScene& scene) {
    using namespace huxerui::avkit;
    scene.JsBindings().RegisterComponent<Glow>(
        "Glow",
        {.allow_assign = true},
        ScriptField("amount", &Glow::amount));
}
```

Set the same `SceneModule` on preview and export to register the same extensions. A system scheduled in `BeforeSpatial` after the built-in script system can consume the frame's component writes. Register a typed native function with `RegisterFunction(group, name, function)` to expose it under `ctx[group][name]`. Functions are synchronous and should derive their results from their arguments. The built-in `ctx.math.smoothstep(minimum, maximum, value)` uses this path. Registration closes when evaluation starts.

```cpp
struct BeatEvent {
    entityx::Entity subject;
    float strength;
};

void InstallBeatEvent(huxerui::avkit::RenderScene& scene) {
    using namespace huxerui::avkit;
    scene.JsBindings().RegisterEvent<BeatEvent>(
        "BeatEvent", {.subjects = {&BeatEvent::subject}},
        ScriptField("subject", &BeatEvent::subject),
        ScriptField("strength", &BeatEvent::strength));
}
```

A native system emits `events.emit<BeatEvent>(BeatEvent{entity, strength})` during the video evaluation stages through `ResolveVisuals`. In `onInit`, call `ctx.ecs.subscribe("BeatEvent", callback)`. The callback receives the frame context and an event payload whose `kind` matches the registered name. A targeted event is delivered only when at least one of its declared subjects is visible to the script. An empty subject list broadcasts within the scene. Produce events from the current media time for consistent playback, seek, and export. Paused spatial recompilation registers callbacks in a fresh context and reuses the retained events for that frame. Repeating a visual stage replaces the events from that stage.

```js
export function onInit(ctx) {
  ctx.ecs.subscribe("TransitionSampleEvent", (frame, event) => {
    const title = frame.ecs.find("title")
    if (title) frame.ecs.patch(title, "LayerCompositing", { opacity: 1 - event.progress })
  })
}

export function onTransition(ctx) {
  const p = ctx.math.smoothstep(0, 1, ctx.transition.progress)
  return {
    progress: p,
    from: { transform: { rotationDegrees: 8 * p } },
    params: { softness: 0.08 },
  }
}
```

Use this module with a `ProgramTransition` whose `RenderEffect` refers to `builtin/wipe`. A `ProgramTransition` with only a `Script` uses `builtin/crossfade` by default. The ECS places the program, script, `TimeRange`, and `TransitionLink` on the transition entity. `ctx.transition.progress` is the linear overlap progress and `ctx.params` contains program defaults with the sampled effect parameters and any additional script controls. `onTransition` may override the visual progress, each side's `Transform2D` and opacity, and declared program parameters for the current frame. The program key is fixed for the instance. Resizing the overlap retimes the local keys and preserves the transition ID. Each side is a canvas-sized composition containing the clip and its attached overlays. A failed script or unavailable program uses a linear crossfade. Project transitions choose one of `MaskTransition`, `PagTransition`, or `ProgramTransition`. The optional controller belongs to `ProgramTransition`.

### GPU effect programs

`ShaderData` holds one compiled graphics program and the names of its samplers and scalar uniforms. The same shader can be referenced from any pass with compatible slots. `EffectProgramData` connects named pictures and resources to an ordered series of passes, maps program parameters to uniforms, and selects the output pass. A program accepts `source` for a filter or `from` and `to` for a transition. A pass can sample another pass's output, an image resource, or a frame from a mask sequence. Passes run on the compositor's GPU at the composition extent, with normalized UV and premultiplied RGBA output. AVKit samples the inputs and parameters in ECS, creates an `EffectNode`, and resolves shaders while lowering the render tree for bgfx. A missing backend binary leaves the original filter input visible or falls back to a linear transition.

A built-in program needs no resource declarations. The Preview example uses `builtin/crossfade`, `builtin/wipe`, and `builtin/page-turn` with JavaScript. Page-turn combines a cylindrical fold, a shadow over the incoming picture, and an over pass. Use `ProjectEdit::AddEffect` to add a picture filter such as `builtin/color`. The clip entity carries an `EffectStack`, and its active entries run in list order before attached overlays are composited. Each entry retains a stable project identity, a local interval, and a parameter time offset that preserves keyframe phase after splitting. Attach a stack to the scene root to process the composited canvas. Ordinary pan, zoom, and rotation use `ProjectEdit::SetTransformAnimation` on the clip, which evaluates geometry through the spatial system. Shader-based distortion can be applied to the same clip as a filter. Both use clip-local project time, including during seeks and reversed source playback.

```cpp
edit.SetTransition(from, to, overlap,
                   {RenderEffect{{"builtin/page-turn"}}, Script{{"effects/page-turn.js"}, ScriptKind::Transition}});
edit.AddEffect(to, {}, RenderEffect{{"builtin/color"}, {{"saturation", 0.7F}}});
edit.SetTransformAnimation(to, {{
    {{0, 1}, Transform2D{}},
    {{2, 1}, Transform2D{{-0.05F, -0.05F}, {1.1F, 1.1F}}}
}});
```

#### Built-in programs and passes

Use a built-in program key directly in `RenderEffect::program`. Use a built-in pass key in `EffectProgramData::Pass::shader` to assemble your own program. Both run on the GPU using code shipped with AVKit. Template authors can register the program JSON alone and optionally add JavaScript to animate the declared parameters.

Built-in programs are ordinary `EffectProgramData` entries in `kPrograms`. The sibling `kShaders` table declares the built-in pass interfaces and their texture and uniform slots. Each pass names its shader key. Built-in keys resolve through those tables. Custom program and shader keys resolve through the resource catalog after registration with `ResourceInputs`. The bgfx backend submits built-in operations using `avkit_fs_effect.sc` and uses the active target binary for a custom shader. [Built-in registry](../src/project/effect_resources.cpp) · [Built-in GPU operations](../src/render/bgfx/shaders/avkit_fs_effect.sc)

A pass is one render step for the current frame. It reads pictures through its named texture slots, applies the selected operation using the available scalar values, and writes one picture. In a color-then-blur program, the color pass reads the clip's picture and writes `graded`. The blur pass uses `graded` as its `source` and writes `softened`. Only `softened` is selected as the program output. Both steps run when composing the same frame at the same timestamp.

| Program key | Picture inputs | Parameters and defaults |
| --- | --- | --- |
| `builtin/crossfade` | `from`, `to` | The current transition progress drives the mix. |
| `builtin/wipe` | `from`, `to` | `angleDegrees: 0`, `softness: 0`. |
| `builtin/page-turn` | `from`, `to` | `curl: -1` follows transition progress, `shadow: 0.35`. |
| `builtin/whip-pan` | `from`, `to` | `direction: 1` moves right. A negative value moves left. `blur: 0.12` sets the maximum shutter radius as a fraction of canvas width. |
| `builtin/color` | `source` | `exposure: 0` in stops, `saturation: 1` at the source level. |
| `builtin/blur` | `source` | `radius: 0.01` in normalized UV units. |

The following keys are recognized in the current program graph. Each input name is a slot on that pass. The parameter names are mapped to program parameters in the pass's `parameters` object. Program defaults apply when the caller omits an instance value. A pass parameter with no mapping receives zero, so explicitly map values such as `saturation: 1` for unchanged saturation or `curl: -1` to follow progress.

| Pass key | Input slots | Parameters and behavior |
| --- | --- | --- |
| `builtin/shader/crossfade` | `from`, `to` | Mixes the pictures with transition progress. |
| `builtin/shader/wipe` | `from`, `to` | `angleDegrees` sets the sweep direction, `softness` sets the edge's half-width in normalized sweep coordinates. Progress moves the edge. |
| `builtin/shader/color` | `source` | `exposure` scales brightness by powers of two. `saturation` uses `0` for grayscale and `1` for the source level. |
| `builtin/shader/blur` | `source` | `radius` is the normalized UV offset of the blur taps. `0` keeps the source sample. |
| `builtin/shader/lut` | `source`, `lut` | `strength` blends the result over `[0, 1]`. `size` is the LUT cube edge length, an integer of at least two. Supply an opaque `N² × N` image with horizontal blue slices. Red runs along X and green along Y within each slice. |
| `builtin/shader/mask` | `from`, `to`, `mask` | The mask's red channel selects `to` at coverage `0.5` and above. `feather` softens that threshold. Use `invert: 1` to reverse coverage. A registered mask sequence advances with transition progress. |
| `builtin/shader/over` | `background`, `foreground` | Composites the premultiplied foreground over the background. |
| `builtin/shader/copy` | `source` | Passes through the sampled picture. |
| `builtin/shader/whip-pan` | `from`, `to` | Sweeps both inputs through one horizontal seam. `direction` sets the sign of travel. The `blur` radius is clamped to `[0, 0.28]` and follows sweep velocity, reaching zero at the endpoints. |
| `builtin/shader/page` | `source` | Draws the curled outgoing page. `curl` is the turn amount in `[0, 1]`. Map a negative value to use current transition progress. |
| `builtin/shader/shadow` | `background`, `caster` | Uses the caster alpha to shade the incoming picture. `shadow` sets the strength in `[0, 1]`. `curl` has the same interpretation as in `page`. |

In the example below, `blurRadius` is a control on the whole program with a default of `0.005`. The blur pass maps that control into its `radius` uniform with `"radius": "blurRadius"`. An instance overrides `blurRadius`, or adds keyframes to it, through `RenderEffect::parameters`. A pass can share that control with other passes by mapping the same name. Register the program with `EffectProgramData::Load`, then reference its registered key through `RenderEffect`.

```json
{
  "inputs": ["source"],
  "parameters": {"saturation": 0.65, "blurRadius": 0.005},
  "passes": [
    {
      "id": "graded",
      "shader": "builtin/shader/color",
      "inputs": {"source": "source"},
      "parameters": {"saturation": "saturation"}
    },
    {
      "id": "softened",
      "shader": "builtin/shader/blur",
      "inputs": {"source": "graded"},
      "parameters": {"radius": "blurRadius"}
    }
  ],
  "output": "softened"
}
```

Program v1 permits up to eight ordered passes. Each pass can bind up to four texture inputs and sixteen scalar uniforms. Connections refer to a top-level picture input, a registered image or mask sequence declared in `resources`, or an earlier pass output. The declared `output` names the pass whose picture the compositor uses.

#### Custom shaders

Use the `shaderc` from the AVKit bgfx build. Author a fragment stage using `avkit_effect.sh`, `avkitSample0` through `avkitSample3`, and `u_effect_params` in binding order. The default vertex stage emits `v_texcoord0`. Supply an optional vertex stage with the same varying interface and fullscreen geometry. The packer places all requested target binaries in one self-contained file.

```sh
python3 tools/pack_shader.py --shaderc "$SHADERC" --bgfx "$BGFX_SOURCE" \
  --target metal-macos --target gles-android --fragment tint.sc \
  --inputs source --parameters strength --output tint.avshader
```

The program resource binds the shader's slots by name. For example:

```json
{
  "inputs": ["source"],
  "parameters": {"amount": 0.6},
  "passes": [{
    "id": "result",
    "shader": "effects/tint-shader",
    "inputs": {"source": "source"},
    "parameters": {"strength": "amount"}
  }],
  "output": "result"
}
```

```cpp
ResourceInputs resources;
resources.RegisterResource({"effects/tint-shader"}, ShaderData::Load(shaderFile));
resources.RegisterResource({"effects/tint"}, EffectProgramData::Load(programFile));
edit.RegisterResources(resources);
edit.AddEffect(clip, {}, RenderEffect{{"effects/tint"}, {{"amount", 0.8F}}});
```

In template v1 JSON, declare the files with kinds `shader` and `effect-program`. Add `RenderEffect` to a transition entity and `EffectStack` to a visual media entity. A transition may also carry `Script`, and a media entity may also carry `TransformAnimation2D`. An effect stack contains an ordered `entries` array. Each entry has an `effect` program and optional `range` and `offset`. Template assembly assigns a new project instance ID to each entry. Project v1 retains shader binaries, program definitions, and per-instance keyframes on save.

#### Clip motion

`TransformAnimation2D` stores a clip-local curve and an optional sampling offset after a split. Use `EaseIn`, `EaseOut`, or `EaseInOut` for a slow setup, quick push, and smooth settle. The curve can animate translation, scale, and rotation together. `scale_anchor` uses normalized canvas coordinates. Set it to `{0.5F, 0.5F}` for a centered zoom. With `cover_canvas`, spatial evaluation adjusts the affine result to cover the composition, and the clip samples its source in cover mode.

A beat-cut template can assign `BeatMotion` alongside `BeatLength` on a visual entity. Template preparation applies the final clip overlap, maps the selected soundtrack's markers to project time, and writes ordinary editable transform keys. Changing the soundtrack and its markers changes the generated motion timing. Authored transform animation and generated beat motion are alternative inputs on a template shot.

For person follow, call `AssetAnalyzer::AnalyzeLandmarks` on a worker with a body-and-hand model pack configured in the project resources. The request names an imported video resource, its track, and a half-open source interval. The independent video cursor feeds the existing tracker in source presentation order and retains the resulting observations in an immutable `LandmarkTrack`. Reuse that track to select another person or adjust framing. Call `BuildPersonMotion` with the track, the target clip, and a subject selected in oriented source coordinates at a project timestamp. The curve holds the last confirmed framing during missing observations, resumes after repeated observations of that identity, and maps source samples to clip-local project time. Commit the returned curve with `ProjectEdit::SetTransformAnimation`. Preview, seek, reversed source playback, and export evaluate the committed curve using the same time mapping. [Asset analysis API](../include/huxerui/avkit/asset_analysis.h) · [Body model pack](../models/mediapipe/body-hand/README.md)

```cpp
#include <huxerui/avkit/component.h>
#include <huxerui/avkit/scene.h>

using namespace huxerui::avkit;

struct Drift { float units_per_second; };

class DriftSystem final : public entityx::System<DriftSystem> {
public:
    void update(entityx::EntityManager& entities, entityx::EventManager&, entityx::TimeDelta) override {
        entities.each<SceneFrameContext>([&](entityx::Entity, const SceneFrameContext& frame) {
            const auto seconds = double(frame.time.ticks) / frame.time.timescale;
            entities.each<Drift, Transform2D>([&](entityx::Entity, const Drift& drift, Transform2D& local) {
                local.translation.x = static_cast<float>(drift.units_per_second * seconds);
            });
        });
    }
};

void InstallMotion(RenderScene& scene) {
    scene.Entities().each<ClipId>([](entityx::Entity entity, const ClipId&) {
        entity.assign<Drift>(0.02F);
    });
    scene.RegisterSystem<DriftSystem>();
}
```

`RenderScene::SetSpatialParent` validates live entities and rejects cycles. `Destroy` detaches direct spatial children and keeps them live. Track membership and compositing order retain their own semantics. Paused transform edits compile against the retained sampled components, and audio mixing continues to sample its own PCM intervals. Seeking retires obsolete decode and analysis work. GPU executors release submitted surfaces according to the backend's completion rules.

### Linked audio and voice processing

When a video clip owns linked original audio, the timeline selects both tracks in the same `MediaSource` on that clip's entity. The audio selection records the track and its offset relative to the video's source trim. `TimeRange` and `SourceTiming` supply the shared project interval, trim, and playback direction. Independent audio uses `MediaSource` with just an audio selection and zero offset. The audio system reads `AudioMix` and any `VoiceEffect` for each PCM block during preview and export. Extensions can adjust parameters in `BeforeAudio` and read the completed block in `Audio`. Decoder cursors and reverse audio windows belong to the media source service and are keyed by entity. Reverse windows start on a grid anchored to the trim so playback and seek decode the same source interval.

`ProjectEdit::SetVoiceEffect` accepts the owner of linked audio or an independent audio clip. The project stores the optional effect on the owner. The editable audio record keeps its existing identifier and remains hidden while linked. Detaching it transfers the effect to the independent audio clip. Preview and offline export sample the same mixer. The robot effect uses the clip-local output sample index and preserves the exact sample count. [Project API](../include/huxerui/avkit/project.h) · [Audio system](../src/ecs/system/audio_system.cpp)

## Vision analysis and tracking anchors

Core schedules analysis according to the current scene's required capabilities. Beauty effects, stickers, and virtual characters can share facial landmarks from the same source. Body pose estimation and portrait segmentation can use separate models. Models run on the analysis sequence and queue results for the owning world to accept. Rendering derives anchors and effect parameters from matched results. [External inference providers](#external-inference-providers)

**Describe submission mode and temporal context separately.** A single-image model can run asynchronously on a worker thread. Trackers and recurrent models can accept frames individually and depend on previous state. Other models require an explicit window of frames before and after the target. The model description declares the sampling interval, history and lookahead lengths, whether it is stateful, and whether it can handle input gaps. MediaPipe's live stream mode uses asynchronous callbacks. VideoPose3D illustrates a temporal model that consumes a sequence of body landmarks across frames. [MediaPipe Face Landmarker](https://developers.google.com/edge/mediapipe/solutions/vision/face_landmarker?tab=Python) · [VideoPose3D](https://github.com/facebookresearch/VideoPose3D)

```cpp
namespace huxerui::avkit::analysis {

struct FrameKey {
    std::uint64_t source, generation, sequence;
    media::MediaTimestamp pts;
    bool operator==(const FrameKey&) const = default;
};
struct AnalysisWindow {
    std::uint32_t past_frames{}, future_frames{};
    std::optional<media::MediaTimestamp> sample_interval;
    bool stateful{}, accepts_gaps{};
};
struct Landmark {
    std::string name;
    Point position;
    std::optional<float> confidence;
};
enum class TrackedSubject { Face, Body, Hand };
struct SubjectLandmarks {
    std::uint64_t subject_id;
    TrackedSubject subject;
    std::vector<Landmark> points;
};
template<class T> struct AnalysisResult {
    FrameKey target;
    AvKitResult<std::optional<T>> result;
};
using LandmarkResult = AnalysisResult<std::vector<SubjectLandmarks>>;

}
```

The analysis service submits leased input frames through a bounded queue. A result's `target` identifies the analyzed source frame, with `pts` in source media time. Core assigns source instances and frame sequence numbers. Two clips using the same resource key each have their own sampling instance. An absent result is pending. Success with an empty `optional` means the target was skipped. A result containing an empty landmark subject list means detection found no subjects. `AvKitResult` carries the reason for a failure. The result cache is keyed by analysis job and target frame. Model versions, parameters, and model subject IDs are scoped to their analysis session.

A source switch, seek, input geometry change, or model change assigns a new generation to the affected source and retires its previous state. Late results from retired generations are handled only to release resources. Results in the current generation can arrive out of order. Live tracking state advances forward only, and exact sampling looks up results by frame identifier.

| Use case | Sampling rules |
| --- | --- |
| Live preview and recording | Prefer the matching frame result within the latency budget. Stickers that permit approximation can use an unexpired anchor from the same source, generation, and subject, at or before the target frame, or predict from it over a short interval. Models that require consecutive samples reset and preroll across gaps according to their contract. Effects that need future frames use bounded frame buffering or declare a live alternative. With buffering, synchronize audio and video by original capture time and deliver the same composite to preview and recording. |
| File seeking, reverse playback, and offline export | Prepare the required window for the target frame. Preroll stateful analysis forward in source presentation order or restore a verified checkpoint. Reverse playback reads the corresponding results in project time. Export waits for the requested target-frame result and handles missing samples at file boundaries according to the model definition. |
| Still photos | Run detection again on pixels decoded from the separate JPEG. Models that depend on video state use their declared single-image path or return a capability result. |

Live camera effects must deliver the matching image within the synchronous frame callback. A template that requires future frames can be applied in the timeline after capture. [Camera frame processing callback](https://github.com/HuxerUI/Lib-Camera/blob/e20e2fa7a26fdc59ff31f1c50fce641427cbc233/include/huxerui/camera.h#L222-L240)

Analysis landmarks use normalized coordinates within the valid source image after orientation correction and before display mirroring, with a top-left origin. Undo model-input scaling, padding, and cropping when mapping landmarks into that space. Core computes final coordinates in the actual render order for mirroring, project cropping, picture-in-picture, and warping. 2D anchor points, expressions, skeletal poses, masks, and depth share the frame identifier. [Data textures](#data-textures) · [Camera frame geometry](https://github.com/HuxerUI/Lib-Camera/blob/e20e2fa7a26fdc59ff31f1c50fce641427cbc233/include/huxerui/camera.h#L201-L219)

**Stickers are children of their anchors.** On the timeline, `FollowLandmarks` is the sticker's spatial following component. `ClipAttachment` supplies the source clip and its active interval. The authored `TrackingAnchor` selects a body part and semantic landmark names on the tracked person. Left and right are from the subject's perspective. A single point drives position, and local offset and size are evaluated in the owning image's normalized layout. With two points, the first point is the origin, the line between them is the horizontal axis, and their pixel distance is the local unit of length. Glasses can use the centers of both eyes. Treat missing, expired, or coincident points as tracking loss. Animation keyframes and JS update the sticker's local transform relative to the anchor.

### Cross-model person association

Core maintains person tracks per source and generation. A model uses `subject_id` to track within its own analysis session. `PersonTrackId` associates body parts within one generation of a source. Each part references an immutable landmark result and records its actual observation frame for checking the sampling interval and freshness.

```cpp
namespace huxerui::avkit::analysis {

struct PersonTrackId {
    std::uint64_t value;
    bool operator==(const PersonTrackId&) const = default;
};
struct TrackedPartSample {
    FrameKey observed;
    std::shared_ptr<const SubjectLandmarks> points;
};
struct TrackedPersonSample {
    FrameKey target;
    PersonTrackId person;
    std::optional<TrackedPartSample> face, body, left_hand, right_hand;
};

}
```

When only face effects are active, face tracks can establish `PersonTrackId`. For combined tracking, prefer deriving head and wrist ROIs from body tracks. Submit local inference with the target frame and person track, then validate the result against position and confidence at the target time. Grouped outputs from a joint model can be registered directly to the same track. Independent full-frame models use one-to-one matching by head position, wrist distance, and track continuity on the same source frame. Leave the part empty when candidates overlap or confidence is low. Match in a common 2D source coordinate space, then bring 3D data for virtual characters into character space using each model's calibration and skeletal retargeting. [MediaPipe Holistic outputs](https://developers.google.com/edge/mediapipe/solutions/vision/holistic_landmarker)

Validate asynchronous results against the track snapshot for their target frame. Published frames keep their frozen results. Live effects can reuse part data for the same person up to an age limit. Use a late result in subsequent frames only when its observation is newer than the current record for that part. Offline processing associates results in source presentation order and then samples them in project time. Scrubbing, reverse playback, and source switches follow the analysis cache and preroll rules.

The first release locks one primary subject per source that meets the effect requirements. Both initial selection and reselection use deterministic candidate ranking. Scenes and projects persist selection rules and semantic anchors, and person track IDs are assigned at runtime. Keep the selected track when a face or hand is temporarily missing. Hide a sticker once its sample expires, while a virtual character can continue using valid body poses. Reselect according to the rules once the whole track expires. Glasses read both eye positions from `TrackedPersonSample::face`. Expressions and skeletal drive data for virtual characters use the same source, person track, and actual observation frame.

## Sticker, effect, and transition libraries

**For assets authored primarily in After Effects, the first animation adapter uses open-source libpag and artists deliver assets through PAGExporter.** Core integrates libpag through an asset adapter. PNGs and transparent image sequences are basic assets. Add Lottie and ThorVG support as needed for existing assets. bgfx handles final compositing, and AVKit manages the timeline, tracking anchors, and sampling of user media. [PAG export options](https://pag.io/docs/en/pag-export.html)

| Content | Initial implementation and existing libraries |
| --- | --- |
| Static stickers, icons, and lightweight image sequences | Decode PNGs to RGBA and store static assets in a texture atlas. Sample sequences by time and draw textured quads with bgfx and ECS local transforms. Support face anchors and occlusion. |
| Vector stickers, complex After Effects animations, and graphics with replaceable text and images | PAGExporter exports vector or mixed PAG. Keep replaceable layers in the vector portion and prerender complex After Effects subcompositions as needed. Core renders a transparent image at the target time with libpag. Use sample assets to validate effect compatibility, replacement layers, and rendering cost. [PAG export options](https://pag.io/docs/en/pag-export.html) · [libpag C++ API](https://github.com/Tencent/libpag/blob/main/include/pag/pag.h) |
| Effects that depend on the input image | Implement skin smoothing, makeup, LUTs, blur, warping, and segmentation-based backgrounds in AVKit render plans. EntityX systems supply landmarks, masks, and animation parameters. bgfx passes sample camera or clip frames. Resource packs can reuse textures, LUTs, masks, and existing shaders. |
| Two-input video transitions | Start with fades, wipes, and mask reveals in bgfx, then port suitable `gl-transitions` source. AVKit supplies frames from both clips, normalized progress, and parameters through the existing shader build. [GL Transition specification](https://github.com/gl-transitions/gl-transitions#gl-transition-specification-v1) |
| Real-time particles | Use seeded ECS emitters and bgfx batched drawing for small particle systems. If the content team needs a dedicated particle editor, evaluate Effekseer's offscreen output, seeking, and platform texture integration with bgfx. [Effekseer rendering backends](https://github.com/effekseer/Effekseer#supported-platforms) |

### After Effects export conventions

- **Standalone overlays.** Use vector PAG for path animation. Complex particles, third-party plug-ins, and fixed lighting effects can export as mixed PAG or PNG sequences with transparency. Short sequences can be packed into atlases. When exporting a sequence from After Effects, choose `RGB + Alpha` and straight alpha. Record frame rate, original frame dimensions, crop position, and anchor in the pack manifest. ProRes 4444 can serve as a production delivery format with alpha. Lib-Media's macOS implementation preserves alpha through `Ayuv16`. For cross-platform packs, start with verifiable RGBA sequences. [Adobe rendering and alpha export](https://helpx.adobe.com/after-effects/desktop/render-and-export/basics-of-rendering-and-exporting/basics-rendering-and-exporting.html) · [Lib-Media ProRes 4444](../../Lib-Media/docs/media-codec.md#prores-422-and-alac)
- **Replaceable content.** Keep text, images, and video placeholders editable. The same PAG resource can include complex prerendered After Effects subcompositions. Replacement values and resources go into the project snapshot together. AVKit's text layout evaluates general titles and subtitles. Validate PAG with the actual fonts, masks, blend modes, and animation sampling used by the asset. [PAG mixed export](https://pag.io/docs/en/pag-export.html) · [PAG replaceable layers](https://github.com/Tencent/libpag/blob/main/include/pag/pag.h)
- **Animations applied to user footage.** After Effects can export animated masks, displacement maps, and transparent decoration layers. For an ink reveal, AVKit samples user clips A and B in sync over the transition overlap, blends them with the current mask frame, and adds the ink decoration. AVKit passes evaluate warping and blending that need the current image's pixels. [Template masks](#template-masks)

### Using user videos in PAG

| Integration | Input, sampling, and ownership |
| --- | --- |
| Enterprise `PAGMovie` | Create a `PAGMovie` from a local video path, set the source range, speed, and volume, and replace the placeholder with a `PAGImage`. The official examples cover Android and iOS. Check capabilities for the target platforms and selected version before using this interface. [Official PAG video replacement documentation](https://pag.io/docs/zh-CN/replace-video.html) |
| Per-frame replacement in the community edition | AVKit gets user video frames through Lib-Media or a software codec provider and composes each clip to a GPU texture. The PAG adapter imports the two textures with `PAGImage::FromTexture` and replaces the authored slots with `PAGFile::replaceImage`. Both source frames are sampled from the same project time. The adapter sets `PAGPlayer` progress and flushes into a GPU target. bgfx consumes the completed texture for final compositing. [libpag C++ API](https://github.com/Tencent/libpag/blob/v4.5.102/include/pag/pag.h) · [PAG team's per-frame replacement guidance](https://github.com/Tencent/libpag/discussions/1233) |

The manifest maps asset slot IDs to layers in the pinned PAG version. Bind layers separately when they need different videos or source times. `getVideoRanges` can help check required asset intervals, and the project retains the final clips and time mappings. In the overlap, the transition instance feeds the outgoing and incoming clips to two placeholders. PAG renders the layout, masks, and animations retained from After Effects. Full-sequence graphics can use several placeholders the same way, with the existing one-click assembly planner arranging clips, music, and output.

`PagCompositionNode` accepts a variable-length list of named slot pictures and a position on the original PAG clock. Pass preparation resolves each input's source sampling and renders it at an aspect-preserving extent inside the output pixel budget. The PAG renderer replaces the slot images and flushes a single composition. An omitted slot restores its authored content, including after seeking back from a populated slot. The two-sided transition lowers to the same renderer and maps its overlap progress onto the PAG clock. [Render nodes](../include/huxerui/avkit/render.h)

General transitions use bgfx two-input compositing. Transitions that mask or displace both video inputs inside PAG use a GPU adapter for the target platform. Validate two-stream decoding, texture sharing, synchronization, and output cost on each supported target. Project planning and hardware and software codecs use the existing AVKit paths.

A PAG transition uses `PagTransition` to select a resource for two clips on the same track. The timeline supplies separate ordered subtrees for the outgoing and incoming clips and a `PagTransitionSample` with the local overlap time. The renderer composes both sides and binds the completed images to the authored slots on every sample. The private PAG adapter flushes at the requested progress and returns a premultiplied image for bgfx to sample in the transition's layer order. [Render API](../include/huxerui/avkit/render.h) · [PAG resource descriptor](../include/huxerui/avkit/resources.h)

The macOS and iOS Metal adapters import completed compositor textures with `PAGImage::FromTexture` and render into textures allocated on the compositor's Metal device. They wait for PAG's GPU work before handing the lease back to bgfx. Android uses a shared EGL context, and Web uses the compositor's current WebGL context. Windows and Linux read the two completed sides, render with PAG, and upload the resulting premultiplied image. Leased outputs retain their storage and remain immutable. [macOS adapter](../platform/macos/src/pag_metal.mm) · [iOS adapter](../platform/ios/src/pag_metal.mm)

### Render plan integration

Still images and PAG samples enter the same frame plan as other drawable sources. The PAG adapter resolves the resource and its named replacements, samples its local media time, and returns a retained `Texture` for bgfx composition.

PAG overlays use the same platform texture adapters as transitions. Android fences PAG's writes in its shared EGL context before bgfx samples the output. Static point text keeps its texture across unchanged draws, and layer opacity is evaluated in the compositor. A failed overlay texture handoff falls back to the retained CPU frame path. Clip-local PAG animation keeps its project-time sample clock across video seeks and reverse playback.

A sticker's authored content is a `StillImageSource` or `PagOverlay`. PAG content binds a versioned `ResourceRef`, named replacements, and an `AnimationPlayback` mode. A `TimelineFrame` carries a `PagLayerSample` with the visible instance ID, replacement values, and elapsed time on its owning clip's project clock. Reversing the video source leaves that clock unchanged. The compositor resolves the sample to a leased color surface and uses the existing EntityX layer and source-over draw. [Project API](../include/huxerui/avkit/project.h) · [Timeline API](../include/huxerui/avkit/timeline.h)

`PagReplacements` stores named text overrides and versioned image references per instance. A `PagTextReplacement` may carry content, a packaged font, a font size multiplier, and foreground and background RGBA. Omitted fields preserve the asset defaults, and an explicit empty text value clears the slot. Templates can supply initial PAG replacement values through `PagOverlayInstance::pag` in the canvas or clip overlay collection. `ProjectEdit::SetStickerReplacements` replaces the instance's values in an undoable edit. The project checks slot uniqueness and resource versions. The registered `PagMetadata` maps the names to editable indices. [Project API](../include/huxerui/avkit/project.h)

`PagMetadata` associates logical names with the editable text and image indices of a specific PAG revision. The catalog holds the metadata and readable PAG payload under the same key. The adapter uses local paths from `FindLocalFile` for compositions, fonts, and image replacements, and opens a stream for bundled resources. The timeline renderer prepares a fresh PAG instance when its resource or replacement values change. It owns font registration, animation sampling, and transition execution. [PAG resource descriptor](../include/huxerui/avkit/resources.h) · [libpag C++ API](https://github.com/Tencent/libpag/blob/v4.5.102/include/pag/pag.h)

PAG evaluation resolves replacement slots by their authored names. The retained sample carries the editable indices to the renderer. The renderer loads the font and image resources, applies replacements when the instance changes, and samples native animation timing with hold or loop behavior. Compatible consecutive overlays share an output-sized PAG composition. Rendering uses the current eight-bit compositor's sRGB code values.

Before compositing, normalize transparent layers to premultiplied linear-light values using their known channel order, transfer function, and alpha semantics. For premultiplied output with a nonlinear transfer function, recover straight RGB first, then apply the transfer conversion and premultiply in linear light. Set the RGB of fully transparent pixels to zero. Background-dependent blend modes receive the background frame as an additional pass input. Selected `gl-transitions` shaders must match the library's UV origin and straight RGBA contract. Reuse the existing cross-backend build and check both images, semitransparent edges, and sample positions. Project time and the overlap determine transition progress, and each clip samples its frame in its own source time.

Sample sticker sequences and vector animations at the given time using the resource's loop or cutoff rule. Live preview can skip frames under the session quality policy. Offline export waits for the target frame. For acceptance, compare sequential playback, random seeks, transparent edges, and sampled export frames for the same asset. Measure rasterization, upload, and GPU budgets for scenes with multiple stickers on target devices.

## C++ rendering contract

The public rendering contract is defined in `avkit/render.h`. `ImagePixels` retains CPU rows with their stride. `Texture` retains a sampleable GPU resource through completion. Both carry physical extent, format, row origin, and alpha information. Video preparation returns the drawable input and its source-to-texture UV mapping. Analysis reports that mapping and its valid region in `AnalysisImageCompletion`. [Render API](../include/huxerui/avkit/render.h)

ECS builds one immutable `RenderPlan` per frame. A `RenderNode` exposes the kind of operation, and each final derived type owns the fields and children that operation consumes. The root `CompositeNode` draws its children back to front at `RenderPlan::target`, which specifies the physical dimensions and format. `TimelineFrame` carries the PTS and the plan. The plan retains CPU pixels, GPU textures, and the exact resource catalog for PAG. `Compositor::Draw` lowers the tree to GPU passes, uploads CPU inputs on its render sequence, and batches eligible PAG layers before submission. [Render API](../include/huxerui/avkit/render.h) · [Timeline API](../include/huxerui/avkit/timeline.h)

Once `TrySubmit` issues a ticket, the backend retains the plan, inputs, and resources. Success with an empty ticket signals backpressure. The caller retains the request for retry. `Pump` advances submission and completion and reclaims resources. Success with an empty `TryTake` result means work is pending. A terminal result is delivered once. `Discard` drops delivery while GPU work holds its leases through completion. Rebuilding the device retires old tickets. Destroy resources on their owning execution sequence. Production sessions associate the request's media time with its ticket, and the backend executes the planned pixel operations.

### Data textures

Mask and depth operations retain R8Unorm or R32Float inputs as CPU pixels or GPU textures. Pass preparation uses the same upload path for color, coverage, and depth. File and resource caches retain decoded pixels by identity and revision, so an unchanged `BufferReference` can reuse its uploaded texture while cached. Submitted passes use GPU texture handles. Numeric sampling preserves the mask or depth values through upload and sampling. [Render API](../include/huxerui/avkit/render.h)

`AnalysisImageCompletion` pairs a CPU or GPU result with the exact request and source frame. `source_to_texture_uv` maps orientation-corrected, pre-mirror source coordinates to logical texture UVs. Coverage and depth sampling use the same clip crop, mirror, and picture-in-picture mapping as the color input, along with the analysis result's `valid_uv`. Samples outside that region are unavailable. Row origin is handled by the renderer. [Internal analysis contract](../src/analysis/analysis.h)

The first release stores foreground mask coverage in `R8Unorm`. For classification output, the adapter extracts foreground coverage. Matting output uses the matte. When detection finds no foreground, return zero coverage. The depth occlusion milestone uses `R32Float` to store optical-axis `Z` in meters, registered to the video camera. Zero, negative, and nonfinite values denote invalid samples. The sensor adapter handles synchronization and calibration. Virtual object projection and depth comparison use the same camera coordinates. Depth uses nearest-neighbor sampling. The planned 3D rasterizer uses `Depth32Float` for depth attachments.

Live effects wait for the corresponding frame result and bridge preparation within their budget. On timeout, apply the effect's declared fallback, such as restoring the original image for background replacement or hiding a virtual layer whose occlusion is unknown. Preview and recording share that choice with the composited frame. Offline processing waits for required frame results and GPU dependencies. A skipped or failed required result produces an analysis error.

The timeline background replacement milestone enables an optional solid background on an individual clip. Its crop is normalized in the oriented, pre-mirror source, and the selected rectangle fills the clip destination. The render plan maps the visible rectangle into the fitted source image and the local mask independently. bgfx interpolates numeric R8 coverage between texels, clamps the samples within the valid mask region, and uses zero outside it. The two surfaces may have different stored row origins. CPU providers return retained `ImagePixels`, which the renderer uploads while preparing the GPU passes. [Render API](../include/huxerui/avkit/render.h)

The video source prepares a shared hardware texture or fitted CPU pixels and records the source-to-texture UV mapping. The transform maps normalized, oriented source coordinates before clip mirroring into the prepared input. Use the identity for an image containing the entire oriented source and describe the visible placement for an image containing padding or a crop. [Timeline API](../include/huxerui/avkit/timeline.h)

The portrait mask capability currently accepts stateless single-frame providers. Each clip owns its analysis session. For an inferred mask, the coverage system passes `PortraitSegmentation::model_id` to the provider when opening the session. An empty selection uses the provider default. Installing a new project revision retires the previous selection and its results. An explicit skipped completion keeps the cropped and mirrored source for this optional effect in preview and export. A valid all-zero texture displays the replacement color. The timeline submits every visible clip's mask request before collecting results. Clocked preview starts a 12 ms deadline at each submission and restores the original for the affected clip on timeout. A completion received within its deadline stays available until collection. Export waits for each current result and reports provider errors. A completion must match the job ID, clip, generation, and source PTS.

`OcclusionDepth` gives a flat sticker a positive, constant camera-space Z. `AnalysisCapability::DepthMap` and `AnalysisSession::SubmitDepth` return an `AnalysisImageCompletion` with the same identity and cancellation rules as portrait masks. The timeline uses one stateless depth session per affected clip and shares its depth map across that clip's stickers. A matching skipped result hides the depth-bound stickers in preview and export. Preview also hides them on timeout, and export waits for a matching result. A missing capability or provider error is reported to the caller. [Internal analysis contract](../src/analysis/analysis.h) · [Project API](../include/huxerui/avkit/project.h)

EntityX includes `render::DepthOcclusion` on each visible depth-bound sticker in the compiled plan. Its target-to-depth UV map follows the owning video's crop, mirror, and canvas placement. A sticker pixel is visible when its depth is at or in front of a valid scene sample inside the clip and depth regions. Invalid samples suppress that sticker pixel. Preview and export use the same image and depth slots. bgfx validates the data slot format and rejects `R32Float` inputs on devices without sampleable 2D float textures. [Render API](../include/huxerui/avkit/render.h)

### Shader programs and resource packs

Effect resources can declare shader names, parameter defaults, keyframe support, textures, masks, and LUTs. Project snapshots pin resource revisions or content digests. Asset packs provide the inputs needed by their effects, while the renderer owns compilation and caching of GPU programs.

bgfx uses `shaderc` pinned to the runtime version to build artifacts offline for each target. Cross builds compile the tool for the host from the same pinned sources. CI checks required shader variants, logical bindings, and platform artifacts. Shared source holds reusable YUV, color grading, warping, and filtering logic. Keep bgfx `.sc` entry points, `varying.def.sc`, and binding maps in the backend directory. A new backend can reuse plans, parameter structures, and algorithm functions and supply its own entry points and compiled artifacts. [bgfx shaderc documentation](https://bkaradzic.github.io/bgfx/tools.html#shader-compiler-shaderc)

### Render passes and framebuffers

The plan orders offscreen passes before composition to the final target. Each pass draws over transparent black at the target size. Transitions use distinct passes for the outgoing and incoming clip layers. A PAG transition samples those results and publishes another image for the final draws. Typed pass references stay independent of the number and order of external inputs.

The bgfx backend validates dimensions, sampling formats, and referenced slots before recording draws. Framebuffers and attachments are owned by the backend, and GPU completion and outstanding leases govern their reuse. Preview publishes the packed color output through HuxerUI. The encoder adapter converts that output to its negotiated Lib-Media input format while preserving the requested PTS and duration.

```text
Video A Y/UV → color normalization → horizontal smoothing → vertical smoothing → LUT ┐
Video B frame → color normalization ─────────────────────────────────────────────────┤
Mask and depth data textures ────────────────────────────────────────────────────────┤
Sticker atlases and subtitle glyphs ─────────────────────────────────────────────────┤
                                                                              Compositing pass
                                                                                     ↓
                                                                              RGB(A) output
```

The planned high-precision working space uses linear BT.709 RGB with premultiplied alpha. Negotiate the working format by configuration and capabilities. Select `RGBA16F` for higher precision and use `RGBA8` within its supported precision range. Interpret matrix, transfer function, range, and chroma location from source metadata, then apply the visible crop and orientation. Explicit asset interpretation settings fill missing color metadata. The output adapter sets transfer, range, and alpha semantics for the destination. Enable P010 and HDR working spaces and outputs only when input, format capabilities, and output all pass negotiation.

### External video frames

The file decode path accepts Lib-Media's `media::VideoFrame` and uses its `VideoFormat` geometry and color, `VideoPlane` row and pixel strides, and `BufferReference` storage leases. Platform-decoded frames use the public texture bridge. During the callback, the camera adapter imports the published image from `camera::PreviewOutput` as a `Texture` and attaches crop, orientation, and mirroring through `CameraFrameGeometry`. The decoder adapter returns a fitted image with a mapping from the oriented source coordinates to its UVs. Asset interpretation rules fill missing metadata such as chroma location.

`Texture` copies share private backing for the sampled image. The bridge acquires a readable producer snapshot, and the backend completes GPU writes before returning an output image. Output slots remain leased while any image copy refers to them. The backend owns device resources and retires uploads on its render sequence once their texture leases are released. Publish a completed image to an SDK `ExternalTexture` for preview, or construct a `media::VideoFrame` with the negotiated encoder layout and PTS. Serialize producer publication and encoder snapshot acquisition to associate them with the target frame.

`ImportVideoTexture` receives hardware-decoded frames through Lib-Media's `MakeExternalTexture` and retains a readable GPU texture through the bound render device. Failed sharing reports `Unsupported` for the per-clip retry. Software-decoded SDR I420 or NV12 pictures are fitted into CPU pixels, which pass preparation uploads explicitly. Both paths supply their source-to-texture UV mapping.

The current eight-bit SDR compositor uses sRGB code values in its color textures. The CPU import expands the signaled YUV range and applies the signaled matrix before converting display-referred BT.709 RGB to sRGB. It uses the normalized BT.1886 display curve with gamma 2.4, and the CPU encoder transfer uses its inverse. This matches the Apple Metal bridge's BT.709 export and keeps the MP4's BT.709 metadata. CPU input with unspecified transfer retains the existing code-value behavior. [ITU-T H.274 colour description](https://www.itu.int/epublications/publication/itu-t-h-274-v3-2023-09-versatile-supplemental-enhancement-information-messages-for-coded-video-bitstreams)

File preview prepares each video picture before admitting it to playback. File export retries an input when its compositor reports `PlatformVideoImportError`. `MovieReader::RetryVideoFrame` replaces only the video cursor with the configured software provider and decodes the same source presentation timestamp and duration. Playback retains prepared surfaces until their timestamps are presented or dropped. Later seeks keep the software video provider. Timeline preview and export use the same input preparation path to retry the affected clip. Other clips, audio, and the open encoder keep their existing sessions.

| Platform | Initial integration and handoff |
| --- | --- |
| Windows | D3D11 builds copy the SDK's immutable BGRA8 snapshot on a compatible adapter and wait for the copy. A BGRA8 output can publish to `D3D11Texture` and use Lib-Media's NV12 conversion. Windows builds hosted on other systems use Vulkan and the CPU transfer path. |
| macOS and iOS | Each platform's Metal bridge retains its SDK `MetalTexture` snapshots and wraps compatible CoreVideo BGRA storage. Core Image converts decoded SDR video to BGRA and renders the composite to pooled BT.709 NV12 for encoding. |
| Android | The background GLES compositor imports a retained `GlFrame` through EGLImage. It publishes an RGBA8 snapshot to HuxerUI and can provide opaque encoder frames to Lib-Media for delivery to the MediaCodec input Surface. A driver that rejects publication of a reused render target can receive a copy into a separate GL texture. A decoder texture that cannot be published reports a transfer failure. |
| Linux | With a current compatible GDK/EGL context, the OpenGL compositor samples compatible `linux::GlTexture` leases and publishes RGBA8 snapshots to HuxerUI. The independent Vulkan compositor uses pixel transfer. Lib-Media's Linux video path uses CPU planes. |
| Web | On the browser main thread, WebGL 2 uploads open `VideoFrame` objects and publishes RGBA8 composites through a canvas and `VideoFrameTexture`. Lib-Media accepts the resulting opaque frame for WebCodecs. |

`MovieReader` restarts a video cursor with the software provider after a recoverable decoder error. Capture imports the published SDK image on the compositor sequence. Preview updates a reusable HuxerUI `ExternalTexture`. A paused update can prepare publication on the render sequence and commit the image together with its artwork geometry on the application sequence. `MakeBgfxEncoderFrame` produces one `media::VideoFrame` with the supplied PTS and duration using the open encoder's negotiated format and input storage. A file or timeline compositor can report `PlatformEncoderInputError` so the writer can reopen the media and retry with a CPU encoder configuration. [Video texture API](../include/huxerui/avkit/timeline.h)

The existing Lib-Media `MakeExternalTexture` and `MakeVideoFrame` APIs can establish the first path. The public Windows and Android bridges create GPU snapshots and may convert color. Apple's `MetalTexture::Publish` also creates a GPU snapshot. Use the actual SDK contracts to determine capabilities and cost. If measurements call for a shorter handoff, negotiate a public platform frame API with retained leases in Lib-Media. The media adapter layer consumes that API.

## Inference configuration

Register the matching ncnn graph and weights as local files or bundled assets. `ConfigureModel` associates their keys with a supported preprocessing and output contract. AVKit creates the provider for the scene and opens the model when an effect requests it. A model load error reports the missing resource or incompatible graph. Use trusted model files that match one of the documented pack recipes. [Model input API](../include/huxerui/avkit/resources.h)

```cpp
using namespace huxerui;
using namespace huxerui::avkit;

ResourceInputs resources;
resources.RegisterResource({"models/selfie/param"}, File(parameter_path));
resources.RegisterResource({"models/selfie/bin"}, File(weights_path));
resources.ConfigureModel({"models/selfie"}, NcnnModelKind::MediaPipeSelfie,
                         {"models/selfie/param"}, {"models/selfie/bin"});

Project project({1920, 1080}, resources);
```

The clip analysis adapters probe the decoded format, storage, ROI support, and temporal window before opening an independent session for each clip and model. AVKit identifies requests by frame key and job ID. A seek retires pending results from the preceding generation. Coverage checks the target frame before accepting a completion, and preview budgets each clip’s request independently. Export waits for the same-frame coverage result. Stateful tracking advances in source presentation order and caches the results for that clip. [Internal analysis contract](../src/analysis/analysis.h)

## Timeline sampling

Create a `TimelineSampler` for an immutable project revision. Direct construction uses software video decode. `TimelineSampler::Open` takes a `Compositor` and retains its render device for platform video texture import. Both forms take `TimelineSamplingOptions` for the scene module and codec policy. The project snapshot supplies registered assets and model declarations.

```cpp
// Sample one exact project timestamp and draw its plan on the device's owning sequence.
auto sampler = TimelineSampler::Open(project, compositor, {.module = module});
sampler->Seek(at);
const auto frame = sampler->SampleVideo(at, stop);
const auto texture = compositor.Draw(*frame.plan);
```

`Seek` starts a new sampling epoch for random access. `SampleVideo` returns the requested project PTS and an immutable plan. `PcmFormat` describes the PCM sample grid, and `SampleAudio` returns the requested number of frames from that grid. The managed preview handles playback timing, lookahead, and temporary layout recomposition internally. [Timeline API](../include/huxerui/avkit/timeline.h)

## Codec adapters and automatic fallback

### GPU composition and software codecs

The GPU performs video composition, image effects, scaling, and blending. Prefer importing hardware-decoded frames as platform textures. Upload the CPU planes from software decoding once upon entry to composition. Subsequent passes run on the GPU. For software encoding, the output adapter converts the final composite to a supported layout and reads it back asynchronously through a bounded queue. Audio DSP runs independently in PCM blocks. On GPU device loss, the render service rebuilds resources and renegotiates frame paths. This recovery is independent of codec switching.

Lib-Media platform adapters already include some software paths, such as GStreamer `x264enc` and `x265enc` on Linux, a shared Vorbis software decoder, and system software encoders in specific Android MediaCodec configurations. `hardware_acceleration` describes capabilities. Use the negotiated session to identify the actual implementation. `VideoStorage::Cpu` describes where the frame resides. Hardware decoding can also return CPU frames.

### Internal codec interfaces

| Interface | Contract |
| --- | --- |
| `CodecProvider` | Pass a Lib-Media configuration to the typed `Probe` and `Open` overloads. Entry preparation can probe and open independent decoders concurrently. Open confirms video storage and layout through `Negotiated()` and reports `Hardware`, `Software`, or `Unknown`. The first format event provides the session's stream description. |
| `VideoDecoderSession` | Submit `media::EncodedPacket` in decode order. Read `media::VideoDecodeOutput` for the frame format, pictures in presentation order, and EOS. Later format events can describe a change. |
| `VideoEncoderSession` | Submit `media::VideoFrame` and read `media::VideoEncodeOutput`. Configure the mux track from the announced bitstream description before writing access units. |
| `AudioDecoderSession` and `AudioEncoderSession` | Supply the exact PCM format in the configuration. Reuse `media::AudioFrame`, `AudioDecodeOutput`, and `AudioEncodeOutput`. The encode summary carries input sample count, priming, and tail padding per channel. |

When submission returns `WouldBlock`, the caller retains the same packet or frame and advances reading. `FinishInput` closes input and drains the reorder queue. `Close` retires the session. Previously delivered frames keep independent leases. The Lib-Media adapter opens platform sessions, and the FFmpeg adapter implements software sessions with the in-process `libavcodec` send/receive API. Muxing, seek indexes, and the timeline stay in the media scheduling layer. The FFmpeg adapter converts extradata, packet representations, and frame layouts as required. [Internal codec contracts](../src/media/codec/codec_provider.h) · [FFmpeg codec session contract](https://ffmpeg.org/doxygen/trunk/group__lavc__encdec.html)

`MovieReader`, `AssetSampler`, and timeline sampling accept a `CodecPolicy`. Managed preview takes its policy in `TimelinePreviewOptions`. `ProbeVideoExport`, `ExportProject`, and `WriteLiveMovie` use `FileExportSettings::policy`. AVKit considers Lib-Media first in `Auto` and uses FFmpeg for `SoftwareOnly` or a recoverable platform failure. On Android the MP4 writer uses FFmpeg AAC for exact priming and padding regardless of the selected video encoder. On macOS the platform encoder requests NV12. FFmpeg requests CPU I420 with the same codec settings and timing. The compositor supplies the selected video encoder's negotiated input. Lib-Media exposes VideoToolbox capabilities and session results, and its adapter reports `Unknown` for the hardware implementation of an individual session. [Codec policy](../include/huxerui/avkit/codec.h) · [File media API](../include/huxerui/avkit/file_movie.h)

The default `MovieReader` constructor opens both tracks. Its single-track constructor takes a `media::TrackKind` and an initial presentation time. A seek keeps that selection. A recoverable decoder failure reopens the affected track with the software provider at its resume position.

Distributions that promise software fallback ship verified implementations and publish separate coverage for decoding and encoding. The first acceptance configuration is H.264 8-bit SDR software decoding and encoding with AAC-LC output. FFmpeg can use OpenH264 or libx264 for H.264 software encoding. Select an implementation that meets the target profile and distribution configuration. Upstream FFmpeg lists libx264 and libx265 integration as GPL build options. Validate WebCodecs and WASM software builds separately for the web. Software decoding and encoding coverage depends on the implementations enabled in the distribution and verified against the full configuration. [FFmpeg encoders and build options](https://ffmpeg.org/general.html#x264) · [OpenH264 configuration](https://ffmpeg.org/ffmpeg-codecs.html#libopenh264)

### Switching and recovery

The default `Auto` policy prefers hardware implementations that can hand off GPU frames directly. It can also probe platform paths whose actual implementation is unknown. If configuration is rejected, hardware resources are exhausted, or a recoverable device or session failure occurs, the scheduler retires the old session and selects a matching, verified software implementation. Use `SoftwareOnly` to select software explicitly or verify the same project. Handle backpressure, temporary input gaps, and normal intermittent output under the session protocol. Record the cause, actual provider, and any extra frame transfer path for each fallback. While a software session is active, probe platform paths again at the next seek, asset switch, or new job.

| Scenario | Switching contract |
| --- | --- |
| Creation or configuration failure | Try a software session with the same settings, then negotiate frame storage. If no matching implementation exists, return the specific cause and preserve the user's codec, profile, bit depth, resolution, and color requirements. |
| File decoding fails midstream | Freeze the source's delivery position, advance the decoder generation, and drop late results from the retired session. Replay configuration and compressed packets in decode order from an independently recoverable random-access point. Prefer a bounded packet cache and seek the demuxer again if needed. Deduplicate delivered frames by source PTS and presentation order, then catch up to the current playback target. Offline processing waits for the first frame still to be delivered. |
| Preview decoder recovery | Keep the last valid image. Audio can continue within its buffered range. Once video recovers, catch up using the audio clock. If the product waits for video, pause and resume at the same playback position. Recovery latency depends on the random-access interval, device performance, and cache. |
| Export encoding failure | Recreate the encoder and replay the current attempt's inputs while the muxer has committed none of that encoder session's dependent data. Once bitstream configuration or samples have been committed, recreate the temporary destination from the same project and resource snapshot and complete the job in software from the start. If direct streaming has already published bytes, end the attempt as an interrupted stream. |
| Live camera recording failure | Report the failure from `CameraSession::RecordVideoAsync` to the workbench. |

Switching encoders can change parameter sets, B-frame reordering, timestamps, and encoding latency. Segment-based export recovery applies to segments that can be validated and muxed independently. Each has its own random-access point, bitstream description, and time offset. The first release restarts the temporary single-file export job to preserve readability and timing precision.

## bgfx backend execution

- **Process-wide rendering service.** The service manages the bgfx instance, texture pool, and program library. It assigns views and submission capacity by session budget. Preview has priority, and export receives a quota so it can keep progressing. Platform integration selects the API and render sequences for thread-affine calls. Headless jobs use the initialization supported by the selected bgfx graphics API. If the host already has a bgfx instance, agree on a single process-wide owner and view allocation. [bgfx threading model](https://bkaradzic.github.io/bgfx/internals.html) · [bgfx initialization contract](https://bkaradzic.github.io/bgfx/bgfx.html)
- **One view per pass.** Set the view and framebuffer in plan order. Use `Sequential` for alpha blending and bind sampled, draw, and compute resources by declared format and usage. The backend tracks asynchronous frame uploads, dependencies across views, and resource destruction. The texture pool owns attachments. Framebuffer destruction follows that attachment ownership. [bgfx view and framebuffer API](https://bkaradzic.github.io/bgfx/bgfx.html)
- **Submission and GPU completion.** `bgfx::frame()` advances submission. The external frame bridge verifies platform texture imports, output handoff, and GPU completion mechanisms for each backend. First verify the path where the adapter allocates a compatible texture to use as the backend's target. Chain submissions where synchronization objects can be passed between components. On other combinations, the bridge waits for a verifiable completion condition on its own sequence. [bgfx frame and external texture API](https://bkaradzic.github.io/bgfx/bgfx.html)

The shared bgfx compositor and texture lifetime code live in `src/render/bgfx/`. One shader source set is compiled for Metal, GLES and WebGL, Direct3D, Vulkan, and desktop OpenGL. Each platform selects its graphics context and provides its own texture bridge under `platform/`. `BgfxPlatformHandles` supplies optional window and display handles for context creation. Web uses the window field for the canvas selector. Platform texture leases remain valid through GPU use and keep output slots busy until the caller releases them. The scaffold sets deployment targets of macOS 12, iOS 15, and Android API 23. Verify the pinned dependencies and GPU capabilities against the deployment targets before distribution. [bgfx C++ API](../include/huxerui/avkit/timeline.h) · [Renderer build](../cmake/AVKitBgfx.cmake) · [bgfx platform support](https://bkaradzic.github.io/bgfx/overview.html)

The portable entry point accepts retained pixel rows and previous GPU output leases. It composes into reusable GPU textures, and the output surface declares the renderer's row origin. Backend-owned output uses a one-pixel staging readback to establish completion. The platform bridges wait for GPU completion with the platform renderer. Explicit full-frame readback supports the bitmap and CPU encoder paths. [Compositor API](../include/huxerui/avkit/render.h)

## First milestone and acceptance checks

**Start with a minimal texture-in, texture-out path on macOS.** Pin bgfx, bx, bimg, and shaderc versions compatible with the target system and configure the scene compiler and bgfx backend in `HuxerUI::AVKit`. Use the bridge to prepare two source textures and a sampleable offscreen target on the same Metal device. The inputs are a base image with known colors and a semitransparent sticker. Verify external texture imports through bgfx's `createTexture2D`, execute one composition pass, and retrieve a leased GPU `Texture`. Show the same result in `examples/preview`. [bgfx external texture parameter](https://bkaradzic.github.io/bgfx/bgfx.html#_CPPv4N4bgfx15createTexture2DE8uint16_t8uint16_tb8uint16_tN13TextureFormat4EnumE8uint64_tPK6Memory8uint64_t)

The milestone has three acceptance checks.

- Core submits the plan and retrieves the frame in a headless session. Check dimensions, orientation, premultiplied alpha, and known output pixels.
- Repeatedly submit inputs in A, B, A order. When B completes, verify the pixels of the first A, which the consumer still holds. Both A outputs must agree. The texture pool reclaims resources after lease return and GPU completion.
- Use an actual GPU completion signal to confirm the target is ready to read, then publish BGRA8 or RGBA8 through `macos::MetalTexture::Publish`. Keep the `ExternalTexture` logical size fixed across updates. Record the SDK's GPU snapshot copy and synchronization points. Use explicit test readback for pixel checks.

The macOS implementation runs bgfx submission inline with one Metal frame in flight. The empty follow-up submission in `Pump` waits on the previous Metal command buffer's completion semaphore. `TryTake` returns the surface after that wait. The pool waits for the returned surface lease before recycling an output. The workbench's offscreen backend has three slots so a pending preview frame can coexist with both sides of a PAG transition. HuxerUI publication makes a synchronous GPU snapshot. [Pinned bgfx Metal queue](https://github.com/bkaradzic/bgfx/blob/0762725e7dbf2863d68ed92bf26348a0b117c79f/src/renderer_mtl.cpp#L5929-L6000)

| Follow-up stage | Acceptance checks |
| --- | --- |
| [File-based production](#macos-file-media-milestone) | Import one video and one audio track. Use one composition plan for preview, seek, MP4 export, and reimport. Verify audio and video duration, PTS, backpressure, temporary output after encoding failure, and software fallback. |
| [Capture and voice effects](#camera-and-microphone-recording) | Record with a sticker and voice effect, switch the effects during the take, pause and resume, inspect the muxed output, and save a composed still. |
| [ECS scene evaluation](#macos-ecs-sticker-milestone) | Register an application-side component and system, reparent a sticker, sample equivalent and backward media timestamps, and check the resulting draw in preview, recording, and file export. |
| [Timeline and edit templates](#macos-timeline-and-edit-template-milestone) | Edit two clips and two sticker instances. Check undo, redo, reopening, and asset relinking. Assemble the same inputs twice and compare preview, seek, and export. |
| [Animated transitions](#macos-animated-mask-transition-milestone) | Change a transition's start and duration and compare instance identity, curve progress, mask sampling, and export pixels. |
| [Thumbnails and waveforms](#macos-thumbnail-and-waveform-milestone) | Scroll, zoom, and relink assets during playback to verify background cancellation and isolation of decode cursors and caches. Use trimmed and reversed clips from one asset to compare actual video PTS, peak buckets, and project-time mappings. |
| Sticker tracking and analysis scheduling | Use a mock provider to verify capability failures, history and lookahead windows, cancellation, and late results, then connect a real model. Check glasses and left and right hand anchors while two people cross. Use two clips of the same asset, seeking, and reverse playback to verify source isolation and history. Confirm expressions and 3D pose belong to the same person. |
| Data textures and template masks | Use a partial-frame mask to verify pixel alignment with mirroring, cropping, and picture-in-picture. Check no foreground, skipped frames, and delayed GPU synchronization. Test occlusion of near and far virtual objects against known camera depth. Replace and undo a static mask, then reopen the project. Compare animated mask pixels at the same transition progress during sequential playback, seek, and export. |
| PAG and advanced effects | Use reference frames from After Effects to validate PAG alpha, per-frame two-input rendering, seeking, and replaceable layers. Measure texture handoffs on each target device. Then validate matting, virtual characters, JS execution budgets, and concurrent batch jobs. |

## macOS file media milestone

The workbench selects one SDR H.264, HEVC, VP8, VP9, AV1, or ProRes 422 track from the combinations demuxed by Lib-Media in MP4, MOV, Matroska, WebM, MPEG-TS, and AVI. Each selected track needs a stable sample description and a finite presentation range. Supported audio descriptions include AAC, Opus, Vorbis, MP3, ALAC, FLAC, and packed PCM, subject to the container mapping and decoder. HE-AAC, HE-AAC v2, and multichannel AAC can use the software decoder. AVKit accepts decoded rates from 8 to 192 kHz with mono, stereo, 5.1 back, 5.1 side, or 7.1 layouts. Readers preserve decoded PCM rates and channel order. The timeline converts those sources to a 44.1 or 48 kHz mono or stereo mix for preview and export. FLAC uses Lib-Media with the bundled FFmpeg SDK, which omits the FLAC decoder.

Lib-Media preserves the media-to-presentation edit mapping, and AVKit applies packet padding to decoded PCM. For local fragmented MP4, import extends the bounded Lib-Media index through the final fragment before reading the track ranges. Audio-only import asks Lib-Media to index Ogg when it needs the presentation bounds. If Matroska or WebM gives only a shared segment duration, the reader fills the interval after the last audio packet with silence through that duration.

AVKit submits complete ADTS frames to FFmpeg for standalone AAC and AAC in MPEG-TS. It decodes a bounded packet prefix to learn the actual PCM rate and layout, including in-band SBR and PS, and keeps the demuxed presentation clock for seek and trim. AC-3, E-AC-3, and DTS Core follow the same discovery path when the selected FFmpeg SDK provides the `ac3`, `eac3`, and `dca` decoders. The pinned SDK omits these three decoders.

AVKit sizes each video decoder's queue before probing or opening it. The output byte limit covers at least 34 coded frames, charged at four bytes per pixel for opaque platform output or at the plane sizes for 8-bit I420 and NV12. AVKit sizes the platform and software configurations separately and retains the configured slot counts. These limits bound queue reservations. Actual allocation follows the decoder's queued frames and platform buffer pool.

The FFmpeg adapter decodes to I420 and reduces supported 10-bit SDR and 4:2:2 layouts to the compositor input profile. HDR tone mapping is outside this profile. Export writes H.264 and AAC-LC MP4. The FFmpeg AVC encoder uses `libx264` with zero B pictures, and its AAC packets carry the encoder PTS including priming. Lib-Media writes the MP4 edit with known leading and trailing trim. Timeline export uses its configured frame grid.

Preview and export evaluate the same scene and execute the bgfx pipeline at their respective output sizes. On macOS the video bridge fits the decoded picture and imports a Metal texture. Preview publishes the completed composite through the HuxerUI texture mailbox. The audio device clock selects due pictures. A seek retires the playback epoch and discards queued PCM and video, seeks to an earlier random-access point, and trims PCM to the target sample. The first published frame can span the target. Export converts the composite to an IOSurface-backed NV12 buffer for VideoToolbox, or reads its completed planes as I420 for FFmpeg. The example waits for the GPU conversion on the rendering sequence.

AVKit configures the file module and both codec provider targets for every platform. The build pins the Lib-Media Git revision and accepts an existing `HuxerUI::Media` target or a local override through `AVKIT_LIB_MEDIA_SOURCE_DIR`. The FFmpeg provider links the prebuilt HuxerUI SDK for the target platform. The SDK supplies AAC and `libx264` encoders and the following baseline decoders. [FFmpeg SDK](../README.md#ffmpeg-sdk)

```text
h264,hevc,vp8,vp9,prores,aac,opus,vorbis,mp3,alac,pcm_u8,pcm_s16le,pcm_s24le,pcm_s32le,pcm_f32le,pcm_s16be,pcm_s24be,pcm_s32be,pcm_f32be
```

AV1 requires a Lib-Media decoder for that configuration or FFmpeg with `libdav1d` or `libaom-av1` enabled. The `libx264` encoder requires the FFmpeg GPL build option. The build and OS compatibility of those dependencies are part of the application's distribution configuration. [FFmpeg release archives](https://ffmpeg.org/download.html)

## Camera and microphone recording

The Android and macOS workbench requests permissions, opens Camera and AudioCapture, applies effect settings, and displays the Camera preview. `CaptureEffects` supplies both processor factories. Its camera processor retains the input during the callback, evaluates crop, rotation, mirroring, and overlays on the AVKit render sequence, and publishes the composed frame for Camera preview and recording. The workbench can also save the latest composed frame as a JPEG. [Capture API](../include/huxerui/avkit/capture.h) · [Capture example](../examples/preview/src/capture_avkit_device.cpp)

Set the physical composition size when creating `CaptureEffects`. Its stable factories share effect settings, and each camera producer and microphone reader owns its frame or PCM state. `SetOverlays` applies on a subsequent frame and `SetVoiceEffect` applies on a subsequent PCM block without replacing the factories. The camera processor draws the evaluated `RenderPlan` directly. Camera maintains the recording clock.

The processed frame uses a retained GLES texture on Android and a pixel-buffer-backed texture on macOS. The `PcmProcessor` applies ring modulation for the robot voice and preserves the timing and sample count. `CameraSession::RecordVideoAsync` handles synchronization, encoding, and MP4 finalization. Project export uses AVKit's file media API. [Camera recording contract](https://github.com/HuxerUI/Lib-Camera/blob/e20e2fa7a26fdc59ff31f1c50fce641427cbc233/include/huxerui/camera.h#L508-L542) · [File media API](../include/huxerui/avkit/file_movie.h)

## macOS ECS sticker milestone

AVKit pins EntityX 1.3.0 and uses Lib-Media's `MediaTimestamp` for scene evaluation. [EntityX dependency](../cmake/AVKitEntityX.cmake)

`RenderScene` owns one EntityX scene. Application code attaches its own component and registers a system. Sampling publishes the exact `SceneFrameContext` before calling registered systems and projects bound `LayerCompositing` entities into an ordered render plan. Spatial links compose local transforms before each draw. `SetSpatialParent` checks entity lifetimes and cycles. [Render scene](../include/huxerui/avkit/scene.h)

## macOS timeline and edit template milestone

The project module owns the project, revision history, and template planner. `Project::Edit` prepares and commits a validated snapshot. `History` lists the retained revision IDs, and `FindRevision` reads a snapshot for preview or export. `Checkout`, undo, and redo move the cursor through the same in-memory history. Committing an edit after checkout replaces the redo tail. The project keeps the identifier counters across cursor moves, and a prepared edit expires on any change of the edit baseline.

Visual track order defines compositing order. Overlays have independent `InstanceId` values and can share the same `ResourceRef`. `Project::Save` writes the selected snapshot and project identifier counters to a local `.avkit` document in the v1 format. Opening the document starts the session history at that revision. The document stores each project media key, its absolute local path, and its source track metadata. Clip and effect records store resource keys. A background record keeps its color and one mask source tagged `p`, `s`, or `a`. A static mask record includes its grayscale or alpha channel. Unavailable paths remain in the project so `ProjectEdit::Relink` can update the location in one transaction. [Project API](../include/huxerui/avkit/project.h)

`SceneTemplate::PrepareEdit` resolves named inputs and packaged defaults before filling remaining slots in selection order. `Project::CommitEdit` verifies the candidate's base revision and referenced media. The preview example uses the same `SceneTemplate` model for sequential cuts, parallel picture-in-picture, and the shared stage effects. [Template API](../include/huxerui/avkit/template.h)

The macOS and Android workbench links a newly imported video's original sound to its `ClipId`. Trimming, moving, or reversing the video updates that sound in the same transaction. The clip's audio panel edits gain, mute, and fades. Detaching the sound exposes it as a separately editable audio clip. A template video can request original sound as part of its assembly.

Canvas and clip overlays use the same `Overlays` collection. It stores `ImageOverlayInstance` and `PagOverlayInstance` as values and preserves one back-to-front order. Each instance has a stable `InstanceId` and shares the placement contract in `OverlayParams`. PAG roles drive editor rows for text, subtitles, and stickers. ECS projection transfers the common transform and timing and installs the instance's image or PAG component. Each active PAG entity contributes a `PagLayerSample` with its local time. The renderer groups eligible layers within the same pass before bgfx composition. The v1 document writes instances in draw order and saves the entire `Transform2D`, including its pivot. [Project API](../include/huxerui/avkit/project.h) · [Timeline API](../include/huxerui/avkit/timeline.h)

Within each pass, adjacent source-over PAG layers share a composition and output texture at the current preview or export canvas size. A single point-text overlay also uses a canvas-sized PAG target so bgfx can composite its glyphs without resampling a smaller layer texture. Text and stickers retain their own positions, transforms, opacity, and local time in that composition. The renderer reuses prepared text layers and can reuse the entire group output when its layers are unchanged. bgfx blends the group at its original position in the draw order. Other layers, masked and depth-tested draws, and pass boundaries interrupt batching. If the shared GPU target cannot be created, the renderer uses the individual sampling path.

The workbench authors titles and imported subtitle cues as `PagOverlay` instances referencing a packaged master. Its registered `PagMetadata` declares the editable slot and enables `fit_text_to_canvas`. Template packs can declare the same behavior with their own resource keys and slot names. The renderer applies the slot overrides and lays out the glyphs at the current output size. The resulting glyph bounds drive the editor selection rectangle. Authored PAG compositions apply the same overrides to their editable text documents and preserve the asset's layer placement and animation. Foreground alpha multiplies the editable layer opacity in authored compositions, including the text document's background. The canvas-fitted point text renderer applies background alpha to its separate panel. The sticker catalog samples packaged animations for its picker previews. Timeline sampling evaluates each animation at its instance-local project time.

The workbench uses `ProjectSnapshot::CanSplit` to enable the split command at the playhead. `ProjectEdit::Split` accepts a video, still image, independent audio clip, or canvas overlay. It keeps the left ID, assigns a new right ID, and preserves the source track, direction, and mixed overlay order. Video and linked original audio split in the same edit. An outgoing transition remains attached to the right half and an incoming transition remains attached to the left half. Cuts within a clip overlap are unavailable. The v1 document retains the original sampling bounds and the offsets needed for audio fades, voice phase, animated masks, and PAG playback. [Project API](../include/huxerui/avkit/project.h)

Independent music clips retain the original media file after import. The mixer selects a shared PCM rate and layout for playback and export. It reads each audio track through an independent decoder cursor, maps the source samples onto the project mix grid, and applies slot-local fades, gain, and voice effects. Waveform sampling still measures the source track on its own clock.

The workbench crop page switches its existing preview session to a `ProjectSnapshot::ClipPreview` of the selected picture and its linked audio. The isolated snapshot starts at zero and preserves the clip's source trim and direction. The crop UI redraws its current external texture while editing the aperture or angle, and seeks the session when the clip playhead moves. Confirming commits one `SetSourceCrop` edit. `SourceCrop` describes an aperture in the rotated oriented source, with optional horizontal mirroring. The clip sampling system fits or covers using the aperture's display aspect ratio and uses the resulting source UV mapping for the picture and clip effects.

The workbench uses Lib-Media's `MediaLibraryPicker` when the host supports photo-library browsing. It imports confirmed references to project media storage in selection order. The desktop video and standalone audio entry points use the file picker. The export resolution menu scales the current canvas ratio to an even-sized 720p, 1080p, or 2160p output. It probes the software encoder before enabling the 2160p preset. The workbench chooses a preview texture size separately. Export renders a separate snapshot at the selected output size.

The timeline samples immutable revisions through `TimelineSampler`. It maps project times to half-open clip ranges, samples the source frames, and activates the corresponding EntityX layers. Each sticker's spatial parent is its clip. Active draws can share one resource input slot. The macOS preview and export pass the same plan and retained inputs to bgfx/Metal. Lib-Media's audio clock drives preview. Export samples a configured frame grid and reuses the existing `CodecProvider` negotiation and staged MP4 writer. Video clips in the file profile may include their original audio. Audio clips retain their decoded sample rates and channel layouts. The timeline uses a 44.1 kHz mix when all audio sources are at 44.1 kHz and uses 48 kHz otherwise. The mix is mono when all sources are mono and stereo when any source has multiple channels. Periods without audio produce silent PCM on the project clock. The preview and CLI export run at 24 fps. [Timeline API](../include/huxerui/avkit/timeline.h)

`Compositor::Open` creates the platform bgfx compositor on the calling render sequence. All AVKit bgfx creation paths, including the standalone factory, share the same process-wide reservation. The backend holds it until context shutdown and resource cleanup finish. Recording and editing preview run on their respective render workers, and export can suspend the associated preview while it owns the renderer. Supply a stoppable token on a native render worker to wait for an occupied renderer. Calls without a stoppable token and calls on Web report contention immediately. Cancellation returns an empty renderer. The renderer releases its GPU resources on its owning sequence before returning the lease. Callers supply the output description and any required platform window or canvas handles.

Open `PreviewTexture` on the application context when platform presentation requires it. A preview texture exposes the HuxerUI texture and its close operation. The renderer imports a live camera input with `ImportTexture` and verifies ownership of completed composites when publishing. Managed preview prepares the frame on the render sequence. `PreviewFrame::Commit()` discards expired publications and lets the application present the texture and its layout together. Recording publishes and encodes the same composite. The low-level bgfx entry points remain available for standalone render plans and texture interop. [Timeline API](../include/huxerui/avkit/timeline.h) · [Render API](../include/huxerui/avkit/render.h)

`TimelineSampler::Open` binds an independent sampler to the compositor device and output format. Call `SampleVideo` on that session and pass the returned frame's `RenderPlan` to `Draw` on the same render sequence. The video source imports hardware frames on the bound device and retries rejected platform pictures in software at the same source PTS. A sampler constructed directly uses a software video provider. The image resource cache on the scene root decodes still images and file-backed coverage from the scene catalog. Mask sequences validate the dimensions of each sampled frame in that cache. PAG compositions retain the same catalog in the plan. The renderer uploads retained CPU pixels during pass preparation and reuses compatible textures. A standalone scene can evaluate its components for the same `Draw` entry point. Both paths can use `EncoderFrame` with the negotiated encoder contract. Application code owns the preview view, transport controls, and export progress. [Timeline API](../include/huxerui/avkit/timeline.h)

The preview worker drives video from consumed PCM and handles seek, audio refill, and suppression of late frames. The session has a physical output size independent of the authored canvas. Export selects its size and frame rate from the export settings. A codec retry reports progress again from zero. Cancellation reaches timeline sampling and codec waits. Progress reaches one after successful MP4 publication. [Timeline API](../include/huxerui/avkit/timeline.h)

Video clips and canvas overlays can store clockwise rotation around their destination center in physical canvas coordinates. The preview session retains a paused sample while a canvas gesture is active. Internal recomposition applies a transform delta to the sampled scene without decoding again. The delta operates in normalized project canvas coordinates and is applied after the target's evaluated transform. `PreviewFrame::FindLayout` returns a `TargetLayout` for the drawn target. Its `transform` maps from local coordinates to normalized project canvas coordinates, and its `local_bounds` stores measured content in those same local coordinates. `PreviewFrame::HitTest` takes a point in normalized project canvas coordinates, walks the same frame's layouts from front to back, and tests the inverse-mapped point against each target's local bounds. The optional filter lets the editor restrict selection without reproducing draw order. The editor maps view coordinates to the fitted picture before querying the frame and handles selection buttons separately. `SetTransform` accepts a complete local-to-canvas matrix in the same coordinates as `TargetLayout::transform`. `SetTransformDelta` accepts a canvas-space delta relative to the original layout at the paused position. Either call replaces the previous temporary transform and returns a request ID that the host can match against the presented frame when displaying gesture feedback. `ClearTransform`, a seek, playback, or a project revision change removes the temporary transform. An `EditTarget` identifies either a timeline clip or an overlay instance and exposes the corresponding typed `ClipId` or `InstanceId`. Timeline selection and paused recomposition use the same target type. `ProjectSnapshot::canvas_size` stores the authored dimensions used for numeric editing. `PreviewFrame::texture_size` describes the published texture. In the app, `preview_view_size` is the outer view extent in logical UI units, and `preview_content_rect` is the fitted image area in the same units. Releasing the gesture commits one undoable edit. The same committed rotation is used by preview and export.

Each timeline cursor opens only its selected video or audio decoder directly at the mapped source time. Sampling retires stale cursors before opening replacements. Audio sampling releases a clip's decoder when it reaches the trim end, including when one PCM block spans a cut.

The macOS timeline preview fills the available capacity of its 250 ms PCM queue before deciding whether to sample another picture. At startup and after a seek, it publishes the requested picture, primes audio, and requests playback. It then schedules up to two upcoming video entries within a rolling 400 ms lookahead. The lookahead also gives the sampling sequence time to collect the result before entry. The preview submits and seals the final PCM block together.

After the PCM clock first advances, preview uses steady elapsed time to pace pictures between device completion updates. The estimate stays within accepted PCM and at most 150 ms ahead of the confirmed position. It resets on seek or when playback leaves the playing state. A batched update can leave multiple pictures due. The preview tries the next picture if it still has a frame interval to compose before the 100 ms lateness threshold. It rechecks the clock after composition and discards pictures that miss the threshold. Once audio drains, the last in-range picture can still be published.

## macOS animated mask transition milestone

`ProjectEdit::SetTransition` gives a pair of adjacent, overlapping video clips on one track a stable `InstanceId`. Each clip supplies its own source-time mapping. Before the transition range the outgoing clip supplies the picture. At the exclusive end the incoming clip takes over. The range must fit both clips, and the clips share a destination rectangle. Their stickers retain individual instance IDs and clip-local layouts. Other visual tracks retain their ordinary compositing order. [Project API](../include/huxerui/avkit/project.h)

`SetTransitionFeather` stores a base value and a typed curve with hold and linear interpolation. `SetTransitionRange` preserves the instance ID. Moving the range keeps the local key times. Resizing scales the keys by the exact duration ratio and validates the proposed range and keys in the transaction. A key may sit at the exclusive end. The project stores the transition instance, mask resource key, and curve.

The transition system maps the half-open local offset to the registered `MaskSequenceData` and retains the selected frame as a coverage input. Both source pictures and the feather curve use the same timeline evaluation. The macOS example packages eight grayscale PNG frames and caches the decoded coverage by version and frame index as `R8Unorm` data textures. The bgfx shader reads numeric coverage, applies the sampled feather and optional inversion, and blends both source images. Preview and export consume the same timeline plan. [Timeline API](../include/huxerui/avkit/timeline.h) · [Masked blend shader](../src/render/bgfx/shaders/avkit_fs_masked_blend.sc)

During the overlap, EntityX builds one subtree for each clip and its spatial children. The video keeps its destination rectangle. Sticker transforms resolve through the clip into canvas coordinates, so coverage outside the clip remains visible up to the canvas edge. The renderer independently composes the two sides to canvas-sized attachments, samples both completed images, and blends them above lower tracks. The mask uses clip-local coordinates and clamps to the edge outside the shared clip rectangle. bgfx reuses the offscreen framebuffers between submissions. [Render plan](../include/huxerui/avkit/render.h)

## macOS thumbnail and waveform milestone

`ClipSource::reverse` reverses a 1× clip. `MapClipToSource` and `MapClipToProject` return ascending time ranges in either direction. Reverse video uses the frame immediately to the left of the mapped time. Reverse audio reads a short source window in increasing presentation time and outputs its sample frames in reverse order with channels intact. On Android, reverse AAC uses the in-process FFmpeg decoder to avoid MediaCodec startup on every audio window. [Project API](../include/huxerui/avkit/project.h)

The preview playback loop invokes the timing and preroll stages. Up to two workers prepare incoming reverse clips and eligible trimmed forward clips in entry order. A spare slot can prepare the next source window of an active reverse clip. The sampling sequence takes that result only when it reaches the window. Reverse decoders close after filling a window. For a forward entry, the worker transfers the cursor after its last call when `CodecNegotiation::allow_sequence_handoff` is set. The sampling sequence then owns subsequent calls and close. Fallback events are delivered on the sampling sequence. The native Lib-Media video adapter and FFmpeg opt in. On Web, preparation uses the software provider when worker threads are available. A missing result uses ordinary sampling. A rejected platform frame retries in software at the exact source PTS. [Timeline API](../include/huxerui/avkit/timeline.h) · [Codec API](../include/huxerui/avkit/codec.h)

Each video cache keeps up to 64 owned pictures within 64 MiB, or one CPU picture if it exceeds the byte budget. Android can cache independent GPU copies of opaque reverse frames, preserving the coded geometry and PTS while releasing the decoder's output slots. Background preparation of an active Android reverse window caches pictures that intersect the preview clock. Opaque decoder picture leases are limited to three, and other platform picture leases are limited to eight. A prepared forward cursor can reuse cached pictures or advance through up to one second of source time on a forward seek. Reverse seeks reuse a window covering the target picture. `Seek` cancels pending jobs and releases future cursors unless the caller supplies the exclusive end of the new lookahead. Up to two prepared entries strictly within that window can be retained, including live forward decoders. A later lookahead update releases preparation for entries it no longer selects. A full reset or project revision change releases the windows. Analysis and composition run at the visible sample time.

`AssetSampler` opens video-only and audio-only cursors on its owning worker sequence. Thumbnail requests report actual decoded PTS. The example selects an interior source time for each thumbnail cell. Lib-Media fits supported platform frames to a small external texture. The software fallback produces a small RGBA bitmap directly. Waveform buckets align to the audio track start and contain each channel's minimum and maximum decoded PCM value. The example maps whole buckets back to the visible clip and draws them in playback order. The cache keys include the asset path, file metadata, relink revision, track, and sampling resolution. Coarse buckets can merge two cached half-size buckets while preserving their extrema. [Sampling API](../include/huxerui/avkit/asset_sampling.h)

The example maintains one active background request and one pending viewport. A scroll, zoom, or relink advances the generation and requests cooperative cancellation. The reader wakes a cancelled codec wait, and the view checks the generation again before displaying results. The timeline retains overlapping samples while the new viewport fills. The first available picture fills unresolved cells on the same clip, and later samples replace their own project-time cells. AVKit's `OpenCanvasThumbnailSource` fits platform frames through Lib-Media. On Android, AVKit transfers the resulting GLES texture to a hardware-backed bitmap on a sampling context independent of the preview renderer. File thumbnail sampling prefers a platform video decoder on the worker and retries a rejected frame in software at the same source PTS. Waveform sampling uses independent audio cursors.

Omit the track and supply the active `TimelinePreviewSession` to request a PAG composition thumbnail. `AssetSampler` prepares the composition's visual inputs using independent software cursors at thumbnail resolution. The preview worker uses its existing bgfx device with an independent thumbnail target and render cache. During playback it admits one small GPU job at a time when the measured render cost fits before the next frame and the PCM queue has headroom. A cancelled request wakes a waiting caller and discards any in-flight GPU result. The small completed texture is read back as a Canvas bitmap. The cache uses the immutable composition and visual dependency records, local file stamps, local PTS and pixel extent. Splitting or moving clips can reuse matching source samples, and relinking affects all retained thumbnails that depend on the changed file. [Sampling API](../include/huxerui/avkit/asset_sampling.h)

### Music beats

`AssetAnalyzer::AnalyzeBeats` decodes the selected audio track on an independent cursor. It measures energy changes on a 10 ms grid, estimates the pulse from nearby attacks, and follows detected attacks through each rhythmic passage. The result contains ascending source timestamps, with no extrapolated beats in silent intervals. The analyzer caches completed beats by audio track and source version. Landmark analyses also use the requested source interval, landmark sets, and model inputs in their cache keys. [Asset analysis API](../include/huxerui/avkit/asset_analysis.h)

The preview example analyzes a selected independent audio clip on a cancellable worker. It maps beats from the source interval to every matching audio clip on the project clock, including trimmed, split, and reversed clips. A main-track cut within the snap distance can use the exact beat time. The editor commits that change through the ordinary trim or split transaction, so undo and redo restore the timeline placement. The project document stores the edit itself. The example keeps the analysis in its bounded session cache.

### Tracking anchor milestone

`TimelineSampler` and rendered export resolve tracking models from the project resources. The internal provider probes body, face, and hand landmark capabilities against the decoded frame’s format and storage before opening their model sessions. A face-only clip uses full-frame face tracks. Clips that use hand tracking derive regions from the body's `head`, `left_wrist`, and `right_wrist` landmarks. The provider returns each region index and a `face_center` or `wrist` landmark for association. Core checks confidence and position against that region and competing regions on the same frame. [Internal analysis contract](../src/analysis/analysis.h)

Stateless file models can request up to eight neighboring frames. A separate video decoder gathers their temporal windows in increasing source PTS order, including available frames outside the clip trim. Models with strict windows skip the target when a sample is missing. Each clip owns a generation and chooses its primary track from the source trim start when a valid reference is available. A missing part or temporarily absent primary hides its dependent stickers. A seek resets stateless reference sampling. The owner waits for the exact frame and job, and cancellation during inference retires the pending job and its sessions. Late completions release their retained resources through the provider.

A full-frame body provider can declare an ordered stateful session with no explicit neighbors. Core opens a separate video cursor at the clip's source trim start and advances it in source presentation order even when the first request is a seek or a reverse sample. It caches the selected person's anchor results, including absent results, under the exact source PTS in that clip. A seek reuses the completed prefix and advances it only when needed. A project revision or relink recreates the clip session. Export builds its own ordered prefix from the same trim. A cold seek near the end of a long clip may require substantial preroll.

A tracked sticker persists its subject part and semantic point names. The EntityX sticker layer is a spatial child of a tracking anchor within its clip. One point supplies a position. Two points also define the local pixel scale and direction. The Metal compositor applies the resulting affine draw in the fitted video coordinates, including in the clip offscreen passes. [Project API](../include/huxerui/avkit/project.h) · [Timeline API](../include/huxerui/avkit/timeline.h)

### YuNet face provider

The AVKit analysis provider uses ncnn 20261020 for CPU inference. Register the versioned FP32 graph and weights as files or bundled assets, and configure the graph as `NcnnModelKind::YuNetFace`. AVKit opens it on the first matching tracking request. Sessions accept unrotated SDR I420 CPU frames and report the face center and five named landmarks in visible-image coordinates. Use software decoding to supply these frames. [Model input API](../include/huxerui/avkit/resources.h) · [YuNet pack](../models/yunet/2023mar)

The first valid picture fixes the reference for the session. An empty or ambiguous reference leaves the session without a subject. Later samples need one eligible face and a close match to the eye-aligned luma patch from the reference. Each comparison uses that same reference, so requesting a target in a different playback order gives the same result for the same clip trim and input format. This selection heuristic is for a single subject. It can hide the sticker when the subject changes pose or lighting significantly. Run model inference and completion on the session's worker sequence. Cancellation skips the result before or after inference.

### ncnn body and hand provider

Register the four MediaPipe graph pairs with the `PersonDetector`, `BodyLandmarks`, `PalmDetector`, and `HandLandmarks` model roles. AVKit uses one provider for those graphs and the configured YuNet model. The two detector and landmark pairs run in ncnn on SDR I420 CPU pictures. Body analysis detects people in the full picture and reports 33 source-space landmarks. Hand analysis searches around the body-derived wrist regions and reports up to 21 landmarks per valid hand. A YuNet session can also process the head regions when the project uses both face and hand stickers. [Model preparation](../models/mediapipe/body-hand) · [Model input API](../include/huxerui/avkit/resources.h)

Each clip initializes its body session at the source trim and selects its primary person once. The session uses source-time motion prediction and normalized torso pose in a one-to-one assignment. Torso chroma contributes a small cost and can corroborate a recovery inside the motion gate. A track that loses a reliable match hides immediately. It needs three consecutive compatible observations before becoming visible again. When trajectories merge, recovery requires additional motion or appearance evidence. If the evidence remains ambiguous, the anchor stays hidden.

The body provider uses the head to stabilize motion prediction when hip landmarks move abruptly. If the pose crop collapses or pulls the torso toward another detected person, it retries with an upright crop centered below the detected head. A replacement needs a valid torso separated from neighboring detections. A short-gap tentative match can restart from the last confirmed track, with a fresh confirmation count.

Hand analysis checks the coarse palm and refined wrist against the closest body region. When the first crop yields no confirmed hand, the provider tries smaller wrist-centered crops with alternate orientations. If a strong palm detection from a measured region still lacks a verified wrist, the provider can reuse its current-frame palm points for a tighter, slightly rotated landmark crop. The alternate crop requires higher landmark confidence. Both detections must remain close to the same body wrist. On the ordered path, a lone visible wrist that stays in nearly the same position while its side label flips is treated as ambiguous. A missing or ambiguous wrist hides only its own sticker while the body track stays confirmed.

The ordered sampler uses the current body wrist for the first search. If it yields no verified hand, a second search for that side can translate the preceding source frame's verified wrist by the head displacement and adjust the center toward a nearby current body wrist. It submits the narrower region as `predicted`. Verified wrists from the first search retain their ownership and compete with retry candidates. Both searches use the target picture, and the two source frames must be adjacent and belong to the same confirmed person and clip.

When the next frame has a usable body wrist, its retry may use the preceding frame's verified hand from either search. When the current body wrist itself is unavailable, a predicted search also requires the preceding frame to have had a usable body wrist. The provider verifies the palm and refined wrist in the target picture, and Core rejects predicted matches near competing regions. Preview, seeks, reverse playback, and export use the same source-ordered result.

If the selected hand has no usable temporal reference after the first search, Core can extend the retry region along the same person's target-frame elbow-to-wrist vector. Both body joints must pass the confidence check. The optional `AnalysisRegion::forearm` carries that vector so the provider can inspect both sides of the projected forearm while validating the palm and refined wrist near its tip. This uses the existing retry for the missing hand and preserves verified hands as competing regions.

### ncnn portrait segmentation

Configure the MediaPipe Selfie Segmentation pack as `NcnnModelKind::MediaPipeSelfie` for default analysis. Configure the optional general PP-HumanSegV2-Lite pack as `NcnnModelKind::PPHumanSegV2Lite` for wide, full-body footage. Both use one unrotated SDR I420 CPU picture per job. The provider resizes the visible source to the pack's 256×256 planar RGB input and quantizes foreground probabilities into an `R8Unorm` image with top-left rows. The UV map is the identity because the grid covers the whole visible source. Select `CodecPolicy::SoftwareOnly` to supply the required CPU frames for timeline inference. [MediaPipe pack](../models/mediapipe/selfie-segmentation) · [PP-HumanSegV2-Lite pack](../models/paddle/pp-humansegv2-lite) · [Model input API](../include/huxerui/avkit/resources.h)

During editing, set `PortraitSegmentation::model_id` to the key passed to `ConfigureModel`, place the component value in `BackgroundReplacementSpec::mask`, and apply the spec with `ProjectEdit::SetBackground`. An empty model ID selects the provider default. The same provider can open both models for different clips of the same asset. An unavailable explicit model produces a diagnostic that names the requested ID.

On threaded builds, sessions of the same model share its inference worker. A timed-out preview job can retire while its ncnn extraction finishes, and a different model has its own worker. Cancelled jobs release their frame leases when retired. On Web builds without pthreads, inference runs inline and deadline checks can discard the result after inference completes. MediaPipe is tuned for close-range people. PP-HumanSegV2-Lite helps preserve people in wider shots. Both output single-frame foreground probabilities.

Prepare each pack with its own Python environment and output directory using PNNX 20261020. Verify both packs before collecting their four runtime files. Each generated pack keeps its own `LICENSE` and `SHA256SUMS` in its output directory.

```sh
pnnx="/path/to/pnnx"
models="$PWD/build/portrait-models"
python3 -m venv "$models/selfie-venv"
python3.11 -m venv "$models/wide-venv"
"$models/selfie-venv/bin/python" -m pip install onnx==1.22.0
"$models/wide-venv/bin/python" -m pip install paddle2onnx==1.3.1 onnx==1.19.1

"$models/selfie-venv/bin/python" models/mediapipe/selfie-segmentation/prepare.py "$pnnx" "$models/selfie"
"$models/wide-venv/bin/python" models/paddle/pp-humansegv2-lite/prepare.py "$pnnx" "$models/wide"
(cd "$models/selfie" && shasum -a 256 -c SHA256SUMS)
(cd "$models/wide" && shasum -a 256 -c SHA256SUMS)

pack="$models/runtime"
mkdir -p "$pack"
cp "$models/selfie/selfie.ncnn.param" "$models/selfie/selfie.ncnn.bin" "$pack/"
cp "$models/wide/pp_humansegv2_lite.ncnn.param" "$models/wide/pp_humansegv2_lite.ncnn.bin" "$pack/"
```
