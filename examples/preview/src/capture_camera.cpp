#include "capture_preview.h"

#include "app_resources.h"
#include "capture_device.h"
#include "workbench_media.h"

#include <array>
#include <cmath>
#include <stdexcept>
#include <utility>

namespace avkit_preview {

using namespace huxerui;

namespace {

using avkit::FaceBeauty;

enum class CapturePanel { Closed, Beauty, Recent };

struct CaptureResult {
  File file;
  bool photo;
};

struct BeautyControl {
  ImageResource icon;
  const char* label;
  float FaceBeauty::* amount;
};

const std::array kBeautyControls{
    BeautyControl{app::images::icons_beauty_smoothing, "磨皮", &FaceBeauty::smoothing},
    BeautyControl{app::images::icons_beauty_brightening, "美白", &FaceBeauty::brightening},
    BeautyControl{app::images::icons_beauty_v_face, "V 脸", &FaceBeauty::v_face},
    BeautyControl{app::images::icons_beauty_eye, "大眼", &FaceBeauty::eye_enlargement},
    BeautyControl{app::images::icons_beauty_lipstick, "口红", nullptr},
};

Color RecordingColor() { return Color::Rgb(244, 77, 91); }

View CaptureTool(ImageResource icon, const char* label, const ThemeSpec& theme, std::function<void()> action,
                 bool enabled, bool selected = false, float width = 52.0F) {
  const auto color = enabled ? selected ? theme.colors.primary : theme.colors.on_surface : theme.colors.on_surface_variant;
  return View(Column {
    Image(icon).With(InheritForeground{}, Frame{.width = 22.0F, .height = 22.0F}),
    Text(label).Style(TextStyle{.font = Font::System(11.0F).WithWeight(FontWeight::Medium), .foreground = color})
        .LineLimit(1),
  }.With(Frame{.width = width, .height = 48.0F}, Spacing(4.0F),
        MainAlign(MainAxisAlignment::Center), CrossAlign(CrossAxisAlignment::Center), Foreground(color),
        Indication{.focus = IndicationLayer{.foreground = theme.colors.primary},
                   .hover = IndicationLayer{.foreground = theme.colors.primary},
                   .press = IndicationLayer{.foreground = theme.colors.primary}},
        Enabled(enabled), Semantics{.role = SemanticRole::Button, .label = label, .selected = selected}))
      .OnClick(std::move(action));
}

View CaptureShutter(const ThemeSpec& theme, bool photo, bool recording, bool enabled, std::function<void()> action) {
  constexpr float size = 74.0F;
  const auto ring = enabled ? theme.colors.on_surface : theme.colors.outline;
  const auto fill = !enabled ? theme.colors.surface_container_high : photo ? Color::White() : RecordingColor();
  return View(Stack {
    Image(app::images::icons_shutter_ring).Tint(ring).With(Frame{.width = size, .height = size}),
    Image(recording ? app::images::icons_shutter_stop : app::images::icons_shutter_record).Tint(fill)
        .With(Frame{.width = size, .height = size}),
  }.With(Frame{.width = size, .height = size}, Align(HorizontalAlignment::Center, VerticalAlignment::Center),
        Enabled(enabled), Semantics{.role = SemanticRole::Button,
                                    .label = photo ? "拍照" : recording ? "停止录像" : "开始录像"}))
      .OnClick(std::move(action));
}

View CaptureBeauty(const ThemeSpec& theme, State<FaceBeauty> beauty, State<std::size_t> selected) {
  const auto index = selected.Get();
  const auto& control = kBeautyControls[index];
  const auto value = control.amount ? beauty.Get().*control.amount : beauty->lipstick.strength;
  ThemeDefinition tune_theme;
  tune_theme.Set(SliderStyle{.track_height = 3.0F,
      .inactive_track = theme.colors.surface_container_high, .active_track = theme.colors.primary,
      .thumb = theme.colors.primary, .thumb_width = 13.0F, .thumb_height = 13.0F,
      .hovered_thumb_width = 14.0F, .hovered_thumb_height = 14.0F,
      .pressed_thumb_width = 15.0F, .pressed_thumb_height = 15.0F});
  std::vector<View> choices;
  for (std::size_t i = 0; i < kBeautyControls.size(); ++i) {
    const auto& item = kBeautyControls[i];
    choices.push_back(CaptureTool(item.icon, item.label, theme, [selected, i] { selected = i; }, true, i == index, 46.0F));
  }
  return Column {
    ScrollView(Row(std::move(choices)).With(Spacing(4.0F))).ScrollAxis(Axis::Horizontal)
        .With(Frame{.height = 48.0F}),
    Row {
      Text(control.label).Style(TextStyle{.font = Font::System(12.0F), .foreground = theme.colors.on_surface_variant})
          .With(Frame{.width = 34.0F}),
      Column {
        Theme{std::move(tune_theme), Slider(value).Range(0.0F, 1.0F).OnChanged([beauty, amount = control.amount](float next) {
          beauty.Update([&](auto& draft) {
            if (amount) draft.*amount = next;
            else draft.lipstick.strength = next;
          });
        }).With(Semantics{.label = control.label})},
      }.With(Grow(), CrossAlign(CrossAxisAlignment::Stretch)),
      Text(std::to_string(std::lround(value * 100))).Style(
          TextStyle{.font = Font::Monospace(12.0F), .foreground = theme.colors.primary})
          .With(Frame{.width = 26.0F}),
    }.With(Spacing(8.0F), CrossAlign(CrossAxisAlignment::Center)),
    control.amount ? View{} : WorkbenchLipstickPalette(theme, beauty->lipstick.color, [beauty](Color color) {
      beauty.Update([&](auto& draft) {
        draft.lipstick.color = color;
        if (draft.lipstick.strength == 0) draft.lipstick.strength = 0.6F;
      });
    }),
  }.With(Spacing(6.0F), CrossAlign(CrossAxisAlignment::Stretch));
}

View CaptureTime(const ThemeSpec& theme, const CaptureDevice& device, bool finishing, bool pending) {
  if (!device.recording && !finishing && !pending)
    return Text("相机").Style(TextStyle{.font = Font::System(15.0F).WithWeight(FontWeight::SemiBold),
                                      .foreground = theme.colors.on_surface});
  if (finishing || pending)
    return Text(finishing ? "正在保存" : "正在准备").Style(
        TextStyle{.font = Font::System(13.0F), .foreground = theme.colors.on_surface});
  return Row {
    View(Column{}).With(Frame{.width = 6.0F, .height = 6.0F}, Background(device.paused ? theme.colors.on_surface_variant :
          RecordingColor()), CornerRadius(3.0F)),
    Text(WorkbenchTimelineTime(device.seconds, true)).Style(
        TextStyle{.font = Font::Monospace(14.0F), .foreground = theme.colors.on_surface}),
    device.paused ? View(Text("暂停", TextRole::Label).With(Foreground(theme.colors.on_surface_variant))) : View{},
  }.With(Spacing(7.0F), CrossAlign(CrossAxisAlignment::Center),
        Padding(EdgeInsets::Symmetric(10.0F, 5.0F)), Background(Color::Rgb(10, 11, 14, 0.76F)), CornerRadius(6.0F));
}

} // namespace

Task<void> RequestCapturePermission(ApplicationHandle application, Permission permission) {
  if (co_await application.CheckPermissionAsync(permission) != PermissionStatus::Granted &&
      co_await application.RequestPermissionAsync(permission) != PermissionStatus::Granted) {
    throw std::runtime_error(permission == Permission::Camera ? "需要相机权限" : "需要麦克风权限");
  }
}

void InstallPreviewCapture(ApplicationContext& context) {
  camera::Install(context);
  audio::Install(context);
}

[[huxerui::composable]]
View WorkbenchCapture(WorkbenchContext context, State<bool> occupied, std::function<void()> back,
                      std::function<void(File)> add_movie, std::function<void()> import_movie) {
  const auto& theme = UseTheme();
  const bool wide = UseViewportClass() == ViewportClass::Expanded;
  const auto tasks = UseTaskScope();
  const auto photo_mode = UseState(false);
  const auto robot = UseState(false);
  const auto sticker = UseState(true);
  const auto panel = UseState(wide ? CapturePanel::Beauty : CapturePanel::Closed);
  const auto beauty_control = UseState(std::size_t{});
  const auto beauty = UseState(FaceBeauty{});
  const auto stopping = UseState(false);
  const auto recent = UseState(std::optional<CaptureResult>{});
  auto device = UseCaptureDevice(robot, sticker, beauty.Get());
  Lifecycle([context, failure = device.error] {
    if (!failure.empty()) context.ReportError("无法打开相机", failure);
  }, device.error);
  const bool photo = photo_mode.Get();
  const bool busy = occupied.Get();
  const bool ready_for_action = !busy && !context.busy.Get();
  const bool can_stop = device.recording && !stopping.Get();
  const bool can_adjust = device.ready && !stopping.Get() && !context.busy.Get();
  const auto latest = recent.Get();
  const auto capture = [=, photo_action = std::move(device.photo), record_action = std::move(device.record),
                        stop = std::move(device.stop)] {
    if (can_stop) {
      if (stopping.Get()) return;
      stopping = true;
      stop();
      return;
    }
    if (occupied.Get() || context.busy.Get()) return;
    if (panel.Get() == CapturePanel::Recent) panel = CapturePanel::Closed;
    occupied = true;
    tasks.Launch([=]() -> Task<void> {
      try {
        auto output = WorkbenchOutput(context.data, "Captures", photo ? "照片.jpg" : "录像.mp4");
        if (photo) co_await photo_action(output);
        else co_await record_action(output);
        recent = CaptureResult{std::move(output), photo};
        panel = CapturePanel::Recent;
      } catch (const std::exception& failure) {
        context.ReportError(photo ? "拍照失败" : "录像失败", failure.what());
      }
      stopping = false;
      occupied = false;
    });
  };
  const auto toggle_panel = [panel](CapturePanel next) {
    panel = panel.Get() == next ? CapturePanel::Closed : next;
  };
  const auto go_back = [=] {
    if (panel.Get() != CapturePanel::Closed) panel = CapturePanel::Closed;
    else if (!occupied.Get() && !context.busy.Get()) back();
  };
  const auto save_copy = [=] {
    if (!latest) return;
    tasks.Launch([=]() -> Task<void> {
      try {
        if (co_await context.picker->SaveFileAsync(latest->file)) context.Notify("副本已保存");
      } catch (const std::exception& failure) {
        context.ReportError("无法保存副本", failure.what());
      }
    });
  };
  const auto tools = [&] {
    std::vector<View> actions;
    if (device.can_flip)
      actions.push_back(CaptureTool(app::images::icons_camera_flip, "翻转", theme, device.flip,
                                    device.ready && ready_for_action));
    actions.push_back(CaptureTool(app::images::icons_beauty, "美颜", theme,
        [toggle_panel] { toggle_panel(CapturePanel::Beauty); }, can_adjust, panel.Get() == CapturePanel::Beauty));
    if (device.sticker_available)
      actions.push_back(CaptureTool(app::images::icons_sticker, "贴纸", theme,
          [sticker] { sticker = !sticker.Get(); }, can_adjust, sticker.Get()));
    if (!photo)
      actions.push_back(CaptureTool(app::images::icons_audio, "变声", theme,
          [robot] { robot = !robot.Get(); }, can_adjust, robot.Get()));
    return actions;
  };
  View panel_content;
  if (panel.Get() == CapturePanel::Beauty) {
    panel_content = CaptureBeauty(theme, beauty, beauty_control);
  } else if (panel.Get() == CapturePanel::Recent && latest) {
    panel_content = Row {
      Image(app::images::icons_confirm).Tint(theme.colors.primary).With(Frame{.width = 16.0F, .height = 16.0F}),
      Text(latest->photo ? "照片已保存" : "录像已保存").LineLimit(1)
          .With(Foreground(theme.colors.on_surface), Grow()),
      context.picker->CanSaveFiles() ? WorkbenchControl(Button("保存副本").OnClick(save_copy), theme,
                                                        WorkbenchActionTone::Surface, true) : View{},
      !latest->photo && HasWorkbenchMedia() ? WorkbenchControl(Button("去剪辑").OnClick([add_movie, latest] {
        add_movie(latest->file);
      }).With(Enabled(ready_for_action)), theme, WorkbenchActionTone::Primary, true) : View{},
    }.With(Frame{.height = 42.0F}, Spacing(8.0F), CrossAlign(CrossAxisAlignment::Center));
  }
  auto preview = device.ready ? std::move(device.preview) : View(Column {
    device.error.empty() ? View(ProgressCircle().With(Frame{.width = 24.0F, .height = 24.0F})) : View{},
    Text(device.error.empty() ? "正在连接相机…" : "相机不可用", TextRole::Title)
        .With(Foreground(theme.colors.on_surface)),
  }.With(Spacing(10.0F), Padding(34.0F), CrossAlign(CrossAxisAlignment::Center)));
  const auto ratio = device.canvas.width > device.canvas.height ? "16:9" : "9:16";
  auto header = Row {
    Row {
      !wide ? WorkbenchBack("返回", theme, go_back, ready_for_action || panel.Get() != CapturePanel::Closed) : View{},
    }.With(Frame{.width = 52.0F}),
    Stack {
      CaptureTime(theme, device, stopping.Get(), busy && !device.recording),
    }.With(Grow(), Align(HorizontalAlignment::Center, VerticalAlignment::Center)),
    Row {
      Text(ratio).Style(TextStyle{.font = Font::Monospace(12.0F), .foreground = theme.colors.on_surface}),
    }.With(Frame{.width = 52.0F}, MainAlign(MainAxisAlignment::End)),
  }.With(Frame{.height = 56.0F}, Padding(EdgeInsets::Symmetric(8.0F, 0.0F)),
        CrossAlign(CrossAxisAlignment::Center), Background(Color::Rgb(8, 9, 12, 0.62F)));
  auto stage = Stack {
    Stack{std::move(preview)}.With(device.ready ? Align(HorizontalAlignment::Stretch, VerticalAlignment::Stretch)
                                               : Align(HorizontalAlignment::Center, VerticalAlignment::Center)),
    Column{std::move(header)}.With(CrossAlign(CrossAxisAlignment::Stretch)),
    !wide && device.ready ? View(Row {
      Column(tools()).With(Spacing(7.0F), Padding(EdgeInsets::Symmetric(2.0F, 5.0F)),
                          Background(Color::Rgb(8, 9, 12, 0.58F)), CornerRadius(10.0F)),
    }.With(Padding(EdgeInsets{.top = 66.0F, .right = 8.0F}),
           MainAlign(MainAxisAlignment::End), CrossAlign(CrossAxisAlignment::Start))) : View{},
    !wide && panel.Get() != CapturePanel::Closed ? View(Column {
      std::move(panel_content).With(Padding(12.0F), Background(theme.colors.surface), CornerRadius(12.0F)),
    }.With(Padding(EdgeInsets{.right = 8.0F, .bottom = 8.0F, .left = 8.0F}),
           CrossAlign(CrossAxisAlignment::Stretch), MainAlign(MainAxisAlignment::End))) : View{},
  }.With(Grow(), Align(HorizontalAlignment::Stretch, VerticalAlignment::Stretch),
         Background(Color::Rgb(8, 9, 12)), CornerRadius(wide ? theme.shapes.medium : 0.0F), ClipChildren{});
  auto shutter_dock = Column {
    Row {
      WorkbenchTab("照片", theme, [photo_mode] { photo_mode = true; }, photo, ready_for_action),
      WorkbenchTab("视频", theme, [photo_mode] { photo_mode = false; }, !photo, ready_for_action),
    }.With(Spacing(12.0F), MainAlign(MainAxisAlignment::Center)),
    Row {
      can_stop ? CaptureTool(device.paused ? app::images::icons_play : app::images::icons_pause,
          device.paused ? "继续" : "暂停", theme, [pause = std::move(device.pause), paused = device.paused] {
            pause(!paused);
          }, true, false, 68.0F)
        : ready_for_action && import_movie ? CaptureTool(app::images::icons_media_library, "素材", theme,
                                                        std::move(import_movie), true, false, 68.0F)
                                           : View(Column{}).With(Frame{.width = 68.0F, .height = 48.0F}),
      CaptureShutter(theme, photo, device.recording, can_stop || (device.ready && ready_for_action), capture),
      latest && ready_for_action ? CaptureTool(latest->photo ? app::images::icons_media_library : app::images::icons_video,
          "最近", theme, [toggle_panel] { toggle_panel(CapturePanel::Recent); }, true,
          panel.Get() == CapturePanel::Recent, 68.0F) : View(Column{}).With(Frame{.width = 68.0F, .height = 48.0F}),
    }.With(Frame{.height = 74.0F}, Spacing(13.0F), MainAlign(MainAxisAlignment::Center),
          CrossAlign(CrossAxisAlignment::Center)),
  }.With(Padding(EdgeInsets{.top = 1.0F, .bottom = wide ? 2.0F : 10.0F}),
        CrossAlign(CrossAxisAlignment::Center), Background(theme.colors.surface));
  if (!wide) {
    return Column {
      std::move(stage),
      std::move(shutter_dock),
    }.With(CrossAlign(CrossAxisAlignment::Stretch), Background(theme.colors.background))
        .On<ViewEvents::BackRequested>(go_back);
  }
  return Row {
    Column {
      std::move(stage),
      std::move(shutter_dock),
    }.With(Grow(), Spacing(12.0F), CrossAlign(CrossAxisAlignment::Stretch)),
    ScrollView(Column {
      Text("拍摄设置", TextRole::Title),
      Row(tools()).With(Spacing(4.0F), CrossAlign(CrossAxisAlignment::Center)),
      Divider(),
      std::move(panel_content),
    }.With(Padding(14.0F), Spacing(12.0F), CrossAlign(CrossAxisAlignment::Stretch)))
        .With(Frame{.width = 282.0F}, Background(theme.colors.surface_container_low), CornerRadius(theme.shapes.medium)),
  }.With(Padding(16.0F), Spacing(16.0F), CrossAlign(CrossAxisAlignment::Stretch), Background(theme.colors.background))
      .On<ViewEvents::BackRequested>(go_back);
}

} // namespace avkit_preview
