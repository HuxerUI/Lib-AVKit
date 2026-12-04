#include "designer_ui.h"

#include "app_resources.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <utility>

namespace designer {
namespace {

using namespace huxerui;

constexpr float kRulerHeight = 29.0F;
constexpr float kLaneHeight = 43.0F;

void DrawFittedImage(PaintContext& paint, const ImageAsset& image, Rect bounds, bool cover,
                     CornerRadii radius = {}) {
  const auto intrinsic = image.IntrinsicSize();
  if (intrinsic.width <= 0 || intrinsic.height <= 0 || bounds.width <= 0 || bounds.height <= 0) return;
  const auto sx = bounds.width / intrinsic.width, sy = bounds.height / intrinsic.height;
  const auto scale = cover ? std::max(sx, sy) : std::min(sx, sy);
  const auto width = intrinsic.width * scale, height = intrinsic.height * scale;
  paint.PushClip(bounds, radius);
  paint.DrawImage(image, {bounds.x + (bounds.width - width) * .5F, bounds.y + (bounds.height - height) * .5F,
                          width, height});
  paint.PopClip();
}

float LaneHeader(bool compact) { return compact ? 63.0F : 106.0F; }

float TimelineWidth(float width, float left) { return std::max(1.0F, width - left - 9.0F); }

double TimelineExtent(const Studio& studio, const Assembly& assembly) {
  return studio.IsLive() ? std::max(6.0, std::ceil(assembly.duration)) : std::max(5.5, assembly.duration + 0.5);
}

std::pair<float, std::string> ViewerRatio(const Studio& studio) {
  if (!studio.IsLive()) {
    const auto size = studio.Current().Template().scene.canvas_size;
    return {static_cast<float>(size.width) / std::max(1U, size.height),
            std::to_string(size.width) + " × " + std::to_string(size.height)};
  }
  switch (studio.session.ratio) {
    case CanvasRatio::Portrait: return {9.0F / 16.0F, "9:16 · 720 × 1280"};
    case CanvasRatio::Square: return {1.0F, "1:1 · 720 × 720"};
    case CanvasRatio::Landscape: return {16.0F / 9.0F, "16:9 · 1280 × 720"};
  }
  return {16.0F / 9.0F, {}};
}

void TogglePlay(const Context& context, bool replay) {
  const auto state = context.studio.Get();
  if (state.Capturing() || (replay && state.session.capture != CapturePhase::Review)) return;
  const auto preview = context.preview.Get();
  if (preview.player) {
    if (preview.player->Status().playing) preview.player->Pause();
    else preview.player->Play();
  } else if (preview.output) {
    if (context.file_player.Snapshot().play_when_ready) context.file_player.Pause();
    else context.file_player.Play();
  } else if (!preview.preparing && state.workspace == Workspace::Trial)
    PrepareTrial(context, preview.recording, preview.camera_input);
}

View PlaybackControls(Context context, const Studio& studio, const Assembly& assembly) {
  const auto& session = studio.session;
  return Row {
    Label(TimeLabel(session.time) + " / " + TimeLabel(assembly.duration), context, 11.0F, true).With(Grow()),
    Action(context, "回到开头", [context] {
      context.studio.Update([](auto& value) { value.session.playing = false; value.session.time = 0.0; });
      SeekTrial(context, 0.0);
    }, Tone::Quiet, true, app::images::icons_chevron_left, true),
    Action(context, session.playing ? "暂停" : "播放", [context] { TogglePlay(context, false); },
           Tone::Quiet, studio.workspace == Workspace::Trial && !context.preview.Get().preparing,
           session.playing ? app::images::icons_pause : app::images::icons_play, true),
    Action(context, "下一个镜头", [context] {
      context.studio.Update([&](auto& value) {
        const auto assembly = DisplayAssembly(context, value);
        const auto next = std::ranges::find_if(assembly.clips, [&](const Clip& clip) {
          return clip.start > value.session.time;
        });
        value.session.playing = false;
        value.session.time = next == assembly.clips.end() ? assembly.duration : next->start;
      });
      SeekTrial(context, context.studio.Get().session.time);
    }, Tone::Quiet, true, app::images::icons_chevron_right, true),
    Row {
      Spacer(),
      Select(std::array{"适合", "填充"}, session.fill ? 1U : 0U,
          [context](const char* label) { return Label(label, context, 11.0F); }).Label("画布适配")
          .OnChanged([context](std::size_t i) {
            context.studio.Update([&](auto& value) { value.session.fill = i == 1; });
          }).With(Frame{.width = context.compact ? 58.0F : 65.0F}),
    }.With(Grow(), CrossAlign(CrossAxisAlignment::Center)),
  }.With(Frame{.min_height = 42.0F}, Padding(EdgeInsets::Symmetric(10.0F, 3.0F)), Spacing(3.0F),
      CrossAlign(CrossAxisAlignment::Center));
}

struct TimelineInput {
  class Extension;
  Context context;
};

class TimelineInput::Extension final : public NodeExtension {
public:
  Extension(ViewNode&, const TimelineInput& config) : config_(config) {}
  void Update(ViewNode&, const TimelineInput& config) { config_ = config; }

  bool HitTest(ViewNode& node, Point point) const override {
    return point.x >= LaneHeader(config_.context.compact) && Rect{0, 0, node.Bounds().width, node.Bounds().height}.Contains(point);
  }

  PointerResult OnPointer(ViewNode& node, const PointerEvent& event) override {
    if (event.type == PointerEventType::Down) {
      if (pointer_ || event.changed_button == PointerButton::Secondary) return PointerResult::Ignored;
      pointer_ = event.pointer_id;
    } else if (pointer_ != event.pointer_id) return PointerResult::Ignored;
    if (event.type == PointerEventType::Cancel) {
      pointer_.reset();
      return PointerResult::Handled;
    }
    const auto& context = config_.context;
    const auto left = LaneHeader(context.compact);
    const auto fraction = std::clamp((event.position.x - left) / TimelineWidth(node.Bounds().width, left), 0.0F, 1.0F);
    context.studio.Update([&](auto& value) {
      if (value.Capturing()) return;
      const auto assembly = DisplayAssembly(context, value);
      const auto time = std::min(assembly.duration, TimelineExtent(value, assembly) * fraction);
      if (!value.IsLive() || value.session.capture == CapturePhase::Review) {
        value.session.time = time;
        value.session.playing = false;
      }
      if (event.type != PointerEventType::Down || event.position.y < kRulerHeight ||
          (value.workspace != Workspace::Author && value.workspace != Workspace::Trial)) return;
      const auto lane = static_cast<std::size_t>((event.position.y - kRulerHeight) / kLaneHeight);
      const auto& source = value.Current().Template();
      const auto overlays = OverlayKeys(source.scene);
      const bool beat = source.beat_cut.has_value();
      if (lane == 0) {
        const auto clip = std::ranges::find_if(assembly.clips, [time](const Clip& item) { return time < item.end; });
        if (clip != assembly.clips.end()) value.selected = clip->entity;
      } else if (value.workspace != Workspace::Author) {
        return;
      } else if (lane == 1 && beat) {
        const auto music = std::ranges::find(source.media_slots, source.beat_cut->music_slot, &avkit::SceneTemplate::MediaSlot::name);
        if (music != source.media_slots.end() && !music->entity_keys.empty()) value.selected = music->entity_keys.front();
      }
      else if (const auto offset = lane - (beat ? 2U : 1U); offset < overlays.size())
        value.selected = overlays[offset];
      value.history.group.clear();
    });
    SeekTrial(context, context.studio.Get().session.time);
    if (event.type == PointerEventType::Down) return PointerResult::Capture;
    if (event.type == PointerEventType::Up) pointer_.reset();
    return PointerResult::Handled;
  }

private:
  TimelineInput config_;
  std::optional<std::int64_t> pointer_;
};

struct CutPosition {
  using Value = std::pair<float, float>;
};

class TimelineCuts : public Layout<TimelineCuts> {
public:
  using Layout::Layout;

  static LayoutResult Measure(LayoutContext& context, ViewNode& node, Constraints constraints) {
    LayoutResult result;
    auto& canvas = node.ChildAt(0);
    const auto size = context.Measure(canvas, constraints);
    result.SetSize(size).Place(canvas, {});
    for (std::size_t index = 1; index < node.ChildCount(); ++index) {
      auto& control = node.ChildAt(index);
      const auto* position = control.LayoutValue<CutPosition>();
      if (!position) continue;
      const auto [left, fraction] = *position;
      const auto extent = context.Measure(control, constraints.Loose());
      const auto center = left + TimelineWidth(size.width, left) * fraction;
      result.Place(control, {center - extent.width * .5F, kRulerHeight + (kLaneHeight - extent.height) * .5F});
    }
    return result;
  }
};

View AddTimelineCuts(Context context, const Studio& studio, const Assembly& assembly, View canvas) {
  const auto& source = studio.Current().Template();
  const auto cuts = TransitionCuts(source);
  if (cuts.empty() || assembly.clips.size() < 2) return canvas;
  std::vector<View> contents{std::move(canvas)};
  const auto span = TimelineExtent(studio, assembly);
  const auto& colors = context.theme.colors;
  for (std::size_t index = 1; index < assembly.clips.size(); ++index) {
    const auto& outgoing = assembly.clips[index - 1];
    const auto& incoming = assembly.clips[index];
    const auto cut = std::ranges::find_if(cuts, [&](const auto& candidate) {
      return candidate.from == outgoing.entity && candidate.to == incoming.entity;
    });
    if (cut == cuts.end() || outgoing.end != incoming.start ||
        outgoing.start >= outgoing.end || incoming.start >= incoming.end) continue;
    const bool editing = !cut->transition.empty();
    auto label = std::string(editing ? "编辑转场 " : "添加转场 ") +
                 std::string(source.scene.EntityLabel(cut->from)) + " → " + std::string(source.scene.EntityLabel(cut->to));
    const auto side = context.compact ? 25.0F : 22.0F;
    contents.push_back(Stack {
      Stack{View{}}.With(Frame{.width = side, .height = side},
          Background(editing ? colors.primary_container : colors.surface),
          Border{editing ? colors.primary : colors.outline, 1.0F}, CornerRadius(5.0F)),
      Action(context, std::move(label), [context, cut = *cut] {
        context.studio.Update([&](auto& current) {
          current.transition_cut = cut.to;
          current.transition_script.clear();
          if (!cut.transition.empty()) current.selected = cut.transition;
          current.history.group.clear();
        });
        context.dialog = cut.transition.empty() ? DialogPage::AddTransition : DialogPage::EditTransition;
      }, Tone::Quiet, true,
             editing ? app::images::icons_transition : app::images::icons_add, true),
    }.With(Align(HorizontalAlignment::Center, VerticalAlignment::Center))
        .LayoutValue<CutPosition>({LaneHeader(context.compact), static_cast<float>(incoming.start / span)})
        .Key("cut:" + cut->to));
  }
  if (contents.size() == 1) return std::move(contents.front());
  return TimelineCuts(std::move(contents));
}

void DrawTimeline(PaintContext& paint, Size size, const Context& context, const Studio& studio,
                  const Assembly& assembly, const std::array<ImageAsset, 3>& images) {
  const auto& palette = context.theme.colors;
  const auto& source = studio.Current().Template();
  const auto& scene = source.scene;
  const auto overlays = OverlayKeys(scene);
  const bool beat = source.beat_cut.has_value();
  const bool dark = context.theme.brightness == ThemeBrightness::Dark;
  const auto left = LaneHeader(context.compact);
  const float width = TimelineWidth(size.width, left);
  const auto span = TimelineExtent(studio, assembly);
  const auto x = [&](double at) { return left + width * float(at / span); };
  const auto label = [&](Rect area, std::string text, Color ink, bool mono = false) {
    paint.DrawText(area, std::move(text), {.font = mono ? Font::Monospace(10.0F) : Font::System(11.0F), .foreground = ink});
  };
  const auto line = [&](float a, float b, float c, float d, Color color) {
    paint.DrawLine({a, b}, {c, d}, color, StrokeStyle{.width = 1.0F});
  };
  const auto lane_y = [](std::size_t lane) { return kRulerHeight + kLaneHeight * static_cast<float>(lane); };
  const auto track_label = [&](std::size_t lane, std::string text) {
    const float y = lane_y(lane);
    line(0, y, size.width, y, palette.outline);
    label({8, y + 14.0F, left - 13.0F, 15}, std::move(text), palette.on_surface_variant);
  };
  const auto clip = [&](std::size_t lane, double start, double end, std::string_view key,
                        std::string_view title, Color fill, Color ink, int asset, std::string count) {
    const float y = lane_y(lane) + 4;
    const float w = std::max(0.0F, x(end) - x(start) - 2);
    if (w < 2.0F) return;
    const Rect bounds{x(start), y, w, kLaneHeight - 8};
    paint.DrawRect(bounds, fill, CornerRadii{5.0F});
    if (studio.selected == key) paint.DrawBorder(bounds, palette.primary, StrokeStyle{.width = 1.25F}, CornerRadii{5.0F});
    paint.PushClip(bounds);
    float offset = 7.0F;
    if (!context.compact && asset && w > 65.0F) {
      DrawFittedImage(paint, images[static_cast<std::size_t>(asset - 1)],
                      {bounds.x + offset, y + 6.0F, 27.0F, 23.0F}, true, CornerRadii{3.0F});
      offset += 34.0F;
    }
    if (!context.compact && !count.empty() && w > 124) {
      label({bounds.x + w - 39.0F, y + 10.0F, 34.0F, 15.0F}, std::move(count), ink);
    }
    label({bounds.x + offset, y + 10.0F, std::max(0.0F, w - offset - 5), 16.0F}, std::string(title), ink);
    paint.PopClip();
  };
  paint.DrawRect({left, 0, size.width - left, size.height}, palette.background);
  line(left, 0, left, size.height, palette.outline);
  const int second_stride = std::max(1, static_cast<int>(std::ceil(span * 38 / width)));
  for (int second = 0; second < span - 0.02; second += second_stride) {
    const float at = x(second);
    line(at, 21, at, size.height - 1, palette.outline);
    label({at + 4, 3, 28.0F, 15}, (second < 10 ? "0" : "") + std::to_string(second) + "s", palette.on_surface_variant, true);
  }
  if (beat && studio.session.show_beats) {
    const auto gold = dark ? Color::Rgb(233, 189, 114) : Color::Rgb(128, 90, 32);
    for (const auto marker : assembly.markers) {
      if (marker > span) break;
      const auto at = x(marker);
      line(at, 22, at, 26, gold);
    }
  }
  track_label(0, studio.Current().IsCamera() ? "相机输入" : "视频");
  for (std::size_t i = 0; i < assembly.clips.size(); ++i) {
    const auto& item = assembly.clips[i];
    clip(0, item.start, item.end, item.entity, scene.ContainsEntity(item.entity) ? scene.EntityLabel(item.entity) : std::string_view(item.entity), palette.primary_container,
         palette.on_surface, item.asset, beat ? std::to_string(item.beats) + " 拍" : "全程");
  }
  if (studio.IsLive() && studio.session.captured > 0.0) {
    const float length = x(std::min(studio.session.captured, span)) - left;
    paint.DrawRect({left, lane_y(0) + kLaneHeight - 6, length, 2}, palette.primary, CornerRadii{1});
  }
  if (beat) {
    track_label(1, "配乐轨");
    const auto music = std::ranges::find(source.media_slots, source.beat_cut->music_slot, &avkit::SceneTemplate::MediaSlot::name);
    const std::string music_entity = music != source.media_slots.end() && !music->entity_keys.empty() ? music->entity_keys.front() : "";
    clip(1, 0, assembly.duration, music_entity,
         TrialMediaPath(studio.session, source.beat_cut->music_slot).empty() ? "模板配乐" : "试填配乐",
         dark ? Color::Rgb(48, 73, 72) : Color::Rgb(198, 217, 217),
         dark ? Color::Rgb(211, 236, 233) : Color::Rgb(24, 61, 57), 0, {});
    const auto wave = dark ? Color::Rgb(126, 174, 170) : Color::Rgb(83, 124, 121);
    for (const auto& [time, peak] : assembly.waveform) {
      if (time > assembly.duration) break;
      const auto height = 7.0F * std::clamp(peak, 0.0F, 1.0F);
      const auto cy = lane_y(1) + 29.0F;
      line(x(time), cy - height, x(time), cy + height, wave);
    }
  }
  for (std::size_t i = 0; i < overlays.size(); ++i) {
    const auto lane = i + (beat ? 2U : 1U);
    const auto key = overlays[i];
    track_label(lane, "叠加层");
    clip(lane, 0, assembly.duration, key, scene.EntityLabel(key), dark ? Color::Rgb(74, 59, 85) : Color::Rgb(232, 224, 238),
         dark ? Color::Rgb(237, 226, 245) : Color::Rgb(75, 48, 87), 0, beat ? "" : "全程");
  }
  if (const auto marks = MotionKeyTimes(context, studio, assembly); !marks.empty()) {
    const auto y = lane_y(0) + kLaneHeight - 8;
    for (const auto key : marks) {
      const auto at = x(key);
      paint.DrawRect({at - 2, y, 4, 4}, palette.primary, CornerRadii{1.0F});
    }
  }
  const float head = x(std::clamp(studio.session.time, 0.0, span));
  line(head, 21, head, size.height, palette.primary);
  paint.DrawRect({head - 3, 20, 6, 5}, palette.primary, CornerRadii{1.0F});
}

} // namespace

[[huxerui::composable]]
View Viewer(Context context, const Studio& studio, const Assembly& assembly) {
  const auto [ratio, specification] = ViewerRatio(studio);
  if (studio.IsLive() && studio.session.capture != CapturePhase::Review) {
    return Column {
      Row { Spacer(), Label(specification, context, 11.0F, true) }.With(Padding(EdgeInsets::Symmetric(11.0F, 6.0F))),
      LiveViewer(context, studio).With(Grow()),
    }.With(CrossAlign(CrossAxisAlignment::Stretch));
  }
  const auto frame = std::ranges::find_if(assembly.clips, [&](const Clip& clip) { return studio.session.time < clip.end; });
  const auto clip = frame != assembly.clips.end() ? *frame : assembly.clips.empty() ? Clip{} : assembly.clips.back();
  const auto image = UseImage(SampleImage(clip.asset));
  const auto spark = UseImage(app::images::samples_spark);
  const auto preview = context.preview.Get();
  const bool live = studio.IsLive();
  auto canvas = Canvas([=](PaintContext& paint, Size size) {
    const float maximum = live && studio.session.ratio == CanvasRatio::Portrait ? (context.compact ? 195.0F : 202.0F) : 675.0F;
    const auto w = std::min({size.width, size.height * ratio, maximum});
    const auto h = w / ratio;
    const Rect frame{(size.width - w) * 0.5F, (size.height - h) * 0.5F, w, h};
    const CornerRadii radius{5.0F};
    paint.DrawRect(frame, context.theme.colors.surface_container_low, radius);
    paint.PushClip(frame, radius);
    if (clip.asset) {
      DrawFittedImage(paint, image, frame, live || studio.session.fill);
      const auto& scene = studio.Current().Template().scene;
      for (const auto key : OverlayKeys(scene)) {
        const auto* overlay = scene.Find<avkit::PagOverlay>(key);
        if (!overlay) continue;
        const auto* authored = scene.Find<avkit::Transform2D>(key);
        const auto transform = authored ? *authored : avkit::Transform2D{};
        const auto* role = scene.Find<avkit::OverlayRole>(key);
        const bool text = role && *role == avkit::OverlayRole::Text;
        const auto cx = frame.x + frame.width * (transform.translation.x + transform.scale.width * .5F);
        const auto cy = frame.y + frame.height * (transform.translation.y + transform.scale.height * .5F);
        const auto width = w * transform.scale.width;
        if (!text) {
          const auto edge = std::min(width, h * transform.scale.height);
          paint.DrawImage(spark, {cx - edge * .5F, cy - edge * .5F, edge, edge});
        } else if (!overlay->replacements.texts.empty()) {
          paint.DrawText({cx - width * .5F, cy - 18.0F, width, 37.0F},
              overlay->replacements.texts.front().text.value_or(""),
              {.font = Font::System(std::max(8.0F, 25.0F * transform.scale.width)).WithWeight(FontWeight::SemiBold),
               .foreground = Color::White()}, {.align = TextAlign::Center});
        }
      }

    } else {
      paint.DrawText({frame.x, frame.y + frame.height * .5F - 10, frame.width, 22},
          live ? "相机输入不可用" : "等待试填素材", {.font = Font::System(13.0F), .foreground = context.theme.colors.on_surface_variant},
          {.align = TextAlign::Center});
    }
    paint.PopClip();
  }).With(Grow(), Padding(EdgeInsets{.right = 10, .bottom = 10, .left = 10}),
          Semantics{.label = live ? "相机样片" : "合成预览"});
  View picture = canvas;
  if (studio.workspace == Workspace::Trial) {
    if (preview.frame) {
      picture = MotionCanvas(context, studio, assembly,
          Image(preview.frame->texture).Fit(studio.session.fill ? ImageFit::Cover : ImageFit::Contain).With(Grow()))
          .With(Grow(), Padding(EdgeInsets{.right = 10, .bottom = 10, .left = 10}));
    } else if (preview.output && context.file_player.Snapshot().status != media::MediaPlayerStatus::Failed) {
      picture = media::VideoSurface(context.file_player, {.fit = studio.session.fill ? ImageFit::Cover : ImageFit::Contain})
          .With(Grow(), Padding(EdgeInsets{.right = 10, .bottom = 10, .left = 10}));
    } else {
      picture = Column {
        preview.preparing ? View(ProgressCircle().With(Frame{.width = 20, .height = 20})) : View{},
        !preview.issue.empty() ? View(Text(preview.issue).Style({.font = Font::System(13), .foreground = context.theme.colors.error}))
                              : Label(preview.preparing ? "正在准备预览" : "等待生成预览", context, 13.0F, true),
        !preview.preparing ? Action(context, "生成预览", [context, recorded = preview.recording, input = preview.camera_input] {
          PrepareTrial(context, recorded, input);
        },
                                   Tone::Primary) : View{},
      }.With(Grow(), Padding(14.0F), Spacing(8.0F), MainAlign(MainAxisAlignment::Center),
          CrossAlign(CrossAxisAlignment::Center));
    }
  }
  return Column {
    Row { Spacer(), Label(specification, context, 11.0F, true) }.With(
        Padding(EdgeInsets{.top = 7, .right = 12, .bottom = 3}), CrossAlign(CrossAxisAlignment::Center)),
    picture,
    live ? View(Divider()) : View{},
    PlaybackControls(context, studio, assembly),
    live ? View(Row {
      Spacer(),
      Action(context, "重新试录", [context] {
        CloseTrial(context);
        context.studio.Update([](auto& state) { state.ResetTake(); });
      }, Tone::Surface, !preview.exporting),
      preview.recording ? Action(context, "保存成片", [context, source = *preview.recording] {
        context.tasks.Launch([context, source]() -> Task<void> {
          if (co_await context.picker->SaveFileAsync(source, {"试录.mp4", {"MP4", {"mp4"}, {"video/mp4"}}}))
            context.studio.Update([](auto& value) { value.notice = "试录成片已保存"; });
        });
      }, Tone::Primary, context.picker->CanSaveFiles()) :
      preview.camera_input ? Action(context, preview.exporting ? "正在导出" : "导出成片", [context] { ExportTrial(context); },
                                    Tone::Primary, preview.revision && !preview.preparing && !preview.exporting &&
                                                   context.picker->CanSaveFiles()) : View{},
    }.With(Padding(EdgeInsets::Symmetric(10, 3)), Spacing(6.0F))) :
    preview.revision ? View(Row {
      Spacer(),
      Action(context, preview.exporting ? "正在导出" : "导出试剪", [context] { ExportTrial(context); },
             Tone::Surface, !preview.preparing && !preview.exporting && context.picker->CanSaveFiles()),
    }.With(Padding(EdgeInsets::Symmetric(10, 3)))) : View{},
  }.With(Background(context.theme.colors.background), CrossAlign(CrossAxisAlignment::Stretch));
}

[[huxerui::composable]]
View Timeline(Context context, const Studio& studio, const Assembly& assembly) {
  const std::array images{UseImage(SampleImage(1)), UseImage(SampleImage(2)), UseImage(SampleImage(3))};
  const bool beat = studio.Current().Template().beat_cut.has_value();
  const auto title = studio.Current().IsCamera() ? "录制时序" : "时间线";
  const auto lanes = 1 + OverlayKeys(studio.Current().Template().scene).size() + static_cast<std::size_t>(beat);
  const auto height = kRulerHeight + kLaneHeight * static_cast<float>(lanes);
  auto tracks = Canvas([context, studio, assembly, images](PaintContext& paint, Size size) {
    DrawTimeline(paint, size, context, studio, assembly, images);
  }).With(Frame{.height = height}, ClipChildren{}, TimelineInput{context},
      Semantics{.label = beat ? "时间线与拍点" : title});
  auto timeline = studio.workspace == Workspace::Author ? AddTimelineCuts(context, studio, assembly, std::move(tracks))
                                                         : std::move(tracks);
  const auto ruler = height > 212.0F ? View(ScrollView(timeline).With(Frame{.height = 212.0F})) : timeline;
  return Column {
    Divider(),
    Row {
      Icon(app::images::icons_beats, context, 15.0F),
      Label(title, context, 13.0F, false, true),
      Spacer(),
      beat ? View(Checkbox("显示拍点", studio.session.show_beats).OnChanged([context](bool show) {
        context.studio.Update([show](auto& value) { value.session.show_beats = show; });
      })) : View{},
    }.With(Frame{.min_height = 39.0F}, Padding(EdgeInsets::Symmetric(11.0F, 2.0F)), Spacing(7.0F),
        CrossAlign(CrossAxisAlignment::Center)),
    Divider(),
    ruler,
  }.With(Background(context.theme.colors.surface), CrossAlign(CrossAxisAlignment::Stretch));
}

} // namespace designer
