#pragma once

/// @file
/// @brief Editable projects, immutable snapshots, source mapping, and persisted effect instances.
///
/// Link HuxerUI::AVKit. Edit a project on one owning sequence. Consumers can retain a committed
/// snapshot for independent playback, asset sampling, or export.

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <variant>
#include <vector>

#include <huxerui/avkit/component.h>
#include <huxerui/avkit/resources.h>
#include <huxerui/avkit/tracking_anchor.h>
#include <huxerui/file.h>
#include <huxerui/media_container.h>

namespace huxerui::avkit {

namespace detail { struct SceneTemplateAccess; }
struct CompositionData;

/// @brief A track ID in an imported file with its available presentation interval.
struct AssetTrack {
  /// Track identifier in the source container.
  std::uint32_t id;
  /// Media kind used to select a compatible timeline track.
  media::TrackKind kind;
  /// Available presentation interval on the source clock.
  TimeRange presentation;
  /// Visible dimensions after applying the source orientation, when known.
  std::optional<PixelSize> display_size;

  bool operator==(const AssetTrack&) const = default;
};

/// @brief Source file and track metadata, retained when the source file becomes unavailable.
struct AssetSource {
  /// Local file path, retained even if the file later becomes unavailable.
  File file;
  /// Imported tracks. The project accepts one track of each supported kind.
  std::vector<AssetTrack> tracks;
  /// A still uses its visual track duration as an insertion default and can be extended in an edit.
  bool still_image{};

  bool operator==(const AssetSource&) const = default;
};

/// @brief Trim and playback direction for a clip's selected source.
struct ClipSource {
  /// Imported media or a composition resource in the current project.
  ResourceRef asset;
  /// Track identifier in a media file. Empty for a composition.
  std::optional<std::uint32_t> track;
  /// Half-open trim on the source presentation clock.
  TimeRange range;
  /// Reads the trim in descending source time while project time advances.
  bool reverse{};

  bool operator==(const ClipSource&) const = default;
};

/// @brief Authored clip placement used by project edits and serialized projects.
/// Scene projection assigns the project TimeRange, resource, track, and any SourceTiming separately.
struct ClipTiming {
  /// Source selection, trim, and direction.
  ClipSource source;
  /// Half-open placement interval on the project clock.
  TimeRange timeline;

  bool operator==(const ClipTiming&) const = default;
};

/// @brief Maps the endpoints of a project subrange into source time.
/// @param clip Trim and project placement, including the source playback direction.
/// @param project Interval contained in the clip's project placement.
/// @return Ascending half-open source boundaries for either playback direction.
/// @throws std::invalid_argument If the interval is invalid or outside the clip.
TimeRange MapClipToSource(const ClipTiming& clip, TimeRange project);

/// @brief Maps the endpoints of a source subrange into project time.
/// @param clip Trim and project placement, including the source playback direction.
/// @param source Interval contained in the clip's source trim.
/// @return Ascending half-open project boundaries for either playback direction.
/// @throws std::invalid_argument If the interval is invalid or outside the trim.
TimeRange MapClipToProject(const ClipTiming& clip, TimeRange source);

/// @brief Transition instance between two adjacent visual clips.
struct TransitionInstance {
  /// Stable ID preserved when editing the overlap or its effect.
  InstanceId id;
  /// Outgoing and incoming clip IDs, respectively.
  ClipId from, to;
  /// Project-time overlap and the selected transition effect.
  TransitionSpec spec;

  bool operator==(const TransitionInstance&) const = default;
};

/// @brief How the editor presents a PAG instance.
enum class OverlayRole { Text, Subtitle, Sticker };

/// @brief Placement, timing, and optional clip attachment shared by drawable overlays.
struct OverlayParams {
  /// Half-open interval on the owning clock. Empty follows the full clip or capture.
  TimeRange range;
  /// Placement in normalized canvas, clip, or landmark anchor coordinates.
  Transform2D transform;
  /// Opacity multiplier in [0, 1].
  float opacity{1.0F};
  /// Optional tracked attachment on a clip. Placement is relative to the resolved anchor.
  std::optional<analysis::TrackingAnchor> anchor;
  /// Optional metric depth for a clip attachment.
  std::optional<OcclusionDepth> depth;
  /// Optional Entity name in the owner's script scope.
  std::string name;

  bool operator==(const OverlayParams&) const = default;
};

/// @brief One independently editable use of a still image.
struct ImageOverlayInstance {
  InstanceId id; ///< Stable instance ID once published.
  OverlayParams params;
  StillImageSource image; ///< Resource used to draw this instance.

  bool operator==(const ImageOverlayInstance&) const = default;
};

/// @brief One independently editable use of a PAG composition.
struct PagOverlayInstance {
  InstanceId id; ///< Stable instance ID once published.
  OverlayParams params;
  PagOverlay pag; ///< Resource, replacement values, and playback for this instance.
  OverlayRole role{OverlayRole::Sticker}; ///< Editor role shared by canvas and template instances.

  bool operator==(const PagOverlayInstance&) const = default;
};

/// @brief Typed overlay values sharing one back-to-front order.
/// Projects assign IDs on insertion. Capture requires unique nonzero IDs. Template inputs may omit them.
class Overlays {
public:
  Overlays() = default;

  Overlays(const Overlays&) = default;

  Overlays(Overlays&&) noexcept = default;

  Overlays& operator=(Overlays other) noexcept;

  /// @brief Appends a still image above the current overlays.
  /// @param overlay Instance value to retain.
  void Add(ImageOverlayInstance overlay);

  /// @brief Appends a PAG composition above the current overlays.
  /// @param overlay Instance value to retain.
  void Add(PagOverlayInstance overlay);

  /// @brief Returns a still image instance by its stable ID, or null if absent.
  /// @param id Published instance ID.
  const ImageOverlayInstance* FindImage(InstanceId id) const;

  /// @brief Returns a PAG instance by its stable ID, or null if absent.
  /// @param id Published instance ID.
  const PagOverlayInstance* FindPag(InstanceId id) const;

  /// @brief Returns common parameters by instance ID, or null if absent.
  /// @param id Published instance ID of either overlay type.
  const OverlayParams* FindParams(InstanceId id) const;

  /// @brief Visits the concrete instances in back-to-front order.
  /// @param visit Callable accepting a const reference to either instance type.
  template<class Visitor>
  void ForEach(Visitor&& visit) const {
    std::size_t image = 0, pag = 0;
    for (const auto kind : order_) {
      if (kind == Kind::Image) visit(images_[image++]);
      else visit(pag_[pag++]);
    }
  }

  /// @brief Returns the total number of instances in both groups.
  std::size_t Size() const noexcept { return order_.size(); }

  /// @brief Returns whether the collection has any instances.
  bool Empty() const noexcept { return order_.empty(); }

  bool operator==(const Overlays&) const = default;

private:
  friend class ProjectEdit;

  enum class Kind : std::uint8_t { Image, Pag };

  template<class T> void Append(std::vector<T>& group, Kind kind, T overlay);

  template<class T> bool Erase(std::vector<T>& group, Kind kind, InstanceId id);

  ImageOverlayInstance* EditImage(InstanceId id);

  PagOverlayInstance* EditPag(InstanceId id);

  OverlayParams* EditParams(InstanceId id);

  bool Remove(InstanceId id);

  std::vector<ImageOverlayInstance> images_;
  std::vector<PagOverlayInstance> pag_;
  /// Each occurrence selects the next value in the matching group.
  std::vector<Kind> order_;
};

/// @brief Authored background fill and its selected coverage source.
struct BackgroundReplacementSpec {
  /// Straight RGBA fill behind the covered foreground.
  Color color;
  /// Exactly one mask source, projected as a separate component on the clip entity.
  std::variant<PortraitSegmentation, StaticMask, AnimatedMask> mask;

  bool operator==(const BackgroundReplacementSpec&) const = default;
};

/// @brief Clip placement, picture effects, audio settings, and clip-local overlays.
struct TimelineClip {
  /// Stable identifier for edits and runtime projection.
  ClipId id;
  /// Source trim and playback direction mapped to the project interval.
  ClipTiming placement;
  /// Normalized canvas rectangle for a video clip.
  Rect destination{0, 0, 1, 1};
  /// Clip-local layers in back-to-front order.
  Overlays stickers;
  /// Color and coverage source applied to this video clip.
  std::optional<BackgroundReplacementSpec> background;
  /// Optional source-space crop and mirroring applied before placement.
  std::optional<SourceCrop> source_crop;
  /// On an audio clip, identifies the video clip that owns its original sound.
  std::optional<ClipId> audio_of;
  AudioMix audio_mix;
  /// Crop the source proportionally to cover the destination rectangle.
  bool fill{};
  float rotation_degrees{}; ///< Clockwise about the center of the destination in canvas pixels.
  std::optional<VoiceEffect> voice_effect; ///< Belongs to this clip's own or linked original audio.

  /// Original source trim retained for sampling after a split. The clip still occupies its own placement interval.
  std::optional<TimeRange> sampling_range;
  /// Skin smoothing and lower-face contour controls for this source.
  FaceBeauty beauty;
  /// Optional Entity name in the owner's script scope.
  std::string name;
  /// Post-layout animation and ordered effects on this clip's picture.
  TransformAnimation2D motion;
  EffectStack effects;

  bool operator==(const TimelineClip&) const = default;
};

/// @brief One visual or audio track and its clips in project time order.
struct TimelineTrack {
  /// Stable identifier used when inserting clips.
  TrackId id;
  /// Kind shared by all clips on this track.
  media::TrackKind kind;
  /// Clips sorted by their start time on the project clock.
  std::vector<TimelineClip> clips;

  bool operator==(const TimelineTrack&) const = default;
};

/// @brief One project-level frame script with its own Entity scope.
struct ProjectScript {
  InstanceId id;
  Script script;
  std::vector<EditTarget> targets;

  bool operator==(const ProjectScript&) const = default;
};

/// @brief Immutable project data shared by prepared edits, preview, export, and history.
/// Track order defines compositing order from bottom to top.
struct ProjectSnapshot {
  /// Authored canvas dimensions in pixels. Preview and export can use different render target sizes.
  PixelSize canvas_size;
  /// Project tracks. Video tracks compose in stored order.
  std::vector<TimelineTrack> tracks;
  /// Transitions between adjacent video clips.
  std::vector<TransitionInstance> transitions;
  /// Canvas layers drawn over the video tracks in stored order.
  Overlays overlays;
  /// Ordered frame scripts evaluated over the project clock.
  std::vector<ProjectScript> scripts;

  /// @brief Returns the full project interval, including overlays beyond the last clip.
  /// @return [0, end), where end is the latest clip or overlay end. An empty project has zero duration.
  TimeRange Range() const;

  /// @brief Reports whether the target covers an interior split point outside any clip overlap.
  /// @param target Canvas overlay, visual clip, or audio clip to split.
  /// @param at Requested cut on the project clock.
  bool CanSplit(EditTarget target, media::MediaTimestamp at) const;

  /// @brief Isolates one visual clip and its linked sound for a source preview on the existing canvas.
  /// The copy uses the clip's trim and direction, starts at zero and displays the complete source picture.
  /// @param id Stable ID of the visual clip in this snapshot.
  /// @return Independent preview snapshot retaining the original media catalog and clip ID.
  /// @throws std::invalid_argument If the requested ID does not identify a visual clip.
  std::shared_ptr<const ProjectSnapshot> ClipPreview(ClipId id) const;

  /// @brief Returns keys of media whose source files are unavailable.
  std::vector<ResourceRef> MissingAssets() const;

  /// @brief Returns imported media in registration order, including unavailable files.
  std::vector<std::pair<ResourceRef, std::shared_ptr<const AssetSource>>> Assets() const;

  /// @brief Returns retained media metadata, or empty if the key does not name imported media.
  /// @param resource Stable resource key used by clips.
  std::shared_ptr<const AssetSource> FindAsset(const ResourceRef& resource) const;

  /// @brief Borrows a composite source from this snapshot, or returns null for another resource type.
  /// @param resource Key used in the clip's source selection.
  const CompositionData* FindComposition(const ResourceRef& resource) const;

  /// @brief Returns PAG metadata borrowed from this snapshot, or null if absent.
  /// @param resource Key of the composition whose editable slots are needed.
  const PagMetadata* FindPagMetadata(const ResourceRef& resource) const;

private:
  friend class Project;
  friend class ProjectEdit;
  friend struct detail::ResourceAccess;
  std::shared_ptr<const detail::ResourceCatalog> resources_;
};

/// @brief Transaction-local draft operations. Use only during a Project edit callback.
class ProjectEdit {
public:
  ProjectEdit(const ProjectEdit&) = delete;

  ProjectEdit& operator=(const ProjectEdit&) = delete;

  /// @brief Imports a file and its track metadata into the draft.
  /// @param source Local media file and inspected track metadata.
  /// @param resource Explicit key, such as a template media key. Empty allocates a project media key.
  /// @return Resource reference used by clips, templates, and asset sampling.
  /// @throws std::invalid_argument If the file is unavailable or the track metadata is invalid.
  ResourceRef Import(AssetSource source, ResourceRef resource = {});

  /// @brief Inspects and registers a still image, video, or audio file in the same edit.
  /// @param file Local media selected by the caller.
  /// @param kind Visual input or independent audio input.
  /// @param resource Explicit key. Empty allocates a project media key.
  /// @param image_duration Default placement duration when the file is a still image.
  ResourceRef Import(const File& file, media::TrackKind kind, ResourceRef resource = {},
                     media::MediaTimestamp image_duration = {3, 1});

  /// @brief Adds new resource entries to this draft. An existing key must refer to the same registered record.
  /// @param resources Inputs to include in this revision and its undo history.
  void RegisterResources(const ResourceInputs& resources);

  /// @brief Appends a video or audio track and returns its stable ID.
  /// @param kind Video for a composited track or audio for a mixed track.
  TrackId AddTrack(media::TrackKind kind);

  /// @brief Creates a clip on the supplied track and returns its stable ID.
  /// @param track ID of an existing track whose kind matches the source.
  /// @param placement Selected source, trim, direction, and project interval. The intervals must have equal duration.
  ClipId InsertClip(TrackId track, ClipTiming placement);

  /// @brief Replaces one visual slot in this clip's own copy of its composition.
  /// @param clip Stable ID of the composite clip to edit.
  /// @param entity_key Authored key of the immediate child carrying the PAG input slot.
  /// @param source Imported visual source and its track. Video starts at the selected trim and holds its last frame
  /// if the slot is longer. A still is displayed throughout the slot's authored local interval.
  void SetCompositionSlotSource(ClipId clip, std::string_view entity_key, ClipSource source);

  /// @brief Places a still image on a visual track without opening a video decoder.
  /// @param track Destination visual track.
  /// @param asset Imported still image.
  /// @param start Position on the project clock.
  /// @param duration Positive interval. Omit to use the asset's configured insertion duration.
  /// @return Stable ID for this use of the image.
  ClipId InsertImage(TrackId track, ResourceRef asset, media::MediaTimestamp start,
                     std::optional<media::MediaTimestamp> duration = {});

  /// @brief Changes the placement or trim of an existing clip.
  /// Updates the project interval, direction, and source trim boundaries of linked original audio in the same edit.
  /// @param clip Stable ID of the clip to edit.
  /// @param placement Replacement source and project timing.
  void SetClip(ClipId clip, ClipTiming placement);

  /// @brief Trims a main-track clip and shifts following clips and their transitions in the same edit.
  /// @param clip Stable identifier on the first visual track.
  /// @param placement New trim and project placement.
  void RippleTrim(ClipId clip, ClipTiming placement);

  /// @brief Divides the target at a project timestamp and keeps the left instance ID.
  /// Linked picture and sound are divided together. Overlay order and continued effect timing are preserved.
  /// @param target Canvas overlay or timeline clip. Linked audio uses its picture's selection and overlap.
  /// @param at Interior boundary on the project clock, outside any overlapping transition clips.
  /// @return Target of the new right segment, of the same type as the requested target.
  /// @throws std::invalid_argument If CanSplit rejects the target or timestamp.
  EditTarget Split(EditTarget target, media::MediaTimestamp at);

  /// @brief Sets normalized canvas bounds for a clip.
  /// @param clip Video clip to position.
  /// @param destination Normalized canvas rectangle with positive extent. The canvas clips overflow.
  void SetLayout(ClipId clip, Rect destination);

  /// @brief Sets clockwise picture rotation around the center of the destination.
  /// @param clip Video clip whose rotation changes.
  /// @param degrees Finite clockwise angle in degrees, evaluated using the physical canvas aspect ratio.
  void SetClipRotation(ClipId clip, float degrees);

  /// @brief Removes a clip, its bound original audio, and its transitions.
  /// @param clip Stable clip ID. Removing linked audio also clears its owner's voice effect.
  void RemoveClip(ClipId clip);

  /// @brief Chooses between fitting the complete image and covering the clip rectangle.
  /// @param clip Video clip whose picture fit changes.
  /// @param fill True to cover the rectangle by cropping. False fits the complete picture.
  void SetClipFill(ClipId clip, bool fill);

  /// @brief Sets the authored canvas dimensions in pixels.
  /// @param canvas_size Positive authored width and height in pixels. Existing normalized layouts scale with the canvas.
  void SetCanvasSize(PixelSize canvas_size);

  /// @brief Attaches audio to its video clip, or exposes it as independent audio when detached.
  /// The edit transfers the voice effect between the original audio record and its video owner.
  /// @param audio Audio clip to attach or detach.
  /// @param video Video clip using the same asset, project interval, and playback direction. Pass empty to detach.
  void BindAudio(ClipId audio, std::optional<ClipId> video);

  /// @brief Sets the mix parameters for an audio clip.
  /// @param audio ID of the audio clip, including a clip that stores linked original sound.
  /// @param mix Gain, mute state, and fades. Preserve the fade offsets to retain the envelope after splitting.
  void SetAudioMix(ClipId audio, AudioMix mix);

  /// @brief Sets the voice effect on an independent audio clip or the owner of linked audio.
  /// @param clip Independent audio clip, a linked audio record, or the video clip that owns it.
  /// @param effect Processing to apply. Pass empty to clear it.
  void SetVoiceEffect(ClipId clip, std::optional<VoiceEffect> effect);

  /// @brief Appends a canvas overlay at the top of the overlay order.
  /// @param overlay Overlay content and placement. AVKit assigns its ID.
  /// @return Stable ID of the new instance.
  InstanceId AddOverlay(ImageOverlayInstance overlay);

  /// @brief Appends a PAG canvas overlay above the current overlays.
  /// @param overlay Composition and placement. AVKit assigns its ID.
  /// @return Stable ID of the new instance.
  InstanceId AddOverlay(PagOverlayInstance overlay);

  /// @brief Replaces an existing canvas overlay in place.
  /// @param overlay Complete replacement value carrying the existing instance ID.
  void SetOverlay(ImageOverlayInstance overlay);

  /// @brief Replaces a PAG canvas overlay and keeps its stacking position.
  /// @param overlay Replacement PAG value carrying the existing instance ID.
  void SetOverlay(PagOverlayInstance overlay);

  /// @brief Updates placement and timing on a canvas overlay of either type.
  /// @param id Stable ID of the instance to edit.
  /// @param params New common parameters. The instance keeps its content and stacking position.
  void SetOverlayParams(InstanceId id, OverlayParams params);

  /// @brief Removes one canvas overlay from the draft.
  /// @param id Stable ID of the overlay to remove.
  void RemoveOverlay(InstanceId id);

  /// @brief Sets or removes a visual clip's background and its coverage source.
  /// @param clip Video clip that receives the background.
  /// @param background Replacement color and mask source. Pass empty to clear the effect.
  void SetBackground(ClipId clip, std::optional<BackgroundReplacementSpec> background);

  /// @brief Sets the source aperture, rotation, and mirroring before fitting a visual clip to its layer.
  /// @param clip Video or still-image clip whose source geometry changes.
  /// @param crop Crop in oriented source coordinates. Pass empty to reset source geometry.
  void SetSourceCrop(ClipId clip, std::optional<SourceCrop> crop);

  /// @brief Applies single-face beauty to one visual clip before compositing it.
  /// @param clip Visual clip whose picture is processed.
  /// @param beauty Skin, face and eye shaping, and lipstick settings with amounts and tint channels in [0, 1].
  void SetFaceBeauty(ClipId clip, FaceBeauty beauty);

  /// @brief Changes the resource of a packaged mask while preserving its channel, playback, and inversion.
  /// @param clip Video clip with a static or animated packaged mask.
  /// @param resource Versioned reference to a resource of the same mask kind.
  /// @throws std::invalid_argument If the clip has no packaged mask binding.
  void SetBackgroundMaskResource(ClipId clip, ResourceRef resource);

  /// @brief Attaches an independently editable sticker to a visual clip.
  /// @param clip Owning video clip.
  /// @param spec Content, clip-local placement, and optional timing, tracking, and depth settings.
  /// @return Stable ID of the new sticker instance.
  InstanceId AddSticker(ClipId clip, ImageOverlayInstance spec);

  /// @brief Attaches a PAG overlay to a visual clip.
  /// @param clip Owning video clip.
  /// @param spec Composition and clip-local placement, with optional tracking and depth.
  /// @return Stable ID of the new sticker instance.
  InstanceId AddSticker(ClipId clip, PagOverlayInstance spec);

  /// @brief Sets an instance's bounds in its clip or anchor coordinates.
  /// @param instance ID returned by AddSticker.
  /// @param destination Positive rectangle in normalized clip coordinates, or landmark anchor coordinates when tracked.
  void SetStickerLayout(InstanceId instance, Rect destination);

  /// @brief Replaces all slot values on an animated sticker. Pass an empty set to restore authored content.
  /// @param instance ID of an existing PAG sticker.
  /// @param replacements Complete set of named text and image overrides.
  /// @throws std::invalid_argument If the sticker does not have PAG content.
  void SetStickerReplacements(InstanceId instance, PagReplacements replacements);

  /// @brief Creates or updates a transition on one visual track.
  /// @param from Outgoing clip.
  /// @param to Adjacent incoming clip on the same track.
  /// @param spec Project-time overlap and the effect to evaluate in it.
  /// @return The stable new or existing transition ID.
  InstanceId SetTransition(ClipId from, ClipId to, TransitionSpec spec);

  /// @brief Creates or updates a programmable transition between adjacent video clips.
  /// @param from Outgoing video clip.
  /// @param to Incoming video clip.
  /// @param range Half-open overlap on the project clock, contained in both clips.
  /// @param program Effect with from and to inputs and its optional script controller.
  /// @return The stable new or existing transition ID.
  InstanceId SetTransition(ClipId from, ClipId to, TimeRange range, ProgramTransition program);

  /// @brief Appends a single-input effect to a visual clip. Effects run in insertion order before attached overlays.
  /// @param clip Owning video or still-image clip.
  /// @param range Half-open clip-local interval. The default-constructed range follows the whole clip.
  /// @param effect Program with a source input and this instance's parameter overrides.
  /// @return Stable ID used to edit the effect instance.
  InstanceId AddEffect(ClipId clip, TimeRange range, RenderEffect effect);

  /// @brief Replaces all scalar overrides on a clip effect or a programmable transition.
  /// @param id Stable instance identifier returned when the effect was created.
  /// @param parameters Values and local curves keyed by program parameter name. Omitted values use program defaults.
  /// @throws std::invalid_argument If the instance is unknown or the overrides are invalid.
  void SetEffectParameters(InstanceId id, std::vector<ScalarParameter> parameters);

  /// @brief Replaces the animation applied after the clip's base layout.
  /// @param clip Owning video clip.
  /// @param motion Clip-local transforms, interpolation, and framing options. Empty keys remove motion.
  void SetTransformAnimation(ClipId clip, TransformAnimation2D motion);

  /// @brief Changes the overlap and scales parameter key times if the duration changes.
  /// Moving the interval without resizing it keeps the existing local key times.
  /// @param instance Stable transition ID.
  /// @param range New half-open overlap on the project clock.
  void SetTransitionRange(InstanceId instance, TimeRange range);

  /// @brief Replaces the feather value and its optional local keyframes.
  /// @param instance ID of a mask transition.
  /// @param feather Base value in [0, 1] used when the curve is empty.
  /// @param keys Optional curve with strictly increasing times relative to the start of the transition.
  /// @throws std::invalid_argument If the transition does not have a mask effect.
  void SetTransitionFeather(InstanceId instance, float feather, std::vector<Keyframe<float>> keys = {});

  /// @brief Sets the Entity name on a clip.
  /// @param id Clip to name.
  /// @param name Name visible to the owning script scope. Empty clears it.
  void SetClipName(ClipId id, std::string name);

  /// @brief Adds a frame script to the project with its own Entity namespace.
  /// @param script Module reference, frame entry kind, and optional parameter curves.
  /// @param targets Stable identities of clips or overlays visible to this script.
  InstanceId AddScript(Script script, std::vector<EditTarget> targets);

  /// @brief Removes a project-level frame script without removing its targets.
  /// @param id Stable script instance identifier.
  void RemoveScript(InstanceId id);

  /// @brief Removes the transition from the draft.
  /// @param instance Stable ID of the transition to remove.
  void RemoveTransition(InstanceId instance);

  /// @brief Updates the stored location of an imported media file.
  /// @param asset Key shared by all uses of this media.
  /// @param file Available file at the new location of the original media.
  void Relink(const ResourceRef& asset, File file);

private:
  friend class Project;
  friend struct detail::SceneTemplateAccess;

  ProjectEdit(ProjectSnapshot& draft, std::uint64_t& next_id) : draft_(draft), next_id_(next_id) {}

  ResourceRef AddComposition(CompositionData composition);

  InstanceId AppendEffect(ClipId clip, EffectInstance effect);

  std::uint64_t AllocateId();
  TimelineClip& Clip(ClipId clip);
  Overlays& Stickers(InstanceId instance);

  template<class T> InstanceId AppendOverlay(Overlays& overlays, T overlay);

  ProjectSnapshot& draft_;
  std::uint64_t& next_id_;
};

/// @brief Stable identity of a committed revision within a project.
struct RevisionId {
  std::uint64_t value{};

  bool operator==(const RevisionId&) const = default;
};

/// @brief Validated candidate tied to the active project revision when it was prepared.
class PreparedEdit {
public:
  /// @brief Returns the candidate for preview or other read-only consumers.
  std::shared_ptr<const ProjectSnapshot> Snapshot() const { return snapshot_; }

private:
  friend class Project;
  friend struct detail::SceneTemplateAccess;

  PreparedEdit(std::shared_ptr<const ProjectSnapshot> base, std::shared_ptr<const ProjectSnapshot> snapshot,
      std::uint64_t generation, std::uint64_t next_id);

  std::shared_ptr<const ProjectSnapshot> base_, snapshot_;
  std::uint64_t generation_, next_id_;
  bool require_available_media_{};
};

/// @brief Owns project revisions and in-memory undo and redo history on one sequence.
class Project {
public:
  /// @brief Creates an empty project with the given physical canvas size.
  /// @param canvas_size Positive authored width and height in pixels.
  /// @param resources Initial resources such as bundled effects and model files.
  explicit Project(PixelSize canvas_size, const ResourceInputs& resources = {});

  /// @brief Starts an editable project from a validated snapshot with empty undo and redo history.
  /// @param snapshot Initial project data with valid stable IDs and timeline layout.
  /// @return Editable project whose initial revision contains the supplied data.
  /// @throws std::invalid_argument If the snapshot violates the project constraints.
  static Project FromSnapshot(ProjectSnapshot snapshot);

  Project(const Project&) = delete;

  Project& operator=(const Project&) = delete;

  Project(Project&&) noexcept = default;

  Project& operator=(Project&&) noexcept = default;

  /// @brief Returns a retained immutable view of the current revision.
  std::shared_ptr<const ProjectSnapshot> Snapshot() const { return history_[head_].snapshot; }

  /// @brief Validates edit operations and returns a candidate without moving the history cursor.
  /// @param changes Synchronous callback. The ProjectEdit reference is valid only during this call.
  /// @return A retained candidate based on the current revision.
  PreparedEdit PrepareEdit(const std::function<void(ProjectEdit&)>& changes) const;

  /// @brief Commits the validated candidate as one undoable revision.
  /// @param edit Candidate prepared on the current project since the last history change.
  /// @return The committed candidate, or the current snapshot for a no-op.
  /// @throws std::invalid_argument If the candidate belongs to another project or is stale.
  std::shared_ptr<const ProjectSnapshot> CommitEdit(const PreparedEdit& edit);

  /// @brief Runs changes against a draft and publishes a new revision after validation.
  /// @param changes Synchronous callback. The ProjectEdit reference is valid only during this call.
  /// @return The committed revision. A rejected or interrupted edit preserves the previous revision.
  std::shared_ptr<const ProjectSnapshot> Edit(const std::function<void(ProjectEdit&)>& changes);

  /// @brief Returns the stable identifier at the current history position.
  RevisionId CurrentRevision() const { return history_[head_].id; }

  /// @brief Lists retained revisions in edit order, including the redo tail.
  std::vector<RevisionId> History() const;

  /// @brief Reads a retained revision without moving the history cursor.
  /// @param id Revision identifier from this project.
  /// @return The retained snapshot, or empty if the revision is unavailable.
  std::shared_ptr<const ProjectSnapshot> FindRevision(RevisionId id) const;

  /// @brief Selects a retained revision and preserves both sides of the history cursor.
  /// @param id Revision identifier from this project.
  /// @return True if the revision exists. An unavailable revision leaves the cursor in place.
  bool Checkout(RevisionId id);

  /// @brief Returns whether there is an edit to undo.
  bool CanUndo() const noexcept { return head_ != 0; }

  /// @brief Returns whether there is an undone edit to restore.
  bool CanRedo() const noexcept { return head_ + 1 < history_.size(); }

  /// @brief Selects the preceding revision, or returns false at the beginning of history.
  bool Undo();

  /// @brief Selects the following revision, or returns false at the end of history.
  bool Redo();

  /// @brief Saves the current revision and stable identifiers to a local project document.
  /// The writer publishes the completed document from a sibling temporary file.
  /// @param destination Local .avkit document to publish. The path must differ from every local resource path.
  /// @throws std::runtime_error On an I/O failure before publication.
  void Save(const File& destination) const;

  /// @brief Opens a supported project document. Unavailable source paths remain available for relinking.
  /// @param source Local document using the current v1 layout.
  /// @param resources Supplies bundled resources and template recipes by their registered keys.
  /// @return An editable project with the stored revision and an empty undo history.
  /// @throws std::runtime_error If the document cannot be read or parsed.
  static Project Open(const File& source, const ResourceInputs& resources = {});

private:
  struct Revision {
    RevisionId id;
    std::shared_ptr<const ProjectSnapshot> snapshot;
  };

  explicit Project(ProjectSnapshot snapshot, RevisionId revision = {}, std::uint64_t next_id = 0,
      RevisionId latest_revision = {});

  std::vector<Revision>::const_iterator FindHistory(RevisionId id) const;
  void SelectHistory(std::size_t index);

  std::vector<Revision> history_;
  std::size_t head_{};
  RevisionId latest_revision_;
  std::uint64_t generation_{}, next_id_{};
  mutable bool editing_{};
};

} // namespace huxerui::avkit
