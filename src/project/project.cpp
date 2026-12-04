#include "project_internal.h"
#include "support/animation.h"
#include "support/face_beauty.h"

#include "project/resource_catalog.h"
#include "project/scene_template_internal.h"

#include <algorithm>
#include <cmath>
#include <stdexcept>
#include <unordered_map>
#include <unordered_set>
#include <utility>

#include "support/media_time.h"
#include "support/geometry.h"

namespace huxerui::avkit {
namespace {

using detail::Before;
using detail::Difference;
using detail::Add;
using media::TrackKind;
using media::MediaTimestamp;

void Check(bool condition, const char* message) {
  if (!condition) throw std::invalid_argument(message);
}

template<class Range, class Id>
decltype(auto) Find(Range& entries, Id id, const char* message) {
  const auto found = std::ranges::find(entries, id, &Range::value_type::id);
  if (found == entries.end()) throw std::invalid_argument(message);
  return *found;
}

void ValidateRange(TimeRange range) {
  Check(range.start.timescale && range.end.timescale && !Before(range.start, {}) && Before(range.start, range.end),
        "Expected a nonempty, nonnegative time range");
}

TimeRange MapInterval(TimeRange interval, TimeRange from, TimeRange to, bool reverse) {
  ValidateRange(interval);
  Check(!Before(interval.start, from.start) && !Before(from.end, interval.end), "Interval exceeds the clip range");
  const auto start = Difference(interval.start, from.start), end = Difference(interval.end, from.start);
  return reverse ? TimeRange{Difference(to.end, end), Difference(to.end, start)}
                 : TimeRange{Add(to.start, start), Add(to.start, end)};
}

void ValidateRect(Rect rect) {
  Check(std::isfinite(rect.x) && std::isfinite(rect.y) && std::isfinite(rect.width) && std::isfinite(rect.height) &&
            !rect.IsEmpty(), "Expected a finite destination with positive size");
}

bool HasResourceKey(const ResourceRef& resource) {
  return !resource.key.empty();
}

void ValidatePagReplacements(const PagReplacements& replacements) {
  std::unordered_set<std::string_view> slots;
  const auto check_slot = [&](const std::string& slot) {
    Check(!slot.empty() && slots.insert(slot).second, "PAG replacement slots must be nonempty and unique");
  };
  const auto check_color = [](const std::optional<Color>& color) {
    if (!color) return;
    for (const auto value : {color->red, color->green, color->blue, color->alpha})
      Check(value >= 0 && value <= 1, "PAG text colors must be in [0, 1]");
  };
  for (const auto& text : replacements.texts) {
    check_slot(text.slot);
    Check(!text.font || HasResourceKey(*text.font), "PAG text font needs a resource key");
    Check(!text.size_scale || (*text.size_scale >= 0.25F && *text.size_scale <= 4.0F), "Invalid PAG text size");
    check_color(text.foreground);
    check_color(text.background);
  }
  for (const auto& image : replacements.images) {
    check_slot(image.slot);
    Check(HasResourceKey(image.image), "PAG image replacement needs a resource key");
  }
}

void ValidateOverlay(const ImageOverlayInstance& overlay) {
  Check(HasResourceKey(overlay.image.resource), "An image overlay needs a resource key");
}

bool Nonnegative(MediaTimestamp time) {
  return time.timescale && time.ticks >= 0;
}

void ValidateOverlay(const PagOverlayInstance& overlay) {
  const auto& pag = overlay.pag;
  Check(HasResourceKey(pag.resource), "A PAG overlay needs a resource key");
  Check(pag.playback == AnimationPlayback::Loop || pag.playback == AnimationPlayback::HoldLast,
        "Invalid PAG playback mode");
  Check(Nonnegative(pag.animation_offset), "Invalid PAG animation offset");
  ValidatePagReplacements(pag.replacements);
  switch (overlay.role) {
    case OverlayRole::Text:
    case OverlayRole::Subtitle:
    case OverlayRole::Sticker:
      return;
  }
  throw std::invalid_argument("Unsupported overlay role");
}

void ValidateOverlayParams(const OverlayParams& params, bool attached) {
  Check(params.name.size() <= 80 && params.name.find('\0') == std::string::npos, "Invalid overlay Entity name");
  const auto& transform = params.transform;
  ValidateRect({transform.translation.x, transform.translation.y, transform.scale.width, transform.scale.height});
  Check(std::isfinite(transform.rotation_degrees) && std::isfinite(transform.pivot.x) &&
            std::isfinite(transform.pivot.y), "Expected a finite overlay rotation and pivot");
  Check(params.opacity >= 0 && params.opacity <= 1, "Invalid overlay opacity");
  if (!attached || params.range != TimeRange{}) ValidateRange(params.range);
  Check(attached || (!params.anchor && !params.depth), "Canvas overlays require clip attachment for tracking or depth");
  if (const auto& depth = params.depth)
    Check(std::isfinite(depth->meters) && depth->meters > 0, "Sticker depth must be positive and finite");
  if (const auto& anchor = params.anchor) {
    using enum analysis::TrackedPart;
    Check(anchor->part == Face || anchor->part == LeftHand || anchor->part == RightHand || anchor->part == Body,
          "Sticker needs a supported tracked part");
    Check(!anchor->point.empty() &&
              (!anchor->axis_point || (!anchor->axis_point->empty() && *anchor->axis_point != anchor->point)),
          "Sticker anchor needs distinct, nonempty landmark names");
  }
}

template<class Group>
auto FindOverlay(Group& values, InstanceId id) {
  const auto it = std::ranges::find(values, id, &Group::value_type::id);
  return it == values.end() ? nullptr : &*it;
}

template<class Snapshot>
auto FindClipTrack(Snapshot& project, ClipId id) {
  const auto track = std::ranges::find_if(project.tracks, [&](const auto& entry) {
    return std::ranges::find(entry.clips, id, &TimelineClip::id) != entry.clips.end();
  });
  return track == project.tracks.end() ? nullptr : &*track;
}

bool ContainsRange(TimeRange outer, TimeRange inner) {
  return !Before(inner.start, outer.start) && !Before(outer.end, inner.end);
}

bool CanCut(TimeRange range, MediaTimestamp at) {
  return Before(range.start, at) && Before(at, range.end);
}

void AdvanceOverlay(ImageOverlayInstance&, MediaTimestamp) {}

void AdvanceOverlay(PagOverlayInstance& overlay, MediaTimestamp elapsed) {
  overlay.pag.animation_offset = Add(overlay.pag.animation_offset, elapsed);
}

std::pair<TimelineClip, TimelineClip> DivideClip(const TimelineClip& original, MediaTimestamp at) {
  auto left = original;
  auto right = original;
  left.placement.timeline.end = at;
  right.placement.timeline.start = at;
  left.placement.source.range = MapClipToSource(original.placement, left.placement.timeline);
  right.placement.source.range = MapClipToSource(original.placement, right.placement.timeline);
  left.sampling_range = right.sampling_range = original.sampling_range.value_or(original.placement.source.range);
  const auto elapsed = Difference(at, original.placement.timeline.start);
  if (left.audio_mix.fade_out.ticks)
    left.audio_mix.fade_out_remaining = Add(left.audio_mix.fade_out_remaining,
                                           Difference(original.placement.timeline.end, at));
  if (right.audio_mix.fade_in.ticks)
    right.audio_mix.fade_in_elapsed = Add(right.audio_mix.fade_in_elapsed, elapsed);
  if (right.background) {
    if (auto* mask = std::get_if<AnimatedMask>(&right.background->mask))
      mask->animation_offset = Add(mask->animation_offset, elapsed);
  }
  return {std::move(left), std::move(right)};
}

void ValidateParameters(std::span<const ScalarParameter> parameters, std::optional<MediaTimestamp> duration = {}) {
  Check(parameters.size() <= 32, "Too many effect or script parameters");
  std::unordered_set<std::string> names;
  for (const auto& parameter : parameters) {
    Check(!parameter.name.empty() && parameter.name.size() <= 80 && parameter.name.find('\0') == std::string::npos &&
          names.insert(parameter.name).second &&
          std::isfinite(parameter.value), "Invalid or duplicate JavaScript parameter");
    std::optional<media::MediaTimestamp> previous;
    for (const auto& key : parameter.keys) {
      Check(key.time.timescale && !Before(key.time, {}) && (!duration || !Before(*duration, key.time)) &&
          (!previous || Before(*previous, key.time)) && std::isfinite(key.value) &&
          detail::ValidInterpolation(key.interpolation),
          "Invalid JavaScript parameter keyframe");
      previous = key.time;
    }
  }
}

void ValidateScript(const Script& script, ScriptKind kind, std::optional<MediaTimestamp> duration = {}) {
  Check(script.kind == kind && HasResourceKey(script.resource), "Invalid JavaScript entry point");
  ValidateParameters(script.parameters, duration);
}

void ValidateEffect(const RenderEffect& effect, std::optional<MediaTimestamp> duration = {}) {
  Check(HasResourceKey(effect.program), "An effect needs a program key");
  ValidateParameters(effect.parameters, duration);
}

void ValidateEffectInstance(const EffectInstance& instance) {
  if (instance.range != TimeRange{}) ValidateRange(instance.range);
  Check(instance.offset.timescale && !Before(instance.offset, {}), "Invalid clip effect offset");
  ValidateEffect(instance.effect);
}

void ValidateMotion(const TransformAnimation2D& motion) {
  Check(motion.offset.timescale && !Before(motion.offset, {}), "Invalid motion curve offset");
  Check(Rect{0, 0, 1, 1}.Contains(motion.scale_anchor), "Invalid scale anchor");
  std::optional<MediaTimestamp> previous;
  for (const auto& key : motion.keys) {
    Check(key.time.timescale && !Before(key.time, {}) && (!previous || Before(*previous, key.time)) &&
          key.value.Validate() && detail::ValidInterpolation(key.interpolation),
          "Invalid transform keyframe");
    previous = key.time;
  }
}

void ValidateTransition(const TransitionSpec& spec) {
  ValidateRange(spec.range);
  const auto duration = Difference(spec.range.end, spec.range.start);
  if (const auto* program = std::get_if<ProgramTransition>(&spec.effect)) {
    ValidateEffect(program->effect, duration);
    if (program->script) ValidateScript(*program->script, ScriptKind::Transition, duration);
    return;
  }
  if (const auto* animation = std::get_if<PagTransition>(&spec.effect)) {
    Check(HasResourceKey(animation->resource), "A PAG transition needs a resource key");
    return;
  }
  const auto& mask = std::get<MaskTransition>(spec.effect);
  Check(HasResourceKey(mask.resource), "A transition needs a mask resource key");
  const auto coverage = [](float value) { return std::isfinite(value) && value >= 0 && value <= 1; };
  Check(coverage(mask.feather), "Transition feather must be between zero and one");
  std::optional<media::MediaTimestamp> previous;
  for (const auto& key : mask.feather_keys) {
    Check(key.time.timescale && !Before(key.time, {}) && !Before(duration, key.time) &&
          (!previous || Before(*previous, key.time)), "Transition keys must increase within the local duration");
    Check(coverage(key.value) && detail::ValidInterpolation(key.interpolation),
          "Invalid transition feather key");
    previous = key.time;
  }
}

void ValidateAsset(const AssetSource& source) {
  Check(!source.tracks.empty(), "The asset has no tracks");
  if (source.still_image)
    Check(source.tracks.size() == 1 && source.tracks.front().kind == TrackKind::Video &&
          source.tracks.front().display_size.has_value(), "A still image needs one visual track and its dimensions");
  std::unordered_set<std::uint32_t> ids;
  std::unordered_set<TrackKind> kinds;
  for (const auto& track : source.tracks) {
    Check((track.kind == TrackKind::Video || track.kind == TrackKind::Audio) &&
              track.id && ids.insert(track.id).second && kinds.insert(track.kind).second,
          "Expected a single source track per media kind");
    ValidateRange(track.presentation);
    if (track.display_size)
      Check(track.kind == TrackKind::Video && track.display_size->width && track.display_size->height,
            "Invalid source display dimensions");
  }
}

std::uint64_t NextRevision(std::uint64_t revision) {
  if (revision == std::numeric_limits<std::uint64_t>::max()) throw std::overflow_error("Project revision overflow");
  return revision + 1;
}

} // namespace

std::optional<Point> Affine2D::Inverse(Point point) const noexcept {
  const auto determinant = m11 * m22 - m12 * m21;
  if (!std::isfinite(determinant) || std::abs(determinant) <= 0.000001F) return std::nullopt;
  const auto x = point.x - translate_x, y = point.y - translate_y;
  return Point{(m22 * x - m21 * y) / determinant, (-m12 * x + m11 * y) / determinant};
}

Affine2D CanvasRotation(Rect destination, PixelSize canvas, float degrees) {
  if (!canvas.width || !canvas.height || !std::isfinite(degrees))
    throw std::invalid_argument("Canvas rotation needs a finite angle and a positive canvas size");
  if (degrees == 0) return {};
  const auto radians = std::remainder(degrees, 360.0F) * 0.017453292519943295F;
  const auto cosine = std::cos(radians), sine = std::sin(radians);
  const auto aspect = float(canvas.width) / canvas.height;
  const auto center = Point{destination.x + destination.width / 2, destination.y + destination.height / 2};
  Affine2D transform{cosine, sine * aspect, -sine / aspect, cosine};
  const auto rotated = transform.Apply(center);
  transform.translate_x = center.x - rotated.x;
  transform.translate_y = center.y - rotated.y;
  return transform;
}

Rect FitCanvasAspect(Rect bounds, PixelSize canvas, Size source) {
  if (!canvas.width || !canvas.height || !(source.width > 0 && source.height > 0)) return bounds;
  const auto ratio = source.width * canvas.height / (source.height * canvas.width);
  if (std::abs(bounds.width - bounds.height * ratio) < 1e-5F) return bounds;
  const auto width = std::min(bounds.width, bounds.height * ratio);
  const auto height = width / ratio;
  return {bounds.x + (bounds.width - width) / 2, bounds.y + (bounds.height - height) / 2, width, height};
}

Transform2D TransformAnimation2D::Sample(media::MediaTimestamp local) const {
  if (keys.empty()) return {};
  local = Add(local, offset);
  const auto upper = std::ranges::upper_bound(keys, local, Before, &Keyframe<Transform2D>::time);
  if (upper == keys.begin()) return upper->value;
  const auto& before = *(upper - 1);
  if (upper == keys.end() || before.interpolation == Interpolation::Hold) return before.value;
  const auto elapsed = Difference(local, before.time), duration = Difference(upper->time, before.time);
  const auto progress = static_cast<float>(double(elapsed.ticks) * duration.timescale /
                                          (double(duration.ticks) * elapsed.timescale));
  const auto eased = detail::InterpolateProgress(before.interpolation, progress);
  const auto blend = [eased](float a, float b) { return std::lerp(a, b, eased); };
  const auto& a = before.value;
  const auto& b = upper->value;
  return {{blend(a.translation.x, b.translation.x), blend(a.translation.y, b.translation.y)},
          {blend(a.scale.width, b.scale.width), blend(a.scale.height, b.scale.height)},
          blend(a.rotation_degrees, b.rotation_degrees),
          {blend(a.pivot.x, b.pivot.x), blend(a.pivot.y, b.pivot.y)}};
}

Size SourceCrop::RotatedSize(Size source) const {
  const auto angle = std::remainder(rotation_degrees, 360.0F) * 0.017453292519943295F;
  const auto c = std::abs(std::cos(angle)), s = std::abs(std::sin(angle));
  return {c * source.width + s * source.height, s * source.width + c * source.height};
}

Affine2D SourceCrop::DrawToSource(Size source) const {
  auto aperture = detail::UvRect(area);
  if (mirrored) {
    aperture.translate_x += aperture.m11;
    aperture.m11 = -aperture.m11;
  }
  if (rotation_degrees == 0) return aperture;
  const auto extent = RotatedSize(source);
  const auto angle = std::remainder(rotation_degrees, 360.0F) * 0.017453292519943295F;
  const auto c = std::cos(angle), s = std::sin(angle);
  Affine2D oriented{c * extent.width / source.width, -s * extent.width / source.height,
                    s * extent.height / source.width, c * extent.height / source.height};
  oriented.translate_x = (1 - oriented.m11 - oriented.m21) / 2;
  oriented.translate_y = (1 - oriented.m12 - oriented.m22) / 2;
  return detail::Compose(oriented, aperture);
}

TimeRange MapClipToSource(const ClipTiming& clip, TimeRange project) {
  return MapInterval(project, clip.timeline, clip.source.range, clip.source.reverse);
}

TimeRange MapClipToProject(const ClipTiming& clip, TimeRange source) {
  return MapInterval(source, clip.source.range, clip.timeline, clip.source.reverse);
}

namespace detail {

const AssetSource& FindAsset(const ProjectSnapshot& snapshot, const ResourceRef& reference) {
  if (const auto media = snapshot.FindAsset(reference)) return *media;
  throw std::invalid_argument("Unknown media resource: " + reference.key);
}

const AssetTrack& FindSourceTrack(const AssetSource& asset, std::uint32_t id) {
  return Find(asset.tracks, id, "Unknown source track identifier");
}

std::uint64_t ValidateProject(const ProjectSnapshot& snapshot) {
  Check(snapshot.canvas_size.width && snapshot.canvas_size.height, "Invalid project canvas");
  std::unordered_set<std::uint64_t> ids;
  std::uint64_t max_id = 0;
  const auto unique_id = [&](auto id) {
    Check(id.value && ids.insert(id.value).second, "Invalid or duplicate project identifier");
    max_id = std::max(max_id, id.value);
  };
  for (const auto& [key, media] : snapshot.Assets()) ValidateAsset(*media);
  std::unordered_set<std::uint64_t> scoped_targets;
  for (const auto& instance : snapshot.scripts) {
    unique_id(instance.id);
    ValidateScript(instance.script, ScriptKind::Frame);
    Check(instance.targets.size() <= 256, "Too many script targets");
    std::unordered_set<std::string> aliases;
    for (const auto& target : instance.targets) {
      const auto clip = target.AsClip();
      const auto overlay = target.AsOverlay();
      Check(((clip && clip->value) || (overlay && overlay->value)) &&
            scoped_targets.insert(clip ? clip->value : overlay->value).second, "Invalid or duplicate script target");
      const auto claim = [&](const std::string& name) {
        Check(name.empty() || aliases.insert(name).second, "Duplicate Entity name in a script scope");
      };
      if (overlay)
        if (const auto* params = snapshot.overlays.FindParams(*overlay)) claim(params->name);
      for (const auto& track : snapshot.tracks) {
        if (clip) {
          const auto found = std::ranges::find(track.clips, *clip, &TimelineClip::id);
          if (found != track.clips.end()) claim(found->name);
        } else {
          for (const auto& source : track.clips)
            if (const auto* params = source.stickers.FindParams(*overlay)) claim(params->name);
        }
      }
    }
  }
  snapshot.overlays.ForEach([&](const auto& overlay) {
    unique_id(overlay.id);
    ValidateOverlayParams(overlay.params, false);
    ValidateOverlay(overlay);
  });
  std::unordered_map<std::uint64_t, const TimelineClip*> video_clips;
  for (const auto& track : snapshot.tracks)
    if (track.kind == TrackKind::Video)
      for (const auto& clip : track.clips) video_clips.emplace(clip.id.value, &clip);
  std::unordered_set<std::uint64_t> linked_audio;
  std::unordered_map<std::uint64_t, const TransitionInstance*> transitions;
  for (const auto& transition : snapshot.transitions) {
    unique_id(transition.id);
    ValidateTransition(transition.spec);
    Check(transitions.emplace(transition.from.value, &transition).second, "A clip can have one outgoing transition");
  }
  for (const auto& track : snapshot.tracks) {
    unique_id(track.id);
    Check(track.kind == TrackKind::Video || track.kind == TrackKind::Audio, "Unsupported timeline track kind");
    const TimelineClip* previous = nullptr;
    media::MediaTimestamp earlier_end;
    for (const auto& clip : track.clips) {
      unique_id(clip.id);
      Check(track.kind == TrackKind::Video || (clip.effects.entries.empty() && clip.motion.keys.empty()),
            "Picture effects and motion require a visual clip");
      ValidateMotion(clip.motion);
      for (const auto& effect : clip.effects.entries) {
        unique_id(effect.id);
        ValidateEffectInstance(effect);
      }
      Check(clip.name.size() <= 80 && clip.name.find('\0') == std::string::npos, "Invalid clip Entity name");
      const auto& source = clip.placement.source;
      const auto& timeline = clip.placement.timeline;
      ValidateRange(timeline);
      ValidateRange(source.range);
      if (previous) {
        const auto prior = previous->placement.timeline;
        Check(!Before(timeline.start, prior.start), "Timeline clips must be ordered by start time");
        if (Before(timeline.start, prior.end)) {
          Check(!Before(timeline.start, earlier_end), "A transition cannot overlap a third clip on its track");
          if (track.kind == TrackKind::Video) {
            const auto match = transitions.find(previous->id.value);
            Check(match != transitions.end() && match->second->to == clip.id,
                  "Overlapping clips on a track need a transition");
            const auto& range = match->second->spec.range;
            Check(!Before(range.start, timeline.start) && !Before(prior.end, range.end) && !Before(timeline.end, prior.end),
                  "Transition range must fit both adjacent clips in playback order");
            Check(previous->destination == clip.destination, "Transitions require matching clip rectangles");
            transitions.erase(match);
          } else {
            const auto follows_transition = previous->audio_of && clip.audio_of &&
                std::ranges::any_of(snapshot.transitions, [&](const auto& transition) {
                  return transition.from == *previous->audio_of && transition.to == *clip.audio_of;
                });
            Check(follows_transition, "Overlapping audio on a track must follow the same video transition");
          }
        }
        earlier_end = prior.end;
      }
      previous = &clip;
      TimeRange available;
      std::optional<PixelSize> display_size;
      bool extendable = false;
      if (const auto* composition = snapshot.FindComposition(source.asset)) {
        Check(track.kind == TrackKind::Video && !source.track && !clip.background && clip.beauty == FaceBeauty{},
              "A PAG composition needs a visual clip with supported picture settings");
        detail::ValidateComposition(snapshot, *composition);
        available.end = composition->duration;
        display_size = composition->scene.canvas_size;
      } else {
        Check(source.track.has_value(), "A file clip needs a source track");
        const auto& asset = FindAsset(snapshot, source.asset);
        const auto& selected = FindSourceTrack(asset, *source.track);
        Check(selected.kind == track.kind, "Clip needs a compatible source track");
        available = selected.presentation;
        display_size = selected.display_size;
        extendable = asset.still_image;
      }
      Check(!Before(source.range.start, available.start) && (extendable || !Before(available.end, source.range.end)),
            "Clip exceeds its available source interval");
      if (const auto& sampling = clip.sampling_range) {
        ValidateRange(*sampling);
        Check(ContainsRange(*sampling, source.range) && !Before(sampling->start, available.start) &&
                  (extendable || !Before(available.end, sampling->end)),
              "Clip sampling range must cover the trim and fit the source track");
      }
      Check(Difference(timeline.end, timeline.start) == Difference(source.range.end, source.range.start),
            "This timeline supports source playback at 1x");
      ValidateRect(clip.destination);
      Check(std::isfinite(clip.rotation_degrees) && (track.kind == TrackKind::Video || !clip.rotation_degrees),
            "Expected finite rotation on visual clips");
      Check(track.kind == TrackKind::Video || !clip.fill, "Only visual clips have a picture fit mode");
      Check(detail::ValidFaceBeauty(clip.beauty) &&
            (track.kind == TrackKind::Video || clip.beauty == FaceBeauty{}), "Invalid visual clip beauty settings");
      const auto& mix = clip.audio_mix;
      Check(std::isfinite(mix.gain) && mix.gain >= 0 && mix.gain <= 2 &&
            Nonnegative(mix.fade_in) && Nonnegative(mix.fade_out) &&
            Nonnegative(mix.fade_in_elapsed) && Nonnegative(mix.fade_out_remaining),
            "Invalid audio clip mix");
      Check(track.kind == TrackKind::Audio || (!clip.audio_of && mix == AudioMix{}), "Audio settings require an audio clip");
      if (clip.voice_effect)
        Check(*clip.voice_effect == VoiceEffect::Robot && !clip.audio_of,
              "Voice effects belong to the independent audio clip or the owner of linked audio");
      if (clip.audio_of) {
        const auto owner = video_clips.find(clip.audio_of->value);
        Check(owner != video_clips.end() && linked_audio.insert(clip.audio_of->value).second,
              "Original sound must have one video owner");
        const auto& picture = owner->second->placement;
        Check(picture.timeline == timeline && picture.source.asset == source.asset && picture.source.reverse == source.reverse,
              "Original sound must follow its video clip");
      }
      Check(track.kind == TrackKind::Video || clip.stickers.Empty(), "Stickers require a visual clip");
      if (const auto& crop = clip.source_crop) {
        Check(track.kind == TrackKind::Video && detail::IsUnitRect(crop->area) && std::isfinite(crop->rotation_degrees),
              "Source cropping requires a visual clip, a normalized aperture, and a finite angle");
        if (crop->rotation_degrees && display_size) {
          const auto size = *display_size;
          const auto sample = crop->DrawToSource({float(size.width), float(size.height)});
          for (const Point corner : {Point{0, 0}, Point{1, 0}, Point{0, 1}, Point{1, 1}}) {
            const auto uv = sample.Apply(corner);
            Check(uv.x >= -0.0001F && uv.x <= 1.0001F && uv.y >= -0.0001F && uv.y <= 1.0001F,
                  "The crop aperture must be inside the rotated source");
          }
        }
      }
      if (clip.background) {
        const auto& effect = *clip.background;
        Check(track.kind == TrackKind::Video, "Background replacement requires a visual clip");
        for (const auto channel : {effect.color.red, effect.color.green, effect.color.blue, effect.color.alpha})
          Check(channel >= 0 && channel <= 1, "Background color channels must be in [0, 1]");
        if (const auto* mask = std::get_if<StaticMask>(&effect.mask))
          Check(HasResourceKey(mask->image.resource) &&
                (mask->image.channel == MaskChannel::Grayscale || mask->image.channel == MaskChannel::Alpha),
                "Static mask needs a resource key and a valid coverage channel");
        if (const auto* mask = std::get_if<AnimatedMask>(&effect.mask)) {
          Check(HasResourceKey(mask->resource) && Nonnegative(mask->animation_offset) &&
                    (mask->playback == AnimationPlayback::HoldLast || mask->playback == AnimationPlayback::Loop),
                "Animated mask needs a resource key and a valid playback mode");
        }
      }
      clip.stickers.ForEach([&](const auto& sticker) {
        unique_id(sticker.id);
        ValidateOverlayParams(sticker.params, true);
        ValidateOverlay(sticker);
      });
    }
  }
  for (const auto& [id, clip] : video_clips)
    Check(!clip->voice_effect || linked_audio.contains(id), "A video clip needs linked audio to apply a voice effect");
  Check(transitions.empty(), "A transition must join adjacent overlapping clips on one visual track");
  return max_id;
}

} // namespace detail

TimeRange ProjectSnapshot::Range() const {
  media::MediaTimestamp end;
  for (const auto& track : tracks) {
    if (!track.clips.empty() && Before(end, track.clips.back().placement.timeline.end))
      end = track.clips.back().placement.timeline.end;
  }
  overlays.ForEach([&](const auto& overlay) {
    if (Before(end, overlay.params.range.end)) end = overlay.params.range.end;
  });
  return {{}, end};
}

bool ProjectSnapshot::CanSplit(EditTarget target, MediaTimestamp at) const {
  if (!Nonnegative(at)) return false;
  if (const auto overlay = target.AsOverlay()) {
    const auto* params = overlays.FindParams(*overlay);
    return params && CanCut(params->range, at);
  }
  auto id = *target.AsClip();
  const auto* track = FindClipTrack(*this, id);
  if (!track) return false;
  const auto& clip = Find(track->clips, id, "Unknown clip identifier");
  if (!CanCut(clip.placement.timeline, at)) return false;
  id = clip.audio_of.value_or(id);
  for (const auto& transition : transitions) {
    if (transition.from != id && transition.to != id) continue;
    const auto other = transition.from == id ? transition.to : transition.from;
    const auto* neighbor = FindClipTrack(*this, other);
    if (!neighbor) return false;
    const auto range = Find(neighbor->clips, other, "Unknown transition clip").placement.timeline;
    if (transition.from == id ? Before(range.start, at) : Before(at, range.end)) return false;
  }
  return true;
}

std::shared_ptr<const ProjectSnapshot> ProjectSnapshot::ClipPreview(ClipId id) const {
  const auto* track = FindClipTrack(*this, id);
  Check(track && track->kind == TrackKind::Video, "Source preview requires a visual clip");
  const auto& clip = Find(track->clips, id, "Unknown clip identifier");
  const TimeRange range{{}, Difference(clip.placement.timeline.end, clip.placement.timeline.start)};
  auto snapshot = std::make_shared<ProjectSnapshot>();
  snapshot->canvas_size = canvas_size;
  snapshot->resources_ = resources_;
  snapshot->tracks.push_back({track->id, TrackKind::Video, {{id, {clip.placement.source, range}}}});
  auto& visual = snapshot->tracks.front().clips.front();
  visual.source_crop = SourceCrop{};
  visual.voice_effect = clip.voice_effect;
  for (const auto& audio : tracks) {
    if (audio.kind != TrackKind::Audio) continue;
    const auto sound = std::ranges::find(audio.clips, std::optional{id}, &TimelineClip::audio_of);
    if (sound == audio.clips.end()) continue;
    auto& copy = snapshot->tracks.emplace_back(audio.id, audio.kind, std::vector<TimelineClip>{*sound});
    copy.clips.front().placement.timeline = range;
    break;
  }
  return snapshot;
}

std::vector<ResourceRef> ProjectSnapshot::MissingAssets() const {
  std::vector<ResourceRef> missing;
  for (const auto& [key, media] : Assets())
    if (!media->file.IsFile()) missing.push_back(key);
  return missing;
}

std::vector<std::pair<ResourceRef, std::shared_ptr<const AssetSource>>> ProjectSnapshot::Assets() const {
  if (!resources_) return {};
  return resources_->Media();
}

std::shared_ptr<const AssetSource> ProjectSnapshot::FindAsset(const ResourceRef& resource) const {
  return resources_ ? resources_->FindMedia(resource) : nullptr;
}

const CompositionData* ProjectSnapshot::FindComposition(const ResourceRef& resource) const {
  return resources_ ? resources_->Find<CompositionData>(resource) : nullptr;
}

const PagMetadata* ProjectSnapshot::FindPagMetadata(const ResourceRef& resource) const {
  return resources_ ? resources_->Find<PagMetadata>(resource) : nullptr;
}

void ProjectEdit::RegisterResources(const ResourceInputs& inputs) {
  const auto& added = detail::ResourceAccess::Catalog(inputs);
  if (!added || added == draft_.resources_) return;
  auto catalog = std::make_shared<ResourceCatalog>(*draft_.resources_);
  catalog->Add(*added);
  draft_.resources_ = std::move(catalog);
}

std::uint64_t ProjectEdit::AllocateId() {
  const auto id = next_id_;
  next_id_ = NextRevision(id);
  return id;
}

ResourceRef ProjectEdit::Import(AssetSource source, ResourceRef resource) {
  ValidateAsset(source);
  Check(source.file.IsFile(), "Cannot import an unavailable file");
  if (resource.key.empty()) {
    do {
      resource.key = "project/media/" + std::to_string(AllocateId());
    } while (draft_.resources_->Contains(resource));
  } else if (const auto registered = draft_.resources_->FindMedia(resource)) {
    Check(*registered == source, "Media key already names a different source");
    return resource;
  }
  auto resources = std::make_shared<ResourceCatalog>(*draft_.resources_);
  resources->Register(resource, std::move(source));
  draft_.resources_ = std::move(resources);
  return resource;
}

ResourceRef ProjectEdit::AddComposition(CompositionData composition) {
  ResourceRef reference;
  do {
    reference.key = "project/composition/" + std::to_string(AllocateId());
  } while (draft_.resources_->Contains(reference));
  auto resources = std::make_shared<ResourceCatalog>(*draft_.resources_);
  resources->Register(reference, std::move(composition));
  draft_.resources_ = std::move(resources);
  return reference;
}

TrackId ProjectEdit::AddTrack(TrackKind kind) {
  const TrackId id{AllocateId()};
  draft_.tracks.push_back({id, kind, {}});
  return id;
}

ClipId ProjectEdit::InsertClip(TrackId track, ClipTiming placement) {
  auto& clips = Find(draft_.tracks, track, "Unknown timeline track").clips;
  const ClipId id{AllocateId()};
  clips.push_back({id, placement});
  return id;
}

TimelineClip& ProjectEdit::Clip(ClipId clip) {
  if (auto* track = FindClipTrack(draft_, clip)) return Find(track->clips, clip, "Unknown clip identifier");
  throw std::invalid_argument("Unknown clip identifier");
}

ClipId ProjectEdit::InsertImage(TrackId track, ResourceRef asset, MediaTimestamp start,
                                std::optional<MediaTimestamp> duration) {
  const auto& image = detail::FindAsset(draft_, asset);
  Check(image.still_image, "Image insertion requires a still image asset");
  const auto& source = image.tracks.front();
  const auto length = duration.value_or(Difference(source.presentation.end, source.presentation.start));
  return InsertClip(track, {{asset, source.id, {source.presentation.start, detail::Add(source.presentation.start, length)}},
                            {start, detail::Add(start, length)}});
}

void ProjectEdit::SetClip(ClipId clip, ClipTiming placement) {
  auto& picture = Clip(clip);
  const auto previous = picture.placement.source.range;
  for (auto& track : draft_.tracks) {
    if (track.kind != TrackKind::Audio) continue;
    for (auto& audio : track.clips) {
      if (audio.audio_of != clip) continue;
      audio.placement.timeline = placement.timeline;
      audio.placement.source.reverse = placement.source.reverse;
      auto& range = audio.placement.source.range;
      range.start = detail::Add(range.start, Difference(placement.source.range.start, previous.start));
      range.end = detail::Add(range.end, Difference(placement.source.range.end, previous.end));
      if (audio.sampling_range && !ContainsRange(*audio.sampling_range, range)) audio.sampling_range.reset();
    }
  }
  if (picture.sampling_range &&
      (picture.placement.source.asset != placement.source.asset || picture.placement.source.track != placement.source.track ||
       !ContainsRange(*picture.sampling_range, placement.source.range)))
    picture.sampling_range.reset();
  picture.placement = placement;
}

void ProjectEdit::RippleTrim(ClipId id, ClipTiming placement) {
  const auto primary = std::ranges::find(draft_.tracks, TrackKind::Video, &TimelineTrack::kind);
  Check(primary != draft_.tracks.end(), "The project has no main visual track");
  const auto clip = std::ranges::find(primary->clips, id, &TimelineClip::id);
  Check(clip != primary->clips.end(), "Ripple trim requires a clip on the main visual track");
  const auto shift = Difference(placement.timeline.end, clip->placement.timeline.end);
  SetClip(id, placement);
  for (auto following = clip + 1; following != primary->clips.end(); ++following) {
    auto next = following->placement;
    next.timeline = {Add(next.timeline.start, shift), Add(next.timeline.end, shift)};
    SetClip(following->id, next);
    for (const auto& transition : draft_.transitions) {
      if (transition.from == following->id) {
        const auto range = transition.spec.range;
        SetTransitionRange(transition.id, {Add(range.start, shift), Add(range.end, shift)});
      }
    }
  }
}

EditTarget ProjectEdit::Split(EditTarget target, MediaTimestamp at) {
  Check(draft_.CanSplit(target, at), "Split inside the selected item and outside transition overlaps");
  if (const auto id = target.AsOverlay()) {
    const InstanceId right_id{AllocateId()};
    Overlays divided;
    draft_.overlays.ForEach([&](const auto& overlay) {
      if (overlay.id != *id) {
        divided.Add(overlay);
        return;
      }
      auto left = overlay;
      auto right = overlay;
      left.params.range.end = at;
      right.id = right_id;
      right.params.range.start = at;
      AdvanceOverlay(right, Difference(at, overlay.params.range.start));
      divided.Add(std::move(left));
      divided.Add(std::move(right));
    });
    draft_.overlays = std::move(divided);
    return EditTarget::ForOverlay(right_id);
  }

  const auto selected = *target.AsClip();
  const auto owner = Clip(selected).audio_of;
  const auto id = owner.value_or(selected);
  auto& track = *FindClipTrack(draft_, id);
  const auto index = std::ranges::find(track.clips, id, &TimelineClip::id) - track.clips.begin();
  const auto& original = track.clips[index];
  const auto elapsed = Difference(at, original.placement.timeline.start);
  auto [left, right] = DivideClip(original, at);
  const ClipId right_id{AllocateId()};
  right.id = right_id;
  right.motion.offset = Add(original.motion.offset, elapsed);
  left.effects.entries.clear();
  right.effects.entries.clear();
  for (const auto& effect : original.effects.entries) {
    const bool whole = effect.range == TimeRange{};
    const bool left_visible = whole || Before(effect.range.start, elapsed);
    if (left_visible) {
      auto first = effect;
      if (!whole) first.range.end = std::min(effect.range.end, elapsed, Before);
      left.effects.entries.push_back(std::move(first));
    }
    if (whole || Before(elapsed, effect.range.end)) {
      auto second = effect;
      if (left_visible) {
        second.id = {AllocateId()};
        second.offset = Add(effect.offset, whole ? elapsed : Difference(elapsed, effect.range.start));
      }
      if (!whole) second.range = {Difference(std::max(effect.range.start, elapsed, Before), elapsed),
                                  Difference(effect.range.end, elapsed)};
      right.effects.entries.push_back(std::move(second));
    }
  }
  left.stickers = Overlays{};
  right.stickers = Overlays{};
  original.stickers.ForEach([&](const auto& sticker) {
    const auto range = sticker.params.range;
    const bool spans_clip = range == TimeRange{};
    const bool has_left = spans_clip || Before(range.start, elapsed);
    if (has_left) {
      auto first = sticker;
      if (!spans_clip) first.params.range.end = std::min(range.end, elapsed, Before);
      left.stickers.Add(std::move(first));
    }
    if (spans_clip || Before(elapsed, range.end)) {
      auto second = sticker;
      if (has_left) second.id = {AllocateId()};
      if (!spans_clip) second.params.range = {Difference(std::max(range.start, elapsed, Before), elapsed),
                                              Difference(range.end, elapsed)};
      if (has_left) AdvanceOverlay(second, spans_clip ? elapsed : Difference(elapsed, range.start));
      right.stickers.Add(std::move(second));
    }
  });

  const auto install = [](TimelineTrack& dest, auto at_index, TimelineClip first, TimelineClip second) {
    dest.clips[at_index] = std::move(first);
    dest.clips.insert(dest.clips.begin() + at_index + 1, std::move(second));
  };
  track.clips.reserve(track.clips.size() + 1);
  auto result = right_id;
  if (track.kind == TrackKind::Video) {
    for (auto& audio : draft_.tracks) {
      if (audio.kind != TrackKind::Audio) continue;
      const auto linked = std::ranges::find(audio.clips, std::optional{id}, &TimelineClip::audio_of);
      if (linked == audio.clips.end()) continue;
      const auto at_index = linked - audio.clips.begin();
      auto [first, second] = DivideClip(*linked, at);
      second.id = {AllocateId()};
      second.audio_of = right_id;
      if (owner) result = second.id;
      audio.clips.reserve(audio.clips.size() + 1);
      install(audio, at_index, std::move(first), std::move(second));
      break;
    }
  }
  install(track, index, std::move(left), std::move(right));
  for (auto& transition : draft_.transitions) {
    if (transition.from == id) transition.from = right_id;
  }
  return EditTarget::ForClip(result);
}

void ProjectEdit::SetLayout(ClipId clip, Rect destination) { Clip(clip).destination = destination; }

void ProjectEdit::SetClipRotation(ClipId clip, float degrees) { Clip(clip).rotation_degrees = degrees; }

void ProjectEdit::RemoveClip(ClipId clip) {
  if (const auto owner = Clip(clip).audio_of) Clip(*owner).voice_effect.reset();
  for (auto& track : draft_.tracks) {
    std::erase_if(track.clips, [clip](const auto& item) { return item.id == clip || item.audio_of == clip; });
  }
  std::erase_if(draft_.transitions, [clip](const auto& item) { return item.from == clip || item.to == clip; });
}

void ProjectEdit::SetClipFill(ClipId clip, bool fill) { Clip(clip).fill = fill; }

void ProjectEdit::SetCanvasSize(PixelSize canvas_size) { draft_.canvas_size = canvas_size; }

void ProjectEdit::BindAudio(ClipId audio, std::optional<ClipId> video) {
  auto& sound = Clip(audio);
  if (sound.audio_of == video) return;
  Check(!video || *video != audio, "Audio cannot be linked to itself");
  if (sound.audio_of) sound.voice_effect = std::exchange(Clip(*sound.audio_of).voice_effect, std::nullopt);
  sound.audio_of = video;
  if (video && sound.voice_effect) Clip(*video).voice_effect = std::exchange(sound.voice_effect, std::nullopt);
}

void ProjectEdit::SetAudioMix(ClipId audio, AudioMix mix) { Clip(audio).audio_mix = mix; }

void ProjectEdit::SetVoiceEffect(ClipId clip, std::optional<VoiceEffect> effect) {
  auto& item = Clip(clip);
  (item.audio_of ? Clip(*item.audio_of) : item).voice_effect = effect;
}

Overlays& Overlays::operator=(Overlays other) noexcept {
  images_.swap(other.images_);
  pag_.swap(other.pag_);
  order_.swap(other.order_);
  return *this;
}

template<class T>
void Overlays::Append(std::vector<T>& group, Kind kind, T overlay) {
  order_.push_back(kind);
  try {
    group.push_back(std::move(overlay));
  } catch (...) {
    order_.pop_back();
    throw;
  }
}

template<class T>
bool Overlays::Erase(std::vector<T>& group, Kind kind, InstanceId id) {
  const auto instance = std::ranges::find(group, id, &T::id);
  if (instance == group.end()) return false;
  auto index = instance - group.begin();
  auto layer = order_.begin();
  for (; layer != order_.end(); ++layer) {
    if (*layer == kind && index-- == 0) break;
  }
  Check(layer != order_.end(), "Overlay group is missing its stacking position");
  group.erase(instance);
  order_.erase(layer);
  return true;
}

void Overlays::Add(ImageOverlayInstance overlay) { Append(images_, Kind::Image, std::move(overlay)); }

void Overlays::Add(PagOverlayInstance overlay) { Append(pag_, Kind::Pag, std::move(overlay)); }

const ImageOverlayInstance* Overlays::FindImage(InstanceId id) const { return FindOverlay(images_, id); }

const PagOverlayInstance* Overlays::FindPag(InstanceId id) const { return FindOverlay(pag_, id); }

const OverlayParams* Overlays::FindParams(InstanceId id) const {
  if (const auto* image = FindImage(id)) return &image->params;
  if (const auto* pag = FindPag(id)) return &pag->params;
  return nullptr;
}

ImageOverlayInstance* Overlays::EditImage(InstanceId id) { return FindOverlay(images_, id); }

PagOverlayInstance* Overlays::EditPag(InstanceId id) { return FindOverlay(pag_, id); }

OverlayParams* Overlays::EditParams(InstanceId id) {
  if (auto* image = EditImage(id)) return &image->params;
  if (auto* pag = EditPag(id)) return &pag->params;
  return nullptr;
}

bool Overlays::Remove(InstanceId id) { return Erase(images_, Kind::Image, id) || Erase(pag_, Kind::Pag, id); }

template<class T>
InstanceId ProjectEdit::AppendOverlay(Overlays& overlays, T overlay) {
  const InstanceId id{AllocateId()};
  overlay.id = id;
  overlays.Add(std::move(overlay));
  return id;
}

InstanceId ProjectEdit::AddOverlay(ImageOverlayInstance overlay) {
  return AppendOverlay(draft_.overlays, std::move(overlay));
}

InstanceId ProjectEdit::AddOverlay(PagOverlayInstance overlay) {
  return AppendOverlay(draft_.overlays, std::move(overlay));
}

void ProjectEdit::SetOverlay(ImageOverlayInstance overlay) {
  auto* instance = draft_.overlays.EditImage(overlay.id);
  Check(instance != nullptr, "Unknown image overlay identifier");
  *instance = std::move(overlay);
}

void ProjectEdit::SetOverlay(PagOverlayInstance overlay) {
  auto* instance = draft_.overlays.EditPag(overlay.id);
  Check(instance != nullptr, "Unknown PAG overlay identifier");
  *instance = std::move(overlay);
}

void ProjectEdit::SetOverlayParams(InstanceId id, OverlayParams params) {
  auto* stored = draft_.overlays.EditParams(id);
  Check(stored != nullptr, "Unknown canvas overlay identifier");
  *stored = std::move(params);
}

void ProjectEdit::RemoveOverlay(InstanceId id) {
  Check(draft_.overlays.Remove(id), "Unknown canvas overlay identifier");
}

void ProjectEdit::SetBackground(ClipId clip, std::optional<BackgroundReplacementSpec> background) {
  Clip(clip).background = std::move(background);
}

void ProjectEdit::SetSourceCrop(ClipId clip, std::optional<SourceCrop> crop) {
  Clip(clip).source_crop = std::move(crop);
}

void ProjectEdit::SetFaceBeauty(ClipId clip, FaceBeauty beauty) { Clip(clip).beauty = beauty; }

void ProjectEdit::SetBackgroundMaskResource(ClipId clip, ResourceRef resource) {
  auto& background = Clip(clip).background;
  Check(background.has_value(), "The clip has no packaged mask binding");
  if (auto* mask = std::get_if<StaticMask>(&background->mask)) mask->image.resource = std::move(resource);
  else if (auto* mask = std::get_if<AnimatedMask>(&background->mask)) mask->resource = std::move(resource);
  else throw std::invalid_argument("The clip has no packaged mask binding");
}

InstanceId ProjectEdit::AddSticker(ClipId clip, ImageOverlayInstance spec) {
  return AppendOverlay(Clip(clip).stickers, std::move(spec));
}

InstanceId ProjectEdit::AddSticker(ClipId clip, PagOverlayInstance spec) {
  return AppendOverlay(Clip(clip).stickers, std::move(spec));
}

Overlays& ProjectEdit::Stickers(InstanceId instance) {
  for (auto& track : draft_.tracks) {
    for (auto& clip : track.clips) {
      if (clip.stickers.FindParams(instance)) return clip.stickers;
    }
  }
  throw std::invalid_argument("Unknown sticker instance");
}

void ProjectEdit::SetStickerLayout(InstanceId instance, Rect destination) {
  auto& transform = Stickers(instance).EditParams(instance)->transform;
  transform.translation = {destination.x, destination.y};
  transform.scale = {destination.width, destination.height};
}

void ProjectEdit::SetStickerReplacements(InstanceId instance, PagReplacements replacements) {
  auto* pag = Stickers(instance).EditPag(instance);
  Check(pag != nullptr, "Sticker replacements require PAG content");
  pag->pag.replacements = std::move(replacements);
}

InstanceId ProjectEdit::SetTransition(ClipId from, ClipId to, TransitionSpec spec) {
  ValidateTransition(spec);
  const auto found = std::ranges::find_if(draft_.transitions, [&](const TransitionInstance& transition) {
    return transition.from == from && transition.to == to;
  });
  if (found != draft_.transitions.end()) {
    found->spec = std::move(spec);
    return found->id;
  }
  const InstanceId id{AllocateId()};
  draft_.transitions.push_back({id, from, to, std::move(spec)});
  return id;
}

InstanceId ProjectEdit::SetTransition(ClipId from, ClipId to, TimeRange range, ProgramTransition program) {
  return SetTransition(from, to, {range, std::move(program)});
}

InstanceId ProjectEdit::AddEffect(ClipId clip, TimeRange range, RenderEffect effect) {
  return AppendEffect(clip, {.range = range, .effect = std::move(effect)});
}

InstanceId ProjectEdit::AppendEffect(ClipId clip, EffectInstance effect) {
  const auto* track = FindClipTrack(draft_, clip);
  Check(track && track->kind == TrackKind::Video, "A picture effect requires a visual clip");
  ValidateEffectInstance(effect);
  const InstanceId id{AllocateId()};
  effect.id = id;
  Clip(clip).effects.entries.push_back(std::move(effect));
  return id;
}

void ProjectEdit::SetEffectParameters(InstanceId id, std::vector<ScalarParameter> parameters) {
  const auto transition = std::ranges::find(draft_.transitions, id, &TransitionInstance::id);
  if (transition != draft_.transitions.end()) {
    auto* program = std::get_if<ProgramTransition>(&transition->spec.effect);
    Check(program != nullptr, "The transition needs an effect program");
    ValidateParameters(parameters, Difference(transition->spec.range.end, transition->spec.range.start));
    program->effect.parameters = std::move(parameters);
    return;
  }
  ValidateParameters(parameters);
  for (auto& track : draft_.tracks)
    for (auto& clip : track.clips) {
      const auto effect = std::ranges::find(clip.effects.entries, id, &EffectInstance::id);
      if (effect == clip.effects.entries.end()) continue;
      effect->effect.parameters = std::move(parameters);
      return;
    }
  throw std::invalid_argument("Unknown effect instance");
}

void ProjectEdit::SetTransformAnimation(ClipId clip, TransformAnimation2D motion) {
  const auto* track = FindClipTrack(draft_, clip);
  Check(track && track->kind == TrackKind::Video, "Picture motion requires a visual clip");
  ValidateMotion(motion);
  Clip(clip).motion = std::move(motion);
}

void ProjectEdit::SetTransitionRange(InstanceId instance, TimeRange range) {
  ValidateRange(range);
  auto& spec = Find(draft_.transitions, instance, "Unknown transition instance").spec;
  const auto before = Difference(spec.range.end, spec.range.start);
  const auto after = Difference(range.end, range.start);
  if (auto* mask = std::get_if<MaskTransition>(&spec.effect); mask && before != after) {
    auto keys = mask->feather_keys;
    for (auto& key : keys) key.time = detail::Retime(key.time, before, after);
    mask->feather_keys = std::move(keys);
  }
  if (auto* program = std::get_if<ProgramTransition>(&spec.effect); program && before != after) {
    const auto retime = [&](auto& parameters) {
      for (auto& parameter : parameters)
        for (auto& key : parameter.keys) key.time = detail::Retime(key.time, before, after);
    };
    retime(program->effect.parameters);
    if (program->script) retime(program->script->parameters);
  }
  spec.range = range;
}

void ProjectEdit::SetTransitionFeather(InstanceId instance, float feather, std::vector<Keyframe<float>> keys) {
  auto& spec = Find(draft_.transitions, instance, "Unknown transition instance").spec;
  auto* mask = std::get_if<MaskTransition>(&spec.effect);
  Check(mask != nullptr, "Only mask transitions support feathering");
  mask->feather = feather;
  mask->feather_keys = std::move(keys);
}

void ProjectEdit::SetClipName(ClipId id, std::string name) { Clip(id).name = std::move(name); }

InstanceId ProjectEdit::AddScript(Script script, std::vector<EditTarget> targets) {
  ValidateScript(script, ScriptKind::Frame);
  const InstanceId id{AllocateId()};
  draft_.scripts.push_back({id, std::move(script), std::move(targets)});
  return id;
}

void ProjectEdit::RemoveScript(InstanceId id) {
  Check(std::erase_if(draft_.scripts, [id](const auto& script) { return script.id == id; }) != 0,
        "Unknown project script");
}

void ProjectEdit::RemoveTransition(InstanceId instance) {
  const auto removed = std::erase_if(draft_.transitions, [&](const TransitionInstance& entry) { return entry.id == instance; });
  Check(removed != 0, "Unknown transition instance");
}

void ProjectEdit::Relink(const ResourceRef& asset, File file) {
  Check(file.IsFile(), "The original media is unavailable at the selected location");
  if (detail::FindAsset(draft_, asset).file == file) return;
  auto resources = std::make_shared<ResourceCatalog>(*draft_.resources_);
  resources->Relink(asset, std::move(file));
  draft_.resources_ = std::move(resources);
}

Project::Project(PixelSize canvas_size, const ResourceInputs& resources) : Project([&] {
  ProjectSnapshot snapshot;
  snapshot.canvas_size = canvas_size;
  snapshot.resources_ = detail::ResourceAccess::Catalog(resources);
  return snapshot;
}()) {}

Project Project::FromSnapshot(ProjectSnapshot snapshot) { return Project(std::move(snapshot)); }

Project::Project(ProjectSnapshot snapshot, RevisionId revision, std::uint64_t next_id, RevisionId latest_revision)
    : latest_revision_{std::max(revision.value, latest_revision.value)} {
  if (!snapshot.resources_) snapshot.resources_ = std::make_shared<const ResourceCatalog>();
  const auto max_id = detail::ValidateProject(snapshot);
  Check(!next_id || next_id > max_id, "Invalid project identifier counter");
  next_id_ = next_id ? next_id : NextRevision(max_id);
  history_.push_back({revision, std::make_shared<const ProjectSnapshot>(std::move(snapshot))});
}

PreparedEdit::PreparedEdit(std::shared_ptr<const ProjectSnapshot> base, std::shared_ptr<const ProjectSnapshot> snapshot,
    std::uint64_t generation, std::uint64_t next_id)
    : base_(std::move(base)), snapshot_(std::move(snapshot)), generation_(generation), next_id_(next_id) {}

PreparedEdit Project::PrepareEdit(const std::function<void(ProjectEdit&)>& changes) const {
  Check(!editing_ && bool(changes), "Expected an edit outside an active transaction");
  editing_ = true;

  struct ResetEditing { bool& value; ~ResetEditing() { value = false; } } reset{editing_};
  const auto base = Snapshot();
  auto draft = *base;
  auto next_id = next_id_;
  ProjectEdit edit(draft, next_id);
  changes(edit);
  for (auto& track : draft.tracks) {
    std::stable_sort(track.clips.begin(), track.clips.end(), [](const TimelineClip& a, const TimelineClip& b) {
      return Before(a.placement.timeline.start, b.placement.timeline.start);
    });
  }
  if (draft.canvas_size == base->canvas_size && draft.tracks == base->tracks &&
      draft.transitions == base->transitions && draft.overlays == base->overlays && draft.scripts == base->scripts &&
      draft.resources_ == base->resources_)
    return {base, base, generation_, next_id_};
  Check(detail::ValidateProject(draft) < next_id, "Invalid project identifier counter");
  return {base, std::make_shared<const ProjectSnapshot>(std::move(draft)), generation_, next_id};
}

std::shared_ptr<const ProjectSnapshot> Project::CommitEdit(const PreparedEdit& edit) {
  Check(!editing_ && edit.base_ == Snapshot() && edit.generation_ == generation_ && edit.snapshot_,
        "Prepared edit is stale for this project");
  if (edit.snapshot_ == edit.base_) return Snapshot();
  if (edit.require_available_media_) {
    const auto check = [&](const ResourceRef& resource) {
      Check(detail::FindAsset(*edit.snapshot_, resource).file.IsFile(), "A template asset became unavailable after planning");
    };
    for (const auto& track : edit.snapshot_->tracks) {
      for (const auto& clip : track.clips) {
        const auto& resource = clip.placement.source.asset;
        const auto* composition = edit.snapshot_->FindComposition(resource);
        if (!composition) {
          check(resource);
          continue;
        }
        const auto& scene = composition->scene;
        for (const auto key : scene.EntityKeys(scene.EntityKeys().front())) {
          if (const auto* still = scene.Find<StillImageSource>(key)) check(still->resource);
          if (const auto* media = scene.Find<MediaSource>(key)) check(media->resource);
        }
      }
    }
  }
  const RevisionId revision{NextRevision(latest_revision_.value)};
  const auto generation = NextRevision(generation_);
  if (CanRedo()) {
    history_[head_ + 1] = {revision, edit.snapshot_};
    history_.erase(history_.begin() + head_ + 2, history_.end());
  } else {
    history_.push_back({revision, edit.snapshot_});
  }
  ++head_;
  latest_revision_ = revision;
  generation_ = generation;
  next_id_ = edit.next_id_;
  return Snapshot();
}

std::shared_ptr<const ProjectSnapshot> Project::Edit(const std::function<void(ProjectEdit&)>& changes) {
  return CommitEdit(PrepareEdit(changes));
}

std::vector<RevisionId> Project::History() const {
  std::vector<RevisionId> ids;
  ids.reserve(history_.size());
  for (const auto& revision : history_) ids.push_back(revision.id);
  return ids;
}

std::vector<Project::Revision>::const_iterator Project::FindHistory(RevisionId id) const {
  const auto it = std::ranges::lower_bound(history_, id.value, {}, [](const auto& revision) { return revision.id.value; });
  return it != history_.end() && it->id == id ? it : history_.end();
}

std::shared_ptr<const ProjectSnapshot> Project::FindRevision(RevisionId id) const {
  const auto it = FindHistory(id);
  return it != history_.end() ? it->snapshot : nullptr;
}

void Project::SelectHistory(std::size_t index) {
  Check(!editing_, "Cannot select history within an edit");
  if (head_ == index) return;
  generation_ = NextRevision(generation_);
  head_ = index;
}

bool Project::Checkout(RevisionId id) {
  const auto it = FindHistory(id);
  if (it == history_.end()) return false;
  SelectHistory(std::size_t(it - history_.cbegin()));
  return true;
}

bool Project::Undo() {
  if (!CanUndo()) return false;
  SelectHistory(head_ - 1);
  return true;
}

bool Project::Redo() {
  if (!CanRedo()) return false;
  SelectHistory(head_ + 1);
  return true;
}

} // namespace huxerui::avkit
