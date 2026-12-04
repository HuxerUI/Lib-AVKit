#include <huxerui/avkit/asset_analysis.h>
#include <huxerui/avkit/project.h>

#include <algorithm>
#include <cmath>
#include <limits>
#include <span>
#include <stdexcept>

#include "support/cancellation.h"
#include "support/geometry.h"
#include "support/media_time.h"

namespace huxerui::avkit {
namespace {

using namespace media;
using namespace detail;
using namespace analysis;

constexpr Rect kPicture{0, 0, 1, 1};

struct Observation {
  PersonTrackId person;
  Rect bounds;
  Point center;
};

std::optional<Observation> ObserveBody(const PersonLandmarks& person) {
  Rect bounds;
  float right{}, bottom{};
  Point torso;
  int count = 0, reliable = 0;
  bounds.x = bounds.y = 1;
  for (const auto& point : person.body) {
    if (point.confidence.value_or(1) < .5F || !kPicture.Contains(point.position)) continue;
    ++reliable;
    bounds.x = std::min(bounds.x, point.position.x);
    bounds.y = std::min(bounds.y, point.position.y);
    right = std::max(right, point.position.x);
    bottom = std::max(bottom, point.position.y);
    if (point.name == "left_shoulder" || point.name == "right_shoulder" ||
        point.name == "left_hip" || point.name == "right_hip") {
      torso = torso + point.position;
      ++count;
    }
  }
  if (count < 2 || reliable < 4) return std::nullopt;
  constexpr float padding = 0.025F;
  bounds = {bounds.x - padding, bounds.y - padding, right - bounds.x + 2 * padding, bottom - bounds.y + 2 * padding};
  return Observation{person.person, bounds, torso * (1.F / count)};
}

std::optional<PersonTrackId> SelectPerson(std::span<const Observation> people, Point at, float aspect) {
  std::optional<PersonTrackId> selected;
  float nearest = std::numeric_limits<float>::infinity();
  float next = nearest;
  for (const auto& person : people) {
    if (!person.bounds.Contains(at)) continue;
    const auto delta = person.center - at;
    const auto distance = std::hypot(delta.x * aspect, delta.y);
    if (distance < nearest) {
      next = nearest;
      nearest = distance;
      selected = person.person;
    } else next = std::min(next, distance);
  }
  if (selected && next - nearest < .018F) return std::nullopt;
  return selected;
}

Affine2D SourceToCanvas(const TimelineClip& clip, PixelSize canvas, Size source, bool match_source_aspect) {
  const auto crop = clip.source_crop.value_or(SourceCrop{});
  const auto aperture = CropAperture(crop, source);
  auto bounds = clip.destination;
  auto draw_to_source = crop.DrawToSource(source);
  if (match_source_aspect) bounds = FitCanvasAspect(bounds, canvas, aperture);
  else draw_to_source = CropToCover(draw_to_source, aperture, canvas, bounds);
  const Transform2D place{{bounds.x, bounds.y}, {bounds.width, bounds.height}, clip.rotation_degrees};
  return Compose(LocalMatrix(place, canvas), InverseAffine(draw_to_source));
}

} // namespace

TransformAnimation2D BuildPersonMotion(const ProjectSnapshot& project, ClipId id, const LandmarkTrack& landmarks,
                                       const PersonMotionOptions& options, std::stop_token stop) {
  CheckCancelled(stop);
  if (!options.at.timescale || !kPicture.Contains(options.subject) || !kPicture.Contains(options.framing) ||
      !(options.zoom >= 1 && options.zoom <= 8))
    throw std::invalid_argument("Invalid person motion selection or framing");
  const TimelineClip* clip = nullptr;
  bool inset = false;
  for (const auto& track : project.tracks) {
    if (track.kind != TrackKind::Video) continue;
    const auto match = std::ranges::find(track.clips, id, &TimelineClip::id);
    if (match != track.clips.end()) {
      clip = &*match;
      break;
    }
    inset = true;
  }
  if (!clip || Before(options.at, clip->placement.timeline.start) || !Before(options.at, clip->placement.timeline.end))
    throw std::invalid_argument("Person selection must be inside an ordinary video clip");
  const auto& source = clip->placement.source;
  if (!source.track || landmarks.asset != source.asset || landmarks.track != *source.track ||
      Before(source.range.start, landmarks.source_range.start) || Before(landmarks.source_range.end, source.range.end) ||
      !(landmarks.display_size.width > 0 && landmarks.display_size.height > 0))
    throw std::invalid_argument("Person motion requires landmark analysis covering the selected video clip");

  const auto range_in_clip = [&](const LandmarkFrame& frame) {
    return TimeRange{std::max(frame.source_range.start, source.range.start, Before),
                     std::min(frame.source_range.end, source.range.end, Before)};
  };
  std::optional<PersonTrackId> selected;
  for (const auto& frame : landmarks.frames) {
    CheckCancelled(stop);
    const auto range = range_in_clip(frame);
    if (!Before(range.start, range.end)) continue;
    const auto placement = MapClipToProject(clip->placement, range);
    if (Before(options.at, placement.start) || !Before(options.at, placement.end)) continue;
    std::vector<Observation> people;
    for (const auto& person : frame.people)
      if (const auto body = ObserveBody(person)) people.push_back(*body);
    selected = SelectPerson(people, options.subject, landmarks.display_size.width / landmarks.display_size.height);
    if (!selected) throw std::invalid_argument("Select a clearly visible person in the source picture");
    break;
  }
  if (!selected) throw std::invalid_argument("No analyzed picture covers the selected time");
  const auto source_to_canvas = SourceToCanvas(*clip, project.canvas_size, landmarks.display_size,
                                               inset && clip->destination != kPicture);

  TransformAnimation2D animation{.cover_canvas = true};
  std::optional<Point> smoothed;
  std::uint8_t confirmed = 0;
  MediaTimestamp prior;
  for (const auto& frame : landmarks.frames) {
    CheckCancelled(stop);
    const auto range = range_in_clip(frame);
    if (!Before(range.start, range.end)) continue;
    const auto placement = MapClipToProject(clip->placement, range);
    const auto person = std::ranges::find(frame.people, *selected, &PersonLandmarks::person);
    const auto body = person != frame.people.end() ? ObserveBody(*person) : std::nullopt;
    if (!body) {
      confirmed = 0;
    } else {
      if (confirmed < 2) ++confirmed;
      const auto target = source_to_canvas.Apply(body->center);
      if (!smoothed) smoothed = target;
      else if (confirmed == 2) {
        const auto step = Difference(frame.pts, prior);
        const auto fraction = std::clamp(float(double(step.ticks) / step.timescale / .16), .04F, .5F);
        smoothed = *smoothed + (target - *smoothed) * fraction;
      }
    }
    prior = frame.pts;
    const auto center = smoothed.value_or(options.framing);
    const auto time = Difference(placement.start, clip->placement.timeline.start);
    animation.keys.push_back({time, Transform2D{options.framing - center * options.zoom, {options.zoom, options.zoom}}});
  }
  if (source.reverse) std::ranges::reverse(animation.keys);
  return animation;
}

} // namespace huxerui::avkit
