#include "app_resources.h"
#include "workbench_media.h"
#include "workbench_overlay.h"

#include <huxerui/avkit/asset_analysis.h>
#include <huxerui/avkit/resources.h>
#include <huxerui/avkit/template.h>
#include <huxerui/data.h>
#include <huxerui/haptics.h>

#include <algorithm>
#include <array>
#include <charconv>
#include <chrono>
#include <cmath>
#include <limits>
#include <numbers>
#include <numeric>
#include <system_error>
#include <type_traits>
#include <utility>

namespace avkit_preview {
namespace {

using namespace huxerui;
using namespace huxerui::avkit;

double Seconds(media::MediaTimestamp time) { return double(time.ticks) / time.timescale; }

bool Before(media::MediaTimestamp a, media::MediaTimestamp b) { return a.Compare(b) == -1; }

constexpr float kRulerHeight = 28.0F;
constexpr float kLaneHeader = 64.0F;
constexpr float kTimelineGutter = 14.0F;
constexpr float kEditorToolbarHeight = 58.0F;
constexpr double kMaxZoom = 3.0;

float LaneHeight(media::TrackKind kind) {
  if (kind == media::TrackKind::Video) return 48.0F;
  if (kind == media::TrackKind::Audio) return 34.0F;
  return 28.0F;
}

enum class EditorTools { Main, Clip, Media, Audio, Captions, Stickers, PictureInPicture, Overlay, Canvas };
enum class OverlayPage { Font, Style, Background, Position };
enum class EditorPanel { None, Overlay, Picture, Audio, Stickers, Beauty, Transition, Composition };
enum class PicturePage { Display, Position, Alignment };
enum class BeautyPage { Categories, Skin, Shape, Makeup, Smoothing, Brightening, VFace, EyeEnlargement, Lipstick };
enum class AudioPage { Volume, Fades, Voice };

struct OverlayCue {
  InstanceId id;
  TimeRange range;
  std::string title;
};

struct TimelineLane {
  const TimelineTrack* track{};
  media::TrackKind kind{media::TrackKind::Video};
  std::string label;
  std::vector<OverlayCue> overlays;
};

bool VisibleClip(const TimelineClip& clip) { return !clip.audio_of; }

const char* OverlayLabel(OverlayRole kind) {
  switch (kind) {
    case OverlayRole::Text: return "文字";
    case OverlayRole::Subtitle: return "字幕";
    case OverlayRole::Sticker: return "贴纸";
  }
  return "叠加";
}

bool IsPointText(const PagOverlay& overlay, const ProjectSnapshot* project) {
  const auto* metadata = project ? project->FindPagMetadata(overlay.resource) : nullptr;
  return metadata && metadata->fit_text_to_canvas;
}

std::string_view OverlayTextSlot(const PagOverlay& overlay, const ProjectSnapshot* project) {
  const auto* metadata = project ? project->FindPagMetadata(overlay.resource) : nullptr;
  if (metadata && !metadata->text_slots.empty()) {
    const auto& slots = metadata->text_slots;
    const auto named_title = std::ranges::find(slots, "title", &PagEditableSlot::name);
    return (named_title == slots.end() ? slots.front() : *named_title).name;
  }
  if (!overlay.replacements.texts.empty()) return overlay.replacements.texts.front().slot;
  return "title";
}

const PagTextReplacement& OverlayText(const PagOverlay& overlay, std::string_view slot) {
  static const PagTextReplacement defaults{};
  const auto& texts = overlay.replacements.texts;
  const auto found = std::ranges::find(texts, slot, &PagTextReplacement::slot);
  return found == texts.end() ? defaults : *found;
}

PagTextReplacement& EditOverlayText(PagOverlay& overlay, std::string_view slot) {
  auto& texts = overlay.replacements.texts;
  const auto found = std::ranges::find(texts, slot, &PagTextReplacement::slot);
  return found == texts.end() ? texts.emplace_back(PagTextReplacement{std::string(slot)}) : *found;
}

Rect OverlayRect(const OverlayParams& params) {
  const auto& transform = params.transform;
  return {transform.translation.x, transform.translation.y, transform.scale.width, transform.scale.height};
}

void SetOverlayRect(OverlayParams& params, Rect rect) {
  params.transform.translation = {rect.x, rect.y};
  params.transform.scale = {rect.width, rect.height};
}

void PlaceOverlayAtBounds(OverlayParams& params, Rect bounds, PixelSize canvas) {
  const auto pivot = params.transform.pivot;
  const Point offset{(pivot.x - 0.5F) * bounds.width, (pivot.y - 0.5F) * bounds.height};
  const auto rotation = CanvasRotation({}, canvas, params.transform.rotation_degrees);
  const auto rotated = rotation.Apply(offset);
  bounds.x += rotated.x - offset.x;
  bounds.y += rotated.y - offset.y;
  SetOverlayRect(params, bounds);
}

std::vector<TimelineLane> TimelineLanes(const ProjectSnapshot* project) {
  std::vector<TimelineLane> rows{{.label = "主轨"}};
  unsigned video_count = 0, audio_count = 0;
  if (project) {
    for (const auto& track : project->tracks) {
      const bool video = track.kind == media::TrackKind::Video;
      if (video && !rows.front().track) {
        rows.front().track = &track;
      } else if (std::ranges::any_of(track.clips, VisibleClip)) {
        auto& count = video ? video_count : audio_count;
        const bool inset = video && std::ranges::all_of(track.clips, [](const auto& clip) {
          return clip.destination != Rect{0, 0, 1, 1};
        });
        auto label = std::string(inset ? "画中画" : video ? "叠加" : "音频");
        if (++count > 1) label += " " + std::to_string(count);
        rows.push_back({&track, track.kind, std::move(label)});
      }
    }
  }
  if (project) {
    for (const auto kind : {OverlayRole::Text, OverlayRole::Subtitle, OverlayRole::Sticker}) {
      const auto first_lane = rows.size();
      std::vector<OverlayCue> overlays;
      project->overlays.ForEach([&](const auto& overlay) {
        if constexpr (std::is_same_v<std::decay_t<decltype(overlay)>, PagOverlayInstance>) {
          if (overlay.role != kind) return;
          const auto& text = OverlayText(overlay.pag, OverlayTextSlot(overlay.pag, nullptr)).text;
          overlays.push_back({overlay.id, overlay.params.range, text && !text->empty() ? *text : OverlayLabel(kind)});
        } else if (kind == OverlayRole::Sticker) {
          overlays.push_back({overlay.id, overlay.params.range, OverlayLabel(kind)});
        }
      });
      std::ranges::stable_sort(overlays, [](const auto& a, const auto& b) {
        return a.range.start.Compare(b.range.start) == -1;
      });
      for (auto& overlay : overlays) {
        auto lane = std::ranges::find_if(rows.begin() + first_lane, rows.end(), [&](const TimelineLane& row) {
          return row.overlays.back().range.end.Compare(overlay.range.start) != 1;
        });
        if (lane == rows.end()) {
          rows.push_back({{}, media::TrackKind::Subtitle, OverlayLabel(kind)});
          lane = rows.end() - 1;
        }
        lane->overlays.push_back(std::move(overlay));
      }
    }
  }
  return rows;
}


struct TimelineWindow {
  double begin, span;
  bool centered{};

  float X(double time, float width) const {
    return Origin() + float((time - begin) / span) * Width(width);
  }

  double Time(float x, float width) const {
    return begin + span * (x - Origin()) / Width(width);
  }

  static float Width(float width) { return std::max(1.0F, width - kLaneHeader - 2 * kTimelineGutter); }

private:
  float Origin() const { return kTimelineGutter + (centered ? kLaneHeader * 0.5F : kLaneHeader); }
};

StripViewport SamplingWindow(TimelineWindow display, double base_span, double duration, double zoom) {
  const auto level = unsigned(std::floor(zoom));
  const auto chunk = base_span / (1U << level);
  const auto first = std::floor(std::max(0.0, display.begin) / chunk) * chunk;
  const auto last = std::min(duration, first + chunk * 3.0);
  return {{{std::llround(first * kStripClock), kStripClock}, {std::llround(last * kStripClock), kStripClock}},
          {1, 1U << level}, {1, 25U << std::min(level, 2U)}};
}

enum class TrimEdge { Start, End, Body };
enum class TrimPhase { Move, Commit, Cancel };


Rect ArtworkBounds(Rect frame, Rect artwork) {
  return {frame.x + artwork.x * frame.width, frame.y + artwork.y * frame.height,
          frame.width * artwork.width, frame.height * artwork.height};
}

Rect FrameFromArtwork(Rect bounds, Rect artwork) {
  const auto width = bounds.width / artwork.width, height = bounds.height / artwork.height;
  return {bounds.x - artwork.x * width, bounds.y - artwork.y * height, width, height};
}

struct CanvasItem {
  EditTarget target;
  Rect bounds;
  Rect artwork{0, 0, 1, 1};
  float degrees{};
  bool text{};
  CanvasGuides guides;
  std::optional<avkit::Affine2D> presented_transform;

  Rect Visible() const { return ArtworkBounds(bounds, artwork); }

  bool operator==(const CanvasItem&) const = default;
};

bool ParticipatesInTransition(const ProjectSnapshot& project, ClipId clip) {
  return std::ranges::any_of(project.transitions, [clip](const auto& transition) {
    return transition.from == clip || transition.to == clip;
  });
}

bool CanEditOnCanvas(const ProjectSnapshot& project, EditTarget target) {
  if (const auto clip = target.AsClip()) {
    bool main = true;
    for (const auto& track : project.tracks) {
      if (track.kind != media::TrackKind::Video) continue;
      if (std::ranges::find(track.clips, *clip, &TimelineClip::id) != track.clips.end())
        return !main && !ParticipatesInTransition(project, *clip);
      main = false;
    }
    return false;
  }
  const auto id = target.AsOverlay();
  return id && project.overlays.FindParams(*id);
}

std::optional<CanvasItem> FindCanvasItem(const PreviewFrame& frame, EditTarget target) {
  const auto layout = frame.FindLayout(target);
  if (!layout) return std::nullopt;
  bool text = false;
  if (const auto id = target.AsOverlay()) {
    const auto* overlay = frame.project->overlays.FindPag(*id);
    text = overlay && overlay->role != OverlayRole::Sticker;
  }
  const auto& matrix = layout->transform;
  const auto center = matrix.Apply({0.5F, 0.5F});
  const auto x_scale = float(frame.texture_size.width) / frame.texture_size.height;
  const auto width = std::hypot(matrix.m11, matrix.m12 / x_scale);
  const auto height = std::hypot(matrix.m22, matrix.m21 * x_scale);
  const auto degrees = std::atan2(matrix.m12 / x_scale, matrix.m11) * 180.0F / std::numbers::pi_v<float>;
  return CanvasItem{target, {center.x - width / 2, center.y - height / 2, width, height},
                    layout->local_bounds, degrees, text, {}, matrix};
}

Rect PreviewContentRect(Size preview_view_size, PixelSize project_canvas_size) {
  const auto scale = std::min(preview_view_size.width / project_canvas_size.width,
                              preview_view_size.height / project_canvas_size.height);
  const auto width = project_canvas_size.width * scale, height = project_canvas_size.height * scale;
  return {(preview_view_size.width - width) / 2, (preview_view_size.height - height) / 2, width, height};
}

Rect PlaceCanvasItem(Rect bounds, float x, float y, float scale = 1.0F) {
  const auto largest = 1.0F / std::max(bounds.width, bounds.height);
  scale = std::clamp(scale, std::min(largest, 0.025F * largest), largest);
  const auto width = std::min(1.0F, bounds.width * scale), height = std::min(1.0F, bounds.height * scale);
  return {std::clamp(x, 0.0F, 1.0F - width), std::clamp(y, 0.0F, 1.0F - height), width, height};
}

enum class CanvasCorner { Delete, Edit, Transform, Duplicate };
constexpr float kCanvasButtonSize = 18.0F;
constexpr float kCanvasButtonHitRadius = 16.0F;

Point CanvasCenter(const CanvasItem& item, Rect preview_content_rect) {
  return {preview_content_rect.x + (item.bounds.x + item.bounds.width / 2) * preview_content_rect.width,
          preview_content_rect.y + (item.bounds.y + item.bounds.height / 2) * preview_content_rect.height};
}

std::array<Point, 4> CanvasCorners(const CanvasItem& item, Rect preview_content_rect, PixelSize project_canvas_size,
                                  bool pad_text = true) {
  auto rect = item.Visible();
  if (pad_text && item.text) {
    constexpr float padding = 6.0F;
    const auto horizontal = padding / preview_content_rect.width, vertical = padding / preview_content_rect.height;
    rect = {rect.x - horizontal, rect.y - vertical, rect.width + 2 * horizontal, rect.height + 2 * vertical};
  }
  const auto rotate = CanvasRotation(item.bounds, project_canvas_size, item.degrees);
  std::array points{Point{rect.x, rect.y}, Point{rect.x + rect.width, rect.y},
      Point{rect.x + rect.width, rect.y + rect.height}, Point{rect.x, rect.y + rect.height}};
  for (auto& point : points) {
    if (item.presented_transform) {
      point = item.presented_transform->Apply({
          (point.x - item.bounds.x) / item.bounds.width, (point.y - item.bounds.y) / item.bounds.height});
    } else {
      point = rotate.Apply(point);
    }
    point = {preview_content_rect.x + point.x * preview_content_rect.width, preview_content_rect.y + point.y * preview_content_rect.height};
  }
  return points;
}

std::optional<float> SnapCanvasAxis(float artwork_start, float artwork_end, float origin, float extent,
                                   std::optional<float> latched, float& offset, float size) {
  constexpr std::array guides{0.0F, 0.5F, 1.0F};
  const std::array anchors{artwork_start, (artwork_start + artwork_end) / 2.0F, artwork_end};
  std::optional<float> snapped;
  auto nearest = 6.0F;
  auto position = offset;
  for (std::size_t index = 0; index < guides.size(); ++index) {
    const auto guide = guides[index];
    const auto delta = origin + guide * extent - anchors[index];
    const auto distance = std::abs(delta);
    const auto candidate = offset + delta / extent;
    if (candidate < -0.0001F || candidate + size > 1.0001F) continue;
    if (latched == guide && distance <= 10.0F) {
      offset = std::clamp(candidate, 0.0F, 1.0F - size);
      return guide;
    }
    if (distance <= nearest) {
      nearest = distance;
      snapped = guide;
      position = candidate;
    }
  }
  if (snapped) offset = std::clamp(position, 0.0F, 1.0F - size);
  return snapped;
}

struct CanvasPointer {
  class Extension;
  PixelSize project_canvas_size;
  PreviewFrame frame;
  std::optional<CanvasItem> active;
  State<std::optional<CanvasCorner>> pressed;
  std::function<void(std::optional<EditTarget>)> select;
  std::function<void(const CanvasItem&, CanvasItem, TrimPhase)> update;
  std::function<void(CanvasCorner)> action;
  bool interactive;
};

class CanvasPointer::Extension final : public NodeExtension {
public:
  Extension(ViewNode&, const CanvasPointer& value) : config_(value) {}

  void Update(ViewNode&, const CanvasPointer& value) { config_ = value; }

  bool HitTest(ViewNode& node, Point point) const override {
    return config_.interactive && Rect{0, 0, node.Bounds().width, node.Bounds().height}.Contains(point);
  }

  PointerResult OnPointer(ViewNode& node, const PointerEvent& event) override {
    const auto preview_content_rect = PreviewContentRect({node.Bounds().width, node.Bounds().height}, config_.project_canvas_size);
    if (preview_content_rect.IsEmpty()) return PointerResult::Ignored;
    if (event.type == PointerEventType::Down) return Begin(event, preview_content_rect);
    if (!first_ || (first_ != event.pointer_id && second_ != event.pointer_id)) return PointerResult::Ignored;
    if (event.type == PointerEventType::Cancel) {
      if (changed_) update_(*initial_, *current_, TrimPhase::Cancel);
      Clear();
      return PointerResult::Handled;
    }
    if (event.type == PointerEventType::Move) {
      (first_ == event.pointer_id ? first_point_ : second_point_) = event.position;
      if (button_ && *button_ != CanvasCorner::Transform) {
        const bool inside = std::hypot(event.position.x - origin_.x, event.position.y - origin_.y) <= kCanvasButtonHitRadius;
        config_.pressed = inside ? button_ : std::nullopt;
      }
      Move(preview_content_rect);
      return PointerResult::Handled;
    }
    if (event.type != PointerEventType::Up) return PointerResult::Handled;
    if (second_) {
      if (first_ == event.pointer_id) {
        first_ = second_;
        first_point_ = second_point_;
      }
      second_.reset();
      base_ = current_;
      origin_ = first_point_;
      move_body_ = true;
      return PointerResult::Handled;
    }
    if (changed_) {
      const bool edited = current_->bounds != initial_->bounds || current_->degrees != initial_->degrees;
      update_(*initial_, *current_, edited ? TrimPhase::Commit : TrimPhase::Cancel);
    } else if (button_ && *button_ != CanvasCorner::Transform &&
               std::hypot(event.position.x - origin_.x, event.position.y - origin_.y) <= kCanvasButtonHitRadius) {
      config_.action(*button_);
    } else if (background_ && !multi_ && std::hypot(event.position.x - origin_.x, event.position.y - origin_.y) < 5.0F) {
      config_.select(tap_target_);
    }
    Clear();
    return PointerResult::Handled;
  }

private:
  static Point Midpoint(Point first, Point second) { return {(first.x + second.x) / 2, (first.y + second.y) / 2}; }

  PointerResult Begin(const PointerEvent& event, Rect preview_content_rect) {
    if (event.changed_button == PointerButton::Secondary) return PointerResult::Ignored;
    if (first_) {
      if (second_ || !current_ || event.device_kind != PointerDeviceKind::Touch) return PointerResult::Ignored;
      button_.reset();
      config_.pressed = std::nullopt;
      second_ = event.pointer_id;
      second_point_ = event.position;
      base_ = current_;
      origin_ = Midpoint(first_point_, second_point_);
      span_ = {second_point_.x - first_point_.x, second_point_.y - first_point_.y};
      multi_ = true;
      return PointerResult::Capture;
    }
    const Point normalized{(event.position.x - preview_content_rect.x) / preview_content_rect.width, (event.position.y - preview_content_rect.y) / preview_content_rect.height};
    if (config_.active) {
      const auto corners = CanvasCorners(*config_.active, preview_content_rect, config_.project_canvas_size);
      const auto active = config_.frame.HitTest(normalized, [&](EditTarget target) {
        return target == config_.active->target;
      });
      auto near = active ? kCanvasButtonSize / 2 : kCanvasButtonHitRadius;
      for (std::size_t index = 0; index < corners.size(); ++index) {
        const auto distance = std::hypot(corners[index].x - event.position.x, corners[index].y - event.position.y);
        if (distance < near) {
          near = distance;
          button_ = static_cast<CanvasCorner>(index);
        }
      }
      if (button_) base_ = config_.active;
    }
    if (!base_) {
      const auto hit = config_.frame.HitTest(normalized, [&](EditTarget target) {
        return CanEditOnCanvas(*config_.frame.project, target);
      });
      if (hit && config_.active && *hit != config_.active->target &&
          event.device_kind == PointerDeviceKind::Touch) {
        base_ = config_.active;
        tap_target_ = hit;
        background_ = true;
      } else if (hit) {
        base_ = FindCanvasItem(config_.frame, *hit);
        move_body_ = true;
        config_.select(hit);
      } else if (config_.active) {
        base_ = config_.active;
        background_ = true;
      } else {
        return PointerResult::Handled;
      }
    }
    current_ = base_;
    initial_ = base_;
    update_ = config_.update;
    first_ = event.pointer_id;
    origin_ = first_point_ = event.position;
    config_.pressed = button_;
    return PointerResult::Capture;
  }

  void Move(Rect preview_content_rect) {
    if (!move_body_ && !second_ && button_ != CanvasCorner::Transform) return;
    Point translation{};
    Point before{}, after{};
    if (second_) {
      const auto center = Midpoint(first_point_, second_point_);
      translation = {center.x - origin_.x, center.y - origin_.y};
      before = span_;
      after = {second_point_.x - first_point_.x, second_point_.y - first_point_.y};
    } else if (button_ == CanvasCorner::Transform) {
      const auto center = CanvasCenter(*base_, preview_content_rect);
      before = {origin_.x - center.x, origin_.y - center.y};
      after = {first_point_.x - center.x, first_point_.y - center.y};
    } else {
      translation = {first_point_.x - origin_.x, first_point_.y - origin_.y};
    }
    const auto distance = std::hypot(before.x, before.y);
    const bool transform = distance >= 4.0F;
    const auto scale = transform ? std::hypot(after.x, after.y) / distance : 1.0F;
    const auto angle = transform ? std::remainder(
        (std::atan2(after.y, after.x) - std::atan2(before.y, before.x)) * (180.0F / std::numbers::pi_v<float>),
        360.0F) : 0.0F;
    if (!changed_ && std::hypot(translation.x, translation.y) < 2.0F && std::abs(scale - 1.0F) < 0.01F && std::abs(angle) < 1.0F)
      return;
    auto next = *base_;
    next.guides = {};
    next.presented_transform.reset();
    const auto rect = next.Visible();
    const auto maximum = 1.0F / std::max(rect.width, rect.height);
    const auto bounded = std::clamp(scale, 0.025F * maximum, maximum);
    auto placed = PlaceCanvasItem(rect, rect.x + (1 - bounded) * rect.width / 2 + translation.x / preview_content_rect.width,
        rect.y + (1 - bounded) * rect.height / 2 + translation.y / preview_content_rect.height, bounded);
    next.bounds = FrameFromArtwork(placed, next.artwork);
    next.degrees = std::remainder(next.degrees + angle, 360.0F);
    next.guides.rotating = transform && (current_->guides.rotating || std::abs(angle) >= 1.0F);
    if (next.guides.rotating) {
      constexpr float angle_step = 45.0F;
      const auto nearest = std::round(next.degrees / angle_step) * angle_step;
      if (current_->guides.angle_snapped &&
          std::abs(std::remainder(next.degrees - current_->degrees, 360.0F)) <= 7.0F) {
        next.degrees = current_->degrees;
        next.guides.angle_snapped = true;
      } else if (std::abs(next.degrees - nearest) <= 4.0F) {
        next.degrees = nearest;
        next.guides.angle_snapped = true;
      }
    }
    if (second_ ? (translation.x != 0.0F || translation.y != 0.0F) : move_body_) {
      const auto corners = CanvasCorners(next, preview_content_rect, config_.project_canvas_size, false);
      const auto [left, right] = std::ranges::minmax_element(corners, {}, &Point::x);
      const auto [top, bottom] = std::ranges::minmax_element(corners, {}, &Point::y);
      next.guides.x = SnapCanvasAxis(left->x, right->x, preview_content_rect.x, preview_content_rect.width, current_->guides.x, placed.x, placed.width);
      next.guides.y = SnapCanvasAxis(top->y, bottom->y, preview_content_rect.y, preview_content_rect.height, current_->guides.y, placed.y, placed.height);
      next.bounds = FrameFromArtwork(placed, next.artwork);
    }
    if (current_ == next) return;
    const bool new_axis_snap = (next.guides.x && next.guides.x != current_->guides.x) ||
                               (next.guides.y && next.guides.y != current_->guides.y);
    const bool new_angle_snap = next.guides.angle_snapped &&
        (!current_->guides.angle_snapped || std::remainder(next.degrees - current_->degrees, 360.0F) != 0.0F);
    current_ = next;
    changed_ = true;
    update_(*initial_, next, TrimPhase::Move);
    if (new_axis_snap || new_angle_snap) haptics::Play(haptics::Feedback::Snap);
  }

  void Clear() {
    first_.reset();
    second_.reset();
    base_.reset();
    current_.reset();
    initial_.reset();
    button_.reset();
    config_.pressed = std::nullopt;
    tap_target_.reset();
    update_ = {};
    changed_ = background_ = move_body_ = multi_ = false;
  }

  CanvasPointer config_;
  std::optional<std::int64_t> first_, second_;
  Point origin_, first_point_, second_point_, span_;
  std::optional<CanvasItem> base_, current_, initial_;
  std::optional<CanvasCorner> button_;
  std::optional<EditTarget> tap_target_;
  std::function<void(const CanvasItem&, CanvasItem, TrimPhase)> update_;
  bool changed_{}, background_{}, move_body_{}, multi_{};
};

std::optional<std::pair<float, float>> GuideInterval(Point origin, Point direction, Rect bounds) {
  auto first = -std::numeric_limits<float>::infinity();
  auto last = std::numeric_limits<float>::infinity();
  const auto intersect = [&](float value, float slope, float low, float high) {
    if (std::abs(slope) < 0.0001F) return value >= low && value <= high;
    const auto a = (low - value) / slope, b = (high - value) / slope;
    first = std::max(first, std::min(a, b));
    last = std::min(last, std::max(a, b));
    return first < last;
  };
  if (!intersect(origin.x, direction.x, bounds.x, bounds.x + bounds.width) ||
      !intersect(origin.y, direction.y, bounds.y, bounds.y + bounds.height)) return std::nullopt;
  return std::pair{first, last};
}

void PaintCanvasGuides(PaintContext& paint, Size preview_view_size, Rect preview_content_rect, const CanvasItem& item,
                       PixelSize project_canvas_size, const CanvasGuides& guides) {
  if (preview_content_rect.width < 2.0F || preview_content_rect.height < 2.0F || (!guides.x && !guides.y && !guides.rotating)) return;
  constexpr float clearance = kCanvasButtonSize / 2 + 3.0F;
  const auto corners = CanvasCorners(item, preview_content_rect, project_canvas_size);
  const auto [left, right] = std::ranges::minmax_element(corners, {}, &Point::x);
  const auto [top, bottom] = std::ranges::minmax_element(corners, {}, &Point::y);
  const Rect excluded{left->x - clearance, top->y - clearance,
                      right->x - left->x + 2 * clearance, bottom->y - top->y + 2 * clearance};
  const StrokeStyle dashed{.width = 1.0F, .dash_pattern = {4.0F, 4.0F}};
  const auto ink = Color::Rgb(235, 236, 239, 0.84F);
  const auto stroke = [&](Point from, Point to, Color tint) {
    paint.StrokePath(Path{}.MoveTo(from).LineTo(to), tint, dashed);
  };
  const auto align = [&](Point origin, Point direction) {
    const auto visible = GuideInterval(origin, direction, preview_content_rect);
    if (!visible) return;
    const auto [start, end] = *visible;
    const auto segment = [&](float first, float last) {
      if (last - first >= 2.0F) stroke(origin + direction * first, origin + direction * last, ink);
    };
    if (const auto gap = GuideInterval(origin, direction, excluded)) {
      const auto [first, last] = *gap;
      segment(start, std::min(end, first));
      segment(std::max(start, last), end);
    } else {
      segment(start, end);
    }
  };
  if (guides.x) {
    const auto x = preview_content_rect.x + std::clamp(*guides.x * preview_content_rect.width, 0.75F, preview_content_rect.width - 0.75F);
    align({x, preview_content_rect.y}, {0, 1});
  }
  if (guides.y) {
    const auto y = preview_content_rect.y + std::clamp(*guides.y * preview_content_rect.height, 0.75F, preview_content_rect.height - 0.75F);
    align({preview_content_rect.x, y}, {1, 0});
  }
  if (guides.rotating) {
    const auto first = (corners[0] + corners[3]) / 2.0F;
    const auto last = (corners[1] + corners[2]) / 2.0F;
    const auto axis = last - first;
    const auto length = std::hypot(axis.x, axis.y);
    if (length < 1.0F) return;
    const auto direction = axis / length;
    const auto center = (first + last) / 2.0F;
    const auto angle_ink = guides.angle_snapped ? Color::White() : ink;
    constexpr float angle_tail = 20.0F;
    paint.PushClip({0, 0, preview_view_size.width, preview_view_size.height});
    stroke(first - direction * clearance, first - direction * (clearance + angle_tail), angle_ink);
    stroke(last + direction * clearance, last + direction * (clearance + angle_tail), angle_ink);
    paint.PopClip();

    constexpr float label_width = 36.0F, label_height = 18.0F, label_gap = 3.0F;
    if (preview_view_size.width < label_width + 2 * label_gap || preview_view_size.height < label_height + 2 * label_gap) return;
    const auto x = std::clamp(center.x - label_width / 2, label_gap, preview_view_size.width - label_width - label_gap);
    const auto y = std::clamp(center.y - label_height / 2, label_gap, preview_view_size.height - label_height - label_gap);
    const std::array positions{Point{x, excluded.y - label_height - label_gap},
        Point{x, excluded.y + excluded.height + label_gap},
        Point{excluded.x + excluded.width + label_gap, y}, Point{excluded.x - label_width - label_gap, y}};
    const auto position = std::ranges::find_if(positions, [&](Point at) {
      return at.x >= label_gap && at.y >= label_gap &&
             at.x + label_width + label_gap <= preview_view_size.width && at.y + label_height + label_gap <= preview_view_size.height;
    });
    if (position == positions.end()) return;
    const Rect label{position->x, position->y, label_width, label_height};
    paint.DrawRect(label, Color::Rgb(24, 25, 28, 0.86F), CornerRadii{4.0F});
    paint.DrawText({label.x, label.y + 2.0F, label.width, label.height - 2.0F},
                   std::to_string(std::lround(item.degrees)) + "°",
                   TextStyle{.font = Font::Monospace(10.5F), .foreground = angle_ink}, {.align = TextAlign::Center});
  }
}

void PaintCanvasSelection(PaintContext& paint, Rect preview_content_rect, const CanvasItem& item, PixelSize project_canvas_size,
                          bool show_controls, std::optional<CanvasCorner> pressed, const VectorAsset& plate_icon,
                          const VectorAsset& pressed_plate_icon,
                          const std::array<VectorAsset, 4>& action_icons) {
  if (preview_content_rect.IsEmpty()) return;
  const auto corners = CanvasCorners(item, preview_content_rect, project_canvas_size);
  auto outline = Path{}.MoveTo(corners[0]).LineTo(corners[1]).LineTo(corners[2]).LineTo(corners[3]).Close();
  paint.StrokePath(outline, Color::White(), StrokeStyle{.width = 1.0F});
  if (!show_controls) return;
  for (std::size_t index = 0; index < corners.size(); ++index) {
    const auto corner = static_cast<CanvasCorner>(index);
    const auto point = corners[index];
    const bool down = pressed == corner;
    const Rect plate{point.x - kCanvasButtonSize / 2, point.y - kCanvasButtonSize / 2,
                     kCanvasButtonSize, kCanvasButtonSize};
    const auto ink = down ? Color::Rgb(19, 21, 24) : Color::White();
    paint.DrawImage(down ? pressed_plate_icon : plate_icon, plate);
    paint.DrawImage(action_icons[index], plate, ink);
  }
}

using GeometryInput = std::array<TextEditingValue, 3>;

GeometryInput GeometryValues(Rect bounds, PixelSize project_canvas_size) {
  return {TextEditingValue::FromText(std::to_string(std::lround(bounds.x * project_canvas_size.width))),
          TextEditingValue::FromText(std::to_string(std::lround(bounds.y * project_canvas_size.height))),
          TextEditingValue::FromText(std::to_string(std::lround(bounds.width * project_canvas_size.width)))};
}

std::optional<Rect> ReadGeometry(const GeometryInput& fields, Rect bounds, PixelSize project_canvas_size) {
  std::array<int, 3> pixels{};
  for (std::size_t index = 0; index < fields.size(); ++index) {
    const auto& text = fields[index].text;
    const auto result = std::from_chars(text.data(), text.data() + text.size(), pixels[index]);
    if (result.ec != std::errc{} || result.ptr != text.data() + text.size()) return {};
  }
  if (pixels[2] <= 0) return {};
  const auto x = pixels[0] == std::lround(bounds.x * project_canvas_size.width) ? bounds.x : float(pixels[0]) / project_canvas_size.width;
  const auto y = pixels[1] == std::lround(bounds.y * project_canvas_size.height) ? bounds.y : float(pixels[1]) / project_canvas_size.height;
  const auto scale = pixels[2] == std::lround(bounds.width * project_canvas_size.width) ? 1.0F :
      float(pixels[2]) / (bounds.width * project_canvas_size.width);
  if (x == bounds.x && y == bounds.y && scale == 1.0F) return bounds;
  const auto width = bounds.width * scale, height = bounds.height * scale;
  if (x < 0 || y < 0 || x + width > 1.00001F || y + height > 1.00001F) return {};
  return Rect{x, y, width, height};
}

View EditorField(TextField field, const ThemeSpec& theme, bool caption = false) {
  auto style = TextFieldStyle::Default();
  style.filled = {.background = theme.colors.surface_container_high, .border = Color::Transparent(),
                  .hovered_border = Color::Transparent(), .focused_border = Color::Transparent(),
                  .corner_radii = CornerRadii{6.0F}, .minimum_height = caption ? 40.0F : 32.0F};
  style.border_width = 0;
  style.focused_border_width = 0;
  style.padding = EdgeInsets::Symmetric(8.0F, caption ? 5.0F : 4.0F);
  style.show_label = false;
  style.text_style = TextStyle{.font = caption ? Font::System(14.0F) : Font::Monospace(12.0F),
                               .foreground = theme.colors.on_surface};
  style.placeholder_style = {style.text_style.font, theme.colors.on_surface_variant};
  style.caret = theme.colors.primary;
  style.composition = theme.colors.primary;
  style.selection = theme.colors.primary;
  style.selection.alpha = 0.24F;
  ThemeDefinition overrides;
  overrides.Set(style);
  return Column{Theme{std::move(overrides), std::move(field).Variant(TextFieldVariant::Filled)
      .Align(caption ? TextAlign::Leading : TextAlign::Center).VerticalAlign(TextVerticalAlign::Center)}}
      .With(CrossAlign(CrossAxisAlignment::Stretch));
}

View GeometryFields(State<GeometryInput> fields, Rect bounds, PixelSize project_canvas_size, const ThemeSpec& theme) {
  const auto values = fields.Get();
  std::vector<View> inputs;
  constexpr std::array labels{"X", "Y", "宽度"};
  for (std::size_t index = 0; index < labels.size(); ++index) {
    auto field = TextField(values[index]).Label(labels[index]).MaxLength(7)
        .InputConfiguration({.type = TextInputType::Number})
        .OnChanged([fields, index](TextEditingValue value) {
          fields.Update([&](GeometryInput& next) { next[index] = std::move(value); });
        });
    inputs.push_back(Column{
      Text(labels[index], TextRole::Label).With(Foreground(theme.colors.on_surface_variant)),
      EditorField(std::move(field), theme),
    }.With(Spacing(3.0F), CrossAlign(CrossAxisAlignment::Stretch), Grow()).Key(labels[index]));
  }
  const auto displayed = ReadGeometry(values, bounds, project_canvas_size);
  return Column{
    Row(std::move(inputs)).With(Spacing(6.0F)),
    Text(displayed ? "像素 · 高度 " + std::to_string(std::lround(displayed->height * project_canvas_size.height)) + " · 等比缩放"
                   : "请输入画布内的位置和宽度", TextRole::Label),
  }.With(Spacing(6.0F), CrossAlign(CrossAxisAlignment::Stretch));
}

template <typename Page>
View EditorTab(const ThemeSpec& theme, const char* label, State<Page> page, Page destination,
               std::function<void()> on_select = {}) {
  return WorkbenchTab(label, theme, [page, destination, on_select = std::move(on_select)] {
    page = destination;
    if (on_select) on_select();
  }, page.Get() == destination)
      .With(Frame{.min_width = 44.0F}, Grow(),
            Semantics{.role = SemanticRole::Button, .label = label, .selected = page.Get() == destination});
}

View EditorChoice(const ThemeSpec& theme, const char* label, std::function<void()> action, bool selected) {
  return WorkbenchControl(Button(label).OnClick(std::move(action)).With(Semantics{.selected = selected}),
      theme, selected ? WorkbenchActionTone::Primary : WorkbenchActionTone::Surface, true).With(Grow());
}

View EditorToolbar(View actions, View back) {
  return Row {
    back,
    std::move(actions).With(Grow()),
  }.With(Frame{.height = kEditorToolbarHeight}, Padding(EdgeInsets::Symmetric(6.0F, 0.0F)),
         CrossAlign(CrossAxisAlignment::Center));
}

View EditorExitDialog(const ThemeSpec& theme, bool saved_before, std::function<void()> stay,
                      std::function<void()> discard, std::function<void()> save) {
  return Column{
    Text("离开剪辑？", TextRole::Title),
    Text("当前工程有未保存的修改。").With(Foreground(theme.colors.on_surface_variant)),
    Row{
      WorkbenchControl(Button("继续编辑").OnClick(std::move(stay)), theme, WorkbenchActionTone::Surface, true),
      Spacer(),
      WorkbenchControl(Button(saved_before ? "丢弃修改" : "丢弃草稿").OnClick(std::move(discard)), theme,
                       WorkbenchActionTone::Quiet, true),
      WorkbenchControl(Button("保存并离开").OnClick(std::move(save)), theme, WorkbenchActionTone::Primary, true),
    }.With(Spacing(6.0F), CrossAlign(CrossAxisAlignment::Center)),
  }.With(Frame{.width = 400.0F}, Padding(16.0F), Spacing(12.0F),
         CrossAlign(CrossAxisAlignment::Stretch), Background(theme.colors.surface_container),
         CornerRadius(theme.shapes.medium));
}

View EditorDock(const ThemeSpec& theme, View header, std::function<void()> done, View details = {},
                bool valid = true, View tabs = {}) {
  const float detail_height = tabs ? 114.0F : 88.0F;
  View content;
  if (details) {
    content = ScrollView(std::move(details).With(Padding(EdgeInsets{.top = 6.0F})))
        .With(Frame{.height = detail_height});
  }
  return Column {
    Row {
      std::move(header).With(Grow()),
      WorkbenchTool(app::images::icons_confirm, "完成编辑", theme, std::move(done), valid, false)
          .With(Frame{.width = 44.0F, .height = 44.0F}),
    }.With(Spacing(4.0F), CrossAlign(CrossAxisAlignment::Center)),
    tabs,
    content ? View(Divider()) : View{},
    content,
  }.With(Padding(EdgeInsets::Symmetric(12.0F, 6.0F)), Spacing(4.0F),
        Background(theme.colors.surface_container_low), CrossAlign(CrossAxisAlignment::Stretch));
}

View EditorSlider(const ThemeSpec& theme, const char* label, std::string display, float value, float low, float high,
                  std::function<void(float)> changed) {
  auto style = SliderStyle::Default();
  style.height = 32.0F;
  style.track_height = 2.0F;
  style.inactive_track = theme.colors.surface_container_highest;
  style.active_track = theme.colors.primary;
  style.thumb = theme.colors.on_surface;
  style.thumb_width = style.thumb_height = 10.0F;
  style.hovered_thumb_width = style.hovered_thumb_height = 12.0F;
  style.pressed_thumb_width = style.pressed_thumb_height = 14.0F;
  style.thumb_track_gap = 0.0F;
  style.stop_indicator_size = style.tick_size = 0.0F;
  ThemeDefinition overrides;
  overrides.Set(style);
  return Row{
    Text(label, TextRole::Label).With(Frame{.width = 54.0F}, Foreground(theme.colors.on_surface_variant)),
    Column{Theme{std::move(overrides), Slider(value).Range(low, high).Step(0.01F).OnChanged(std::move(changed))
        .With(Semantics{.label = label})}}.With(CrossAlign(CrossAxisAlignment::Stretch), Grow()),
    Text(std::move(display)).Style(TextStyle{.font = Font::Monospace(12.0F),
        .foreground = theme.colors.on_surface}).Align(TextAlign::Trailing).With(Frame{.width = 48.0F}),
  }.With(Spacing(8.0F), CrossAlign(CrossAxisAlignment::Center));
}

struct TrimPreview {
  ClipId clip;
  std::optional<ClipId> linked;
  TimeRange range;
  std::optional<InstanceId> overlay;
  std::optional<media::MediaTimestamp> ripple_from;
  media::MediaTimestamp ripple;
  double thumbnail_shift{};
  std::optional<media::MediaTimestamp> beat;

  bool operator==(const TrimPreview&) const = default;
};

struct BeatSource {
  std::weak_ptr<Project> owner;
  ResourceRef asset;
  std::uint32_t track;

  bool operator==(const BeatSource& other) const {
    return !owner.owner_before(other.owner) && !other.owner.owner_before(owner) &&
           asset == other.asset && track == other.track;
  }
};

struct BeatAnalysis {
  BeatSource source;
  std::shared_ptr<const AssetSource> version;
  std::vector<media::MediaTimestamp> beats;
};

struct BeatWorker {
  WorkerSequence sequence;
  AssetAnalyzer analyzer;
};

using ClipBeats = std::vector<std::pair<ClipId, std::vector<media::MediaTimestamp>>>;

template<class CanSnap>
std::optional<media::MediaTimestamp> NearestBeat(const ClipBeats& beats, double time, double radius, CanSnap can_snap) {
  std::optional<media::MediaTimestamp> result;
  for (const auto& [clip, points] : beats) {
    auto beat = std::ranges::lower_bound(points, time - radius, {}, [](auto at) { return Seconds(at); });
    for (; beat != points.end() && Seconds(*beat) <= time + radius; ++beat) {
      const auto distance = std::abs(Seconds(*beat) - time);
      if (distance > radius || !can_snap(*beat)) continue;
      result = *beat;
      radius = distance;
    }
  }
  return result;
}

struct TrimLimits {
  double minimum, maximum;

  void Intersect(TrimLimits other) {
    minimum = std::max(minimum, other.minimum);
    maximum = std::min(maximum, other.maximum);
  }
};

TrimLimits LimitTrim(const ProjectSnapshot& project, const TimelineClip& clip, TrimEdge edge, double minimum_length, bool ripple) {
  const auto source = clip.placement.source;
  const auto interval = clip.placement.timeline;
  const auto asset = project.FindAsset(source.asset);
  const auto* composition = project.FindComposition(source.asset);
  const auto available = composition ? TimeRange{{}, composition->duration}
      : std::ranges::find(asset->tracks, *source.track, &AssetTrack::id)->presentation;
  const auto length = Seconds(interval.end) - Seconds(interval.start);
  const auto remaining = asset && asset->still_image && edge == TrimEdge::End && !source.reverse ?
      std::numeric_limits<double>::infinity() : edge == TrimEdge::Start
      ? source.reverse ? Seconds(available.end) - Seconds(source.range.end)
                       : Seconds(source.range.start) - Seconds(available.start)
      : source.reverse ? Seconds(source.range.start) - Seconds(available.start)
                       : Seconds(available.end) - Seconds(source.range.end);
  if (ripple) return edge == TrimEdge::Start ? TrimLimits{-remaining, std::max(0.0, length - minimum_length)}
                                           : TrimLimits{std::min(0.0, minimum_length - length), remaining};
  for (const auto& lane : project.tracks) {
    const auto at = std::ranges::find(lane.clips, clip.id, &TimelineClip::id);
    if (at == lane.clips.end()) continue;
    if (edge == TrimEdge::Start) {
      const auto previous = at == lane.clips.begin() ? 0.0 : Seconds((at - 1)->placement.timeline.end);
      return {std::min(0.0, std::max(-remaining, previous - Seconds(interval.start))), std::max(0.0, length - minimum_length)};
    }
    const auto next = at + 1;
    const auto gap = next == lane.clips.end() ? remaining : Seconds(next->placement.timeline.start) - Seconds(interval.end);
    return {std::min(0.0, minimum_length - length), std::max(0.0, std::min(remaining, gap))};
  }
  return {};
}

ClipTiming MoveClipEdge(ClipTiming placement, TrimEdge edge, media::MediaTimestamp delta, bool ripple) {
  const bool start = edge == TrimEdge::Start;
  auto& project_edge = start && !ripple ? placement.timeline.start : placement.timeline.end;
  const auto project_delta = start && ripple ? media::MediaTimestamp{-delta.ticks, delta.timescale} : delta;
  project_edge = AddWorkbenchTime(project_edge, project_delta);
  auto& source_edge = start != placement.source.reverse ? placement.source.range.start : placement.source.range.end;
  if (placement.source.reverse) delta.ticks = -delta.ticks;
  source_edge = AddWorkbenchTime(source_edge, delta);
  return placement;
}

struct TrimHandles {
  TimeRange range;
  Rect lane;
  std::function<void(TrimEdge, double, double, TrimPhase)> update;
  bool movable{};
};

constexpr float kTrimHandleWidth = 12.0F;

std::optional<TrimEdge> HitTrimHandle(const TrimHandles& handles, TimelineWindow window, Point point, float width) {
  if (point.y < handles.lane.y || point.y >= handles.lane.y + handles.lane.height) return {};
  const auto left = window.X(Seconds(handles.range.start), width);
  const auto right = window.X(Seconds(handles.range.end), width);
  const auto near_edge = std::min(3.0F, (right - left) * 0.48F);
  if (left >= kLaneHeader && left < width && point.x >= left - kTrimHandleWidth - 4.0F && point.x <= left + near_edge)
    return TrimEdge::Start;
  if (right >= kLaneHeader && right < width && point.x >= right - near_edge && point.x <= right + kTrimHandleWidth + 4.0F)
    return TrimEdge::End;
  if (handles.movable && point.x >= std::max(kLaneHeader, left) && point.x < right) return TrimEdge::Body;
  return {};
}

struct TimelinePointer {
  class Extension;
  TimelineWindow window;
  bool centered;
  double duration;
  EditorTransport transport;
  State<double> zoom;
  State<float> track_scroll;
  float track_scroll_limit;
  std::function<void(double, float)> select;
  std::optional<TrimHandles> trim;
  WindowHandle window_handle;
  TaskScope tasks;
  std::function<void(double)> zoom_by;
};

class TimelinePointer::Extension final : public NodeExtension {
public:
  Extension(ViewNode& node, const TimelinePointer& value) : config_(value) {
    stop_magnify_ = ObserveWorkbenchMagnification(value.window_handle, [this, &node](Point point, double amount) {
      if (!node.IsEnabled() || first_ || !node.PresentationBounds().Contains(point)) return false;
      config_.tasks.Post([zoom = config_.zoom_by, amount] { zoom(amount); });
      return true;
    });
  }

  ~Extension() override {
    if (stop_magnify_) stop_magnify_();
  }

  void Update(ViewNode&, const TimelinePointer& value) { config_ = value; }

  bool HitTest(ViewNode& node, Point point) const override {
    return (point.x >= kLaneHeader || (config_.track_scroll_limit > 0.0F &&
            point.y >= kRulerHeight + LaneHeight(media::TrackKind::Video))) && point.x <= node.Bounds().width;
  }

  PointerResult OnPointer(ViewNode& node, const PointerEvent& event) override {
    const auto width = node.Bounds().width;
    if (event.type == PointerEventType::Down) {
      if (event.changed_button == PointerButton::Secondary) return PointerResult::Ignored;
      if (!first_) {
        first_ = event.pointer_id;
        origin_ = first_point_ = event.position;
        start_time_ = config_.transport.position.Get();
        start_window_ = config_.window;
        start_scroll_ = config_.track_scroll.Get();
        last_seek_ = {};
        moved_ = zoomed_ = scrolling_ = false;
        trim_edge_ = config_.trim ? HitTrimHandle(*config_.trim, start_window_, origin_, width) : std::nullopt;
        trim_ = trim_edge_ ? config_.trim : std::nullopt;
        config_.transport.scrubbing = true;
      } else if (!second_ && event.device_kind == PointerDeviceKind::Touch && (!trim_ || !moved_)) {
        trim_.reset();
        trim_edge_.reset();
        second_ = event.pointer_id;
        second_point_ = event.position;
        start_distance_ = std::max(1.0, Distance());
        start_zoom_ = config_.zoom.Get();
        zoomed_ = true;
      } else {
        return PointerResult::Ignored;
      }
      return PointerResult::Capture;
    }
    const bool first = first_ == event.pointer_id, second = second_ == event.pointer_id;
    if (!first && !second) return PointerResult::Ignored;
    if (event.type == PointerEventType::Move) {
      (first ? first_point_ : second_point_) = event.position;
      if (first_ && second_) {
        const auto zoom = std::clamp(start_zoom_ + std::log2(std::max(1.0, Distance()) / start_distance_), 0.0, kMaxZoom);
        config_.zoom_by(zoom - config_.zoom.Get());
      } else if (trim_) {
        const auto dx = event.position.x - origin_.x;
        moved_ |= std::abs(dx) > 2.0F;
        const auto scale = start_window_.span / TimelineWindow::Width(width);
        if (moved_) trim_->update(*trim_edge_, dx * scale, scale, TrimPhase::Move);
      } else if (!zoomed_) {
        const auto dx = std::abs(event.position.x - origin_.x);
        const auto dy = std::abs(event.position.y - origin_.y);
        if (!moved_ && std::max(dx, dy) > 5.0F) {
          moved_ = true;
          scrolling_ = origin_.y >= kRulerHeight + LaneHeight(media::TrackKind::Video) &&
              config_.track_scroll_limit > 0.0F && (dy > dx || origin_.x < kLaneHeader);
        }
        if (scrolling_) {
          config_.track_scroll = std::clamp(start_scroll_ + origin_.y - event.position.y, 0.0F, config_.track_scroll_limit);
        } else if (moved_ && origin_.x >= kLaneHeader) {
          Seek(DragTime(event.position.x, width), false);
        }
      }
      return PointerResult::Handled;
    }
    if (event.type == PointerEventType::Up || event.type == PointerEventType::Cancel) {
      if (first) first_.reset();
      if (second) second_.reset();
      if (!first_ && !second_) {
        if (trim_) {
          if (moved_) {
            const auto dx = event.position.x - origin_.x;
            const auto phase = event.type == PointerEventType::Up ? TrimPhase::Commit : TrimPhase::Cancel;
            const auto scale = start_window_.span / TimelineWindow::Width(width);
            trim_->update(*trim_edge_, dx * scale, scale, phase);
          }
          trim_.reset();
          trim_edge_.reset();
        } else if (!zoomed_ && !scrolling_ && origin_.x >= kLaneHeader && event.type == PointerEventType::Up) {
          const auto time = moved_ ? DragTime(event.position.x, width) : start_window_.Time(event.position.x, width);
          if (!moved_ && event.position.y >= kRulerHeight) config_.select(time, event.position.y);
          Seek(time, true);
        } else if (moved_ && !zoomed_ && !scrolling_ && origin_.x >= kLaneHeader) {
          Seek(config_.transport.position.Get(), true);
        }
        config_.transport.scrubbing = false;
      }
      return PointerResult::Handled;
    }
    return PointerResult::Ignored;
  }

private:
  double Distance() const {
    return std::hypot(double(first_point_.x - second_point_.x), double(first_point_.y - second_point_.y));
  }

  double DragTime(float x, float width) const {
    return config_.centered ? start_time_ - (start_window_.Time(x, width) - start_window_.Time(origin_.x, width))
                            : start_window_.Time(x, width);
  }

  void Seek(double time, bool commit) {
    time = std::clamp(time, 0.0, config_.duration);
    config_.transport.position = time;
    const auto now = std::chrono::steady_clock::now();
    if (commit || now - last_seek_ >= std::chrono::milliseconds(55)) {
      config_.transport.seek = time;
      last_seek_ = now;
    }
  }

  TimelinePointer config_;
  std::function<void()> stop_magnify_;
  std::optional<TrimHandles> trim_;
  std::optional<TrimEdge> trim_edge_;
  TimelineWindow start_window_{};
  std::optional<std::int64_t> first_, second_;
  Point origin_, first_point_, second_point_;
  std::chrono::steady_clock::time_point last_seek_;
  double start_time_{}, start_zoom_{}, start_distance_{};
  float start_scroll_{};
  bool moved_{}, zoomed_{}, scrolling_{};
};

struct TimelineResize {
  class Extension;
  State<std::optional<float>> height;
  float visible_height;
};

class TimelineResize::Extension final : public NodeExtension {
public:
  Extension(ViewNode&, const TimelineResize& resize) : config_(resize) {}

  void Update(ViewNode&, const TimelineResize& resize) { config_ = resize; }

  bool HitTest(ViewNode& node, Point point) const override {
    return Rect{0, 0, node.Bounds().width, node.Bounds().height}.Contains(point);
  }

  PointerResult OnPointer(ViewNode& node, const PointerEvent& event) override {
    const auto y = node.PresentationBounds().y + event.position.y;
    if (event.type == PointerEventType::Down && event.changed_button == PointerButton::Primary) {
      pointer_ = event.pointer_id;
      start_y_ = y;
      start_height_ = config_.visible_height;
      previous_ = config_.height.Get();
      return PointerResult::Capture;
    }
    if (pointer_ != event.pointer_id) return PointerResult::Ignored;
    if (event.type == PointerEventType::Move)
      config_.height = std::clamp(start_height_ + start_y_ - y, 64.0F, 320.0F);
    if (event.type == PointerEventType::Cancel) config_.height = previous_;
    if (event.type == PointerEventType::Up || event.type == PointerEventType::Cancel) pointer_.reset();
    return PointerResult::Handled;
  }

private:
  TimelineResize config_;
  std::optional<float> previous_;
  std::optional<std::int64_t> pointer_;
  float start_y_{}, start_height_{};
};

void PaintEditorTimeline(PaintContext& paint, Size size, const ProjectSnapshot* project, TimelineWindow window,
                         const StripResult* samples, const ClipBeats& beats, const std::vector<TimelineLane>& lanes,
                         float track_scroll, float scroll_limit,
                         std::optional<ClipId> selected, std::optional<InstanceId> selected_overlay, bool show_handles,
                         const std::optional<TrimPreview>& trim,
                         double position, const ColorScheme& colors) {
  const auto x = [&](double time) { return window.X(time, size.width); };
  const auto grips = [&](Rect clip) {
    const auto right = clip.x + clip.width, bottom = clip.y + clip.height;
    const auto ink = colors.on_surface;
    const Rect rim{clip.x - kTrimHandleWidth, clip.y, clip.width + 2.0F * kTrimHandleWidth, clip.height};
    auto shape = Path::RoundedRect(rim, CornerRadii{5.0F});
    shape.MoveTo({clip.x, clip.y + 1.5F}).LineTo({right, clip.y + 1.5F})
        .LineTo({right, bottom - 1.5F}).LineTo({clip.x, bottom - 1.5F}).Close();
    paint.FillPath(std::move(shape), ink, PathFillRule::EvenOdd);
    for (const auto center : {clip.x - kTrimHandleWidth * 0.5F, right + kTrimHandleWidth * 0.5F}) {
      paint.DrawRect({center - 0.85F, clip.y + (clip.height - 10.0F) / 2, 1.7F, 10.0F},
                     colors.surface_container_highest, CornerRadii{0.85F});
    }
  };
  const auto label = [&](Rect rect, std::string text, Color color, bool mono = false) {
    paint.DrawText(rect, std::move(text), TextStyle{.font = mono ? Font::Monospace(10.0F) : Font::System(11.0F),
                                                  .foreground = color});
  };
  const float track_width = std::max(1.0F, size.width - kLaneHeader);
  paint.DrawRect({0, 0, size.width, size.height}, colors.background);
  paint.DrawRect({0, kRulerHeight, kLaneHeader - 2.0F, size.height - kRulerHeight}, colors.surface_container_low);
  paint.DrawRect({0, 0, size.width, kRulerHeight}, colors.surface_container_low);
  const auto duration = project ? Seconds(project->Range().end) : 0.0;
  paint.PushClip({kLaneHeader, 0, std::max(1.0F, size.width - kLaneHeader), size.height});
  constexpr std::array periods{0.1, 0.2, 0.5, 1.0, 2.0, 5.0, 10.0, 20.0};
  const auto content_width = std::max(1.0F, size.width - kLaneHeader);
  const auto period = std::ranges::find_if(periods, [&](double seconds) {
    return seconds * content_width / window.span >= (seconds < 1.0 ? 53.0 : 36.0);
  });
  const auto label_period = period == periods.end() ? periods.back() : *period;
  const auto label_width = label_period < 1.0 ? 47.0F : 35.0F;
  const auto end = std::min(duration, window.begin + window.span);
  const auto tick_step = label_period / 4.0;
  for (auto index = static_cast<std::int64_t>(std::ceil(std::max(0.0, window.begin) / tick_step));
       index * tick_step <= end; ++index) {
    const auto time = index * tick_step;
    const auto px = x(time);
    const bool major = index % 4 == 0;
    paint.DrawRect({px, major ? 20.0F : 24.0F, 1.0F, major ? 7.0F : 3.0F},
                   major ? Color::Rgb(112, 121, 135) : Color::Rgb(59, 65, 75));
    if (major && px + label_width < size.width) {
      label({px + 3.0F, 4.0F, label_width, 14.0F}, WorkbenchTimelineTime(time, label_period < 1.0),
            colors.on_surface_variant, true);
    }
  }
  paint.PopClip();

  auto y = kRulerHeight;
  const auto draw_track = [&](const TimelineLane& row) {
    const auto* track = row.track;
    const bool audio = row.kind == media::TrackKind::Audio;
    const bool captions = row.kind == media::TrackKind::Subtitle;
    const auto height = LaneHeight(row.kind);
    const auto marker = audio ? Color::Rgb(111, 202, 184) :
        captions ? Color::Rgb(191, 163, 223) : Color::Rgb(160, 179, 203);
    const auto middle = y + height * 0.5F;
    paint.DrawRect({8.0F, middle - 5.0F, 2.0F, 10.0F}, marker, CornerRadii{1.0F});
    label({15.0F, middle - 7.0F, kLaneHeader - 16.0F, 16.0F}, row.label, colors.on_surface_variant);
    paint.PushClip({kLaneHeader, y, track_width, height});
    paint.DrawRect({kLaneHeader, y + 2.0F, track_width, height - 4.0F}, colors.surface, CornerRadii{4.0F});
    std::optional<Rect> selected_grips;
    if (track) {
      for (const auto& clip : track->clips) {
        if (!VisibleClip(clip)) continue;
        const auto range = trim && (trim->clip == clip.id || trim->linked == clip.id) ? trim->range : clip.placement.timeline;
        const auto shift = trim && trim->ripple_from && &row == &lanes.front() &&
            range.start.Compare(*trim->ripple_from) != -1 ? Seconds(trim->ripple) : 0.0;
        const auto thumbnail_shift = trim && trim->clip == clip.id ? trim->thumbnail_shift : shift;
        const auto left = x(Seconds(range.start) + shift), right = x(Seconds(range.end) + shift);
        if (right <= kLaneHeader || left >= size.width) continue;
        const bool trimming = show_handles && selected == clip.id;
        const auto gap = trimming ? 0.0F : std::min(1.0F, (right - left) * 0.12F);
        const Rect rect{left + gap, y + 3.0F, right - left - 2.0F * gap, height - 6.0F};
        const auto corner = CornerRadii{trimming ? 0.0F : 4.0F};
        paint.DrawRect(rect, audio ? Color::Rgb(21, 53, 49) : colors.surface_container_high, corner);
        paint.PushClip(rect, corner);
        if (samples && !audio) {
          const StripThumbnail* first_ready = nullptr;
          for (const auto& item : samples->thumbnails) {
            if (item.clip != clip.id || !item.thumbnail) continue;
            if (!first_ready || item.placeholder_source) first_ready = &item;
            if (item.placeholder_source) break;
          }
          for (const auto& item : samples->thumbnails) {
            if (item.clip != clip.id || !first_ready) continue;
            const auto first = x(Seconds(item.project.start) + thumbnail_shift);
            const auto last = x(Seconds(item.project.end) + thumbnail_shift);
            if (last <= kLaneHeader || first >= size.width) continue;
            const auto scale = std::max((last - first) / 16.0F, rect.height / 9.0F);
            const auto image_width = scale * 16.0F;
            const auto image_height = scale * 9.0F;
            paint.PushClip({first, rect.y, last - first, rect.height});
            DrawStripThumbnail(paint, item.thumbnail ? *item.thumbnail : *first_ready->thumbnail,
                {(first + last - image_width) * 0.5F, rect.y + (rect.height - image_height) * 0.5F, image_width, image_height});
            paint.PopClip();
          }
        }
        if (samples && audio) {
          const auto baseline = rect.y + rect.height * 0.68F;
          paint.DrawRect({rect.x, baseline, rect.width, 0.6F}, Color::Rgb(73, 113, 104));
          for (const auto& item : samples->waveform) {
            if (item.clip != clip.id || item.peaks.empty()) continue;
            const auto first = x(Seconds(item.project.start)), last = x(Seconds(item.project.end));
            if (last <= kLaneHeader || first >= size.width) continue;
            float low = 0.0F, high = 0.0F;
            for (const auto& channel : item.peaks) {
              low = std::min(low, channel.minimum);
              high = std::max(high, channel.maximum);
            }
            const auto amplitude = rect.height * 0.25F;
            const auto start = baseline - std::clamp(high, 0.0F, 1.0F) * amplitude;
            const auto end = baseline - std::clamp(low, -1.0F, 0.0F) * amplitude;
            paint.DrawRect({first, start, std::max(0.65F, last - first - 0.6F), std::max(0.85F, end - start)}, marker);
          }
        }
        if (audio) {
          const auto markers = std::ranges::find_if(beats, [&](const auto& value) { return value.first == clip.id; });
          if (markers != beats.end()) {
            for (const auto beat : markers->second) {
              const auto px = x(Seconds(beat));
              if (px < std::max(kLaneHeader, rect.x) || px >= std::min(size.width, right)) continue;
              paint.DrawRect({px - 1.25F, rect.y + rect.height - 7.0F, 2.5F, 5.0F},
                             colors.primary, CornerRadii{1.25F});
            }
          }
        }
        const auto asset = project->FindAsset(clip.placement.source.asset);
        const auto title_x = std::max(kLaneHeader, rect.x) + 5.0F;
        const auto title_width = std::min(size.width, right) - title_x - 4.0F;
        if (title_width > 19.0F) {
          auto name = !asset ? (!clip.name.empty() ? clip.name : std::string("合成片段")) : asset->file.Stem();
          const auto top = audio ? rect.y + 1.0F : rect.y + rect.height - 15.0F;
          if (!audio) paint.DrawRect({rect.x, rect.y + rect.height * 0.45F, rect.width, rect.height * 0.55F},
              LinearGradient{.start = {0, 0}, .end = {0, 1},
                .stops = {{0.0F, Color::Rgb(6, 8, 11, 0.0F)}, {1.0F, Color::Rgb(6, 8, 11, 0.87F)}}});
          paint.PushClip({title_x, top, title_width, 14.0F});
          label({title_x, top, title_width, 14.0F}, std::move(name), audio ? Color::Rgb(198, 234, 225) : Color::White());
          paint.PopClip();
        }
        paint.PopClip();
        if (trimming) selected_grips = rect;
        else if (selected == clip.id) paint.DrawBorder(rect, colors.on_surface, StrokeStyle{.width = 1.5F}, corner);
      }
    }
    for (const auto& cue : row.overlays) {
      const auto range = trim && trim->overlay == cue.id ? trim->range : cue.range;
      const auto left = x(Seconds(range.start)), right = x(Seconds(range.end));
      if (right <= std::max(kLaneHeader, left) || left >= size.width) continue;
      const Rect rect{left, y + 3.0F, right - left, height - 7.0F};
      const auto corner = CornerRadii{selected_overlay == cue.id ? 0.0F : 4.0F};
      paint.DrawRect(rect, Color::Rgb(63, 49, 81), corner);
      paint.PushClip(rect);
      const auto title = std::max(left, kLaneHeader) + 5.0F;
      label({title, y + 5.0F, std::max(0.0F, right - title), 15.0F}, cue.title, Color::Rgb(228, 213, 239));
      paint.PopClip();
      if (selected_overlay == cue.id) selected_grips = rect;
    }
    if (selected_grips) grips(*selected_grips);
    paint.PopClip();
    y += height;
  };
  draw_track(lanes.front());
  const auto pinned_bottom = y;
  paint.PushClip({0, pinned_bottom, size.width, std::max(0.0F, size.height - pinned_bottom)});
  y -= track_scroll;
  for (auto row = lanes.begin() + 1; row != lanes.end() && y < size.height; ++row) {
    if (y + LaneHeight(row->kind) > pinned_bottom) draw_track(*row);
    else y += LaneHeight(row->kind);
  }
  paint.PopClip();

  if (trim && trim->beat) {
    const auto beat = x(Seconds(*trim->beat));
    if (beat >= kLaneHeader && beat <= size.width)
      paint.DrawRect({beat - 0.5F, kRulerHeight, 1.0F, size.height - kRulerHeight}, colors.primary);
  }
  if (scroll_limit > 0.0F) {
    const auto viewport = size.height - pinned_bottom;
    const auto thumb = std::min(viewport, std::max(13.0F, viewport * viewport / (viewport + scroll_limit)));
    const auto offset = track_scroll / scroll_limit * (viewport - thumb);
    paint.DrawRect({size.width - 3.0F, pinned_bottom + offset, 3.0F, thumb},
                   colors.on_surface_variant, CornerRadii{1.0F});
  }

  const auto playhead = x(position);
  if (project && playhead >= kLaneHeader && playhead <= size.width) {
    paint.DrawRect({playhead - 0.5F, 22.0F, 1.0F, size.height - 22.0F}, Color::White());
    paint.DrawRect({playhead - 3.0F, 20.0F, 6.0F, 5.0F}, Color::White(), CornerRadii{1.0F});
  }
}


} // namespace

[[huxerui::composable]]
View StickerChoice(const WorkbenchSticker& sticker, State<int> frame, const ThemeSpec& theme, std::function<void()> action) {
  const auto image = UseImage(sticker.preview);
  auto preview = Canvas([image, index = frame.Get()](PaintContext& paint, Size size) {
    const auto side = std::min(size.width, size.height);
    paint.DrawImageRect(image, {80.0F * index, 0, 80, 80}, {(size.width - side) / 2, 0, side, side});
  });
  return View(Column{
    std::move(preview).With(Frame{.width = 40.0F, .height = 44.0F}),
    Text(sticker.title, TextRole::Label),
  }.With(Spacing(3.0F), Padding(EdgeInsets::Symmetric(4.0F, 6.0F)), Grow(), CrossAlign(CrossAxisAlignment::Center),
      Background(theme.colors.surface_container_low), CornerRadius(8.0F),
      Semantics{.role = SemanticRole::Button, .label = sticker.title})).OnClick(std::move(action));
}

[[huxerui::composable]]
View StickerCatalog(std::function<void(const WorkbenchSticker&)> select) {
  const auto& theme = UseTheme();
  const auto tasks = UseTaskScope();
  const auto frame = UseState(0);
  Lifecycle([tasks, frame] {
    auto timer = tasks.Launch([frame]() -> Task<void> {
      for (;;) {
        co_await Delay(std::chrono::milliseconds(120));
        frame = (frame.Get() + 1) % 8;
      }
    });
    return [timer] { timer.Cancel(); };
  });
  std::vector<View> choices;
  for (const auto& sticker : kWorkbenchStickers) {
    choices.push_back(StickerChoice(sticker, frame, theme, [select, sticker] { select(sticker); }).Key(sticker.key));
  }
  return Row(std::move(choices)).With(Spacing(4.0F), CrossAlign(CrossAxisAlignment::Stretch));
}

[[huxerui::composable]]
View WorkbenchEditor(WorkbenchContext context, State<std::optional<WorkbenchPage>> exit_target,
                     std::function<void(WorkbenchPage)> show_page) {
  const auto& theme = UseTheme();
  const bool wide = UseViewportClass() == ViewportClass::Expanded;
  const auto sheets = UseBottomSheet();
  const auto section = UseState(EditorTools::Main);
  const auto panel = UseState(EditorPanel::None);
  const auto selected = UseState(std::optional<ClipId>{});
  const auto selected_overlay = UseState(std::optional<InstanceId>{});
  const auto text_draft = UseState(TextEditingValue::FromText(""));
  const auto overlay_draft = UseState(OverlayParams{});
  const auto pag_draft = UseState(PagOverlay{});
  const auto overlay_page = UseState(OverlayPage::Style);
  const auto text_focused = UseState(false);
  const auto text_input = UseViewHandle();
  const auto geometry = UseState(GeometryInput{});
  const auto overlay_artwork_draft = UseState(Rect{0, 0, 1, 1});
  const auto picture_draft = UseState(Rect{});
  const auto fill_draft = UseState(false);
  const auto picture_page = UseState(PicturePage::Display);
  const auto dragging = UseState(std::optional<WorkbenchDrag>{});
  const auto presented = UseState(std::optional<WorkbenchFrame>{});
  const auto pressed_corner = UseState(std::optional<CanvasCorner>{});
  const auto gain_draft = UseState(1.0F);
  const auto mute_draft = UseState(false);
  const auto fade_in_draft = UseState(0.0F);
  const auto fade_out_draft = UseState(0.0F);
  const auto robot_draft = UseState(false);
  const auto audio_page = UseState(AudioPage::Volume);
  const auto beat_source = UseState(std::optional<BeatSource>{});
  const auto beat_result = UseState(std::shared_ptr<const BeatAnalysis>{});
  const auto beat_worker = UseState(std::shared_ptr<BeatWorker>{});
  const auto beauty_draft = UseState(FaceBeauty{});
  const auto beauty_page = UseState(BeautyPage::Categories);
  const auto edit_base = UseState(std::shared_ptr<const ProjectSnapshot>{});
  const auto prepared_edit = UseState(std::shared_ptr<const PreparedEdit>{});
  const auto transport = EditorTransport{UseState(0.0), UseState(std::optional<double>{}), UseState(false)};
  const auto crop_transport = EditorTransport{UseState(0.0), UseState(std::optional<double>{}), UseState(false)};
  const auto crop_page = UseState(std::optional<CropPage>{});
  const auto crop_draft = UseState(SourceCrop{});
  const auto timeline_left = UseState(0.0);
  const auto timeline_zoom = UseState(0.0);
  const auto track_scroll = UseState(0.0F);
  const auto desktop_tracks = UseState(std::optional<float>{});
  const auto trim_preview = UseState(std::optional<TrimPreview>{});
  const auto window_handle = UseWindow();
  const auto document = context.document.Get();
  const auto project = document ? document->revision : nullptr;
  const bool has_media = project && project->Range().end.ticks > 0;
  const bool has_file_media = HasWorkbenchMedia();
  const bool allowed = !context.busy.Get();
  const auto back = [context, exit_target] {
    if (!exit_target.Get() && !context.busy.Get()) exit_target = WorkbenchPage::Home;
  };
  const auto close_panel = [panel, window_handle, edit_base, prepared_edit] {
    if (panel.Get() == EditorPanel::None) return;
    window_handle.HideKeyboard();
    edit_base = nullptr;
    prepared_edit = nullptr;
    panel = EditorPanel::None;
  };
  const auto begin_panel_edit = [context, edit_base, prepared_edit] {
    const auto next = context.document.Get();
    edit_base = next ? next->project->Snapshot() : nullptr;
    prepared_edit = nullptr;
  };
  const auto select_target = [selected, selected_overlay, close_panel](std::optional<EditTarget> target) {
    close_panel();
    selected = target ? target->AsClip() : std::nullopt;
    selected_overlay = target ? target->AsOverlay() : std::nullopt;
  };
  const auto enter = [section, select_target](EditorTools next) {
    select_target({});
    section = next;
  };
  const auto edit = [context](auto change) {
    auto next = context.document.Get();
    if (!next || context.busy.Get()) return false;
    try {
      if (change(*next->project)) {
        next->revision = next->project->Snapshot();
        context.document = std::move(next);
      }
      return true;
    } catch (const std::exception& error) {
      context.ReportError("无法应用编辑", error.what());
      return false;
    }
  };
  const auto commit_prepared = [edit, edit_base, prepared_edit](const auto& matches, const auto& changes) {
    return edit([&](Project& value) {
      const auto current = value.Snapshot();
      if (current != edit_base.Get()) throw std::invalid_argument("工程已更改，请重新打开编辑面板");
      const auto prepared = prepared_edit.Get();
      if (prepared && matches(*prepared->Snapshot())) return value.CommitEdit(*prepared) != current;
      return value.CommitEdit(value.PrepareEdit(changes)) != current;
    });
  };

  const auto missing = UseState(std::vector<ResourceRef>{});
  const auto tasks = UseTaskScope();
  Lifecycle([tasks, project, missing] {
    missing = std::vector<ResourceRef>{};
    TaskHandle request;
    if (project) {
      request = tasks.Launch([project, missing]() -> Task<void> {
        missing = co_await RunWorker([project] { return project->MissingAssets(); });
      });
    }
    return [request] { request.Cancel(); };
  }, project);

  const auto import_movie = [context, transport](std::optional<media::TrackKind> layer) {
    const auto position = media::MediaTimestamp{std::llround(transport.position.Get() * 12.0), 12};
    const auto title = !layer ? "导入主轨" : *layer == media::TrackKind::Video ? "选择画中画" : "从视频提取音频";
    using Imported = std::pair<AssetSource, bool>;
    using ImportResult = Result<Imported, std::string>;
    const auto select = layer == media::TrackKind::Audio ? SelectWorkbenchVideo : SelectWorkbenchVisual;
    select(context, title, layer ? 1 : 10, [context, layer, position](std::vector<File> files) -> Task<void> {
      auto assets = co_await RunWorker([files = std::move(files), layer] {
        std::vector<ImportResult> items;
        for (const auto& file : files) {
          try {
            auto asset = ReadWorkbenchVisual(file);
            const bool linked = layer == media::TrackKind::Video &&
                std::ranges::find(asset.tracks, media::TrackKind::Audio, &AssetTrack::kind) != asset.tracks.end();
            items.push_back(ImportResult::Success({std::move(asset), linked}));
          } catch (const std::exception& error) {
            items.push_back(ImportResult::Failure(file.Name() + "：" + error.what()));
          }
        }
        return items;
      });
      auto next = context.document.Get();
      if (!next) next = EmptyWorkbenchProject(context.Inputs());
      std::size_t imported = 0;
      std::string first_failure;
      for (auto& item : assets) {
        if (!item.Succeeded()) {
          if (first_failure.empty()) first_failure = std::move(item).Error();
          continue;
        }
        auto& [asset, linked] = item.Value();
        const auto name = asset.file.Name();
        try {
          if (layer) InsertWorkbenchLayer(*next, std::move(asset), *layer, position, linked);
          else AppendWorkbenchMovie(*next, std::move(asset));
          ++imported;
        } catch (const std::exception& error) {
          if (first_failure.empty()) first_failure = name + "：" + error.what();
        }
      }
      if (imported) context.document = std::move(next);
      if (!first_failure.empty()) {
        const auto failed = assets.size() - imported;
        context.ReportError(imported ? "部分素材无法导入" : "无法导入素材",
            "已导入 " + std::to_string(imported) + " 个，失败 " + std::to_string(failed) + " 个。\n" + first_failure);
      }
    });
  };
  const auto add_movie = [import_movie] { import_movie(std::nullopt); };
  const auto add_inset = [import_movie] { import_movie(media::TrackKind::Video); };
  const auto add_audio = [import_movie] { import_movie(media::TrackKind::Audio); };
  const auto add_music = [context, transport] {
    const auto position = media::MediaTimestamp{std::llround(transport.position.Get() * 12.0), 12};
    RunWorkbenchAction(context, [context, position]() -> Task<void> {
      auto next = context.document.Get();
      if (!next) co_return;
      const auto picked = co_await PickWorkbenchFile(context, WorkbenchAudioFilter(), "AudioImports", "audio.m4a");
      if (!picked) co_return;
      auto asset = co_await RunWorker([file = *picked] { return ReadWorkbenchMusic(file); });
      InsertWorkbenchLayer(*next, std::move(asset), media::TrackKind::Audio, position);
      context.document = std::move(next);
    });
  };

  std::vector<View> sources;
  sources.push_back(Text("项目素材", TextRole::Label));
  if (has_file_media && wide) {
    sources.push_back(WorkbenchControl(Button("导入到主轨").OnClick(add_movie)
        .With(Enabled(allowed && CanSelectWorkbenchVideo(context))), theme, WorkbenchActionTone::Surface, true));
    if (wide && has_media) {
      sources.push_back(WorkbenchControl(Button("添加画中画").OnClick(add_inset)
          .With(Enabled(allowed && CanSelectWorkbenchVideo(context))), theme, WorkbenchActionTone::Quiet, true));
      sources.push_back(WorkbenchControl(Button("从视频提取音频").OnClick(add_audio)
          .With(Enabled(allowed && CanSelectWorkbenchVideo(context))), theme, WorkbenchActionTone::Quiet, true));
      sources.push_back(WorkbenchControl(Button("添加音乐").OnClick(add_music)
          .With(Enabled(allowed && context.picker->CanOpenFiles())), theme, WorkbenchActionTone::Quiet, true));
    }
  } else if (!has_file_media) {
    sources.push_back(Text("此构建无法导入视频。"));
  }
  if (project) {
    const auto missing_ids = missing.Get();

    for (const auto& [key, asset] : project->Assets()) {
      const bool absent = std::ranges::find(missing_ids, key) != missing_ids.end();
      const bool video = std::ranges::any_of(asset->tracks, [](const AssetTrack& track) {
        return track.kind == media::TrackKind::Video;
      });
      sources.push_back(Column{
        Text(asset->file.Name(), TextRole::Label).LineLimit(1).Overflow(TextOverflow::Ellipsis),
        Text(absent ? "素材离线" : video ? "视频素材" : "音频素材").With(Foreground(absent ? theme.colors.error : theme.colors.on_surface_variant)),
      }.With(Padding(8.0F), Spacing(3.0F), Background(theme.colors.surface_container_low), CornerRadius(6.0F),
          CrossAlign(CrossAxisAlignment::Stretch)).Key(key.key));
      if (absent) {
        if (has_file_media) sources.push_back(WorkbenchControl(Button("重新链接").OnClick([context, video, key] {
          const auto relink = [context, key](File file) {
            auto next = context.document.Get();
            if (!next) return;
            next->revision = next->project->Edit([&](ProjectEdit& draft) { draft.Relink(key, std::move(file)); });
            context.document = std::move(next);
          };
          if (video) {
            SelectWorkbenchVisual(context, "重新链接素材", 1, [relink](std::vector<File> files) -> Task<void> {
              if (!files.empty()) relink(std::move(files.front()));
              co_return;
            });
          } else {
            RunWorkbenchAction(context, [context, relink]() -> Task<void> {
              const auto picked = co_await PickWorkbenchFile(context, WorkbenchAudioFilter(), "AudioImports", "audio.m4a");
              const auto project = context.document.Get();
              if (!picked || !project) co_return;
              relink(*picked);
            });
          }
        }).With(Enabled(allowed && (video ? CanSelectWorkbenchVideo(context) : context.picker->CanOpenFiles()))), theme));
        else sources.push_back(Text("素材丢失"));
      }
    }
  }
  if (!project || project->Assets().empty()) sources.push_back(Text("导入视频后在此显示。").With(Foreground(theme.colors.on_surface_variant)));
  View library = WorkbenchPanel(Column(std::move(sources)).With(Spacing(8.0F), CrossAlign(CrossAxisAlignment::Stretch)), theme);

  std::optional<TimelineClip> selection;
  const auto overlay_id = selected_overlay.Get();
  const auto* params = project && overlay_id ? project->overlays.FindParams(*overlay_id) : nullptr;
  const auto overlay_selection = params ? std::optional{*params} : std::nullopt;
  const auto* selected_pag = project && overlay_id ? project->overlays.FindPag(*overlay_id) : nullptr;
  const auto overlay_role = selected_pag ? selected_pag->role : OverlayRole::Sticker;
  auto selected_kind = media::TrackKind::Video;
  if (project && selected.Get()) {
    for (const auto& track : project->tracks) {
      const auto clip = std::ranges::find(track.clips, *selected.Get(), &TimelineClip::id);
      if (clip != track.clips.end()) {
        selection = *clip;
        selected_kind = track.kind;
        break;
      }
    }
  }
  const auto* composition = selection ? project->FindComposition(selection->placement.source.asset) : nullptr;
  const auto selected_beat_source = selection && selected_kind == media::TrackKind::Audio && !selection->audio_of &&
          selection->placement.source.track
      ? std::optional{BeatSource{document->project, selection->placement.source.asset, *selection->placement.source.track}}
      : std::nullopt;
  const auto requested_beats = beat_source.Get();
  const auto beat_version = document && requested_beats && requested_beats->owner.lock() == document->project
      ? project->FindAsset(requested_beats->asset) : nullptr;
  const auto worker = beat_worker.Get();
  Lifecycle([tasks, context, worker, project, requested_beats, beat_version, beat_source, beat_result] {
    TaskHandle request;
    if (worker && requested_beats && beat_version) {
      request = tasks.Launch([=]() -> Task<void> {
        const auto is_current = [&] {
          const auto next = context.document.Get();
          return beat_source.Get() == requested_beats && next && next->project == requested_beats->owner.lock() &&
                 next->revision->FindAsset(requested_beats->asset) == beat_version;
        };
        try {
          auto points = co_await worker->sequence.Run([worker, project, input = *requested_beats](std::stop_token stop) {
            return worker->analyzer.AnalyzeBeats(*project, input.asset, input.track, stop);
          });
          if (!is_current()) co_return;
          if (points.empty()) context.Notify("未找到稳定拍点");
          beat_result = std::make_shared<const BeatAnalysis>(BeatAnalysis{*requested_beats, beat_version, std::move(points)});
        } catch (const std::exception& error) {
          if (!is_current()) co_return;
          if (const auto* failure = dynamic_cast<const std::system_error*>(&error);
              failure && failure->code() == std::errc::operation_canceled) co_return;
          beat_source = std::nullopt;
          context.ReportError("无法分析卡点", error.what());
        }
      });
    }
    return [request] { request.Cancel(); };
  }, worker, requested_beats, beat_version);
  const auto analyzed = beat_result.Get();
  const bool beats_ready = beat_version && analyzed && requested_beats && analyzed->source == *requested_beats &&
                           analyzed->version == beat_version;
  const bool beats_selected = selected_beat_source && selected_beat_source == requested_beats;
  const auto beats_label = beats_selected ? (beats_ready ? "关闭卡点" : "取消分析") : "自动卡点";
  const auto toggle_beats = [selected_beat_source, beat_source, beat_worker, beat_result] {
    if (!selected_beat_source) return;
    beat_result = nullptr;
    if (beat_source.Get() == selected_beat_source) {
      beat_source = std::nullopt;
    } else {
      if (!beat_worker.Get()) beat_worker = std::make_shared<BeatWorker>();
      beat_source = selected_beat_source;
    }
  };
  auto beat_clips = std::make_shared<ClipBeats>();
  if (beats_ready) {
    for (const auto& track : project->tracks) {
      if (track.kind != media::TrackKind::Audio) continue;
      for (const auto& clip : track.clips) {
        const auto& source = clip.placement.source;
        if (!clip.audio_of && source.asset == analyzed->source.asset && source.track == analyzed->source.track)
          beat_clips->emplace_back(clip.id, MapBeatPositions(clip.placement, analyzed->beats));
      }
    }
  }
  const auto open_composition = [panel] { panel = EditorPanel::Composition; };
  const auto editing_text = !wide && panel.Get() == EditorPanel::Overlay && overlay_selection &&
      overlay_role != OverlayRole::Sticker ? overlay_id : std::nullopt;
  Lifecycle([tasks, panel, selected_overlay, editing_text, text_input, window_handle] {
    if (!editing_text) return;
    tasks.Launch([=]() -> Task<void> {
      if (panel.Get() == EditorPanel::Overlay && selected_overlay.Get() == editing_text && text_input.RequestFocus())
        window_handle.ShowKeyboard();
      co_return;
    });
  }, editing_text);
  const auto duration = has_media ? Seconds(project->Range().end) : 0.0;
  const auto position = std::clamp(transport.position.Get(), 0.0, duration);
  const auto zoom = timeline_zoom.Get();
  const auto base_span = wide ? std::clamp(duration, 8.0, 20.0) : 8.0;
  const auto span = base_span / std::exp2(zoom);
  const auto left = std::clamp(timeline_left.Get(), 0.0, std::max(0.0, duration - span));
  const auto follow = position >= left && position <= left + span ? left : position - span * 0.5;
  const TimelineWindow visible{wide ? std::clamp(follow, 0.0, std::max(0.0, duration - span)) : position - span * 0.5,
                               span, !wide};
  const auto strip_preview = UseState(std::shared_ptr<TimelinePreviewSession>{});
  const auto samples = UseEditorStrip(has_media ? project : nullptr,
                                      SamplingWindow(visible, base_span, duration, zoom), strip_preview.Get());
  const auto move_to = [transport, duration](double time) {
    time = std::clamp(time, 0.0, duration);
    transport.position = time;
    transport.seek = time;
  };
  const auto show_edit_range = [transport, move_to](TimeRange range) {
    const auto start = Seconds(range.start), end = Seconds(range.end);
    const auto at = transport.position.Get();
    if (at < start || at >= end) move_to(start);
  };
  auto active_section = section.Get();
  if (active_section == EditorTools::Canvas && !has_media) active_section = EditorTools::Main;
  const auto current = selection ? EditorTools::Clip : overlay_selection ? EditorTools::Overlay : active_section;
  const bool can_transition = project && selection && CanAddWorkbenchTransition(*project, selection->id);
  const auto choose_transition = [edit, selection, move_to](std::optional<ResourceRef> effect) {
    if (!selection) return;
    std::optional<TimeRange> range;
    if (edit([&](Project& value) {
          const auto before = value.Snapshot();
          range = SetWorkbenchTransition(value, selection->id, std::move(effect));
          return before != value.Snapshot();
        }) && range) {
      move_to(std::midpoint(Seconds(range->start), Seconds(range->end)));
    }
  };
  const auto lanes = TimelineLanes(project.get());
  const float pinned_height = kRulerHeight + LaneHeight(media::TrackKind::Video);
  const auto auxiliary_height = std::accumulate(lanes.begin() + 1, lanes.end(), 0.0F,
      [](float sum, const TimelineLane& row) { return sum + LaneHeight(row.kind); });
  constexpr float compact_auxiliary_height = 120.0F;
  constexpr float desktop_auxiliary_height = 156.0F;
  const auto auxiliary_visible = wide ? desktop_tracks.Get().value_or(desktop_auxiliary_height) : compact_auxiliary_height;
  const auto scroll_limit = std::max(0.0F, auxiliary_height - auxiliary_visible);
  const auto scrolled = std::clamp(track_scroll.Get(), 0.0F, scroll_limit);
  Lifecycle([track_scroll, scrolled] { track_scroll = scrolled; }, scroll_limit);

  const auto select = [lanes, select_target, pinned_height, scrolled](double time, float y) {
    const TimelineLane* lane = &lanes.front();
    if (y >= pinned_height) {
      auto edge = pinned_height - scrolled;
      lane = nullptr;
      for (auto row = lanes.begin() + 1; row != lanes.end(); ++row) {
        edge += LaneHeight(row->kind);
        if (y < edge) { lane = &*row; break; }
      }
    }
    if (lane && lane->track) {
      for (const auto& clip : lane->track->clips) {
        if (!VisibleClip(clip)) continue;
        if (time >= Seconds(clip.placement.timeline.start) && time < Seconds(clip.placement.timeline.end)) {
          select_target(EditTarget::ForClip(clip.id));
          return;
        }
      }
    }
    if (lane) {
      for (const auto& overlay : lane->overlays) {
        if (time >= Seconds(overlay.range.start) && time < Seconds(overlay.range.end)) {
          select_target(EditTarget::ForOverlay(overlay.id));
          return;
        }
      }
    }
    select_target({});
  };
  const auto tools = [&](const char* label, std::function<void()> action, bool enabled, const char* accessible = nullptr) {
    View button = Button(label).OnClick(std::move(action)).With(Enabled(allowed && enabled));
    if (accessible) button = std::move(button).With(Semantics{.label = accessible});
    return WorkbenchControl(std::move(button), theme, WorkbenchActionTone::Quiet, true);
  };
  const auto reverse = [edit, selection] {
    if (!selection) return;
    edit([&](Project& value) {
      auto placement = selection->placement;
      placement.source.reverse = !placement.source.reverse;
      value.Edit([&](ProjectEdit& draft) { draft.SetClip(selection->id, placement); });
      return true;
    });
  };
  const auto inset = selection && selected_kind == media::TrackKind::Video && lanes.front().track &&
      std::ranges::find(lanes.front().track->clips, selection->id, &TimelineClip::id) == lanes.front().track->clips.end();
  const auto source_size = inset ? WorkbenchVideoSize(*project, *selection) : std::nullopt;
  std::function<bool()> finish_panel;
  bool panel_changed = false;
  const auto layout = [=] {
    if (!selection) return;
    const auto bounds = inset ? FitWorkbenchInset(selection->destination, project->canvas_size, source_size) : selection->destination;
    picture_draft = bounds;
    fill_draft = inset || selection->fill;
    geometry = GeometryValues(bounds, project->canvas_size);
    picture_page = inset ? PicturePage::Position : PicturePage::Display;
    panel = EditorPanel::Picture;
  };
  const auto picture_editor = [&]() -> View {
    if (!selection || selected_kind != media::TrackKind::Video) return {};
    const auto basis = picture_draft.Get();
    const auto bounds = ReadGeometry(geometry.Get(), basis, project->canvas_size);
    panel_changed = !bounds || selection->destination != *bounds || selection->fill != fill_draft.Get();
    const auto apply = [=] {
      if (!bounds) return false;
      if (!edit([&](Project& value) {
        if (selection->destination == *bounds && selection->fill == fill_draft.Get()) return false;
        value.Edit([&](ProjectEdit& draft) {
          draft.SetLayout(selection->id, *bounds);
          draft.SetClipFill(selection->id, fill_draft.Get());
        });
        return true;
      })) return false;
      close_panel();
      return true;
    };
    finish_panel = apply;
    const auto option = [&](const char* title, Rect rect) {
      const auto fitted = inset ? FitWorkbenchInset(rect, project->canvas_size, source_size) : rect;
      return EditorChoice(theme, title, [picture_draft, geometry, fitted, project_canvas_size = project->canvas_size] {
        picture_draft = fitted;
        geometry = GeometryValues(fitted, project_canvas_size);
      }, bounds == fitted);
    };
    View details;
    switch (picture_page.Get()) {
      case PicturePage::Display:
        details = Row {
          EditorChoice(theme, "适应", [fill_draft] { fill_draft = false; }, !fill_draft.Get()),
          EditorChoice(theme, "铺满", [fill_draft] { fill_draft = true; }, fill_draft.Get()),
        }.With(Spacing(6.0F));
        break;
      case PicturePage::Position:
        details = GeometryFields(geometry, basis, project->canvas_size, theme);
        break;
      case PicturePage::Alignment:
        details = Column {
          Row {
            option("左上", kWorkbenchInsetPositions[2]), option("右上", kWorkbenchInsetPositions[0]),
            option("左下", kWorkbenchInsetPositions[3]), option("右下", kWorkbenchInsetPositions[1]),
          }.With(Spacing(6.0F)),
          !inset ? View(Row {
            option("全画布", {0, 0, 1, 1}),
            Spacer(),
          }.With(Spacing(6.0F))) : View{},
        }.With(Spacing(6.0F), CrossAlign(CrossAxisAlignment::Stretch));
        break;
    }
    return EditorDock(theme, Row {
      !inset ? EditorTab(theme, "显示", picture_page, PicturePage::Display) : View{},
      EditorTab(theme, "位置", picture_page, PicturePage::Position),
      EditorTab(theme, "对齐", picture_page, PicturePage::Alignment),
    }.With(Spacing(2.0F)), apply, details, bounds.has_value());
  };
  // Two preview frames also align to the supported 44.1 and 48 kHz PCM grids.
  const auto now = media::MediaTimestamp{std::llround(position * 12.0), 12};
  std::optional<TimelineClip> linked;
  if (selection && selected_kind == media::TrackKind::Video) {
    for (const auto& track : project->tracks) {
      if (track.kind != media::TrackKind::Audio) continue;
      for (const auto& clip : track.clips) {
        if (clip.audio_of == selection->id) linked = clip;
      }
    }
  }
  const auto audio_clip = selected_kind == media::TrackKind::Audio ? selection : linked;
  const bool can_adjust_beauty = selection && selected_kind == media::TrackKind::Video && !composition;
  const auto adjust_beauty = [=] {
    if (!can_adjust_beauty) return;
    begin_panel_edit();
    beauty_draft = selection->beauty;
    beauty_page = BeautyPage::Categories;
    show_edit_range(selection->placement.timeline);
    panel = EditorPanel::Beauty;
  };
  const auto finish_beauty = [=] {
    if (!can_adjust_beauty) return false;
    const auto id = selection->id;
    const auto beauty = beauty_draft.Get();
    if (!commit_prepared([&](const ProjectSnapshot& snapshot) {
          return std::ranges::any_of(snapshot.tracks, [&](const auto& track) {
            const auto clip = std::ranges::find(track.clips, id, &TimelineClip::id);
            return clip != track.clips.end() && clip->beauty == beauty;
          });
        }, [&](ProjectEdit& draft) { draft.SetFaceBeauty(id, beauty); })) return false;
    close_panel();
    return true;
  };
  const auto back_beauty = [beauty_page, finish_beauty] {
    switch (beauty_page.Get()) {
      case BeautyPage::Categories: finish_beauty(); break;
      case BeautyPage::Skin:
      case BeautyPage::Shape:
      case BeautyPage::Makeup: beauty_page = BeautyPage::Categories; break;
      case BeautyPage::Smoothing:
      case BeautyPage::Brightening: beauty_page = BeautyPage::Skin; break;
      case BeautyPage::VFace:
      case BeautyPage::EyeEnlargement: beauty_page = BeautyPage::Shape; break;
      case BeautyPage::Lipstick: beauty_page = BeautyPage::Makeup; break;
    }
  };
  const auto beauty_editor = [&]() -> View {
    if (!can_adjust_beauty) return {};
    const auto page = beauty_page.Get();
    const auto tool = [&](ImageResource icon, const char* label, BeautyPage destination) {
      return WorkbenchTool(icon, label, theme, [beauty_page, destination] { beauty_page = destination; },
                           allowed, true, page == destination)
          .With(Frame{.min_width = 60.0F, .min_height = 53.0F});
    };
    const auto slider = [&](const char* label, float FaceBeauty::* field) {
      const auto amount = beauty_draft.Get().*field;
      return EditorSlider(theme, label, std::to_string(std::lround(amount * 100)), amount, 0.0F, 1.0F,
          [beauty_draft, field](float next) {
            beauty_draft.Update([&](auto& beauty) { beauty.*field = next; });
          });
    };
    std::vector<View> actions;
    View details;
    switch (page) {
      case BeautyPage::Categories:
        actions = {
          tool(app::images::icons_beauty_skin, "肤质", BeautyPage::Skin),
          tool(app::images::icons_beauty_face, "塑形", BeautyPage::Shape),
          tool(app::images::icons_beauty_makeup, "美妆", BeautyPage::Makeup),
        };
        break;
      case BeautyPage::Skin:
      case BeautyPage::Smoothing:
      case BeautyPage::Brightening:
        actions.push_back(tool(app::images::icons_beauty_smoothing, "磨皮", BeautyPage::Smoothing));
        actions.push_back(tool(app::images::icons_beauty_brightening, "美白", BeautyPage::Brightening));
        if (page == BeautyPage::Smoothing) details = slider("磨皮", &FaceBeauty::smoothing);
        else if (page == BeautyPage::Brightening) details = slider("美白", &FaceBeauty::brightening);
        break;
      case BeautyPage::Shape:
      case BeautyPage::VFace:
      case BeautyPage::EyeEnlargement:
        actions.push_back(tool(app::images::icons_beauty_v_face, "V 脸", BeautyPage::VFace));
        actions.push_back(tool(app::images::icons_beauty_eye, "大眼", BeautyPage::EyeEnlargement));
        if (page == BeautyPage::VFace) details = slider("V 脸", &FaceBeauty::v_face);
        else if (page == BeautyPage::EyeEnlargement) details = slider("大眼", &FaceBeauty::eye_enlargement);
        break;
      case BeautyPage::Makeup:
      case BeautyPage::Lipstick:
        actions.push_back(tool(app::images::icons_beauty_lipstick, "口红", BeautyPage::Lipstick));
        if (page == BeautyPage::Makeup) break;
        details = Column {
          WorkbenchLipstickPalette(theme, beauty_draft->lipstick.color, [beauty_draft](Color color) {
            beauty_draft.Update([&](auto& value) {
              value.lipstick.color = color;
              if (value.lipstick.strength == 0) value.lipstick.strength = 0.6F;
            });
          }),
          EditorSlider(theme, "口红", std::to_string(std::lround(beauty_draft->lipstick.strength * 100)),
              beauty_draft->lipstick.strength, 0.0F, 1.0F, [beauty_draft](float strength) {
                beauty_draft.Update([&](auto& value) { value.lipstick.strength = strength; });
              }),
        }.With(Spacing(8.0F), CrossAlign(CrossAxisAlignment::Stretch));
        break;
    }
    auto toolbar = EditorToolbar(
        ScrollView(Row(std::move(actions)).With(Spacing(2.0F))).ScrollAxis(Axis::Horizontal),
        WorkbenchBack("返回上一级", theme, back_beauty, allowed));
    return Column {
      details ? View(std::move(details).With(Padding(EdgeInsets::Symmetric(12.0F, 8.0F)))) : View{},
      toolbar,
    }.With(Background(theme.colors.surface_container_low), CrossAlign(CrossAxisAlignment::Stretch));
  };
  const auto adjust_audio = [=] {
    if (!audio_clip) return;
    const auto clip = *audio_clip;
    gain_draft = clip.audio_mix.gain;
    mute_draft = clip.audio_mix.muted;
    fade_in_draft = static_cast<float>(Seconds(clip.audio_mix.fade_in));
    fade_out_draft = static_cast<float>(Seconds(clip.audio_mix.fade_out));
    const auto& owner = selected_kind == media::TrackKind::Video ? *selection : clip;
    robot_draft = owner.voice_effect == VoiceEffect::Robot;
    audio_page = AudioPage::Volume;
    panel = EditorPanel::Audio;
  };
  const auto audio_editor = [&]() -> View {
    if (!audio_clip) return {};
    const auto clip = *audio_clip;
    const auto original_voice = selected_kind == media::TrackKind::Video ? selection->voice_effect : clip.voice_effect;
    const auto row = [&](const char* label, State<float> value, float high) {
      return EditorSlider(theme, label, WorkbenchSeconds(value.Get()), value.Get(), 0.0F, high,
                          [value](float next) { value = next; });
    };
    auto mix = clip.audio_mix;
    mix.gain = gain_draft.Get();
    mix.muted = mute_draft.Get();
    if (fade_in_draft.Get() != static_cast<float>(Seconds(mix.fade_in))) {
      mix.fade_in = {std::llround(fade_in_draft.Get() * 1000), 1000};
      mix.fade_in_elapsed = {};
    }
    if (fade_out_draft.Get() != static_cast<float>(Seconds(mix.fade_out))) {
      mix.fade_out = {std::llround(fade_out_draft.Get() * 1000), 1000};
      mix.fade_out_remaining = {};
    }
    const auto voice = robot_draft.Get() ? std::optional{VoiceEffect::Robot} : std::nullopt;
    const bool changed = mix != clip.audio_mix || voice != original_voice;
    panel_changed = changed;
    const auto apply = [=](bool detach) {
      if ((detach || changed) && !edit([&](Project& value) {
        value.Edit([&](ProjectEdit& draft) {
          draft.SetAudioMix(clip.id, mix);
          draft.SetVoiceEffect(clip.id, voice);
          if (detach) draft.BindAudio(clip.id, std::nullopt);
        });
        return true;
      })) return false;
      close_panel();
      return true;
    };
    finish_panel = [apply] { return apply(false); };
    View details;
    switch (audio_page.Get()) {
      case AudioPage::Volume:
        details = Column {
          EditorSlider(theme, "音量", std::to_string(std::lround(gain_draft.Get() * 100)) + "%",
              gain_draft.Get(), 0.0F, 2.0F, [gain_draft](float gain) { gain_draft = gain; }),
          Row {
            EditorChoice(theme, "静音", [mute_draft] { mute_draft = !mute_draft.Get(); }, mute_draft.Get()),
            clip.audio_of ? WorkbenchControl(Button("分离原声").OnClick([apply] { apply(true); }), theme,
                WorkbenchActionTone::Surface, true).With(Grow()) : View(Spacer()),
          }.With(Spacing(6.0F)),
        }.With(Spacing(6.0F), CrossAlign(CrossAxisAlignment::Stretch));
        break;
      case AudioPage::Fades:
        details = Column {
          row("淡入", fade_in_draft, 5.0F),
          row("淡出", fade_out_draft, 5.0F),
        }.With(Spacing(6.0F), CrossAlign(CrossAxisAlignment::Stretch));
        break;
      case AudioPage::Voice:
        details = Row {
          EditorChoice(theme, "原声", [robot_draft] { robot_draft = false; }, !robot_draft.Get()),
          EditorChoice(theme, "机器人", [robot_draft] { robot_draft = true; }, robot_draft.Get()),
        }.With(Spacing(6.0F));
        break;
    }
    return EditorDock(theme, Row {
      EditorTab(theme, "音量", audio_page, AudioPage::Volume),
      EditorTab(theme, "淡化", audio_page, AudioPage::Fades),
      EditorTab(theme, "变声", audio_page, AudioPage::Voice),
    }.With(Spacing(2.0F)), finish_panel, details);
  };
  const auto has_transition = [&](ClipId id) { return ParticipatesInTransition(*project, id); };
  const bool can_layout = selection && selected_kind == media::TrackKind::Video && !has_transition(selection->id);
  const auto overlay_artwork = [presented](InstanceId id) {
    const auto frame = presented.Get();
    if (frame) {
      if (const auto layout = frame->preview.FindLayout(EditTarget::ForOverlay(id))) return layout->local_bounds;
    }
    return Rect{0, 0, 1, 1};
  };
  const auto find_selected_canvas_item = [clip = selected.Get(), overlay = selected_overlay.Get()](const PreviewFrame& frame)
      -> std::optional<CanvasItem> {
    const auto target = clip ? std::optional{EditTarget::ForClip(*clip)}
                             : overlay ? std::optional{EditTarget::ForOverlay(*overlay)} : std::nullopt;
    if (!target || !CanEditOnCanvas(*frame.project, *target)) return std::nullopt;
    return FindCanvasItem(frame, *target);
  };
  const auto change_canvas = [context, project, edit, dragging](const CanvasItem& initial, CanvasItem item, TrimPhase phase) {
    const auto document = context.document.Get();
    if (phase == TrimPhase::Cancel || !document || document->revision != project || context.busy.Get()) {
      dragging = std::nullopt;
      return;
    }
    if (phase == TrimPhase::Move) {
      const auto& basis = initial.bounds;
      const auto& destination = item.bounds;
      const auto scale = destination.width / basis.width;
      auto transform = CanvasRotation(basis, project->canvas_size, item.degrees - initial.degrees);
      const auto old_center = Point{basis.x + basis.width / 2, basis.y + basis.height / 2};
      transform.m11 *= scale;
      transform.m12 *= scale;
      transform.m21 *= scale;
      transform.m22 *= scale;
      transform.translate_x = destination.x + destination.width / 2 - transform.m11 * old_center.x - transform.m21 * old_center.y;
      transform.translate_y = destination.y + destination.height / 2 - transform.m12 * old_center.x - transform.m22 * old_center.y;
      dragging = WorkbenchDrag{item.target, transform, item.guides};
      return;
    }
    dragging = std::nullopt;
    edit([&](Project& value) {
      if (const auto id = item.target.AsClip()) {
        value.Edit([&](ProjectEdit& draft) {
          draft.SetLayout(*id, item.bounds);
          draft.SetClipRotation(*id, item.degrees);
          draft.SetClipFill(*id, true);
        });
      } else {
        const auto instance = *item.target.AsOverlay();
        const auto* original = project->overlays.FindParams(instance);
        if (!original) return false;
        auto changed = *original;
        changed.transform.rotation_degrees = item.degrees;
        PlaceOverlayAtBounds(changed, item.bounds, project->canvas_size);
        if (changed == *original) return false;
        value.Edit([&](ProjectEdit& draft) { draft.SetOverlayParams(instance, std::move(changed)); });
      }
      return true;
    });
  };
  const auto preview_drag = [dragging] { return dragging.Get(); };
  const auto zoom_by = [timeline_zoom, timeline_left, transport, base_span, duration, wide](double steps) {
    const auto current = timeline_zoom.Get();
    const auto next = std::clamp(current + steps, 0.0, kMaxZoom);
    if (next == current) return;
    if (wide) {
      const auto span = base_span / std::exp2(current);
      const auto position = transport.position.Get();
      const auto left = std::clamp(timeline_left.Get(), 0.0, std::max(0.0, duration - span));
      const auto visible = position >= left && position <= left + span ? left :
          std::clamp(position - span * 0.5, 0.0, std::max(0.0, duration - span));
      timeline_left = position - (position - visible) * std::exp2(current - next);
    }
    timeline_zoom = next;
  };
  std::optional<TrimHandles> handles;
  const bool trimmable = selection && !has_transition(selection->id) && (!linked || !has_transition(linked->id));
  if (trimmable) {
    const auto main = lanes.front().track;
    const bool ripple = main && std::ranges::find(main->clips, selection->id, &TimelineClip::id) != main->clips.end();
    const auto clock = linked || selected_kind == media::TrackKind::Audio ? 12U : 24U;
    const auto length = 1.0 / clock;
    auto start = LimitTrim(*project, *selection, TrimEdge::Start, length, ripple);
    auto end = LimitTrim(*project, *selection, TrimEdge::End, length, ripple);
    if (linked) {
      start.Intersect(LimitTrim(*project, *linked, TrimEdge::Start, length, ripple));
      end.Intersect(LimitTrim(*project, *linked, TrimEdge::End, length, ripple));
    }
    auto y = kRulerHeight;
    for (const auto& lane : lanes) {
      const auto height = LaneHeight(lane.kind);
      const auto top = &lane == &lanes.front() ? y : y - scrolled;
      if (lane.track && std::ranges::find(lane.track->clips, selection->id, &TimelineClip::id) != lane.track->clips.end()) {
        const auto visible_top = std::max(top, &lane == &lanes.front() ? kRulerHeight : pinned_height);
        const auto visible_bottom = std::min(top + height, pinned_height + auxiliary_visible);
        handles = TrimHandles{selection->placement.timeline, {0, visible_top, 0, std::max(0.0F, visible_bottom - visible_top)},
            [context, project, edit, transport, trim_preview, selection, linked, clock, start, end, position, ripple, beat_clips]
            (TrimEdge edge, double seconds, double seconds_per_point, TrimPhase phase) {
          const auto document = context.document.Get();
          if (phase == TrimPhase::Cancel || !document || document->revision != project || context.busy.Get()) {
            trim_preview = std::nullopt;
            transport.seek = position;
            return;
          }
          const auto limits = edge == TrimEdge::Start ? start : end;
          const auto original = selection->placement.timeline;
          const auto old = trim_preview.Get();
          auto delta = media::MediaTimestamp{
              std::clamp(std::llround(seconds * clock), std::llround(std::ceil(limits.minimum * clock - 1e-7)),
                         std::isfinite(limits.maximum) ? std::llround(std::floor(limits.maximum * clock + 1e-7))
                                                      : std::numeric_limits<long long>::max()), clock};
          std::optional<media::MediaTimestamp> snapped;
          if (ripple && !beat_clips->empty()) {
            // Ripple trimming the opening edge changes the outgoing cut by the opposite delta.
            const auto direction = edge == TrimEdge::Start ? -1 : 1;
            const auto cut = Seconds(original.end) + direction * std::clamp(seconds, limits.minimum, limits.maximum);
            const auto radius = std::clamp(8.0 * seconds_per_point, 0.015, 0.090);
            const auto permitted = [&](media::MediaTimestamp at) {
              const auto offset = direction * (Seconds(at) - Seconds(original.end));
              return offset >= limits.minimum - 1e-7 && offset <= limits.maximum + 1e-7;
            };
            if (old && old->clip == selection->id && old->beat && permitted(*old->beat) &&
                std::abs(Seconds(*old->beat) - cut) <= radius * 1.4) snapped = old->beat;
            else snapped = NearestBeat(*beat_clips, cut, radius, permitted);
            if (snapped) {
              delta = AddWorkbenchTime(*snapped, {-original.end.ticks, original.end.timescale});
              delta.ticks *= direction;
            }
          }
          const auto placement = MoveClipEdge(selection->placement, edge, delta, ripple);
          const auto first = Seconds(placement.timeline.start);
          const auto last = Seconds(placement.timeline.end) - 1.0 / 24.0;
          const auto preview = edge == TrimEdge::Start ? first : std::max(first, last);
          if (phase == TrimPhase::Move) {
            const TrimPreview next{selection->id, linked ? std::optional(linked->id) : std::nullopt, placement.timeline, {},
                                   ripple ? std::optional(original.end) : std::nullopt,
                                   AddWorkbenchTime(placement.timeline.end, {-original.end.ticks, original.end.timescale}),
                                   ripple && edge == TrimEdge::Start ? -Seconds(delta) : 0.0, snapped};
            if (old == next) return;
            if (snapped && (!old || old->beat != snapped)) haptics::Play(haptics::Feedback::Snap);
            trim_preview = next;
            const auto source_preview = ripple && edge == TrimEdge::Start ? first + Seconds(delta) : preview;
            transport.seek = std::clamp(source_preview, Seconds(original.start),
                std::max(Seconds(original.start), Seconds(original.end) - 1.0 / 24.0));
            return;
          }
          trim_preview = std::nullopt;
          if (delta.ticks == 0) {
            transport.seek = position;
            return;
          }
          edit([&](Project& value) {
            value.Edit([&](ProjectEdit& draft) {
              if (ripple) draft.RippleTrim(selection->id, placement);
              else draft.SetClip(selection->id, placement);
            });
            transport.position = preview;
            transport.seek = preview;
            return true;
          });
        }};
        break;
      }
      y += height;
    }
  }
  if (overlay_selection) {
    auto top = pinned_height - scrolled;
    for (auto lane = lanes.begin() + 1; lane != lanes.end(); ++lane) {
      const auto height = LaneHeight(lane->kind);
      if (std::ranges::find(lane->overlays, *overlay_id, &OverlayCue::id) != lane->overlays.end()) {
        const auto shown_top = std::max(top, pinned_height);
        const auto shown_end = std::min(top + height, pinned_height + auxiliary_visible);
        const auto overlay = *overlay_selection;
        handles = TrimHandles{overlay.range, {0, shown_top, 0, std::max(0.0F, shown_end - shown_top)},
            [=](TrimEdge edge, double seconds, double, TrimPhase phase) {
              const auto next = context.document.Get();
              if (phase == TrimPhase::Cancel || !next || next->revision != project || context.busy.Get()) {
                trim_preview = std::nullopt;
                return;
              }
              const auto start = Seconds(overlay.range.start), end = Seconds(overlay.range.end);
              const auto length = end - start;
              const auto quantum = std::min(length, 1.0 / 12.0);
              const auto lower = edge == TrimEdge::End ? quantum - length : -start;
              const auto upper = edge == TrimEdge::Start ? length - quantum : duration - end;
              const auto delta = media::MediaTimestamp{
                  std::clamp(std::llround(seconds * 12), std::llround(std::ceil(lower * 12 - 1e-7)),
                             std::llround(std::floor(upper * 12 + 1e-7))), 12};
              auto changed = overlay;
              if (edge != TrimEdge::End) changed.range.start = AddWorkbenchTime(changed.range.start, delta);
              if (edge != TrimEdge::Start) changed.range.end = AddWorkbenchTime(changed.range.end, delta);
              if (phase == TrimPhase::Move) {
                trim_preview = TrimPreview{{}, {}, changed.range, *overlay_id};
              } else {
                trim_preview = std::nullopt;
                if (delta.ticks) edit([&](Project& value) {
                  value.Edit([&](ProjectEdit& draft) { draft.SetOverlayParams(*overlay_id, changed); });
                  return true;
                });
              }
            }, true};
        break;
      }
      top += height;
    }
  }
  View tracks = Canvas([project, visible, samples, beat_clips, lanes, scrolled, scroll_limit, selection = selected.Get(),
                        overlay = selected_overlay.Get(),
                        trimmable, trim = trim_preview.Get(), position,
                        colors = theme.colors](PaintContext& paint, Size size) {
    PaintEditorTimeline(paint, size, project.get(), visible, samples.get(), *beat_clips, lanes, scrolled, scroll_limit, selection, overlay,
                        trimmable, trim, position, colors);
  }).With(Frame{.height = pinned_height + auxiliary_visible}, Semantics{.label = "可拖动的多轨时间线"});
  if (has_media) tracks = std::move(tracks)
      .With(TimelinePointer{visible, !wide, duration, transport, timeline_zoom, track_scroll, scroll_limit, select,
                            handles, window_handle, tasks, zoom_by}, Enabled(allowed))
      .On<ViewEvents::ScrollInput>([move_to, transport, span, track_scroll, scroll_limit, zoom_by](const ScrollInputEvent& event) {
        if (event.modifiers.control) {
          const auto amount = std::abs(event.delta_y) >= std::abs(event.delta_x) ? event.delta_y : event.delta_x;
          if (amount == 0.0F) return false;
          if (!transport.scrubbing.Get()) zoom_by(-amount / 72.0);
          return true;
        }
        if (std::abs(event.delta_y) > std::abs(event.delta_x) && scroll_limit > 0.0F) {
          track_scroll = std::clamp(track_scroll.Get() + event.delta_y, 0.0F, scroll_limit);
          return true;
        }
        if (event.delta_x == 0) return false;
        move_to(transport.position.Get() - event.delta_x * span / 350.0);
        return true;
      });
  const auto strip_error = samples ? samples->error : std::string{};
  const auto reported_strip_error = UseState(std::string{});
  Lifecycle([context, reported_strip_error, strip_error] {
    if (strip_error.empty() || reported_strip_error.Get() == strip_error) return;
    reported_strip_error = strip_error;
    context.Notify("部分缩略图或波形暂不可用");
  }, strip_error);
  View timeline_panel = std::move(tracks).With(Frame{.height = pinned_height + auxiliary_visible},
      Background(theme.colors.surface_container_low));

  std::string clip_name;
  if (selection) {
    const auto source = project->FindAsset(selection->placement.source.asset);
    clip_name = source ? source->file.Name() : selection->name;
  }
  View inspector = WorkbenchPanel(Column{
    Text("片段属性", TextRole::Label),
    Divider(),
    selection ? View(Column{
      Text(clip_name, TextRole::Title).LineLimit(1).Overflow(TextOverflow::Ellipsis),
      Text(WorkbenchTimelineTime(Seconds(selection->placement.timeline.start), true) + " – " +
           WorkbenchTimelineTime(Seconds(selection->placement.timeline.end), true))
          .Style(TextStyle{.font = Font::Monospace(11.0F), .foreground = theme.colors.on_surface_variant}),
      WorkbenchControl(Button("画面").OnClick(layout)
          .With(Enabled(allowed && can_layout)), theme, WorkbenchActionTone::Surface, true),
      composition ? WorkbenchControl(Button("合成素材").OnClick(open_composition).With(Enabled(allowed)),
          theme, WorkbenchActionTone::Surface, true) : View{},
      WorkbenchControl(Button(selection->placement.source.reverse ? "恢复正放" : "倒放").OnClick(reverse)
          .With(Enabled(allowed)), theme, WorkbenchActionTone::Surface, true),
      selected_beat_source ? WorkbenchControl(Button(beats_label).OnClick(toggle_beats).With(Enabled(allowed)),
          theme, WorkbenchActionTone::Surface, true) : View{},
      audio_clip ? WorkbenchControl(Button(linked ? "原声" : "音量").OnClick(adjust_audio)
          .With(Enabled(allowed)), theme, WorkbenchActionTone::Surface, true) : View{},
    }.With(Spacing(8.0F), CrossAlign(CrossAxisAlignment::Stretch))) :
      View(Text("选中时间线上的片段以裁切或调整画面。").With(Foreground(theme.colors.on_surface_variant))),
  }.With(Spacing(12.0F), CrossAlign(CrossAxisAlignment::Stretch)), theme);

  const auto import_captions = [context] {
    RunWorkbenchAction(context, [context]() -> Task<void> {
      const auto picked = co_await PickWorkbenchFile(context, {"SRT 字幕", {"srt"}, {}}, "Captions", "字幕.srt");
      if (!picked) co_return;
      auto captions = co_await RunWorker([file = *picked] { return ReadWorkbenchCaptions(file); });
      auto next = context.document.Get();
      if (!next) co_return;
      next->revision = next->project->Edit([&](ProjectEdit& edit) {
        for (const auto& cue : captions) {
          const auto timestamp = [](double seconds) { return media::MediaTimestamp{std::llround(seconds * 1000), 1000}; };
          const auto start = timestamp(cue.begin);
          const auto end = std::min(timestamp(cue.end), next->revision->Range().end, Before);
          if (!Before(start, end)) continue;
          edit.AddOverlay(PagOverlayInstance{
              .params = {{start, end}, {{0.06F, 0.78F}, {0.88F, 0.17F}}},
              .pag = PreviewPointText(cue.text), .role = OverlayRole::Subtitle});
        }
      });
      context.document = std::move(next);
    });
  };
  const auto open_overlay = [=](const OverlayParams& params, const PagOverlay* pag, Rect artwork) {
    begin_panel_edit();
    overlay_draft = params;
    pag_draft = pag ? *pag : PagOverlay{};
    const auto text = pag ? OverlayText(*pag, OverlayTextSlot(*pag, project.get())).text.value_or("") : std::string{};
    text_draft = TextEditingValue::FromText(text);
    overlay_page = pag && IsPointText(*pag, project.get()) ? OverlayPage::Style : OverlayPage::Position;
    overlay_artwork_draft = artwork;
    geometry = GeometryValues(ArtworkBounds(OverlayRect(params), artwork), project->canvas_size);
    show_edit_range(params.range);
    panel = EditorPanel::Overlay;
  };
  const auto add_overlay = [=](const WorkbenchSticker* sticker) {
    if (!has_media) return;
    const auto end = project->Range().end;
    const auto last = std::max<std::int64_t>(0, std::floor(Seconds(end) * 12.0) - 1);
    const auto start = media::MediaTimestamp{std::clamp(now.ticks, std::int64_t{}, last), 12};
    const auto stop = std::min(media::MediaTimestamp{start.ticks + 24, 12}, end, Before);
    const auto sticker_width = sticker ? std::clamp(0.24F * project->canvas_size.height * sticker->aspect /
                                                   project->canvas_size.width, 0.06F, 0.65F) : 0.0F;
    const Rect bounds = sticker ? Rect{0.92F - sticker_width, 0.08F, sticker_width, 0.24F}
                                : Rect{0.08F, 0.73F, 0.84F, 0.19F};
    const auto kind = sticker ? OverlayRole::Sticker : OverlayRole::Text;
    const auto pag = sticker ? PagOverlay{{sticker->key}} : PreviewPointText("标题");
    PagOverlayInstance overlay{.params = {.range = {start, stop}}, .pag = pag, .role = kind};
    SetOverlayRect(overlay.params, bounds);
    edit([&](Project& value) {
      value.Edit([&](ProjectEdit& draft) {
        overlay.id = draft.AddOverlay(overlay);
      });
      return true;
    });
    if (!overlay.id.value) return;
    select_target(EditTarget::ForOverlay(overlay.id));
    move_to(Seconds(start));
    if (!sticker && !wide) open_overlay(overlay.params, &overlay.pag, {0, 0, 1, 1});
  };
  const auto add_text = [add_overlay] { add_overlay(nullptr); };
  const auto sticker_catalog = [panel] { panel = EditorPanel::Stickers; };
  const auto adjust_overlay = [=] {
    if (!overlay_selection) return;
    const auto* pag = project->overlays.FindPag(*overlay_id);
    open_overlay(*overlay_selection, pag ? &pag->pag : nullptr, overlay_artwork(*overlay_id));
  };
  const auto read_overlay_params = [=]() -> std::optional<OverlayParams> {
    if (!overlay_selection) return std::nullopt;
    auto changed = overlay_draft.Get();
    const auto artwork = overlay_artwork_draft.Get();
    const auto basis = ArtworkBounds(OverlayRect(changed), artwork);
    const auto entered = geometry.Get();
    if (std::ranges::equal(entered, GeometryValues(basis, project->canvas_size), std::equal_to{},
                           &TextEditingValue::text, &TextEditingValue::text)) return changed;
    const auto bounds = ReadGeometry(entered, basis, project->canvas_size);
    if (!bounds) return std::nullopt;
    if (*bounds != basis) SetOverlayRect(changed, FrameFromArtwork(*bounds, artwork));
    return changed;
  };
  const auto read_pag = [=] {
    auto changed = pag_draft.Get();
    if (selected_pag && overlay_role != OverlayRole::Sticker) {
      const std::string slot(OverlayTextSlot(changed, project.get()));
      if (text_draft->text != OverlayText(selected_pag->pag, slot).text.value_or(""))
        EditOverlayText(changed, slot).text = text_draft->text;
    }
    return changed;
  };
  const auto finish_overlay = [=] {
    const auto changed = read_overlay_params();
    if (!changed) return false;
    const auto pag = read_pag();
    if (selected_pag && overlay_role != OverlayRole::Sticker) {
      const PagOverlayInstance overlay{*overlay_id, *changed, pag, overlay_role};
      if (!commit_prepared([&](const ProjectSnapshot& snapshot) {
            const auto* candidate = snapshot.overlays.FindPag(overlay.id);
            return candidate && *candidate == overlay;
          }, [&](ProjectEdit& draft) { draft.SetOverlay(overlay); })) return false;
    } else {
      const bool content_changed = selected_pag && pag != selected_pag->pag;
      if ((*changed != *overlay_selection || content_changed) && !edit([&](Project& value) {
            value.Edit([&](ProjectEdit& draft) {
              if (content_changed) draft.SetOverlay(PagOverlayInstance{*overlay_id, *changed, pag, overlay_role});
              else draft.SetOverlayParams(*overlay_id, *changed);
            });
            return true;
          })) return false;
    }
    close_panel();
    return true;
  };
  const bool live_text = panel.Get() == EditorPanel::Overlay && selected_pag && overlay_role != OverlayRole::Sticker;
  const bool live_beauty = panel.Get() == EditorPanel::Beauty && can_adjust_beauty;
  const auto edit_clip = live_beauty ? std::optional{selection->id} : std::nullopt;
  const auto edit_beauty = live_beauty ? beauty_draft.Get() : FaceBeauty{};
  std::optional<PagOverlayInstance> edit_overlay;
  if (live_text) {
    if (auto params = read_overlay_params())
      edit_overlay = PagOverlayInstance{*overlay_id, *params, read_pag(), overlay_role};
  }
  const auto base = edit_base.Get();
  Lifecycle([context, project, base, prepared_edit, edit_clip, edit_beauty, edit_overlay] {
    if ((!edit_clip && !edit_overlay) || base != project) return;
    const auto next = context.document.Get();
    if (!next || next->project->Snapshot() != base) return;
    try {
      prepared_edit = std::make_shared<const PreparedEdit>(next->project->PrepareEdit([&](ProjectEdit& draft) {
        if (edit_clip) draft.SetFaceBeauty(*edit_clip, edit_beauty);
        if (edit_overlay) draft.SetOverlay(*edit_overlay);
      }));
    } catch (const std::exception& failure) {
      context.ReportError("无法预览当前编辑", failure.what());
    }
  }, project, base, edit_clip, edit_beauty, edit_overlay);
  std::function<bool()> finish_preview_edit;
  if (live_beauty) finish_preview_edit = finish_beauty;
  else if (live_text) finish_preview_edit = finish_overlay;
  const auto overlay_editor = [&]() -> View {
    if (!overlay_selection) return {};
    finish_panel = finish_overlay;
    const auto changed = read_overlay_params();
    panel_changed = !changed || *changed != *overlay_selection || (selected_pag && read_pag() != selected_pag->pag);
    const auto original_pag = selected_pag ? std::optional{selected_pag->pag} : std::nullopt;
    const bool text = original_pag && overlay_role != OverlayRole::Sticker;
    const bool styled_text = text && IsPointText(*original_pag, project.get());
    const auto overlay = overlay_draft.Get();
    const auto pag = pag_draft.Get();
    const std::string text_slot(OverlayTextSlot(pag, project.get()));
    const auto& replacement = OverlayText(pag, text_slot);
    const auto foreground = replacement.foreground.value_or(Color::White());
    const auto background_color = replacement.background.value_or(Color{0, 0, 0, 0});
    const auto artwork = overlay_artwork_draft.Get();
    const auto basis = ArtworkBounds(OverlayRect(overlay), artwork);
    const auto bounds = ReadGeometry(geometry.Get(), basis, project->canvas_size);
    const auto tab = [&](const char* label, OverlayPage page) {
      return EditorTab(theme, label, overlay_page, page, [=] {
        if (!wide) window_handle.HideKeyboard();
      });
    };
    const auto slider = [&](const char* label, float value, float low, float high, std::function<void(float)> changed) {
      return EditorSlider(theme, label, WorkbenchSeconds(value, 2), value, low, high, std::move(changed));
    };
    if (!text) {
      auto details = overlay_page.Get() == OverlayPage::Position
          ? GeometryFields(geometry, basis, project->canvas_size, theme)
          : slider("透明度", overlay.opacity, 0, 1, [overlay_draft](float alpha) {
              overlay_draft.Update([&](OverlayParams& draft) { draft.opacity = alpha; });
            });
      return EditorDock(theme, Row {
        tab("位置", OverlayPage::Position),
        tab("样式", OverlayPage::Style),
      }.With(Spacing(2.0F)), finish_panel, details, bounds.has_value());
    }
    const bool valid = bounds.has_value();
    const auto page = overlay_page.Get();
    auto tabs = Row{
      styled_text ? tab("字体", OverlayPage::Font) : View{},
      styled_text ? tab("样式", OverlayPage::Style) : View{},
      styled_text ? tab("背景", OverlayPage::Background) : View{},
      tab("位置", OverlayPage::Position),
    }.With(Spacing(2.0F));
    auto field = TextField(text_draft).Placeholder("输入文字").LineLimits(TextFieldLineLimits::MultiLine(1, 3))
        .OnChanged([text_draft](TextEditingValue value) { text_draft = std::move(value); })
        .With(text_input).On<ViewEvents::FocusChanged>([text_focused](bool focused) { text_focused = focused; });

    const auto palette = [&](bool background) {
      const auto current = background ? background_color : foreground;
      std::vector<View> colors;
      for (const auto& [name, color] : std::array{
               std::pair{"白色", Color::White()}, std::pair{"黑色", Color::Rgb(0, 0, 0)},
               std::pair{"珊瑚红", Color::Rgb(255, 101, 119)}, std::pair{"暖黄", Color::Rgb(255, 211, 82)},
               std::pair{"淡绿", Color::Rgb(192, 250, 92)}, std::pair{"天蓝", Color::Rgb(126, 191, 255)}}) {
        const bool selected = current.red == color.red && current.green == color.green && current.blue == color.blue;
        colors.push_back(View(Column{}.With(Frame{.width = 34.0F, .height = 34.0F}, Background(color),
            CornerRadius(17.0F), Border{selected ? theme.colors.primary : theme.colors.outline, selected ? 3.0F : 1.0F},
            Semantics{.role = SemanticRole::Button, .label = name, .selected = selected}))
            .OnClick([pag_draft, color, background, text_slot] {
              pag_draft.Update([&](PagOverlay& draft) {
                auto& slot = EditOverlayText(draft, text_slot);
                auto& paint = background ? slot.background : slot.foreground;
                const auto current = paint.value_or(background ? Color{0, 0, 0, 0} : Color::White());
                const auto alpha = background && current.alpha == 0 ? 0.65F : current.alpha;
                paint = Color{color.red, color.green, color.blue, alpha};
              });
            }));
      }
      return Row(std::move(colors)).With(Spacing(8.0F));
    };
    View content;
    switch (page) {
      case OverlayPage::Font:
        content = Row {
          EditorChoice(theme, "系统字体", [pag_draft, text_slot] {
            pag_draft.Update([&](PagOverlay& draft) { EditOverlayText(draft, text_slot).font.reset(); });
          }, !replacement.font),
          EditorChoice(theme, "Preview Sans", [pag_draft, text_slot] {
            pag_draft.Update([&](PagOverlay& draft) {
              EditOverlayText(draft, text_slot).font = ResourceRef{"preview-sans"};
            });
          }, replacement.font.has_value()),
        }.With(Spacing(12.0F));
        break;
      case OverlayPage::Style:
        content = Column{
          palette(false),
          slider("字号", replacement.size_scale.value_or(1.0F), 0.4F, 2.4F, [pag_draft, text_slot](float size) {
            pag_draft.Update([&](PagOverlay& draft) { EditOverlayText(draft, text_slot).size_scale = size; });
          }),
          slider("透明度", foreground.alpha, 0, 1, [pag_draft, foreground, text_slot](float alpha) {
            pag_draft.Update([&](PagOverlay& draft) {
              EditOverlayText(draft, text_slot).foreground = Color{foreground.red, foreground.green, foreground.blue, alpha};
            });
          }),
        }.With(Spacing(8.0F));
        break;
      case OverlayPage::Background:
        content = Column{
          palette(true),
          slider("透明度", background_color.alpha, 0, 1, [pag_draft, background_color, text_slot](float alpha) {
            pag_draft.Update([&](PagOverlay& draft) {
              EditOverlayText(draft, text_slot).background = Color{background_color.red, background_color.green, background_color.blue, alpha};
            });
          }),
        }.With(Spacing(8.0F));
        break;
      case OverlayPage::Position:
        content = GeometryFields(geometry, basis, project->canvas_size, theme);
        break;
    }
    const bool typing = editing_text && text_focused.Get() && window_handle.KeyboardBounds();
    return EditorDock(theme, EditorField(std::move(field), theme, true).With(Frame{.height = 40.0F}),
        finish_panel, typing ? View{} : content, valid, tabs);
  };
  const auto remove_overlay = [=] {
    if (!overlay_selection) return;
    edit([&](Project& value) {
      value.Edit([&](ProjectEdit& draft) { draft.RemoveOverlay(*overlay_id); });
      return true;
    });
    select_target({});
  };
  const auto save = [context, finish_preview_edit] {
    if (finish_preview_edit && !finish_preview_edit()) return;
    RunWorkbenchAction(context, [context]() -> Task<void> {
      co_await SaveWorkbenchDocument(context);
      context.Notify("工程已保存");
    }, "无法保存工程");
  };
  const auto create = [context, enter, transport, timeline_left, timeline_zoom, track_scroll, finish_preview_edit] {
    if (finish_preview_edit && !finish_preview_edit()) return;
    StartWorkbenchProject(context, [=] {
      enter(EditorTools::Main);
      transport.position = 0.0;
      transport.seek = 0.0;
      timeline_left = 0.0;
      timeline_zoom = 0.0;
      track_scroll = 0.0F;
    });
  };
  const auto utility = [&](ImageResource icon, const char* label, std::function<void()> action, bool enabled) {
    return WorkbenchTool(icon, label, theme, std::move(action), allowed && enabled)
        .With(Frame{.min_width = 60.0F, .min_height = 53.0F});
  };
  const auto open_project = [context, enter, transport, timeline_left, timeline_zoom, track_scroll, finish_preview_edit] {
    if (finish_preview_edit && !finish_preview_edit()) return;
    RunWorkbenchAction(context, [=]() -> Task<void> {
      const auto file = co_await PickWorkbenchFile(context, WorkbenchProjectFilter(), "Projects", "project.avkit");
      if (!file) co_return;
      auto opened = co_await RunWorker([file = *file, resources = context.Inputs()] { return OpenWorkbenchProject(file, resources); });
      if (const auto current = context.document.Get(); current && current->HasUnsavedChanges())
        co_await SaveWorkbenchDocument(context);
      context.document = std::move(opened);
      enter(EditorTools::Main);
      timeline_left = 0.0;
      timeline_zoom = 0.0;
      track_scroll = 0.0F;
      transport.position = 0.0;
      transport.seek = 0.0;
    });
  };
  const auto project_menu = [=] {
    sheets.Show([=](BottomSheetContext sheet) {
      return Column{
        Text("工程", TextRole::Title),
        WorkbenchControl(Button("新建工程").OnClick([=] { sheet.Dismiss(); create(); })
            .With(Enabled(HasWorkbenchMedia() && CanSelectWorkbenchVideo(context))), theme),
        WorkbenchControl(Button("打开工程").OnClick([=] { sheet.Dismiss(); open_project(); })
            .With(Enabled(context.picker->CanOpenFiles())), theme),
        WorkbenchControl(Button("保存工程").OnClick([=] { sheet.Dismiss(); save(); })
            .With(Enabled(document.has_value())), theme),
      }.With(Padding(16.0F), Spacing(8.0F), CrossAlign(CrossAxisAlignment::Stretch));
    });
  };
  const auto canvas_menu = [enter] { enter(EditorTools::Canvas); };
  const auto canvas_options = [&]() -> View {
    if (!project) return {};
    auto original = project->canvas_size;
    for (const auto& [key, asset] : project->Assets()) {
      const auto track = std::ranges::find_if(asset->tracks, [](const AssetTrack& item) { return item.display_size.has_value(); });
      if (track != asset->tracks.end()) { original = *track->display_size; break; }
    }
    const auto short_edge = std::clamp(std::min(original.width, original.height), 2U, 1080U) & ~1U;
    bool has_active_ratio = false;
    const auto choose = [&](ImageResource icon, const char* label, unsigned w, unsigned h) {
      const auto unit = double(short_edge) / std::min(w, h);
      const auto even = [unit](unsigned n) { return static_cast<unsigned>(std::clamp(std::round(n * unit / 2), 1.0, 4096.0)) * 2; };
      const PixelSize size{even(w), even(h)};
      const bool active = project->canvas_size == size && !std::exchange(has_active_ratio, true);
      return WorkbenchTool(icon, label, theme, [=] {
        edit([&](Project& value) {
          if (value.Snapshot()->canvas_size == size) return false;
          value.Edit([&](ProjectEdit& draft) { draft.SetCanvasSize(size); });
          return true;
        });
      }, allowed, true, active).With(Grow());
    };
    return Row{
      choose(app::images::icons_canvas, "原比例", original.width, original.height),
      choose(app::images::icons_portrait, "9:16", 9, 16),
      choose(app::images::icons_landscape, "16:9", 16, 9),
      choose(app::images::icons_square, "1:1", 1, 1),
    }.With(CrossAlign(CrossAxisAlignment::Center));
  };
  const auto show_library = [sheets, library] {
    sheets.Show([library] { return ScrollView(library).With(Frame{.max_height = 310.0F}); });
  };
  const auto can_pick = has_file_media && CanSelectWorkbenchVideo(context);
  const auto entry = [enter](EditorTools page) {
    return [enter, page] { enter(page); };
  };
  const auto canvas_action = [=](CanvasCorner corner) {
    const auto frame = presented.Get();
    const auto canvas_item = frame ? find_selected_canvas_item(frame->preview) : std::nullopt;
    if (!canvas_item) return;
    if (corner == CanvasCorner::Edit) {
      if (overlay_selection) adjust_overlay();
      else if (can_layout) layout();
      return;
    }
    if (corner == CanvasCorner::Delete) {
      if (overlay_selection) remove_overlay();
      else if (selection) {
        edit([&](Project& value) {
          value.Edit([&](ProjectEdit& draft) { draft.RemoveClip(selection->id); });
          return true;
        });
        select_target({});
      }
      return;
    }
    if (corner != CanvasCorner::Duplicate) return;
    const auto item = *canvas_item;
    const auto visible = item.Visible();
    const auto bounds = FrameFromArtwork(PlaceCanvasItem(visible, visible.x + 0.035F, visible.y + 0.035F), item.artwork);
    std::optional<EditTarget> duplicate;
    edit([&](Project& value) {
      value.Edit([&](ProjectEdit& draft) {
        if (overlay_selection) {
          auto params = *overlay_selection;
          PlaceOverlayAtBounds(params, bounds, project->canvas_size);
          if (const auto* pag = project->overlays.FindPag(*overlay_id)) {
            duplicate = EditTarget::ForOverlay(draft.AddOverlay(PagOverlayInstance{{}, params, pag->pag, pag->role}));
          } else if (const auto* image = project->overlays.FindImage(*overlay_id)) {
            duplicate = EditTarget::ForOverlay(draft.AddOverlay(ImageOverlayInstance{{}, params, image->image}));
          }
        } else if (selection) {
          const auto lane = draft.AddTrack(media::TrackKind::Video);
          const auto id = draft.InsertClip(lane, selection->placement);
          draft.SetLayout(id, bounds);
          draft.SetClipFill(id, true);
          draft.SetClipRotation(id, selection->rotation_degrees);
          draft.SetFaceBeauty(id, selection->beauty);
          if (selection->background) draft.SetBackground(id, selection->background);
          if (selection->source_crop) draft.SetSourceCrop(id, selection->source_crop);
          selection->stickers.ForEach([&](const auto& sticker) { draft.AddSticker(id, sticker); });
          duplicate = EditTarget::ForClip(id);
        }
      });
      return true;
    });
    if (duplicate) select_target(duplicate);
  };
  View dock;
  switch (panel.Get()) {
    case EditorPanel::None: break;
    case EditorPanel::Overlay: dock = overlay_editor(); break;
    case EditorPanel::Picture: dock = picture_editor(); break;
    case EditorPanel::Audio: dock = audio_editor(); break;
    case EditorPanel::Composition:
      if (composition) {
        std::vector<View> slots;
        const auto& scene = composition->scene;
        const auto root = scene.EntityKeys().front();
        for (const auto key : scene.EntityKeys(root)) {
          if (!scene.Find<PagInputSlot>(key)) continue;
          const auto* still = scene.Find<StillImageSource>(key);
          const auto asset = project->FindAsset(still ? still->resource : scene.Find<MediaSource>(key)->resource);
          const auto replace = [context, document = document->project, id = selection->id, key = std::string(key)] {
            SelectWorkbenchVisual(context, "替换 " + key, 1,
                [context, document, id, key](std::vector<File> files) -> Task<void> {
              if (files.empty()) co_return;
              auto asset = co_await RunWorker([file = files.front()] { return ReadWorkbenchVisual(file); });
              const auto track = std::ranges::find(asset.tracks, media::TrackKind::Video, &AssetTrack::kind);
              if (track == asset.tracks.end()) throw std::invalid_argument("所选素材没有可用的画面");
              const auto source_id = track->id;
              const auto range = track->presentation;
              auto next = context.document.Get();
              if (!next || next->project != document) co_return;
              next->revision = document->Edit([&](ProjectEdit& draft) {
                const auto resource = draft.Import(std::move(asset));
                draft.SetCompositionSlotSource(id, key, {resource, source_id, range});
              });
              context.document = std::move(next);
            });
          };
          slots.push_back(Row{
            Column{Text(std::string(key), TextRole::Label),
                   Text(asset->file.Name()).LineLimit(1).Overflow(TextOverflow::Ellipsis)
                       .With(Foreground(theme.colors.on_surface_variant))}.With(Spacing(3.0F), Grow()),
            WorkbenchControl(Button("替换").OnClick(replace).With(Enabled(allowed && CanSelectWorkbenchVideo(context))),
                             theme, WorkbenchActionTone::Surface, true),
          }.With(Spacing(8.0F), CrossAlign(CrossAxisAlignment::Center)));
        }
        dock = EditorDock(theme, Text("合成素材", TextRole::Title), close_panel,
            ScrollView(Column(std::move(slots)).With(Spacing(10.0F), CrossAlign(CrossAxisAlignment::Stretch)))
                .With(Frame{.max_height = 224.0F}));
      }
      break;
    case EditorPanel::Beauty:
      dock = beauty_editor();
      if (live_beauty) {
        panel_changed = beauty_draft.Get() != selection->beauty;
        finish_panel = finish_beauty;
      }
      break;
    case EditorPanel::Stickers:
      dock = EditorDock(theme, StickerCatalog([add_overlay](const WorkbenchSticker& sticker) {
        add_overlay(&sticker);
      }), close_panel);
      break;
    case EditorPanel::Transition:
      if (can_transition) {
        const auto current_transition = std::ranges::find(project->transitions, selection->id, &TransitionInstance::from);
        const auto* program = current_transition == project->transitions.end() ? nullptr
            : std::get_if<ProgramTransition>(&current_transition->spec.effect);
        std::vector<View> choices;
        choices.push_back(WorkbenchTool(app::images::icons_transition, "无", theme,
            [choose_transition] { choose_transition(std::nullopt); }, allowed, true,
            current_transition == project->transitions.end()).With(Grow()).Key("none"));
        for (const auto& choice : kWorkbenchTransitions) {
          const bool active = program && (program->script ? program->script->resource.key == choice.key
                                                          : !choice.script && program->effect.program.key == choice.program);
          choices.push_back(WorkbenchTool(choice.icon, choice.label, theme,
              [choose_transition, key = choice.key] { choose_transition(ResourceRef{key}); },
              allowed, true, active).With(Grow()).Key(choice.key));
        }
        dock = EditorDock(theme, Text("转场", TextRole::Title), close_panel,
            Row(std::move(choices)).With(Spacing(4.0F), CrossAlign(CrossAxisAlignment::Center)));
      }
      break;
  }
  const bool dock_open = bool(dock);
  const auto up = [current, dock_open, back, allowed, close_panel, select_target, enter, crop_page,
                   finish_panel, live_text, live_beauty, back_beauty, window_handle] {
    if (!allowed) return;
    if (crop_page.Get()) crop_page = std::nullopt;
    else if (live_text && window_handle.KeyboardBounds()) window_handle.HideKeyboard();
    else if (live_beauty) back_beauty();
    else if (finish_panel) finish_panel();
    else if (dock_open) close_panel();
    else if (current == EditorTools::Main) back();
    else if (current == EditorTools::Clip || current == EditorTools::Overlay) select_target({});
    else enter(EditorTools::Main);
  };
  std::function<View(const WorkbenchFrame&, bool)> canvas_controls;
  if (has_media) {
    const auto plate_icon = UseVectorImage(app::images::icons_corner_plate);
    const auto pressed_plate_icon = UseVectorImage(app::images::icons_corner_plate_pressed);
    const std::array action_icons{
        UseVectorImage(app::images::icons_corner_delete), UseVectorImage(app::images::icons_corner_edit),
        UseVectorImage(app::images::icons_corner_transform), UseVectorImage(app::images::icons_corner_duplicate)};
    canvas_controls = [=](const WorkbenchFrame& frame, bool current) {
      const auto project_canvas_size = frame.preview.project->canvas_size;
      const auto pressed = pressed_corner.Get();
      const auto item = find_selected_canvas_item(frame.preview);
      const auto guides = item && frame.drag && frame.drag->target == item->target && dragging.Get()
          ? frame.drag->guides : CanvasGuides{};
      return Canvas([=](PaintContext& paint, Size preview_view_size) {
        if (!item) return;
        const auto preview_content_rect = PreviewContentRect(preview_view_size, project_canvas_size);
        PaintCanvasGuides(paint, preview_view_size, preview_content_rect, *item, project_canvas_size, guides);
        PaintCanvasSelection(paint, preview_content_rect, *item, project_canvas_size, !dock_open, pressed, plate_icon,
                             pressed_plate_icon, action_icons);
      }).With(CanvasPointer{project_canvas_size, frame.preview, item, pressed_corner, select_target, change_canvas,
                            canvas_action, current},
              Enabled(allowed && !dock_open), Semantics{.label = "画布对象编辑区"});
    };
  }
  EditorMonitorViews monitor_views{std::move(canvas_controls), {}, {}};
  monitor_views.strip_preview = strip_preview;
  if ((live_beauty || live_text) && base == project) {
    if (const auto prepared = prepared_edit.Get()) monitor_views.prepared_preview = prepared->Snapshot();
  }
  monitor_views.finish_preview_edit = finish_preview_edit;
  if (live_beauty) monitor_views.back_label = "返回上一级";
  if (wide) {
    if (overlay_selection) {
      inspector = WorkbenchPanel(Column {
        Text(OverlayLabel(overlay_role), TextRole::Title),
        WorkbenchControl(Button("编辑属性").OnClick(adjust_overlay), theme),
        WorkbenchControl(Button("删除").OnClick(remove_overlay), theme),
      }.With(Spacing(8.0F), CrossAlign(CrossAxisAlignment::Stretch)), theme);
    }
    monitor_views.media = ScrollView(library).With(Frame{.width = 216.0F}, Background(theme.colors.surface_container_low),
                                                  CornerRadius(theme.shapes.medium), ClipChildren{});
    monitor_views.inspector = (dock_open ? std::move(dock) : View(ScrollView(std::move(inspector))))
        .With(Frame{.width = 288.0F}, Background(theme.colors.surface_container_low),
              CornerRadius(theme.shapes.medium), ClipChildren{});
  }
  const auto split_target = selection ? std::optional{EditTarget::ForClip(selection->id)}
      : overlay_selection ? std::optional{EditTarget::ForOverlay(*overlay_id)} : std::nullopt;
  auto split_at = media::MediaTimestamp{std::llround(position * 24), 24};
  if (selection && lanes.front().track && !beat_clips->empty() &&
      std::ranges::find(lanes.front().track->clips, selection->id, &TimelineClip::id) != lanes.front().track->clips.end()) {
    if (const auto beat = NearestBeat(*beat_clips, position, 0.070,
          [&](media::MediaTimestamp at) { return project->CanSplit(*split_target, at); })) split_at = *beat;
  }
  const bool can_split = project && split_target && project->CanSplit(*split_target, split_at);
  const auto split = [=] {
    if (!can_split) return;
    std::optional<EditTarget> right;
    edit([&](Project& value) {
      std::optional<EditTarget> result;
      value.Edit([&](ProjectEdit& draft) { result = draft.Split(*split_target, split_at); });
      right = result;
      return true;
    });
    if (right) {
      select_target(right);
      move_to(Seconds(split_at));
    }
  };
  const auto crop_size = project && selection && selected_kind == media::TrackKind::Video
      ? WorkbenchVideoSize(*project, *selection) : std::nullopt;
  const auto open_crop = [=] {
    if (!crop_size || !selection || !project || context.busy.Get()) return;
    try {
      const auto preview = project->ClipPreview(selection->id);
      const auto start = Seconds(selection->placement.timeline.start);
      const auto end = Seconds(selection->placement.timeline.end);
      crop_transport.position = position >= start && position < end ? position - start : 0.0;
      crop_transport.seek = std::nullopt;
      crop_transport.scrubbing = false;
      const auto asset = project->FindAsset(selection->placement.source.asset);
      close_panel();
      crop_draft = selection->source_crop.value_or(SourceCrop{});
      crop_page = CropPage{selection->id, preview, {float(crop_size->width), float(crop_size->height)},
                           selection->source_crop, asset && asset->still_image};
    } catch (const std::exception& error) {
      context.ReportError("无法打开裁剪", error.what());
    }
  };
  monitor_views.crop = crop_page.Get();
  monitor_views.crop_draft = crop_draft;
  const auto destination = exit_target.Get();
  const bool cropping = monitor_views.crop.has_value();
  if (const auto& page = monitor_views.crop) {
    const auto initial = page->initial.value_or(SourceCrop{});
    const auto apply_crop = [edit, crop_page, clip = page->clip, initial](std::optional<SourceCrop> crop) {
      if (crop.value_or(SourceCrop{}) != initial && !edit([&](Project& value) {
            value.Edit([&](ProjectEdit& draft) { draft.SetSourceCrop(clip, crop); });
            return true;
          })) return false;
      crop_page = std::nullopt;
      return true;
    };
    monitor_views.commit_crop = apply_crop;
    monitor_views.cancel_crop = [crop_page] { crop_page = std::nullopt; };
    if (destination) {
      const auto draft = crop_draft.Get();
      panel_changed = draft != initial;
      finish_panel = [apply_crop, draft] { return apply_crop(draft == SourceCrop{} ? std::nullopt : std::optional{draft}); };
    }
  }
  const auto stay = [exit_target] { exit_target = std::nullopt; };
  const auto leave = [show_page, destination, stay] {
    stay();
    show_page(*destination);
  };
  const bool confirm_exit = document && (document->HasUnsavedChanges() || panel_changed);
  const bool showing_error = context.error.Get().has_value();
  Lifecycle([destination, confirm_exit, allowed, showing_error, leave] {
    if (destination && !confirm_exit && allowed && !showing_error) leave();
  }, destination, confirm_exit, allowed, showing_error);
  const auto with_navigation = [&](View view) {
    view = std::move(view).On<ViewEvents::BackRequested>(up);
    if (!destination || !confirm_exit || showing_error) return view;
    const auto save_and_leave = [=] {
      if (!exit_target.Get() || context.busy.Get()) return;
      stay();
      if (panel_changed && (!finish_panel || !finish_panel())) {
        context.ReportError("无法保存工程", "请检查当前编辑面板中的输入。");
        return;
      }
      RunWorkbenchAction(context, [context, leave]() -> Task<void> {
        co_await SaveWorkbenchDocument(context);
        leave();
      }, "无法保存工程");
    };
    const auto discard_and_leave = [=] {
      if (!exit_target.Get() || context.busy.Get()) return;
      stay();
      const auto current = context.document.Get();
      if (!current || !current->file) {
        context.document = std::nullopt;
        leave();
        return;
      }
      if (!current->HasUnsavedChanges()) {
        leave();
        return;
      }
      RunWorkbenchAction(context, [context, leave, file = *current->file]() -> Task<void> {
        context.document = co_await RunWorker([file, resources = context.Inputs()] {
          return OpenWorkbenchProject(file, resources);
        });
        leave();
      }, "无法恢复已保存的工程");
    };
    return std::move(view).With(Dialog{.visible = true,
        .content = [theme, saved_before = document->file.has_value(), stay, discard_and_leave, save_and_leave] {
          return EditorExitDialog(theme, saved_before, stay, discard_and_leave, save_and_leave);
        }, .dismiss_on_cancel = true, .on_dismiss_request = stay});
  };
  auto monitor = EditorMonitor(context, project, cropping ? crop_transport : transport, wide,
                               [back, live_beauty, back_beauty] {
                                 if (live_beauty) back_beauty();
                                 else back();
                               }, project_menu,
                               std::move(monitor_views), presented, preview_drag);
  if (wide) {
    if (cropping) return with_navigation(Column{std::move(monitor).With(Grow())}
        .With(Background(theme.colors.surface), CrossAlign(CrossAxisAlignment::Stretch)));
    auto controls = current == EditorTools::Canvas ? View(Row{
      WorkbenchBack("返回上一级", theme, up, allowed), canvas_options().With(Grow()),
    }.With(Frame{.width = 344.0F}, CrossAlign(CrossAxisAlignment::Center))) : View(Row{
      tools("添加文字", add_text, has_media),
      tools("导入 SRT", import_captions, has_media && context.picker->CanOpenFiles()),
      tools("贴纸", sticker_catalog, has_media),
      split_target ? tools("分割", split, can_split) : View{},
      crop_size ? tools("裁剪", open_crop, true) : View{},
      can_adjust_beauty ? tools("美颜", adjust_beauty, allowed) : View{},
      tools("画布", canvas_menu, has_media),
    }.With(Spacing(4.0F), CrossAlign(CrossAxisAlignment::Center)));
    return with_navigation(Column {
      std::move(monitor).With(Grow()),
      Canvas([ink = theme.colors.on_surface_variant](PaintContext& paint, Size size) {
        paint.DrawRect({(size.width - 34.0F) / 2, 4.0F, 34.0F, 2.0F}, ink, CornerRadii{1.0F});
      }).With(Frame{.height = 10.0F}, PointerCursor(PointerCursorKind::ResizeVertical),
              TimelineResize{desktop_tracks, auxiliary_visible}),
      Divider(),
      Row{Text("时间线", TextRole::Label), Spacer(), std::move(controls)}
          .With(Frame{.height = 46.0F}, Padding(EdgeInsets::Symmetric(14.0F, 0.0F)),
                CrossAlign(CrossAxisAlignment::Center), Enabled(!dock_open)),
      std::move(timeline_panel).With(Enabled(!dock_open)),
    }.With(Background(theme.colors.surface), CrossAlign(CrossAxisAlignment::Stretch)));
  }
  std::vector<View> actions;
  switch (current) {
    case EditorTools::Main:
      actions.push_back(utility(app::images::icons_video, "素材", entry(EditorTools::Media), can_pick));
      actions.push_back(utility(app::images::icons_audio, "音频", entry(EditorTools::Audio), has_media && can_pick));
      actions.push_back(utility(app::images::icons_captions, "文字", entry(EditorTools::Captions), has_media));
      actions.push_back(utility(app::images::icons_sticker, "贴纸", entry(EditorTools::Stickers), has_media));
      actions.push_back(utility(app::images::icons_layout, "画中画", entry(EditorTools::PictureInPicture), has_media));
      actions.push_back(utility(app::images::icons_canvas, "画布", canvas_menu, has_media));
      break;
    case EditorTools::Clip:
      actions.push_back(utility(app::images::icons_split, "分割", split, can_split));
      if (composition) actions.push_back(utility(app::images::icons_video, "合成素材", open_composition, allowed));
      if (can_transition)
        actions.push_back(utility(app::images::icons_transition, "转场", [panel] { panel = EditorPanel::Transition; }, true));
      if (crop_size) actions.push_back(utility(app::images::icons_crop, "裁剪", open_crop, true));
      actions.push_back(utility(app::images::icons_reverse, selection->placement.source.reverse ? "正放" : "倒放", reverse, true));
      if (selected_kind == media::TrackKind::Video)
        actions.push_back(utility(app::images::icons_layout, "画面", layout, can_layout));
      if (can_adjust_beauty)
        actions.push_back(utility(app::images::icons_beauty, "美颜", adjust_beauty, allowed));
      if (selected_beat_source)
        actions.push_back(utility(app::images::icons_beats, beats_label, toggle_beats, allowed));
      if (audio_clip) actions.push_back(utility(app::images::icons_audio, linked ? "原声" : "音量", adjust_audio, true));
      break;
    case EditorTools::Media:
      actions.push_back(utility(app::images::icons_add, "导入主轨", add_movie, can_pick));
      if (project && !project->Assets().empty())
        actions.push_back(utility(app::images::icons_video, "素材库", show_library, true));
      break;
    case EditorTools::Audio:
      actions.push_back(utility(app::images::icons_add, "添加音乐", add_music, context.picker->CanOpenFiles()));
      actions.push_back(utility(app::images::icons_audio, "从视频提取音频", add_audio, can_pick));
      break;
    case EditorTools::Captions:
      actions.push_back(utility(app::images::icons_captions, "添加文字", add_text, has_media));
      actions.push_back(utility(app::images::icons_captions, "导入 SRT", import_captions, context.picker->CanOpenFiles()));
      break;
    case EditorTools::Stickers:
      actions.push_back(utility(app::images::icons_sticker, "添加贴纸", sticker_catalog, has_media));
      break;
    case EditorTools::PictureInPicture:
      actions.push_back(utility(app::images::icons_add, "添加画中画", add_inset, has_media && can_pick));
      break;
    case EditorTools::Overlay:
      actions.push_back(utility(app::images::icons_split, "分割", split, can_split));
      actions.push_back(utility(app::images::icons_duplicate, "复制", [canvas_action] {
        canvas_action(CanvasCorner::Duplicate);
      }, overlay_selection.has_value()));
      actions.push_back(utility(app::images::icons_captions, "编辑", adjust_overlay, true));
      actions.push_back(utility(app::images::icons_delete, "删除", remove_overlay, true));
      break;
    case EditorTools::Canvas: break;
  }
  View tool_actions;
  if (current == EditorTools::Canvas) {
    tool_actions = canvas_options();
  } else {
    tool_actions = ScrollView(Row(std::move(actions)).With(Spacing(2.0F), CrossAlign(CrossAxisAlignment::Center)))
        .ScrollAxis(Axis::Horizontal).Key(std::to_string(static_cast<int>(current)));
  }
  auto bottom = Column {
    timeline_panel,
    EditorToolbar(tool_actions, current != EditorTools::Main ? WorkbenchBack("返回上一级", theme, up, allowed) : View{}),
  }.With(CrossAlign(CrossAxisAlignment::Stretch), Enabled(!dock_open), Semantics{.hidden = dock_open});
  return with_navigation(Stack{
    Column{
      std::move(monitor).With(Grow()),
      cropping ? View{} : std::move(bottom).With(
          Frame{.height = pinned_height + auxiliary_visible + kEditorToolbarHeight}, ClipChildren{}),
    }.With(Background(theme.colors.surface), CrossAlign(CrossAxisAlignment::Stretch)),
    dock_open && !cropping ? View(Stack{
      std::move(dock).With(Frame{.min_height = kEditorToolbarHeight}, AvoidKeyboard{}),
    }.With(Align(HorizontalAlignment::Stretch, VerticalAlignment::End))) : View{},
  }.With(Align(HorizontalAlignment::Stretch, VerticalAlignment::Stretch)));
}

} // namespace avkit_preview
