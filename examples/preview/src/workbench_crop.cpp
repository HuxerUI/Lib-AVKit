#include "workbench_media.h"

#include "app_resources.h"
#include <huxerui/haptics.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <numbers>

namespace avkit_preview {
namespace {

using namespace huxerui;
using avkit::EditTarget;
using avkit::PreviewFrame;
using avkit::SourceCrop;
using avkit::TimeRange;

constexpr Rect kSourceRect{0, 0, 1, 1};
constexpr float kCropHandleHitRadius = 22.0F;
constexpr float kCropEdgeInset = 12.0F;

enum class CropRatio { Free, Original, Square, FourThree, SixteenNine, NineSixteen };

constexpr std::array kRatios{
    std::pair{CropRatio::Free, "自由"}, std::pair{CropRatio::Original, "原始"}, std::pair{CropRatio::Square, "1:1"},
    std::pair{CropRatio::FourThree, "4:3"}, std::pair{CropRatio::SixteenNine, "16:9"}, std::pair{CropRatio::NineSixteen, "9:16"},
};

float Aspect(CropRatio ratio, Size source, float quarter_turn) {
  switch (ratio) {
    case CropRatio::Free: return 0;
    case CropRatio::Original:
      return std::abs(std::remainder(quarter_turn, 180.0F)) > 1 ? source.height / source.width : source.width / source.height;
    case CropRatio::Square: return 1;
    case CropRatio::FourThree: return 4.0F / 3;
    case CropRatio::SixteenNine: return 16.0F / 9;
    case CropRatio::NineSixteen: return 9.0F / 16;
  }
  return 0;
}

Point Center(Rect rect) { return {rect.x + rect.width / 2, rect.y + rect.height / 2}; }

Rect RectAt(Point center, float width, float height) {
  return {center.x - width / 2, center.y - height / 2, width, height};
}

std::array<Point, 4> Corners(Rect rect) {
  return {{{rect.x, rect.y}, {rect.x + rect.width, rect.y},
           {rect.x, rect.y + rect.height}, {rect.x + rect.width, rect.y + rect.height}}};
}

Rect Interpolate(Rect a, Rect b, float t) {
  return {std::lerp(a.x, b.x, t), std::lerp(a.y, b.y, t),
          std::lerp(a.width, b.width, t), std::lerp(a.height, b.height, t)};
}

Rect ToView(Rect crop, Rect viewport) {
  return {viewport.x + crop.x * viewport.width, viewport.y + crop.y * viewport.height,
          crop.width * viewport.width, crop.height * viewport.height};
}

Rect ToSource(Rect box, Rect viewport) {
  return {(box.x - viewport.x) / viewport.width, (box.y - viewport.y) / viewport.height,
          box.width / viewport.width, box.height / viewport.height};
}

bool ValidCrop(SourceCrop crop, Size source) {
  if (crop.area.x < 0 || crop.area.y < 0 || crop.area.IsEmpty() ||
      crop.area.x + crop.area.width > 1 || crop.area.y + crop.area.height > 1) return false;
  const auto mapping = crop.DrawToSource(source);
  return std::ranges::all_of(Corners(kSourceRect), [&](Point point) {
    const auto uv = mapping.Apply(point);
    return uv.x >= -0.00004F && uv.x <= 1.00004F && uv.y >= -0.00004F && uv.y <= 1.00004F;
  });
}

Rect LimitCrop(SourceCrop crop, Size source, Rect desired) {
  const auto original = crop.area;
  crop.area = desired;
  if (ValidCrop(crop, source)) return desired;
  float low = 0;
  float high = 1;
  for (int update = 0; update < 18; ++update) {
    const auto t = (low + high) / 2;
    crop.area = Interpolate(original, desired, t);
    if (ValidCrop(crop, source)) low = t;
    else high = t;
  }
  return Interpolate(original, desired, low);
}

Rect LimitCropPosition(SourceCrop crop, Size source, Rect desired) {
  const auto aperture = crop.area;
  crop.area = kSourceRect;
  crop.mirrored = false;
  const auto to_source = crop.DrawToSource(source);
  const auto center = to_source.Apply(Center(desired));
  // The rotated aperture can slide along either source edge independently.
  const auto half_width = std::min(.5F,
      (std::abs(to_source.m11) * aperture.width + std::abs(to_source.m21) * aperture.height) / 2);
  const auto half_height = std::min(.5F,
      (std::abs(to_source.m12) * aperture.width + std::abs(to_source.m22) * aperture.height) / 2);
  const auto limited = to_source.Inverse({std::clamp(center.x, half_width, 1 - half_width),
                                          std::clamp(center.y, half_height, 1 - half_height)}).value();
  return {std::clamp(limited.x - aperture.width / 2, 0.0F, 1 - aperture.width),
          std::clamp(limited.y - aperture.height / 2, 0.0F, 1 - aperture.height), aperture.width, aperture.height};
}

SourceCrop ChangeAperture(SourceCrop crop, Size source, float rotation, float aspect, bool quarter_turn) {
  auto entire = crop;
  entire.area = kSourceRect;
  entire.mirrored = false;
  const auto original_extent = entire.RotatedSize(source);
  const auto center_in_source = entire.DrawToSource(source).Apply(Center(crop.area));
  entire.rotation_degrees = rotation;
  const auto center = entire.DrawToSource(source).Inverse(center_in_source).value();
  const auto extent = entire.RotatedSize(source);
  auto width = crop.area.width * original_extent.width;
  auto height = crop.area.height * original_extent.height;
  if (quarter_turn) std::swap(width, height);
  if (aspect > 0) {
    width = std::sqrt(width * height * aspect);
    height = width / aspect;
  }
  crop.rotation_degrees = rotation;
  const auto aperture = RectAt(center, width / extent.width, height / extent.height);
  if (rotation == 0 && aperture.width >= .99999F && aperture.height >= .99999F &&
      std::abs(center.x - .5F) < .00001F && std::abs(center.y - .5F) < .00001F) {
    crop.area = kSourceRect;
    return crop;
  }
  // Keep the same subject under the center of the frame as the bounds change.
  crop.area = RectAt(center, .000001F, .000001F);
  crop.area = LimitCrop(crop, source, aperture);
  return crop;
}

Rect FrameAperture(Size available, Size extent, Rect crop, bool focus) {
  const auto width = std::max(1.0F, available.width - (focus ? 44 : 2 * kCropEdgeInset));
  const auto height = std::max(1.0F, available.height - (focus ? 42 : 2 * kCropEdgeInset));
  const auto full = std::min(width / extent.width, height / extent.height);
  const auto scale = focus ? std::min({width / (extent.width * crop.width), height / (extent.height * crop.height),
                                       full * 4}) : full;
  const auto center = focus ? Center(crop) : Point{.5F, .5F};
  return {available.width / 2 - center.x * extent.width * scale, available.height / 2 - center.y * extent.height * scale,
          extent.width * scale, extent.height * scale};
}

float CornerTravel(float drag, float pointer_room, float source_room) {
  const auto available = std::max(1.0F, pointer_room - kCropEdgeInset);
  if (drag <= 0 || source_room <= available) return drag;
  const auto progress = std::min(1.0F, drag / available);
  // Let the viewport edge reach the rest of the source while retaining fine control near the handle.
  return drag + (source_room - available) * progress * progress;
}

struct CropPreview {
  class Extension;
  Size source;
  SourceCrop crop;
  float ratio;
  std::optional<PreviewFrame> frame;
  avkit::ClipId clip;
  std::function<void(SourceCrop)> change;
  std::function<void()> pause;
};

class CropPreview::Extension final : public NodeExtension {
public:
  Extension(ViewNode&, const CropPreview& value) : config_(value) {}

  void Update(ViewNode&, const CropPreview& value) {
    if (config_.crop != value.crop && !first_) {
      animation_.Set(1);
      viewport_ = FrameAperture(size_, value.crop.RotatedSize(value.source), value.crop.area, value.crop.area != kSourceRect);
    }
    config_ = value;
    InvalidatePaint();
  }

  PaintInvalidation PrepareGeometry(ViewNode& node, TextMeasurer&) override {
    const Size size{node.Bounds().width, node.Bounds().height};
    if (size == size_) return PaintInvalidation::None;
    size_ = size;
    viewport_ = FrameAperture(size_, Extent(), config_.crop.area, config_.crop.area != kSourceRect);
    animation_.Set(1);
    return PaintInvalidation::Foreground;
  }

  FrameResult OnFrame(ViewNode&, const FrameInfo& frame) override {
    const auto result = animation_.Advance(frame);
    if (result.changed) {
      viewport_ = Interpolate(animation_start_, animation_end_, animation_.Value());
      InvalidatePaint();
    }
    return {.needs_frame = result.needs_frame, .wake_after = result.wake_after};
  }

  bool HitTest(ViewNode&, Point point) const override {
    return config_.frame && !viewport_.IsEmpty() && Rect{0, 0, size_.width, size_.height}.Contains(point);
  }

  PointerResult OnPointer(ViewNode&, const PointerEvent& event) override {
    if (event.type == PointerEventType::Down) {
      if (event.changed_button == PointerButton::Secondary) return PointerResult::Ignored;
      if (!first_) {
        animation_.Set(1);
        first_ = event.pointer_id;
        first_point_ = event.position;
        original_crop_ = config_.crop;
        original_viewport_ = viewport_;
        const auto handles = Corners(ToView(config_.crop.area, viewport_));
        auto nearest = kCropHandleHitRadius;
        for (std::size_t i = 0; i < handles.size(); ++i) {
          const auto distance = std::hypot(handles[i].x - first_point_.x, handles[i].y - first_point_.y);
          if (distance >= nearest) continue;
          nearest = distance;
          corner_ = static_cast<int>(i);
        }
        Rebase();
        config_.pause();
      } else if (!second_ && corner_ < 0 && event.device_kind == PointerDeviceKind::Touch) {
        second_ = event.pointer_id;
        second_point_ = event.position;
        Rebase();
      } else return PointerResult::Ignored;
      InvalidatePaint();
      return PointerResult::Capture;
    }
    if (!first_ || (first_ != event.pointer_id && second_ != event.pointer_id)) return PointerResult::Ignored;
    if (event.type == PointerEventType::Move) {
      if (corner_ >= 0 && viewport_.width < base_viewport_.width) {
        const auto dx = event.position.x - first_point_.x;
        const auto dy = event.position.y - first_point_.y;
        const bool moving_inward = ((corner_ & 1) ? dx < 0 : dx > 0) || ((corner_ & 2) ? dy < 0 : dy > 0);
        // Continue from the visible geometry when the finger reverses after zooming out.
        if (moving_inward) Rebase();
      }
      (first_ == event.pointer_id ? first_point_ : second_point_) = event.position;
      Move();
    } else if (event.type == PointerEventType::Cancel) {
      Apply(original_crop_.area);
      viewport_ = original_viewport_;
      Clear();
    } else if (event.type == PointerEventType::Up) {
      if (second_) {
        if (first_ == event.pointer_id) {
          first_ = second_;
          first_point_ = second_point_;
        }
        second_.reset();
        Rebase();
      } else {
        if (corner_ >= 0 && (config_.crop.area != original_crop_.area || viewport_ != original_viewport_)) {
          animation_start_ = viewport_;
          animation_end_ = FrameAperture(size_, Extent(), config_.crop.area, config_.crop.area != kSourceRect);
          animation_.Set(0);
          animation_.AnimateTo(1, TweenSpec{.duration = .20, .easing = Easing::EaseOut});
        }
        Clear();
      }
    }
    InvalidatePaint();
    return PointerResult::Handled;
  }

  void PaintAboveContent(const ViewNode&, PaintContext& paint) const override {
    if (!config_.frame || size_.width <= 0 || size_.height <= 0 || viewport_.IsEmpty()) return;
    const auto& frame = *config_.frame;
    const auto layout = frame.FindLayout(EditTarget::ForClip(config_.clip));
    if (!layout || !frame.texture) return;
    const auto first = layout->transform.Apply({0, 0});
    const auto last = layout->transform.Apply({1, 1});
    const auto intrinsic = frame.texture->IntrinsicSize();
    const auto left = std::clamp(first.x * intrinsic.width, 0.0F, intrinsic.width);
    const auto top = std::clamp(first.y * intrinsic.height, 0.0F, intrinsic.height);
    const Rect sample{left, top, std::clamp(last.x * intrinsic.width, left, intrinsic.width) - left,
                      std::clamp(last.y * intrinsic.height, top, intrinsic.height) - top};
    const auto box = ToView(config_.crop.area, viewport_);
    const auto extent = Extent();
    const auto center = Center(viewport_);
    const auto angle = config_.crop.rotation_degrees * std::numbers::pi_v<float> / 180;
    const auto c = std::cos(angle), s = std::sin(angle);
    const auto mirror = config_.crop.mirrored ? -1.0F : 1.0F;
    const auto reflected_center = Center(box).x * (1 - mirror) + center.x * mirror;
    paint.PushTransform(huxerui::Transform2D{
        mirror * c, s, -mirror * s, c, reflected_center - mirror * (c * center.x - s * center.y),
        center.y - s * center.x - c * center.y});
    paint.DrawImageRect(frame.texture, sample, RectAt(center, viewport_.width * config_.source.width / extent.width,
                                                      viewport_.height * config_.source.height / extent.height));
    paint.PopTransform();

    const auto shade = [&](Rect rect) {
      if (!rect.IsEmpty()) paint.DrawRect(rect, Color::Rgb(0, 0, 0, .58F));
    };
    const auto x0 = std::clamp(box.x, 0.0F, size_.width), x1 = std::clamp(box.x + box.width, x0, size_.width);
    const auto y0 = std::clamp(box.y, 0.0F, size_.height), y1 = std::clamp(box.y + box.height, y0, size_.height);
    shade({0, 0, size_.width, y0});
    shade({0, y1, size_.width, size_.height - y1});
    shade({0, y0, x0, y1 - y0});
    shade({x1, y0, size_.width - x1, y1 - y0});
    const auto line = [&](Point from, Point to, float width, Color color) {
      paint.DrawLine(from, to, color, StrokeStyle{.width = width});
    };
    for (int i : {1, 2}) {
      const auto ink = Color::Rgb(255, 255, 255, first_ ? .55F : .28F);
      const auto x = box.x + box.width * i / 3;
      const auto y = box.y + box.height * i / 3;
      line({x, box.y}, {x, box.y + box.height}, 1, ink);
      line({box.x, y}, {box.x + box.width, y}, 1, ink);
    }
    paint.DrawBorder(box, Color::Rgb(255, 255, 255, .8F), StrokeStyle{.width = 1});
    const auto handles = Corners(box);
    for (std::size_t i = 0; i < handles.size(); ++i) {
      const auto p = handles[i];
      const auto length = std::min({14.0F, box.width / 3, box.height / 3});
      const Point horizontal{p.x + (i % 2 ? -length : length), p.y};
      const Point vertical{p.x, p.y + (i >= 2 ? -length : length)};
      paint.StrokePath(Path{}.MoveTo(horizontal).LineTo(p).LineTo(vertical),
                       Color::White(), StrokeStyle{.width = 2.5F, .join = StrokeJoin::Miter});
    }
  }

private:
  Size Extent() const { return config_.crop.RotatedSize(config_.source); }

  Point CenterOfPointers() const {
    return second_ ? Point{(first_point_.x + second_point_.x) / 2, (first_point_.y + second_point_.y) / 2} : first_point_;
  }

  float Span() const { return std::hypot(first_point_.x - second_point_.x, first_point_.y - second_point_.y); }

  void Rebase() {
    base_viewport_ = viewport_;
    base_area_ = config_.crop.area;
    origin_ = CenterOfPointers();
    span_ = second_ ? std::max(1.0F, Span()) : 1.0F;
  }

  void Apply(Rect area) {
    if (area == config_.crop.area) return;
    config_.crop.area = area;
    config_.change(config_.crop);
  }

  void Move() {
    const auto base_box = ToView(base_area_, base_viewport_);
    const auto at = CenterOfPointers();
    auto base = config_.crop;
    base.area = base_area_;
    if (corner_ >= 0) {
      const bool east = corner_ & 1, south = corner_ & 2;
      const Point anchor{east ? base_area_.x : base_area_.x + base_area_.width,
                         south ? base_area_.y : base_area_.y + base_area_.height};
      const auto step_x = CornerTravel((at.x - origin_.x) * (east ? 1 : -1), east ? size_.width - origin_.x : origin_.x,
          (east ? 1 - base_area_.x - base_area_.width : base_area_.x) * base_viewport_.width);
      const auto step_y = CornerTravel((at.y - origin_.y) * (south ? 1 : -1), south ? size_.height - origin_.y : origin_.y,
          (south ? 1 - base_area_.y - base_area_.height : base_area_.y) * base_viewport_.height);
      const auto minimum = std::min({42.0F, base_box.width, base_box.height});
      auto width = std::max(minimum, base_box.width + step_x);
      auto height = std::max(minimum, base_box.height + step_y);
      if (const auto ratio = config_.ratio; ratio > 0) {
        const auto horizontal = step_x / ratio;
        // Follow the dominant axis when both axes agree, and blend opposing motion continuously.
        const auto change = horizontal > 0 && step_y > 0 ? std::max(horizontal, step_y) :
                            horizontal < 0 && step_y < 0 ? std::min(horizontal, step_y) : horizontal + step_y;
        height = std::max({base_box.height + change, minimum, minimum / ratio});
        width = height * ratio;
      }
      width /= base_viewport_.width;
      height /= base_viewport_.height;
      if (config_.ratio == 0) {
        width = std::min(width, east ? 1 - anchor.x : anchor.x);
        height = std::min(height, south ? 1 - anchor.y : anchor.y);
      }
      const auto area = LimitCrop(base, config_.source,
          {east ? anchor.x : anchor.x - width, south ? anchor.y : anchor.y - height, width, height});
      const Point pivot{base_viewport_.x + anchor.x * base_viewport_.width,
                        base_viewport_.y + anchor.y * base_viewport_.height};
      const auto room_x = std::max(1.0F, (east ? size_.width - pivot.x : pivot.x) - kCropEdgeInset);
      const auto room_y = std::max(1.0F, (south ? size_.height - pivot.y : pivot.y) - kCropEdgeInset);
      const auto scale = std::min({viewport_.width / base_viewport_.width, room_x / (area.width * base_viewport_.width),
                                  room_y / (area.height * base_viewport_.height)});
      viewport_ = {pivot.x + (base_viewport_.x - pivot.x) * scale, pivot.y + (base_viewport_.y - pivot.y) * scale,
                   base_viewport_.width * scale, base_viewport_.height * scale};
      Apply(area);
      return;
    }

    const auto scale = second_ ? std::clamp(Span() / span_, .125F, 8.0F) : 1.0F;
    const auto source_x = [&](float x) { return base.mirrored ? 2 * Center(base_box).x - x : x; };
    const Rect requested{source_x(at.x) + (base_viewport_.x - source_x(origin_.x)) * scale,
                         at.y + (base_viewport_.y - origin_.y) * scale,
                         base_viewport_.width * scale, base_viewport_.height * scale};
    const auto desired = ToSource(base_box, requested);
    const auto crop = second_ ? LimitCrop(base, config_.source, desired) : LimitCropPosition(base, config_.source, desired);
    viewport_ = {base_box.x - crop.x * base_box.width / crop.width, base_box.y - crop.y * base_box.height / crop.height,
                 base_box.width / crop.width, base_box.height / crop.height};
    Apply(crop);
    if (!second_) Rebase();
  }

  void Clear() {
    first_.reset();
    second_.reset();
    corner_ = -1;
  }

  CropPreview config_;
  Size size_{};
  Rect viewport_{}, base_viewport_{}, base_area_{}, original_viewport_{}, animation_start_{}, animation_end_{};
  SourceCrop original_crop_;
  std::optional<std::int64_t> first_, second_;
  Point first_point_{}, second_point_{}, origin_{};
  float span_{};
  int corner_{-1};
  MotionController animation_{1};
};

struct CropScrub {
  class Extension;
  std::function<void()> begin;
  std::function<void(float)> move;
  std::function<void(bool)> end;
  bool relative;
};

class CropScrub::Extension final : public NodeExtension {
public:
  Extension(ViewNode&, const CropScrub& value) : config_(value) {}

  void Update(ViewNode&, const CropScrub& value) { config_ = value; }

  bool HitTest(ViewNode& node, Point point) const override {
    return Rect{0, 0, node.Bounds().width, node.Bounds().height}.Contains(point);
  }

  PointerResult OnPointer(ViewNode& node, const PointerEvent& event) override {
    const auto current = event.position.x;
    const auto update = [&] {
      config_.move(config_.relative ? (start_ - current) / 5.0F :
                                     std::clamp(current / std::max(1.0F, node.Bounds().width), 0.0F, 1.0F));
    };
    if (event.type == PointerEventType::Down) {
      if (id_ || event.changed_button == PointerButton::Secondary) return PointerResult::Ignored;
      id_ = event.pointer_id;
      start_ = current;
      config_.begin();
      if (!config_.relative) update();
      return PointerResult::Capture;
    }
    if (id_ != event.pointer_id) return PointerResult::Ignored;
    if (event.type == PointerEventType::Move || event.type == PointerEventType::Up) update();
    if (event.type == PointerEventType::Up || event.type == PointerEventType::Cancel) {
      id_.reset();
      config_.end(event.type == PointerEventType::Cancel);
    }
    return PointerResult::Handled;
  }

private:
  CropScrub config_;
  std::optional<std::int64_t> id_;
  float start_{};
};

double Seconds(media::MediaTimestamp value) { return double(value.ticks) / value.timescale; }

} // namespace

[[huxerui::composable]]
View WorkbenchCropEditor(const CropPage& page, State<SourceCrop> draft, EditorTransport transport, std::optional<PreviewFrame> frame,
    const avkit::TimelinePreviewStatus& status, bool wide, std::shared_ptr<avkit::TimelinePreviewSession> preview,
    std::function<void()> toggle_play, std::function<void()> pause,
    std::function<void(std::optional<SourceCrop>)> commit, std::function<void()> cancel) {
  const auto& theme = UseTheme();
  const auto initial = page.initial.value_or(SourceCrop{});
  const auto ratio_mode = UseState(CropRatio::Free);
  const auto straighten = UseState(std::remainder(initial.rotation_degrees, 90.0F));
  const auto quarter = UseState(initial.rotation_degrees - straighten.Get());
  const auto ruler_start = UseState(std::pair{initial, straighten.Get()});
  const auto crop = draft.Get();
  const auto ratio = Aspect(ratio_mode.Get(), page.source_size, quarter.Get());
  const auto range = page.preview->Range();
  const auto duration = Seconds(range.end);
  const auto position = std::clamp(transport.position.Get(), 0.0, duration);
  const auto step = std::max<std::int64_t>(1, std::llround(duration * kStripClock / 9));
  const auto thumbnails = UseEditorStrip(page.still_image ? nullptr : page.preview, {range, {step, kStripClock}, {}},
                                         std::move(preview));
  auto stage = Stack{
    Spacer().With(Grow(), CropPreview{page.source_size, crop, ratio, frame, page.clip,
        [draft](SourceCrop next) { draft = next; }, pause}, Semantics{.label = "裁剪取景区"}),
    frame ? View{} : View(Column{
      status.error.empty() ? View(ProgressCircle().With(Frame{.width = 22.0F, .height = 22.0F})) : View{},
      Text(status.error.empty() ? "正在准备素材…" : "预览不可用", TextRole::Label)
          .With(Foreground(theme.colors.on_surface_variant)),
    }.With(Spacing(8.0F), MainAlign(MainAxisAlignment::Center), CrossAlign(CrossAxisAlignment::Center))),
  }.With(Grow(), Frame{.min_height = 124.0F}, Align(HorizontalAlignment::Stretch, VerticalAlignment::Stretch),
         Background(theme.colors.background), ClipChildren{});

  const auto angle = straighten.Get();
  const auto seek = [transport, duration](float fraction) {
    const auto time = std::min(duration * fraction, std::max(0.0, duration - 1.0 / 48));
    transport.position = time;
    transport.seek = time;
  };
  const auto playhead = position / duration;
  auto strip = Canvas([thumbnails, duration, playhead, colors = theme.colors](PaintContext& paint, Size size) {
    paint.DrawRect({0, 0, size.width, size.height}, colors.surface_container_high);
    if (thumbnails) {
      const avkit::Thumbnail* fallback = nullptr;
      for (const auto& cell : thumbnails->thumbnails) {
        if (!fallback && cell.thumbnail) fallback = &*cell.thumbnail;
      }
      for (const auto& cell : thumbnails->thumbnails) {
        const auto* picture = cell.thumbnail ? &*cell.thumbnail : fallback;
        if (!picture) continue;
        const auto left = float(Seconds(cell.project.start) / duration * size.width);
        const auto right = float(Seconds(cell.project.end) / duration * size.width);
        if (right <= left || !picture->size.width || !picture->size.height) continue;
        const Rect bounds{left, 0, right - left, size.height};
        const auto scale = std::max(bounds.width / picture->size.width, bounds.height / picture->size.height);
        paint.PushClip(bounds);
        DrawStripThumbnail(paint, *picture, RectAt(Center(bounds), picture->size.width * scale, picture->size.height * scale));
        paint.PopClip();
      }
    }
    const auto x = std::clamp(float(playhead * size.width), 1.0F, std::max(1.0F, size.width - 1));
    paint.DrawRect({x - 1, 0, 2, size.height}, colors.primary);
  }).With(Frame{.height = 40.0F}, ClipChildren{}, CropScrub{
      [pause, transport] { pause(); transport.scrubbing = true; }, seek,
      [transport](bool) { transport.scrubbing = false; }, false},
      Semantics{.label = "当前片段时间轴"});

  auto ruler = Canvas([angle, colors = theme.colors](PaintContext& paint, Size size) {
    const auto center = size.width / 2;
    for (int degrees = -45; degrees <= 45; degrees += 3) {
      const auto x = center + (degrees - angle) * 5;
      if (x < 2 || x > size.width - 2) continue;
      const bool major = degrees % 15 == 0;
      paint.DrawRect({x, 5, 1, major ? 10.0F : 5.0F}, colors.on_surface_variant);
      if (degrees % 30 == 0 && x >= 18 && x <= size.width - 18)
        paint.DrawText({x - 17, 17, 34, 14}, std::to_string(degrees) + "°",
            TextStyle{.font = Font::System(10), .foreground = colors.on_surface_variant},
            TextLayoutOptions{.align = TextAlign::Center});
    }
    paint.DrawRect({center - 1, 2, 2, 16}, colors.primary);
  }).With(Frame{.height = 40.0F}, ClipChildren{}, CropScrub{
      [=] { pause(); ruler_start = std::pair{draft.Get(), straighten.Get()}; },
      [=](float delta) {
        const auto [start_crop, start_angle] = ruler_start.Get();
        auto current = std::clamp(start_angle + delta, -45.0F, 45.0F);
        if (std::abs(current) <= (straighten.Get() == 0 ? 1.0F : .6F)) current = 0;
        if (current == straighten.Get()) return;
        if (current == 0) haptics::Play(haptics::Feedback::Snap);
        straighten = current;
        draft = current == start_angle ? start_crop : ChangeAperture(start_crop, page.source_size, quarter.Get() + current,
            Aspect(ratio_mode.Get(), page.source_size, quarter.Get()), false);
      },
      [=](bool cancelled) {
        if (cancelled) {
          draft = ruler_start.Get().first;
          straighten = ruler_start.Get().second;
        }
      }, true}, Semantics{.label = "旋转校正刻度尺"});

  std::vector<View> ratios;
  for (const auto& [mode, label] : kRatios) {
    const bool selected = ratio_mode.Get() == mode;
    const auto choose = [=] {
      ratio_mode = mode;
      if (mode != CropRatio::Free)
        draft = ChangeAperture(draft.Get(), page.source_size, draft.Get().rotation_degrees,
            Aspect(mode, page.source_size, quarter.Get()), false);
    };
    ratios.push_back(WorkbenchControl(Button(label).OnClick(choose), theme,
        selected ? WorkbenchActionTone::Surface : WorkbenchActionTone::Quiet, true).With(Grow()));
  }
  const auto restore = [=] {
    draft = SourceCrop{};
    quarter = 0.0F;
    straighten = 0.0F;
    ratio_mode = CropRatio::Free;
  };
  const auto rotate = [=] {
    const auto next = std::remainder(quarter.Get() - 90, 360.0F);
    quarter = next;
    draft = ChangeAperture(draft.Get(), page.source_size, next + straighten.Get(), Aspect(ratio_mode.Get(), page.source_size, next), true);
  };
  const auto flip = [draft] {
    auto next = draft.Get();
    next.mirrored = !next.mirrored;
    draft = next;
  };
  const auto done = [draft, commit = std::move(commit)] {
    const auto result = draft.Get();
    commit(result == SourceCrop{} ? std::nullopt : std::optional{result});
  };
  auto tools = Column{
    page.still_image ? View{} : View(Column{
      Row{
        WorkbenchCompactAction(Image(status.playing ? app::images::icons_pause : app::images::icons_play)
            .With(InheritForeground{}, Frame{.width = 15.0F, .height = 15.0F}), status.playing ? "暂停片段" : "播放片段",
            theme, std::move(toggle_play), frame.has_value()),
        Text(WorkbenchTimelineTime(position, true) + " / " + WorkbenchTimelineTime(duration, true), TextRole::Label)
            .With(Foreground(theme.colors.on_surface_variant)),
      }.With(Spacing(3.0F), CrossAlign(CrossAxisAlignment::Center)),
      std::move(strip),
    }.With(Spacing(2.0F), Padding(EdgeInsets::Symmetric(12.0F, 4.0F)), Background(theme.colors.background),
           CrossAlign(CrossAxisAlignment::Stretch))),
    Divider(),
    Text((angle > 0 ? "+" : "") + WorkbenchSeconds(angle, 1) + "°", TextRole::Label)
        .Align(TextAlign::Center).With(Padding(EdgeInsets::Symmetric(12.0F, 4.0F))),
    std::move(ruler),
    Row(std::move(ratios)).With(Padding(EdgeInsets::Symmetric(10.0F, 4.0F)), Spacing(2.0F), CrossAlign(CrossAxisAlignment::Center)),
    Divider(),
    Row{
      WorkbenchControl(Button("旋转 90°").OnClick(rotate), theme, WorkbenchActionTone::Quiet, true).With(Grow()),
      WorkbenchControl(Button("镜像").OnClick(flip), theme,
          crop.mirrored ? WorkbenchActionTone::Surface : WorkbenchActionTone::Quiet, true).With(Grow()),
      WorkbenchControl(Button("重置").OnClick(restore), theme, WorkbenchActionTone::Quiet, true).With(Grow()),
    }.With(Padding(EdgeInsets::Symmetric(12.0F, 5.0F)), Spacing(6.0F), CrossAlign(CrossAxisAlignment::Center)),
  }.With(CrossAlign(CrossAxisAlignment::Stretch));

  return Column{
    Row{
      WorkbenchControl(Button("取消").OnClick(std::move(cancel)), theme, WorkbenchActionTone::Quiet, true).With(Frame{.width = 64.0F}),
      Text("裁剪画面", TextRole::Title).Align(TextAlign::Center).With(Grow()),
      WorkbenchControl(Button("完成").OnClick(done).With(Enabled(frame.has_value())), theme,
          WorkbenchActionTone::Primary, true).With(Frame{.width = 64.0F}),
    }.With(Padding(EdgeInsets::Symmetric(10.0F, 5.0F)), CrossAlign(CrossAxisAlignment::Center)),
    Divider(),
    std::move(stage),
    wide ? View(Column{std::move(tools)}.With(Frame{.max_width = 640.0F},
        Align(HorizontalAlignment::Center, VerticalAlignment::Stretch), CrossAlign(CrossAxisAlignment::Stretch))) : View(std::move(tools)),
  }.With(Grow(), Background(theme.colors.surface), CrossAlign(CrossAxisAlignment::Stretch));
}

} // namespace avkit_preview
