#include "workbench_media.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <mutex>
#include <stdexcept>
#include <stop_token>
#include <utility>

#include <huxerui/avkit/timeline.h>
#include "workbench_platform.h"
#include "app_resources.h"
#include <huxerui/avkit/file_movie.h>

namespace avkit_preview {
namespace {

using namespace huxerui;
using namespace huxerui::avkit;

double Seconds(media::MediaTimestamp time) { return time.timescale ? double(time.ticks) / time.timescale : 0.0; }

media::MediaTimestamp ProjectTime(double seconds) {
  constexpr std::uint32_t scale = 1'000'000;
  return {std::llround(seconds * scale), scale};
}

void ReportFallback(const CodecFallback& fallback) {
  constexpr std::array operations{"Video decode", "Audio decode", "Video encode", "Audio encode"};
  LogWorkbench(WorkbenchLogLevel::Warning, "%s, %s to %s, PTS %.3f: %s [%s]",
      operations[static_cast<std::size_t>(fallback.operation)], fallback.from.c_str(), fallback.to.c_str(),
      fallback.resume_at ? Seconds(*fallback.resume_at) : -1, fallback.cause.message.c_str(),
      fallback.cause.platform_code.c_str());
}

PixelSize ChoosePreviewTextureSize(PixelSize project_canvas_size, float display_scale) {
  const auto short_edge = std::min(project_canvas_size.width, project_canvas_size.height);
  const auto long_edge = std::max(project_canvas_size.width, project_canvas_size.height);
  const auto preferred_short = display_scale >= 2.0F ? 720.0 : 540.0;
  const auto scale = std::min(preferred_short / short_edge, 1280.0 / long_edge);
  if (scale >= 1.0) return project_canvas_size;
  const auto pixels = [scale](std::uint32_t edge) {
    return static_cast<std::uint32_t>(std::max(1L, std::lround(edge * scale / 2.0)) * 2);
  };
  return {pixels(project_canvas_size.width), pixels(project_canvas_size.height)};
}

PixelSize ExportSize(PixelSize project_canvas_size, unsigned short_edge) {
  const auto scale = double(short_edge) / std::min(project_canvas_size.width, project_canvas_size.height);
  const auto even = [scale](unsigned size) {
    return static_cast<unsigned>(std::clamp(std::round(size * scale / 2.0), 1.0, 8192.0) * 2.0);
  };
  return {even(project_canvas_size.width), even(project_canvas_size.height)};
}

std::string ResolutionLabel(unsigned short_edge) { return short_edge == 2160 ? "4K" : std::to_string(short_edge) + "p"; }

constexpr std::uint32_t kWorkbenchExportFrameRate = 24;

bool ProbeExportSize(PixelSize size) {
  if (size.width > 8192 || size.height > 8192) return false;
  auto settings = FileExportSettings::Sdr(size);
  settings.video.frame_rate_numerator = kWorkbenchExportFrameRate;
  return ProbeVideoExport(settings).Succeeded();
}

enum class ExportStage { Rendering, Cancelling, Generated, Saving, Saved, Failed };

struct ExportWork {
  std::stop_source stop;
  std::atomic<float> progress{};
};

struct ExportFile {
  explicit ExportFile(File location) : path(std::move(location)) {}

  ~ExportFile() {
    if (path.Delete()) {
      if (const auto directory = path.Parent()) (void)directory->Delete();
    }
  }
  File path;
};

struct ExportStatus {
  ExportStage stage;
  std::string project_title;
  PixelSize resolution;
  double duration;
  std::shared_ptr<ExportWork> work;
  std::shared_ptr<ExportFile> file;
  std::string error;

  bool operator==(const ExportStatus&) const = default;
};

View ExportPanel(const ThemeSpec& theme, const ExportStatus& status, float progress,
                 std::function<void()> close, std::function<void()> save, std::function<void()> retry) {
  const char* title{};
  const char* message{};
  View activity, actions;
  const auto button = [&](const char* label, const std::function<void()>& action, WorkbenchActionTone tone) {
    return WorkbenchControl(Button(label).OnClick(action), theme, tone);
  };
  switch (status.stage) {
    case ExportStage::Rendering:
      title = "正在导出视频";
      message = progress >= 0.99F ? "正在封装音视频" : "正在合成时间线";
      activity = Column{
        Row{Text(message, TextRole::Label), Spacer().With(Grow()),
            Text(std::to_string(int(progress * 100.0F)) + "%", TextRole::Label)}
            .With(Spacing(8.0F), CrossAlign(CrossAxisAlignment::Center)),
        ProgressBar(progress),
      }.With(Spacing(8.0F), CrossAlign(CrossAxisAlignment::Stretch));
      actions = button("取消导出", close, WorkbenchActionTone::Surface);
      break;
    case ExportStage::Cancelling:
      title = "正在取消导出";
      activity = ProgressBar();
      break;
    case ExportStage::Generated:
      title = status.error.empty() ? "成片已生成" : "无法保存成片";
      if (status.error.empty()) message = "选择保存位置";
      actions = Row{button("返回剪辑", close, WorkbenchActionTone::Surface).With(Grow()),
                    button("保存视频", save, WorkbenchActionTone::Primary).With(Grow())}.With(Spacing(8.0F));
      break;
    case ExportStage::Saving:
      title = "正在保存视频";
      activity = ProgressBar();
      break;
    case ExportStage::Saved:
      title = "视频已保存";
      actions = button("完成", close, WorkbenchActionTone::Primary);
      break;
    case ExportStage::Failed:
      title = "导出未完成";
      actions = Row{button("返回剪辑", close, WorkbenchActionTone::Surface).With(Grow()),
                    button("重新导出", retry, WorkbenchActionTone::Primary).With(Grow())}.With(Spacing(8.0F));
      break;
  }
  const auto spec = "MP4  ·  " + std::to_string(status.resolution.width) + " × " + std::to_string(status.resolution.height) +
      "  ·  " + std::to_string(kWorkbenchExportFrameRate) + " fps";
  return Column{
    Text(title, TextRole::Title),
    Column{
      Text(status.project_title).LineLimit(1).Overflow(TextOverflow::Ellipsis),
      Text(spec, TextRole::Label).With(Foreground(theme.colors.on_surface_variant)),
      Text(WorkbenchTimelineTime(status.duration, true), TextRole::Label).With(Foreground(theme.colors.on_surface_variant)),
    }.With(Padding(12.0F), Spacing(4.0F), Background(theme.colors.surface_container_low), CornerRadius(8.0F),
           CrossAlign(CrossAxisAlignment::Stretch)),
    !status.error.empty() ? View(ScrollView(Column{
      Text(status.error).Style(TextStyle{.font = Font::System(13.0F), .foreground = theme.colors.on_surface_variant}),
    }.With(CrossAlign(CrossAxisAlignment::Stretch))).With(Frame{.max_height = 155.0F})) :
        message && !activity ? View(Text(message)) : View{},
    std::move(activity),
    std::move(actions),
  }.With(Frame{.width = 360.0F}, Padding(20.0F), Spacing(16.0F), Background(theme.colors.surface_container),
         CornerRadius(theme.shapes.medium), CrossAlign(CrossAxisAlignment::Stretch));
}

} // namespace

AssetSource ReadWorkbenchMusic(const File& file) { return InspectTimelineAudio(file); }

bool HasWorkbenchMedia() { return true; }

AssetSource ReadWorkbenchVisual(const File& file) { return InspectTimelineVisual(file); }

[[huxerui::composable]]
View EditorMonitor(WorkbenchContext context, std::shared_ptr<const ProjectSnapshot> project, EditorTransport timeline, bool wide,
                       std::function<void()> back, std::function<void()> project_menu, EditorMonitorViews views,
                       State<std::optional<WorkbenchFrame>> presented,
                       std::function<std::optional<WorkbenchDrag>()> preview_drag) {
  const auto& theme = UseTheme();
  const auto tasks = UseTaskScope();
  const bool has_media = project && project->Range().end.ticks > 0;
  const bool allowed = !context.busy.Get();
  const auto empty_preview = [&](const char* label, bool pending = false) {
    return Column{
      pending ? View(ProgressCircle().With(Frame{.width = 22.0F, .height = 22.0F})) :
          View(Image(app::images::icons_video).Tint(theme.colors.on_surface_variant)
              .With(Frame{.width = 26.0F, .height = 26.0F})),
      Text(label, TextRole::Label).With(Foreground(theme.colors.on_surface_variant)),
    }.With(Spacing(9.0F), MainAlign(MainAxisAlignment::Center), CrossAlign(CrossAxisAlignment::Center));
  };
  View preview;
  View transport{};
  struct PendingPresentation {
    std::mutex mutex;
    std::optional<WorkbenchFrame> latest;
    std::optional<WorkbenchDrag> drag;
    std::uint64_t drag_request{};
    bool posted{};
  };
  struct PreviewSession {
    PixelSize size;
    std::shared_ptr<TimelinePreviewSession> session;
    std::shared_ptr<PendingPresentation> pending;
  };
  const auto player = UseState(PreviewSession{});
  const auto playback = UseState(TimelinePreviewStatus{});
  const auto exporting = context.exporting;
  const auto display_scale = UseService<Resources>()->Configuration().display_scale;
  const auto preview_texture_size = has_media
      ? std::optional(ChoosePreviewTextureSize(project->canvas_size, display_scale)) : std::nullopt;
  Lifecycle([player, playback, presented, preview_texture_size, project, timeline, tasks, strip_preview = views.strip_preview] {
    auto pending = std::make_shared<PendingPresentation>();
    auto present = [tasks, presented, pending](PreviewFrame frame) {
      {
        std::scoped_lock lock(pending->mutex);
        auto drag = frame.transform_request && *frame.transform_request == pending->drag_request ? pending->drag : std::nullopt;
        pending->latest.emplace(WorkbenchFrame{std::move(frame), std::move(drag)});
        if (std::exchange(pending->posted, true)) return;
      }
      tasks.Post([presented, pending] {
        std::optional<WorkbenchFrame> frame;
        {
          std::scoped_lock lock(pending->mutex);
          frame = std::exchange(pending->latest, std::nullopt);
          pending->posted = false;
        }
        try {
          if (frame && frame->preview.Commit()) presented = std::move(frame);
        } catch (const std::exception& error) {
          LogWorkbench(WorkbenchLogLevel::Error, "Cannot present the preview frame: %s", error.what());
        }
      });
    };
    const auto start = ProjectTime(timeline.position.Get());
    std::shared_ptr<TimelinePreviewSession> active;
    auto initial = TimelinePreviewStatus{.pts = start};
    try {
      if (preview_texture_size) active = std::make_shared<TimelinePreviewSession>(
          project, *preview_texture_size, std::move(present), TimelinePreviewOptions{.start = start, .on_fallback = ReportFallback});
    } catch (const std::exception& error) {
      initial.error = error.what();
    }
    player = PreviewSession{preview_texture_size.value_or(PixelSize{}), active, std::move(pending)};
    strip_preview = active;
    playback = std::move(initial);
    presented = std::nullopt;
    return [active, strip_preview] {
      if (active) active->Close();
      if (strip_preview.Get() == active) strip_preview = std::shared_ptr<TimelinePreviewSession>{};
    };
  }, preview_texture_size);
  const auto session = player.Get();
  const auto active = preview_texture_size && *preview_texture_size == session.size ? session.session : nullptr;
  const auto picture = views.crop ? views.crop->preview : views.prepared_preview ? views.prepared_preview : project;
  const bool editing_preview = bool(views.finish_preview_edit);
  Lifecycle([active, picture, timeline] {
    if (!active || !picture) return;
    active->Pause();
    active->ApplyProject(picture, ProjectTime(timeline.position.Get()));
  }, active, picture);
  Lifecycle([active, editing_preview] {
    if (active && editing_preview) active->Pause();
  }, active, editing_preview);
  const auto drag = preview_drag ? preview_drag() : std::nullopt;
  Lifecycle([active, pending = session.pending, drag] {
    if (!active) return;
    if (drag) active->Pause();
    std::scoped_lock lock(pending->mutex);
    pending->drag_request = drag ? active->SetTransformDelta(drag->target, drag->delta) : 0;
    pending->drag = drag;
    if (!drag) active->ClearTransform();
  }, active, drag);
  const auto seek = timeline.seek.Get();
  Lifecycle([active, picture, timeline, playback, seek] {
    if (!active || !picture || !seek || active->Status().closed) return;
    timeline.seek = std::nullopt;
    const auto at = ProjectTime(*seek);
    playback = TimelinePreviewStatus{.pts = at};
    if (timeline.scrubbing.Get()) active->Pause();
    active->Seek(at);
  }, active, picture, seek);
  Lifecycle([active, tasks, playback, timeline] {
    TaskHandle poll;
    if (active) poll = tasks.Launch([active, playback, timeline]() -> Task<void> {
      for (;;) {
        const auto state = active->Status();
        if (state.closed) break;
        const auto previous = playback.Get();
        if (state != previous) playback = state;
        const auto seconds = Seconds(state.pts);
        if (state.ready && (state.playing || previous.playing) && !timeline.scrubbing.Get() && !timeline.seek.Get() &&
            seconds != timeline.position.Get())
          timeline.position = seconds;
        co_await Delay(std::chrono::milliseconds(60));
      }
    });
    return [poll] { poll.Cancel(); };
  }, active, picture);
  const auto duration = has_media ? Seconds(project->Range().end) : 0.0;
  const auto status = playback.Get();
  const auto reported_preview_error = UseState(std::string{});
  Lifecycle([context, reported_preview_error, failure = status.error] {
    if (failure.empty() || reported_preview_error.Get() == failure) return;
    reported_preview_error = failure;
    LogWorkbench(WorkbenchLogLevel::Error, "Timeline preview failed: %s", failure.c_str());
    if (!context.exporting.Get()) context.ReportError("无法预览工程", failure);
  }, status.error);
  const auto shown = presented.Get();
  View canvas_controls;
  if (has_media) {
    if (active && shown) {
      preview = WorkbenchVideoPicture(shown->preview.texture).With(Grow());
      if (views.preview_controls) canvas_controls = views.preview_controls(*shown, shown->preview.project == picture);
    } else if (!exporting.Get()) {
      preview = status.error.empty() ? empty_preview("正在准备预览…", true) : empty_preview("预览不可用");
    }
  } else preview = empty_preview("导入素材开始剪辑");
  const auto play = [active, picture] {
    if (!active || !picture) return;
    const auto status = active->Status();
    if (status.closed) return;
    if (status.playing) active->Pause();
    else active->Play();
  };
  const auto document = context.document.Get();
  const auto change_history = [context](bool redo) {
    auto next = context.document.Get();
    if (!next || context.busy.Get()) return;
    try {
      if (redo ? next->project->Redo() : next->project->Undo()) {
        next->revision = next->project->Snapshot();
        context.document = std::move(next);
      }
    } catch (const std::exception& failure) {
      context.ReportError(redo ? "无法重做" : "无法撤销", failure.what());
    }
  };
  const auto restart = [timeline] {
    timeline.position = 0.0;
    timeline.seek = 0.0;
  };
  const auto clock = WorkbenchTimelineTime(std::clamp(timeline.position.Get(), 0.0, duration), true) +
      " / " + WorkbenchTimelineTime(duration, false);
  View position = Text(clock).Style(TextStyle{.font = Font::Monospace(11.0F),
                                             .foreground = theme.colors.on_surface_variant}).LineLimit(1);
  if (active && allowed) {
    position = std::move(position).With(Padding(EdgeInsets::Symmetric(0.0F, 9.0F)),
        Semantics{.role = SemanticRole::Button, .label = clock + "，回到起点"}).OnClick(restart);
  }
  transport = Row{
    Row{std::move(position), Spacer()}.With(Grow(), CrossAlign(CrossAxisAlignment::Center)),
    WorkbenchCompactAction(Image(status.playing ? app::images::icons_pause : app::images::icons_play)
        .With(InheritForeground{}, Frame{.width = 19.0F, .height = 19.0F}),
        status.playing ? "暂停" : "播放", theme, play, allowed && bool(active) && !editing_preview)
        .With(Frame{.width = 46.0F, .height = 36.0F}),
    views.preview_only ? View(Spacer().With(Grow())) : View(Row {
      Spacer(),
      WorkbenchTool(app::images::icons_undo, "撤销", theme, [change_history] { change_history(false); },
                    allowed && !editing_preview && document && document->project->CanUndo(), false),
      WorkbenchTool(app::images::icons_redo, "重做", theme, [change_history] { change_history(true); },
                    allowed && !editing_preview && document && document->project->CanRedo(), false),
    }.With(Grow(), CrossAlign(CrossAxisAlignment::Center))),
  }.With(Frame{.height = 48.0F}, Padding(EdgeInsets::Symmetric(12.0F, 0.0F)),
        CrossAlign(CrossAxisAlignment::Center), Background(theme.colors.surface));

  const auto export_menu = UseMenu();
  const auto export_anchor = UseViewHandle();
  const auto export_height = UseState(1080U);
  const auto export_status = UseState(std::optional<ExportStatus>{});
  const auto export_progress = UseState(0.0F);
  const auto export_view = export_status.Get();
  const auto export_work = export_view ? export_view->work : nullptr;
  Lifecycle([tasks, export_status, export_progress, export_work] {
    TaskHandle poll;
    if (export_work) poll = tasks.Launch([=]() -> Task<void> {
      while (const auto current = export_status.Get()) {
        if (current->work != export_work) break;
        export_progress = export_work->progress.load(std::memory_order_relaxed);
        co_await Delay(std::chrono::milliseconds(100));
      }
    });
    return [poll] { poll.Cancel(); };
  }, export_work);
  const auto export_probe = UseState(std::optional<std::pair<PixelSize, bool>>{});
  const auto largest = has_media && !views.preview_only ? std::optional(ExportSize(project->canvas_size, 2160U)) : std::nullopt;
  Lifecycle([tasks, export_probe, largest] {
    TaskHandle probe;
    if (largest) probe = tasks.Launch([export_probe, largest]() -> Task<void> {
      const auto supported = co_await RunWorker([size = *largest] { return ProbeExportSize(size); });
      export_probe = std::pair{*largest, supported};
    });
    return [probe] { probe.Cancel(); };
  }, largest);
  const auto probed = export_probe.Get();
  const bool high_resolution = probed && largest == probed->first && probed->second;
  const auto selected_height = export_height.Get();
  const auto resolution = has_media ? ExportSize(project->canvas_size, selected_height) : PixelSize{};
  const auto fits_encoder = [high_resolution](PixelSize size, unsigned height) {
    return size.width <= 8192 && size.height <= 8192 && (height != 2160 || high_resolution);
  };
  const auto show_resolutions = [=] {
    std::vector<MenuEntry> choices;
    for (auto height : {720U, 1080U, 2160U}) {
      const auto size = ExportSize(project->canvas_size, height);
      choices.emplace_back(MenuItem(ResolutionLabel(height) + "  " + std::to_string(size.width) + "×" +
          std::to_string(size.height), [export_height, height] { export_height = height; })
          .Checked(selected_height == height).Enabled(fits_encoder(size, height)));
    }
    export_menu.Show(export_anchor, std::move(choices));
  };
  const auto begin_export = [=, finish = views.finish_preview_edit] {
    if (!has_media || context.busy.Get()) return;
    if (finish && !finish()) return;
    const auto current = context.document.Get();
    if (!current) return;
    const auto revision = current->revision;
    const auto work = std::make_shared<ExportWork>();
    export_progress = 0.0F;
    export_status = ExportStatus{ExportStage::Rendering, document ? document->title : "剪辑工程", resolution, duration, work};
    RunWorkbenchAction(context, [=]() -> Task<void> {
      exporting = true;
      try {
        auto preview = player.Get().session;
        auto encoded = co_await RunWorker([cache = context.cache, revision, resolution, work,
                                           preview = std::move(preview)] {
          const auto output = std::make_shared<ExportFile>(WorkbenchOutput(cache, "Exports", "成片.mp4"));
          auto settings = FileExportSettings::Sdr(resolution);
          settings.video.frame_rate_numerator = kWorkbenchExportFrameRate;
          ExportProject(revision, output->path, settings, {
              .on_fallback = ReportFallback,
              .on_progress = [work](double progress) {
                work->progress.store(static_cast<float>(progress), std::memory_order_relaxed);
              },
              .stop = work->stop.get_token(),
              .preview = preview.get(),
          });
          return output;
        });
        export_status.Update([&](auto& current) {
          current->stage = ExportStage::Generated;
          current->work.reset();
          current->file = std::move(encoded);
        });
      } catch (const std::exception& error) {
        export_status.Update([&](auto& current) {
          current->stage = ExportStage::Failed;
          current->work.reset();
          current->error = error.what();
        });
      }
      exporting = false;
      if (work->stop.stop_requested()) export_status = std::nullopt;
    });
  };
  const auto close_export = [export_status] {
    const auto current = export_status.Get();
    if (!current || current->stage == ExportStage::Saving || current->stage == ExportStage::Cancelling) return;
    if (current->work) {
      current->work->stop.request_stop();
      export_status.Update([](auto& next) { next->stage = ExportStage::Cancelling; });
    } else {
      export_status = std::nullopt;
    }
  };
  const auto save_export = [context, export_status] {
    const auto current = export_status.Get();
    if (!current || current->stage != ExportStage::Generated || context.busy.Get()) return;
    export_status.Update([](auto& next) {
      next->stage = ExportStage::Saving;
      next->error.clear();
    });
    RunWorkbenchAction(context, [context, export_status, file = current->file]() -> Task<void> {
      bool saved = false;
      std::string error;
      try {
        saved = co_await context.picker->SaveFileAsync(file->path, {"成片.mp4", {"MP4 视频", {"mp4"}, {"video/mp4"}}});
      } catch (const std::exception& failure) { error = failure.what(); }
      export_status.Update([&](auto& next) {
        next->stage = saved ? ExportStage::Saved : ExportStage::Generated;
        next->error = std::move(error);
        if (saved) next->file.reset();
      });
    });
  };
  if (views.crop) {
    auto frame = shown && shown->preview.project == picture ? std::optional{shown->preview} : std::nullopt;
    return WorkbenchCropEditor(*views.crop, views.crop_draft, timeline, std::move(frame), status, wide, active, play,
        [active] { if (active) active->Pause(); }, std::move(views.commit_crop), std::move(views.cancel_crop));
  }
  auto stage = Column{
    Stack{
      std::move(preview),
      std::move(canvas_controls),
    }
        .With(Grow(), Frame{.min_height = 110.0F}, Background(theme.colors.background),
              Align(HorizontalAlignment::Stretch, VerticalAlignment::Stretch), ClipChildren{}),
    std::move(transport),
  }.With(Grow(), CrossAlign(CrossAxisAlignment::Stretch));
  if (views.preview_only) return stage;
  View monitor = Column{
    Row{
      wide ? View{} : WorkbenchBack(views.back_label,
                                   theme, std::move(back), allowed),
      Column{
        Text(document ? document->title : "剪辑工程")
            .Style(TextStyle{.font = Font::System(14.0F).WithWeight(FontWeight::SemiBold),
                             .foreground = theme.colors.on_surface})
            .LineLimit(1).Overflow(TextOverflow::Ellipsis),
        document ? View(Text(document->HasUnsavedChanges() ? "草稿未保存" : "草稿已保存")
             .Style(TextStyle{.font = Font::System(10.0F), .foreground = theme.colors.on_surface_variant})) : View{},
      }.With(Spacing(2.0F), Grow(), Frame{.min_width = 0.0F}),
      WorkbenchCompactAction(Image(app::images::icons_more).With(InheritForeground{}, Frame{.width = 12.0F, .height = 12.0F}),
                             "工程菜单", theme,
                             std::move(project_menu), allowed),
      has_media ? WorkbenchCompactAction(Row{
        Text(ResolutionLabel(selected_height)).Style(TextStyle{.font = Font::System(12.0F).WithWeight(FontWeight::SemiBold)})
            .With(InheritForeground{}),
        Image(app::images::icons_dropdown).With(InheritForeground{}, Frame{.width = 7.0F, .height = 12.0F}),
      }.With(Spacing(3.0F), CrossAlign(CrossAxisAlignment::Center)), "导出分辨率 " + ResolutionLabel(selected_height),
          theme, show_resolutions, allowed).With(export_anchor) : View{},
      WorkbenchControl(Button(wide ? "导出 MP4" : "导出").OnClick(begin_export)
          .With(Enabled(allowed && has_media && fits_encoder(resolution, selected_height) &&
                        context.picker->CanSaveFiles())),
          theme, WorkbenchActionTone::Primary, true),
    }.With(Frame{.height = 54.0F}, Padding(EdgeInsets::Symmetric(wide ? 18.0F : 8.0F, 0.0F)),
           Spacing(6.0F), CrossAlign(CrossAxisAlignment::Center)),
    Divider(),
    wide ? View(Row{std::move(views.media), std::move(stage), std::move(views.inspector)}
        .With(Grow(), Spacing(8.0F), Padding(8.0F), CrossAlign(CrossAxisAlignment::Stretch))) : View(std::move(stage)),
    Divider(),
  }.With(Background(theme.colors.surface), CrossAlign(CrossAxisAlignment::Stretch));
  if (export_view) {
    const auto progress = export_progress.Get();
    monitor = std::move(monitor).With(Dialog{
        .visible = true,
        .content = [=] { return ExportPanel(theme, *export_view, progress, close_export, save_export, begin_export); },
        .dismiss_on_cancel = true,
        .on_dismiss_request = close_export,
    });
  }
  return monitor;
}

std::shared_ptr<const StripResult> UseEditorStrip(std::shared_ptr<const ProjectSnapshot> project, StripViewport visible,
                                                 std::shared_ptr<TimelinePreviewSession> preview) {
  if (preview && (!project || !std::ranges::any_of(project->tracks, [&](const auto& track) {
        return track.kind == media::TrackKind::Video && std::ranges::any_of(track.clips, [&](const auto& clip) {
          const auto range = clip.placement.timeline;
          return !clip.placement.source.track && range.start.Compare(visible.range.end) == -1 &&
                 visible.range.start.Compare(range.end) == -1;
        });
      }))) preview.reset();
  const auto tasks = UseTaskScope();
  const auto worker = UseState(std::shared_ptr<StripWorker>{});
  const auto generation = UseState(std::uint64_t{});
  using Sample = std::pair<std::shared_ptr<const ProjectSnapshot>, std::shared_ptr<const StripResult>>;
  struct PendingStrip {
    std::mutex mutex;
    std::shared_ptr<const StripResult> latest;
    bool complete{};
    bool queued{};
  };
  const auto result = UseState(Sample{});
  Lifecycle([worker] {
    worker = std::make_shared<StripWorker>(OpenCanvasThumbnailSource());
  });
  const auto sampler = worker.Get();
  const auto [previous, cached] = result.Get();
  if (project && previous && project != previous && SameStripInputs(*previous, *project)) project = previous;
  const auto displayed = project == previous ? cached :
      project && cached ? RetainStripSamples(*cached, *previous, project) : nullptr;
  Lifecycle([=] {
    std::uint64_t request{};
    if (result->first != project) result = Sample{project, displayed};
    if (sampler && project && visible.range.start.Compare(visible.range.end) == -1) {
      auto pending = std::make_shared<PendingStrip>();
      const auto deliver = [tasks, generation, result, project, pending](std::shared_ptr<const StripResult> strip, bool complete) {
        {
          std::scoped_lock lock(pending->mutex);
          pending->latest = std::move(strip);
          pending->complete = complete;
          if (std::exchange(pending->queued, true)) return;
        }
        tasks.Post([generation, result, project, pending] {
          std::shared_ptr<const StripResult> strip;
          bool complete;
          {
            std::scoped_lock lock(pending->mutex);
            strip = std::move(pending->latest);
            complete = pending->complete;
            pending->queued = false;
          }
          if (generation.Get() != strip->generation) return;
          const auto current = result.Get();
          result = Sample{project, UpdateStripSamples(current.first == project ? current.second : nullptr,
                                                     std::move(strip), complete)};
        });
      };
      request = sampler->Schedule(project, visible, [deliver](auto strip) { deliver(std::move(strip), true); },
                                                  [deliver](auto strip) { deliver(std::move(strip), false); }, preview);
    }
    generation = request;
    return [sampler, request] { if (request) sampler->Cancel(request); };
  }, sampler, project, visible, preview);
  return displayed;
}

} // namespace avkit_preview
