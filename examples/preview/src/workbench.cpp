#include <algorithm>

#include <huxerui/avkit/template.h>
#include <array>
#include <cctype>
#include <cmath>
#include <iomanip>
#include <sstream>
#include <stdexcept>
#include <utility>

#include <huxerui/media_library.h>

#include "app_resources.h"

#include "capture_preview.h"
#include "workbench_media.h"
#include "workbench_overlay.h"

namespace avkit_preview {
namespace {

using namespace huxerui;
using namespace huxerui::avkit;

Task<File> ImportWorkbenchReference(const File& data, const FileReference& picked,
                                   std::string directory, std::string fallback) {
  auto name = picked.Name();
  if (name.empty() || name == "." || name == ".." || name.find_first_of("/\\") != std::string::npos)
    name = std::move(fallback);
  const auto destination = WorkbenchOutput(data, directory, name);
  if (!co_await picked.ImportToAsync(destination)) throw std::runtime_error("无法复制所选文件");
  co_return destination;
}

void SelectWorkbenchMedia(const WorkbenchContext& context, WorkbenchMediaRequest request) {
  if (context.browse_library.Get()) {
    context.media_request = std::make_shared<const WorkbenchMediaRequest>(std::move(request));
    return;
  }
  RunWorkbenchAction(context, [context, request = std::move(request)]() -> Task<void> {
    if (!request.include_photos) {
      const auto selected = co_await PickWorkbenchFile(context, WorkbenchMovieFilter(), "Media", "movie.mp4");
      if (selected) co_await request.confirmed(std::vector<File>{*selected});
      co_return;
    }
    auto filter = WorkbenchMovieFilter();
    filter.name = "视频和图片";
    filter.extensions.insert(filter.extensions.end(), {"jpg", "jpeg", "png"});
    filter.content_types.insert(filter.content_types.end(), {"image/jpeg", "image/png"});
    const auto picked = co_await context.picker->OpenFilesAsync(std::move(filter));
    if (picked.empty()) co_return;
    std::vector<File> files;
    for (const auto& file : picked)
      files.push_back(co_await ImportWorkbenchReference(context.data, file, "Media", "media"));
    co_await request.confirmed(std::move(files));
  }, "无法导入素材");
}

struct Preset {
  const char* key;
  const char* title;
  const char* description;
  const char* layout;
  ImageResource image;
  std::optional<RawResource> manifest;
};

const std::array kPresets{
    Preset{"motion-reel", "AVKit 运镜样片 · 红袖", "红绸折叠、三面分镜、旋入镜心。", "16:9  ·  30 秒  ·  内置素材",
           app::images::workbench_motion_reel, app::raw::motion_reel_template_json},
    Preset{"stage-cut", "舞台快剪", "两段视频依次拼接，每段最多六秒。", "16:9  ·  2 段素材  ·  12 秒", app::images::workbench_stage},
    Preset{"portrait", "竖屏记录", "两段视频排进竖屏画布，每段最多五秒。", "9:16  ·  2 段素材", app::images::workbench_portrait},
    Preset{"picture-in-picture", "双镜头", "两段视频同时播放，保留主镜头音轨。", "画中画  ·  2 段素材", app::images::workbench_dissolve},
    Preset{"pag-dissolve", "双镜渐变", "两份素材进入同一个 PAG 合成，可在剪辑中分别替换。", "PAG 合成  ·  2 份素材", app::images::workbench_dissolve},
    Preset{"stage-scene", "舞台现场", "为一段视频加上星光、美颜和变声。", "16:9  ·  1 段素材", app::images::workbench_stage},
    Preset{"beat-cut", "卡点快剪", "按配乐拍点安排三段镜头，可以换歌。", "16:9  ·  3 段素材",
           app::images::workbench_stage, app::raw::music_beat_cut_template_json},
};

ThemeSpec WorkbenchTheme() {
  auto theme = MaterialDarkThemeSpec();
  theme.colors.background = Color::Rgb(10, 11, 13);
  theme.colors.surface = Color::Rgb(19, 21, 25);
  theme.colors.surface_container_low = Color::Rgb(22, 24, 28);
  theme.colors.surface_container = Color::Rgb(27, 30, 35);
  theme.colors.surface_container_high = Color::Rgb(39, 43, 51);
  theme.colors.surface_container_highest = Color::Rgb(48, 53, 62);
  theme.colors.on_surface = Color::Rgb(244, 245, 246);
  theme.colors.on_surface_variant = Color::Rgb(171, 177, 188);
  theme.colors.primary = Color::Rgb(207, 247, 118);
  theme.colors.on_primary = Color::Rgb(21, 28, 12);
  theme.colors.secondary_container = Color::Rgb(37, 46, 29);
  theme.colors.on_secondary_container = theme.colors.primary;
  theme.colors.outline = Color::Rgb(40, 43, 50);
  theme.shapes.medium = 12.0F;
  return theme;
}

View WorkbenchErrorDialog(const ThemeSpec& theme, const WorkbenchError& error, std::function<void()> close) {
  return Column {
    Text(error.title).Style(TextStyle{.font = Font::System(19.0F).WithWeight(FontWeight::SemiBold),
                                      .foreground = theme.colors.on_surface}),
    ScrollView(Column {
      Text(error.detail)
          .Style(TextStyle{.font = Font::System(13.0F), .foreground = theme.colors.on_surface_variant}),
    }.With(CrossAlign(CrossAxisAlignment::Stretch))).With(Frame{.max_height = 176.0F}),
    Row {
      WorkbenchControl(Button("知道了").OnClick(std::move(close)), theme, WorkbenchActionTone::Primary),
    }.With(MainAlign(MainAxisAlignment::End)),
  }.With(Padding(20.0F), Spacing(14.0F), Frame{.width = 380.0F}, CrossAlign(CrossAxisAlignment::Stretch),
         Background(theme.colors.surface_container), CornerRadius(theme.shapes.medium));
}

View Cover(ImageResource image, float height) {
  return Image(image).Fit(ImageFit::Cover).With(Frame{.height = height});
}

void OpenDocument(const WorkbenchContext& context, State<WorkbenchPage> page, std::optional<File> stored = {}) {
  RunWorkbenchAction(context, [context, page, stored = std::move(stored)]() -> Task<void> {
    auto file = stored;
    if (!file) file = co_await PickWorkbenchFile(context, WorkbenchProjectFilter(), "Projects", "project.avkit");
    if (!file) co_return;
    if (const auto current = context.document.Get(); current && current->HasUnsavedChanges())
      co_await SaveWorkbenchDocument(context);
    auto opened = co_await RunWorker([source = *file, resources = context.Inputs()] { return OpenWorkbenchProject(source, resources); });
    context.document = std::move(opened);
    page = WorkbenchPage::Edit;
  }, "无法打开工程");
}

View Entry(const ThemeSpec& theme, ImageResource icon, const char* title, const char* detail,
           std::function<void()> open, bool enabled, bool primary) {
  const auto surface = primary ? theme.colors.primary : theme.colors.surface_container_low;
  const auto ink = primary ? theme.colors.on_primary : theme.colors.on_surface;
  const auto secondary = primary ? Color::Rgb(50, 60, 26) : theme.colors.on_surface_variant;
  return View(Column {
    Row {
      Image(icon).Tint(ink).With(Frame{.width = 27.0F, .height = 27.0F}),
      Spacer(),
      Image(app::images::icons_chevron_right).Tint(secondary).With(Frame{.width = 16.0F, .height = 16.0F}),
    }.With(CrossAlign(CrossAxisAlignment::Center)),
    Spacer(),
    Text(title).Style(TextStyle{.font = Font::System(18.0F).WithWeight(FontWeight::SemiBold), .foreground = ink}),
    Text(detail).Style(TextStyle{.font = Font::System(11.0F), .foreground = secondary})
        .LineLimit(1).Overflow(TextOverflow::Ellipsis),
  }.With(Frame{.height = primary ? 125.0F : 116.0F}, Padding(14.0F), Spacing(2.0F),
         CrossAlign(CrossAxisAlignment::Stretch), Background(surface),
         CornerRadius(theme.shapes.medium), Enabled(enabled), Opacity(enabled ? 1.0F : 0.55F),
         Indication{.focus = IndicationLayer{.border = Border{ink, 2.0F}}, .hover = IndicationLayer{
             .fill = Color::Rgb(255, 255, 255, 0.06F)}, .press = IndicationLayer{
             .fill = Color::Rgb(0, 0, 0, 0.09F)}},
         Semantics{.role = SemanticRole::Button, .label = title})).OnClick(std::move(open));
}

[[huxerui::composable]]
View Home(WorkbenchContext context, State<WorkbenchPage> page, bool wide) {
  const auto& theme = UseTheme();
  const auto tasks = UseTaskScope();
  const auto recent = UseState(std::vector<File>{});
  Lifecycle([context, tasks, recent] {
    tasks.Launch([context, recent]() -> Task<void> {
      try {
        recent = co_await RunWorker([data = context.data] { return RecentWorkbenchProjects(data); });
      } catch (const std::exception& failure) {
        context.ReportError("无法读取最近工程", failure.what());
      }
    });
  });

  const bool busy = context.busy.Get();
  const auto files = recent.Get();
  const auto current = context.document.Get();
  const auto new_project = [context, page] { StartWorkbenchProject(context, [page] { page = WorkbenchPage::Edit; }); };
  auto create = Entry(theme, app::images::icons_add, "新建剪辑", "从视频和图片开始", new_project,
      !busy && HasWorkbenchMedia() && CanSelectWorkbenchVideo(context), true);
  auto tools = Row {
    Entry(theme, app::images::icons_video, "录制", "拍照与录像", [page] { page = WorkbenchPage::Capture; }, !busy, false).With(Grow()),
    Entry(theme, app::images::icons_layout, "模板", "套用模板生成工程", [page] { page = WorkbenchPage::Templates; }, !busy, false).With(Grow()),
  }.With(Spacing(10.0F), CrossAlign(CrossAxisAlignment::Center));
  View entries = wide ? View(Row{std::move(create).With(Grow()), std::move(tools).With(Grow(2.0F))}
      .With(Spacing(12.0F), CrossAlign(CrossAxisAlignment::Center))) :
      View(Column{std::move(create), std::move(tools)}.With(Spacing(10.0F), CrossAlign(CrossAxisAlignment::Stretch)));
  const auto project_icon = [&] {
    return Image(app::images::icons_project).Tint(theme.colors.on_surface_variant)
        .With(Frame{.width = 22.0F, .height = 22.0F});
  };
  View resume;
  if (current) {
    resume = Row {
      project_icon(),
      Column {
        Text(current->title, TextRole::Label).LineLimit(1).Overflow(TextOverflow::Ellipsis),
        Text(current->HasUnsavedChanges() ? "未保存的草稿" : "当前工程").Style(
            TextStyle{.font = Font::System(11.0F), .foreground = theme.colors.on_surface_variant}),
      }.With(Spacing(3.0F), Grow()),
      WorkbenchControl(Button("继续剪辑").OnClick([page] { page = WorkbenchPage::Edit; }).With(Enabled(!busy)), theme,
                       WorkbenchActionTone::Surface, true),
    }.With(Frame{.height = 66.0F}, Padding(12.0F), Spacing(11.0F), CrossAlign(CrossAxisAlignment::Center),
           Background(theme.colors.surface_container_low), CornerRadius(theme.shapes.medium));
  }
  std::vector<View> rows;
  for (const auto& file : files) {
    if (current && current->file && current->file->Path() == file.Path()) continue;
    rows.push_back(View(Row {
      project_icon(),
      Text(file.Stem(), TextRole::Label).LineLimit(1).Overflow(TextOverflow::Ellipsis).With(Grow()),
      Image(app::images::icons_chevron_right).Tint(theme.colors.on_surface_variant)
          .With(Frame{.width = 16.0F, .height = 16.0F}),
    }.With(Frame{.height = 54.0F}, Padding(12.0F), Spacing(10.0F), CrossAlign(CrossAxisAlignment::Center),
           Background(theme.colors.surface_container_low), CornerRadius(8.0F), Enabled(!busy),
           Semantics{.role = SemanticRole::Button, .label = file.Stem()}))
        .OnClick([context, page, file] { OpenDocument(context, page, file); }).Key(file.Path()));
  }
  if (rows.empty()) rows.push_back(Text(files.empty() ? "暂无已保存的工程" : "暂无其他工程", TextRole::Label)
      .With(Foreground(theme.colors.on_surface_variant), Padding(EdgeInsets::Symmetric(12.0F, 16.0F)),
            Background(theme.colors.surface_container_low), CornerRadius(8.0F)));
  auto heading = Row{
    Text("工作台").Style(TextStyle{.font = Font::System(wide ? 34.0F : 27.0F).WithWeight(FontWeight::SemiBold),
                               .foreground = theme.colors.on_surface}).With(Grow()),
    WorkbenchControl(Button("打开工程").OnClick([context, page] { OpenDocument(context, page); })
        .With(Enabled(!busy && context.picker->CanOpenFiles())), theme, WorkbenchActionTone::Surface, true),
  }.With(CrossAlign(CrossAxisAlignment::Center));
  return ScrollView(Column {
    Column{
      std::move(heading),
      std::move(entries),
      std::move(resume),
      Column{
        Text("最近工程", TextRole::Title),
        Column(std::move(rows)).With(Spacing(5.0F), CrossAlign(CrossAxisAlignment::Stretch)),
      }.With(Spacing(9.0F), CrossAlign(CrossAxisAlignment::Stretch)),
    }.With(Frame{.max_width = 1040.0F}, Spacing(18.0F), CrossAlign(CrossAxisAlignment::Stretch)),
  }.With(Padding(wide ? 26.0F : 16.0F), CrossAlign(CrossAxisAlignment::Center)));
}

[[huxerui::composable]]
View BeatCutPreview(WorkbenchContext context, std::shared_ptr<const ProjectSnapshot> revision, bool wide,
                    std::function<void()> change, std::function<void()> accept) {
  const auto& theme = UseTheme();
  const EditorTransport transport{UseState(0.0), UseState(std::optional<double>{}), UseState(false)};
  const auto presented = UseState(std::optional<WorkbenchFrame>{});
  EditorMonitorViews monitor;
  monitor.strip_preview = UseState(std::shared_ptr<TimelinePreviewSession>{});
  monitor.preview_only = true;
  const auto enabled = !context.busy.Get();
  return Column {
    EditorMonitor(context, std::move(revision), transport, wide, {}, {}, std::move(monitor), presented, {}).With(Grow()),
    Divider(),
    Row {
      WorkbenchControl(Button("返回选材").OnClick(std::move(change)).With(Enabled(enabled)), theme),
      Spacer(),
      WorkbenchControl(Button("应用并进入剪辑").OnClick(std::move(accept)).With(Enabled(enabled)),
                       theme, WorkbenchActionTone::Primary),
    }.With(Padding(12.0F), Spacing(8.0F), CrossAlign(CrossAxisAlignment::Center)),
  }.With(CrossAlign(CrossAxisAlignment::Stretch));
}

[[huxerui::composable]]
View Templates(WorkbenchContext context, State<WorkbenchPage> page, State<bool> detail, bool wide) {
  struct Selection {
    ResourceRef reference;
    std::shared_ptr<const SceneTemplate> source;
    std::string error;

    bool operator==(const Selection&) const = default;
  };
  const auto& theme = UseTheme();
  const auto which = UseState(std::size_t{});
  const auto inputs = UseState(std::vector<std::optional<AssetSource>>{});
  const auto music = UseState(std::optional<File>{});
  const auto candidate = UseState(std::shared_ptr<const WorkbenchTemplateCandidate>{});
  const auto worker = UseState(std::shared_ptr<WorkerSequence>{});
  const auto selection = UseState(Selection{});
  const auto resources = UseService<Resources>();
  const auto templates = context.resources;
  const auto& preset = kPresets[which.Get()];
  const ResourceRef reference{preset.key};
  Lifecycle([selection, templates, resources, reference, manifest = preset.manifest] {
    if (!templates) return;
    try {
      auto source = manifest ? SceneTemplate::FromJson(resources->GetRawResource(*manifest).ReadString(true))
                             : SceneTemplate::FromResource(*templates, reference);
      if (manifest && source.reference != reference) throw std::invalid_argument("模板资源键不匹配");
      selection = Selection{reference, std::make_shared<const SceneTemplate>(std::move(source)), {}};
    } catch (const std::exception& error) {
      selection = Selection{reference, {}, error.what()};
    }
  }, resources, templates, reference, preset.manifest);
  const auto loaded = selection.Get();
  const auto source = loaded.reference == reference ? loaded.source : nullptr;
  const auto template_error = loaded.reference == reference ? loaded.error : std::string{};
  std::vector<std::string> names;
  const bool beat_cut = source && source->beat_cut.has_value();
  if (source)
    for (const auto& slot : source->media_slots)
      if (!slot.default_resource) names.push_back(slot.name);
  Lifecycle([context, template_error, detail, wide] {
    if ((wide || detail.Get()) && !template_error.empty()) context.ReportError("无法读取模板", template_error);
  }, reference, template_error, detail, wide);
  Lifecycle([candidate, detail, wide] {
    if (!wide && !detail.Get()) candidate = nullptr;
  }, detail, wide);
  if (const auto prepared = candidate.Get(); prepared && (wide || detail.Get())) {
    const auto accept = [context, page, prepared, title = std::string(preset.title)] {
      RunWorkbenchAction(context, [context, page, prepared, title]() -> Task<void> {
        if (const auto current = context.document.Get(); current && current->HasUnsavedChanges())
          co_await SaveWorkbenchDocument(context);
        const auto revision = prepared->project->CommitEdit(prepared->edit);
        context.document = WorkbenchDocument{prepared->project, revision, {}, title};
        page = WorkbenchPage::Edit;
      }, "无法应用模板");
    };
    return BeatCutPreview(context, prepared->edit.Snapshot(), wide, [candidate] { candidate = nullptr; }, accept);
  }
  const bool busy = context.busy.Get();
  const auto card = [&](std::size_t index, float height) {
    const auto& item = kPresets[index];
    const bool selected = wide && index == which.Get();
    return View(Column{
      Cover(item.image, height),
      Column{
        Row{
          Text(item.title).Style(TextStyle{.font = Font::System(15.0F).WithWeight(FontWeight::SemiBold),
              .foreground = selected ? theme.colors.primary : theme.colors.on_surface}).With(Grow()),
          Image(app::images::icons_chevron_right).Tint(theme.colors.on_surface_variant)
              .With(Frame{.width = 13.0F, .height = 13.0F}),
        }.With(CrossAlign(CrossAxisAlignment::Center)),
        Text(item.layout).Style(TextStyle{.font = Font::System(10.0F), .foreground = theme.colors.on_surface_variant})
            .LineLimit(1).Overflow(TextOverflow::Ellipsis),
      }.With(Padding(10.0F), Spacing(3.0F), CrossAlign(CrossAxisAlignment::Stretch)),
    }.With(CrossAlign(CrossAxisAlignment::Stretch), Background(theme.colors.surface_container_low),
        CornerRadius(theme.shapes.medium), Border{selected ? theme.colors.primary : theme.colors.outline, 1.0F},
        ClipChildren{}, Enabled(!busy), Semantics{.role = SemanticRole::Button, .label = item.title, .selected = selected}))
        .OnClick([which, detail, inputs, music, index] {
          if (which.Get() != index) {
            inputs = std::vector<std::optional<AssetSource>>{};
            music = std::nullopt;
          }
          which = index;
          detail = true;
        });
  };
  std::vector<View> cards;
  if (wide) {
    for (std::size_t i = 0; i < kPresets.size(); ++i) cards.push_back(card(i, 96.0F));
  } else {
    cards.push_back(card(0, 162.0F));
    for (std::size_t i = 1; i < kPresets.size(); i += 2) {
      auto next = i + 1 < kPresets.size() ? card(i + 1, 119.0F) : View(Spacer());
      cards.push_back(Row{card(i, 119.0F).With(Grow()), std::move(next).With(Grow())}.With(Spacing(10.0F)));
    }
  }
  View catalog = Column(std::move(cards)).With(Spacing(12.0F), CrossAlign(CrossAxisAlignment::Stretch));
  if (!wide && !detail.Get())
    return ScrollView(std::move(catalog).With(Padding(16.0F)));
  auto bound = inputs.Get();
  bound.resize(names.size());
  const auto selected = std::ranges::count_if(bound, [](const auto& asset) { return bool(asset); });
  const auto total = names.size();
  const auto complete = source && static_cast<std::size_t>(selected) == total;
  const auto portrait = source && source->scene.canvas_size.width < source->scene.canvas_size.height;
  const auto height = wide ? 320.0F : portrait ? 236.0F : 182.0F;
  View artwork = portrait ? View(Row{Cover(preset.image, height).With(
      Frame{.width = height * 9.0F / 16.0F, .height = height})}.With(MainAlign(MainAxisAlignment::Center))) :
      Cover(preset.image, height);
  View preview = Column{
    std::move(artwork).With(Background(theme.colors.background), ClipChildren{}, CornerRadius(theme.shapes.medium)),
    Column{
      Text(preset.title, TextRole::Title),
      Text(preset.layout, TextRole::Label).With(Foreground(theme.colors.primary)),
      Text(preset.description).With(Foreground(theme.colors.on_surface_variant)),
    }.With(Spacing(5.0F), Padding(12.0F), CrossAlign(CrossAxisAlignment::Stretch)),
  }.With(Background(theme.colors.surface_container_low), CornerRadius(theme.shapes.medium),
         CrossAlign(CrossAxisAlignment::Stretch));

  std::vector<View> slots;
  if (total) slots.push_back(Row{
    Text("替换素材", TextRole::Title).With(Grow()),
    Text(std::to_string(selected) + " / " + std::to_string(total)).Style(
        TextStyle{.font = Font::Monospace(11.0F),
                  .foreground = complete ? theme.colors.primary : theme.colors.on_surface_variant}),
  }.With(CrossAlign(CrossAxisAlignment::Center)));
  const bool has_media = HasWorkbenchMedia();
  for (std::size_t i = 0; has_media && i < bound.size(); ++i) {
    const auto& asset = bound[i];
    const auto name = names[i];
    const auto action = [context, inputs, i, name, total] {
      SelectWorkbenchMedia(context, {name, 1, true, [inputs, i, total](std::vector<File> files) -> Task<void> {
        if (files.empty()) co_return;
        auto asset = co_await RunWorker([file = files.front()] { return ReadWorkbenchVisual(file); });
        inputs.Update([&](auto& current) {
          current.resize(total);
          current[i] = std::move(asset);
        });
      }});
    };
    slots.push_back(View(Row{
      Column{
        Text(name, TextRole::Label),
        Text(asset ? asset->file.Name() : "未选择").LineLimit(1).Overflow(TextOverflow::Ellipsis)
          .With(Foreground(theme.colors.on_surface_variant)),
      }.With(Grow(), Spacing(3.0F)),
      Row{
        Text(asset ? "替换" : "选择", TextRole::Label).With(Foreground(theme.colors.primary)),
        Image(app::images::icons_chevron_right).Tint(theme.colors.primary),
      }.With(Spacing(3.0F), CrossAlign(CrossAxisAlignment::Center)),
    }.With(Frame{.height = 62.0F}, Padding(12.0F), Spacing(8.0F), CrossAlign(CrossAxisAlignment::Center),
           Background(theme.colors.surface_container_low), CornerRadius(8.0F),
           Enabled(!busy && CanSelectWorkbenchVideo(context)), Semantics{.role = SemanticRole::Button, .label = name}))
        .OnClick(action).Key(std::to_string(i)));
  }
  if (has_media && total > 1) {
    slots.push_back(WorkbenchControl(Button("选择多段素材").OnClick([context, inputs, total] {
      SelectWorkbenchMedia(context, {"选择模板素材", static_cast<std::uint32_t>(total), true,
          [inputs, total](std::vector<File> files) -> Task<void> {
        auto assets = co_await RunWorker([files = std::move(files)] {
          std::vector<AssetSource> result;
          for (const auto& file : files) result.push_back(ReadWorkbenchVisual(file));
          return result;
        });
        inputs.Update([&](auto& current) {
          current.resize(total);
          for (std::size_t index = 0; index < std::min(total, assets.size()); ++index)
            current[index] = std::move(assets[index]);
        });
      }});
    }).With(Enabled(!busy)), theme));
  }
  if (has_media && beat_cut) {
    const auto chosen = music.Get();
    const auto select_music = [context, music] {
      RunWorkbenchAction(context, [context, music]() -> Task<void> {
        if (auto file = co_await PickWorkbenchFile(context, WorkbenchAudioFilter(), "AudioImports", "audio.m4a"))
          music = std::move(file);
      }, "无法选择配乐");
    };
    slots.push_back(WorkbenchPanel(Column {
      Text("配乐", TextRole::Label),
      Text(chosen ? chosen->Name() : "内置节奏").LineLimit(1).Overflow(TextOverflow::Ellipsis)
          .With(Foreground(theme.colors.on_surface_variant)),
      Row {
        WorkbenchControl(Button("更换配乐").OnClick(select_music)
            .With(Enabled(!busy && context.picker->CanOpenFiles())), theme),
        chosen ? WorkbenchControl(Button("恢复内置").OnClick([music] { music = std::nullopt; })
            .With(Enabled(!busy)), theme) : View{},
      }.With(Spacing(6.0F)),
    }.With(Spacing(5.0F), CrossAlign(CrossAxisAlignment::Stretch)), theme));
  }
  if (!has_media) slots.push_back(Text("此构建无法导入视频素材。").With(Foreground(theme.colors.on_surface_variant)));
  View binding = Column(std::move(slots)).With(Spacing(8.0F), CrossAlign(CrossAxisAlignment::Stretch));
  View apply = WorkbenchControl(Button(beat_cut ? "预览快剪" : total ? "生成并进入剪辑" : "打开模板").OnClick(
      [context, inputs, page, total, templates, resources, source, manifest = preset.manifest,
       title = std::string(preset.title), beat_cut, worker, candidate, music] {
    RunWorkbenchAction(context, [context, inputs, page, total, templates, resources, source, manifest, title,
                                 beat_cut, worker, candidate, music]() -> Task<void> {
      if (!templates || !source) co_return;
      auto selected = inputs.Get();
      if (selected.size() != total ||
          !std::ranges::all_of(selected, [](const auto& asset) { return bool(asset); })) co_return;
      std::vector<AssetSource> assets;
      for (auto& asset : selected) assets.push_back(std::move(*asset));
      auto registered = *templates;
      if (manifest) {
        const auto prefix = std::string(manifest->Key().substr(0, manifest->Key().rfind('/') + 1));
        std::vector<std::pair<std::string, RawAsset>> files;
        files.reserve(source->resources.size());
        for (const auto& entry : source->resources) {
          if (entry.kind == SceneTemplate::Resource::Kind::MaskSequence) continue;
          files.emplace_back(entry.path, resources->GetRawResource({manifest->Domain(), prefix + entry.path}));
        }
        const auto bundle_path = std::string(manifest->Domain()) + "/" + prefix;
        registered = co_await RunWorker([source, data = context.data, bundle_path, files = std::move(files),
                                         registered = std::move(registered)]() mutable {
          return RegisterWorkbenchTemplatePackage(*source, data, bundle_path, files, std::move(registered));
        });
      }
      if (beat_cut) {
        if (!worker.Get()) worker = std::make_shared<WorkerSequence>();
        auto prepared = co_await worker.Get()->Run([assets = std::move(assets), registered = std::move(registered),
                                                     source, soundtrack = music.Get()](std::stop_token stop) mutable {
          return PrepareWorkbenchBeatCut(registered, *source, std::move(assets), soundtrack, stop);
        });
        candidate = std::make_shared<const WorkbenchTemplateCandidate>(std::move(prepared));
        co_return;
      }
      auto document = co_await RunWorker([assets = std::move(assets), registered = std::move(registered), source, title]() mutable {
        return MakeWorkbenchTemplate(registered, *source, title, std::move(assets));
      });
      if (const auto current = context.document.Get(); current && current->HasUnsavedChanges())
        co_await SaveWorkbenchDocument(context);
      context.document = std::move(document);
      page = WorkbenchPage::Edit;
    }, "无法生成模板工程");
  }).With(Enabled(!busy && has_media && complete)), theme, WorkbenchActionTone::Primary);

  if (wide) {
    return ScrollView(Row{
      std::move(catalog).With(Frame{.width = 210.0F}),
      Column{std::move(preview)}.With(Grow(), CrossAlign(CrossAxisAlignment::Stretch)),
      Column{std::move(binding), std::move(apply)}
          .With(Frame{.width = 258.0F}, Spacing(14.0F), CrossAlign(CrossAxisAlignment::Stretch)),
    }.With(Padding(16.0F), Spacing(16.0F)));
  }
  return Column{
    ScrollView(Column{std::move(preview), std::move(binding)}
        .With(Spacing(18.0F), Padding(16.0F), CrossAlign(CrossAxisAlignment::Stretch))).With(Grow()),
    Divider(),
    Column{std::move(apply)}.With(Padding(EdgeInsets::Symmetric(16.0F, 10.0F)), Background(theme.colors.surface),
                                   CrossAlign(CrossAxisAlignment::Stretch)),
  }.With(Background(theme.colors.background), CrossAlign(CrossAxisAlignment::Stretch));
}

[[huxerui::composable]]
View CapturePage(WorkbenchContext context, State<WorkbenchPage> page, State<bool> capturing, std::function<void()> back) {
  const auto append = [context, page](File file) -> Task<void> {
    auto asset = co_await RunWorker([file] { return ReadWorkbenchVisual(file); });
    auto edited = context.document.Get();
    if (!edited) edited = EmptyWorkbenchProject(context.Inputs());
    AppendWorkbenchMovie(*edited, std::move(asset));
    context.document = std::move(edited);
    page = WorkbenchPage::Edit;
  };
  std::function<void()> import;
  if (HasWorkbenchMedia() && CanSelectWorkbenchVideo(context)) {
    import = [context, append] {
      SelectWorkbenchVideo(context, "选择视频", 1, [append](std::vector<File> files) -> Task<void> {
        if (!files.empty()) co_await append(std::move(files.front()));
      });
    };
  }
  return WorkbenchCapture(context, capturing, std::move(back), [context, append](File file) {
    RunWorkbenchAction(context, [append, file = std::move(file)] { return append(file); }, "无法打开录像");
  }, std::move(import));
}

[[huxerui::composable]]
View Workbench() {
  const auto& theme = UseTheme();
  const auto wide = UseViewportClass() == ViewportClass::Expanded;
  const auto directories = UseApplication().Directories();
  const auto page = UseState(WorkbenchPage::Home);
  const auto exit_target = UseState(std::optional<WorkbenchPage>{});
  const auto template_detail = UseState(false);
  const auto document = UseState(std::optional<WorkbenchDocument>{});
  const auto error = UseState(std::optional<WorkbenchError>{});
  const auto toasts = UseToast();
  const auto toast = UseState(std::optional<LayerId>{});
  const auto busy = UseState(false);
  const auto exporting = UseState(false);
  const auto capturing = UseState(false);
  const auto media_request = UseState(std::shared_ptr<const WorkbenchMediaRequest>{});
  const auto browse_library = UseState(false);
  const auto library = media::UseMediaLibrary();
  const auto tasks = UseTaskScope();
  Lifecycle([tasks, library, browse_library] {
    tasks.Launch([library, browse_library]() -> Task<void> {
      auto result = co_await library.CapabilitiesAsync();
      if (result.Succeeded()) browse_library = result.Value().can_browse;
    });
  });
  const auto resources = UseService<Resources>();
  const auto inputs = UseState(std::shared_ptr<const ResourceInputs>{});
  const WorkbenchContext context{tasks, UseService<FilePicker>(), directories.data_directory, directories.cache_directory,
                                document, error, toasts, toast, busy, exporting, media_request, browse_library, inputs.Get()};
  Lifecycle([resources, inputs, context] {
    try { inputs = LoadWorkbenchResources(*resources); }
    catch (const std::exception& failure) { context.ReportError("无法加载工作台资源", failure.what()); }
  }, resources);
  const auto selected = page.Get();
  Lifecycle([toasts, toast] {
    if (const auto id = toast.Get()) toasts.Dismiss(*id);
    toast = std::nullopt;
  }, selected);
  const bool can_switch = !busy.Get() && !capturing.Get();
  const auto show_page = [page, template_detail](WorkbenchPage target) {
    template_detail = false;
    page = target;
  };
  const auto navigate = [page, exit_target, show_page, busy, capturing](WorkbenchPage target) {
    if (page.Get() == target || exit_target.Get() || busy.Get() || capturing.Get()) return;
    if (page.Get() == WorkbenchPage::Edit) exit_target = target;
    else show_page(target);
  };
  const auto back = [navigate] { navigate(WorkbenchPage::Home); };
  const auto template_back = [back, template_detail, busy] {
    if (busy.Get()) return;
    if (template_detail.Get()) template_detail = false;
    else back();
  };
  View content;
  switch (selected) {
    case WorkbenchPage::Home: content = Home(context, page, wide); break;
    case WorkbenchPage::Edit: content = WorkbenchEditor(context, exit_target, show_page); break;
    case WorkbenchPage::Templates:
      content = Templates(context, page, template_detail, wide).On<ViewEvents::BackRequested>(template_back);
      break;
    case WorkbenchPage::Capture: content = CapturePage(context, page, capturing, back); break;
  }
  const auto nav_item = [&](const char* label, WorkbenchPage target) {
    const bool new_edit = target == WorkbenchPage::Edit && !document.Get();
    return WorkbenchTab(label, theme, [context, navigate, target, new_edit] {
      if (new_edit) StartWorkbenchProject(context, [navigate] { navigate(WorkbenchPage::Edit); });
      else navigate(target);
    }, selected == target, can_switch && (!new_edit || (HasWorkbenchMedia() && CanSelectWorkbenchVideo(context))));
  };
  View navigation = Row{nav_item("工作台", WorkbenchPage::Home), nav_item("录制", WorkbenchPage::Capture),
                        nav_item("剪辑", WorkbenchPage::Edit), nav_item("模板", WorkbenchPage::Templates)}
        .With(Spacing(5.0F), CrossAlign(CrossAxisAlignment::Center));
  const bool template_header = !wide && selected == WorkbenchPage::Templates;
  View header = Row{
      template_header ? WorkbenchBack(template_detail.Get() ? "返回模板" : "返回工作台",
          theme, template_back, can_switch) : View{},
      !template_header ? View(Image(app::images::icons_brand).Tint(theme.colors.primary)
          .With(Frame{.width = 19.0F, .height = 19.0F})) : View{},
      Text(template_header ? "模板" : "AVKit").Style(TextStyle{.font = Font::System(16.0F).WithWeight(FontWeight::SemiBold),
                                   .foreground = theme.colors.on_surface}),
      Spacer(),
      wide ? std::move(navigation) : View{},
    }.With(Frame{.height = 52.0F}, Padding(EdgeInsets::Symmetric(template_header ? 6.0F : 16.0F, 0.0F)), Spacing(7.0F),
        Background(theme.colors.surface), CrossAlign(CrossAxisAlignment::Center));
  std::vector<View> layout;
  if (wide || (selected != WorkbenchPage::Edit && selected != WorkbenchPage::Capture)) {
    layout.push_back(std::move(header));
    layout.emplace_back(Divider());
  }
  layout.push_back(std::move(content).With(Grow()).Key(std::to_string(static_cast<unsigned>(selected))));
  const auto request = media_request.Get();
  View workbench = Column(std::move(layout)).With(CrossAlign(CrossAxisAlignment::Stretch), Background(theme.colors.background),
      Enabled(!request), Semantics{.hidden = bool(request)});
  View picker;
  if (request) {
    picker = media::MediaLibraryPicker({.filter = request->include_photos ? media::MediaFilter::ImagesAndVideos : media::MediaFilter::Videos,
        .selection_limit = request->limit,
        .title = request->title, .on_confirm = [context, request](std::vector<FileReference> references) {
          context.media_request = nullptr;
          if (references.empty()) return;
          RunWorkbenchAction(context, [context, request, references = std::move(references)]() -> Task<void> {
            std::vector<File> files;
            for (const auto& reference : references)
              files.push_back(co_await ImportWorkbenchReference(context.data, reference, "Media",
                                                                request->include_photos ? "media" : "movie.mp4"));
            co_await request->confirmed(std::move(files));
          }, "无法导入素材");
        }, .on_cancel = [media_request] { media_request = nullptr; }});
    picker = std::move(picker).With(Align(HorizontalAlignment::Stretch, VerticalAlignment::Stretch),
                                    Background(theme.colors.background));
  }
  View root = Stack{std::move(workbench), std::move(picker)}
      .With(Align(HorizontalAlignment::Stretch, VerticalAlignment::Stretch));
  if (const auto problem = error.Get()) {
    const auto close_error = [error] { error = std::nullopt; };
    root = std::move(root).With(Dialog{.visible = true,
        .content = [theme, problem, close_error] { return WorkbenchErrorDialog(theme, *problem, close_error); },
        .dismiss_on_cancel = true, .on_dismiss_request = close_error});
  }
  return root;
}

} // namespace

View WorkbenchRoot() {
  auto tokens = WorkbenchTheme();
  auto definition = MaterialThemeDefinition(tokens);
  definition.Set(DividerStyle{.color = tokens.colors.outline, .thickness = 1.0F});
  definition.Set(ToastStyle{.background = tokens.colors.surface_container_high,
      .text_style = TextStyle{.font = Font::System(13.0F), .foreground = tokens.colors.on_surface},
      .padding = EdgeInsets::Symmetric(15.0F, 10.0F), .corner_radii = CornerRadii{9.0F}, .maximum_width = 340.0F,
      .viewport_padding = EdgeInsets{.top = 64.0F, .right = 16.0F, .bottom = 16.0F, .left = 16.0F},
      .placement = VerticalPlacement::Top, .motion = PresentationMotion{}});
  return Theme{std::move(definition), Workbench()};
}

View WorkbenchPanel(View view, const ThemeSpec& theme) {
  return std::move(view).With(Padding(12.0F), Background(theme.colors.surface_container_low),
      CornerRadius(theme.shapes.medium));
}

View WorkbenchBack(std::string label, const ThemeSpec& theme, std::function<void()> action, bool enabled) {
  return View(Row {
    Image(app::images::icons_back).With(InheritForeground{}, Frame{.width = 18.0F, .height = 18.0F}),
  }.With(Frame{.width = 44.0F, .height = 44.0F}, MainAlign(MainAxisAlignment::Center),
        CrossAlign(CrossAxisAlignment::Center),
        Foreground(enabled ? theme.colors.on_surface : theme.colors.on_surface_variant),
        Indication{.focus = IndicationLayer{.foreground = theme.colors.primary},
                   .hover = IndicationLayer{.foreground = theme.colors.on_surface},
                   .press = IndicationLayer{.foreground = theme.colors.primary}},
        Enabled(enabled), Semantics{.role = SemanticRole::Button, .label = std::move(label)})).OnClick(std::move(action));
}

View WorkbenchControl(View view, const ThemeSpec& theme, WorkbenchActionTone tone, bool compact) {
  ButtonStyle style;
  const auto primary = tone == WorkbenchActionTone::Primary;
  style.background = primary ? theme.colors.primary :
      tone == WorkbenchActionTone::Surface ? theme.colors.surface_container : Color::Rgb(0, 0, 0, 0.0F);
  style.disabled_background = primary ? theme.colors.surface_container : Color::Rgb(0, 0, 0, 0.0F);
  style.label_style.foreground = primary ? theme.colors.on_primary : theme.colors.on_surface;
  style.label_style.font = Font::System(compact ? 12.0F : 14.0F).WithWeight(FontWeight::SemiBold);
  style.disabled_label = Color::Rgb(116, 124, 141);
  style.minimum_width = 0.0F;
  style.minimum_height = compact ? 36.0F : 44.0F;
  style.padding = EdgeInsets::Symmetric(compact ? 10.0F : 13.0F, 6.0F);
  style.corner_radii = CornerRadii{7.0F};
  ThemeDefinition overrides;
  overrides.Set(style);
  return Column{Theme{std::move(overrides), std::move(view)}}.With(CrossAlign(CrossAxisAlignment::Stretch));
}

View WorkbenchTab(std::string label, const ThemeSpec& theme, std::function<void()> action, bool active, bool enabled) {
  auto underline = Canvas([active, primary = theme.colors.primary](PaintContext& paint, Size) {
    if (active) paint.DrawRect({0, 0, 14.0F, 2.0F}, primary, CornerRadii{1.0F});
  });
  return View(Column{
    Text(std::move(label)).Style(TextStyle{.font = Font::System(13.0F).WithWeight(FontWeight::Medium),
        .foreground = active ? theme.colors.on_surface : theme.colors.on_surface_variant}),
    std::move(underline).With(Frame{.width = 14.0F, .height = 2.0F}),
  }.With(Frame{.height = 40.0F, .min_width = 55.0F}, Spacing(4.0F), MainAlign(MainAxisAlignment::Center),
        CrossAlign(CrossAxisAlignment::Center), Enabled(enabled))).OnClick(std::move(action));
}

View WorkbenchCompactAction(View content, std::string label, const ThemeSpec& theme,
                            std::function<void()> action, bool enabled) {
  return View(Column{std::move(content)}.With(Frame{.height = 36.0F}, Padding(EdgeInsets::Symmetric(10.0F, 6.0F)),
      MainAlign(MainAxisAlignment::Center), CrossAlign(CrossAxisAlignment::Center),
      Foreground(enabled ? theme.colors.on_surface : Color::Rgb(116, 124, 141)),
      Indication{.focus = IndicationLayer{.foreground = theme.colors.primary},
                 .hover = IndicationLayer{.foreground = theme.colors.primary},
                 .press = IndicationLayer{.foreground = theme.colors.primary}},
      Enabled(enabled), Semantics{.role = SemanticRole::Button, .label = std::move(label)})).OnClick(std::move(action));
}

View WorkbenchTool(ImageResource icon, std::string label, const ThemeSpec& theme,
                   std::function<void()> action, bool enabled, bool show_label, std::optional<bool> selected) {
  const auto ink = !enabled ? Color::Rgb(94, 100, 111) : selected.value_or(false) ? theme.colors.primary : theme.colors.on_surface;
  View title = show_label ? View(Text(label).Style(TextStyle{.font = Font::System(11.0F), .foreground = ink}).LineLimit(1)) : View{};
  return View(Column{Image(icon).Tint(ink).With(Frame{.width = 20.0F, .height = 20.0F}), std::move(title)}
      .With(Frame{.min_width = 42.0F, .min_height = show_label ? 53.0F : 42.0F}, Spacing(5.0F),
            MainAlign(MainAxisAlignment::Center), CrossAlign(CrossAxisAlignment::Center),
            Semantics{.role = SemanticRole::Button, .label = std::move(label), .selected = selected}, Enabled(enabled)))
      .OnClick(std::move(action));
}

View WorkbenchLipstickPalette(const ThemeSpec& theme, Color selected, std::function<void(Color)> apply) {
  std::vector<View> colors;
  for (const auto& [name, color] : std::array{
       std::pair{"口红·玫瑰", Color::Rgb(182, 46, 74)}, std::pair{"口红·珊瑚", Color::Rgb(220, 87, 77)},
       std::pair{"口红·正红", Color::Rgb(190, 29, 49)}, std::pair{"口红·豆沙", Color::Rgb(155, 76, 89)},
       std::pair{"口红·莓果", Color::Rgb(125, 39, 82)}}) {
    const bool active = color == selected;
    colors.push_back(View(Column{}.With(Frame{.width = 30.0F, .height = 30.0F},
        Background(color), CornerRadius(15.0F), Border{active ? theme.colors.primary : theme.colors.outline,
        active ? 2.0F : 1.0F}, Semantics{.role = SemanticRole::Button, .label = name}))
        .OnClick([apply, color] { apply(color); }));
  }
  return Row(std::move(colors)).With(Spacing(8.0F));
}

void WorkbenchContext::Notify(std::string message) const {
  if (error.Get()) return;
  if (const auto id = toast.Get()) toasts.Dismiss(*id);
  toast = toasts.Show(std::move(message), ToastOptions{3.0});
}

void WorkbenchContext::ReportError(std::string title, std::string detail) const {
  if (error.Get()) return;
  if (const auto id = toast.Get()) toasts.Dismiss(*id);
  toast = std::nullopt;
  error = WorkbenchError{std::move(title), std::move(detail)};
}

void RunWorkbenchAction(const WorkbenchContext& context, std::function<Task<void>()> action, std::string failure_title) {
  if (context.busy.Get()) return;
  context.busy = true;
  context.tasks.Launch([context, action = std::move(action), failure_title = std::move(failure_title)]() -> Task<void> {
    try { co_await action(); }
    catch (const std::exception& error) { context.ReportError(failure_title, error.what()); }
    context.busy = false;
  });
}

Task<void> SaveWorkbenchDocument(WorkbenchContext context) {
  auto next = context.document.Get();
  if (!next) co_return;
  const auto revision = next->project->CurrentRevision();
  next->file = co_await RunWorker([next, data = context.data] {
    const auto target = next->file ? *next->file : WorkbenchOutput(data, "Projects", next->title + ".avkit");
    next->project->Save(target);
    return target;
  });
  next->saved_revision = revision;
  context.document = std::move(next);
}

Task<std::optional<File>> PickWorkbenchFile(
    WorkbenchContext context, FilePickerFilter filter, std::string directory, std::string fallback) {
  const auto picked = co_await context.picker->OpenFileAsync(std::move(filter));
  if (!picked) co_return std::nullopt;
  co_return co_await ImportWorkbenchReference(context.data, *picked, std::move(directory), std::move(fallback));
}

FilePickerFilter WorkbenchMovieFilter() {
  return {"视频", {"mp4", "mov", "m4v", "mkv", "webm", "ts", "avi"},
          {"video/mp4", "video/quicktime", "video/x-m4v", "video/x-matroska", "video/webm", "video/mp2t",
           "video/x-msvideo"}};
}

FilePickerFilter WorkbenchAudioFilter() {
  return {"音乐", {"mp3", "m4a", "aac", "adts", "wav", "flac", "ogg", "opus", "aif", "aiff", "caf"},
          {"audio/mpeg", "audio/mp4", "audio/x-m4a", "audio/aac", "audio/x-aac", "audio/wav", "audio/x-wav", "audio/flac", "audio/x-flac",
           "audio/ogg", "application/ogg", "audio/opus", "audio/aiff", "audio/x-aiff", "audio/x-caf"}};
}

FilePickerFilter WorkbenchProjectFilter() { return {"AVKit 工程", {"avkit"}, {}}; }

bool CanSelectWorkbenchVideo(const WorkbenchContext& context) {
  return context.browse_library.Get() || context.picker->CanOpenFiles();
}

void SelectWorkbenchVisual(const WorkbenchContext& context, std::string title, std::uint32_t limit,
                           WorkbenchMediaSelection confirmed) {
  SelectWorkbenchMedia(context, {std::move(title), limit, true, std::move(confirmed)});
}

void SelectWorkbenchVideo(const WorkbenchContext& context, std::string title, std::uint32_t limit,
                          WorkbenchMediaSelection confirmed) {
  SelectWorkbenchMedia(context, {std::move(title), limit, false, std::move(confirmed)});
}

void StartWorkbenchProject(const WorkbenchContext& context, std::function<void()> on_created) {
  SelectWorkbenchMedia(context, {"选择初始素材", 10, true,
      [context, on_created = std::move(on_created)](std::vector<File> files) -> Task<void> {
        std::vector<AssetSource> assets;
        for (const auto& file : files) {
          try {
            assets.push_back(co_await RunWorker([file] { return ReadWorkbenchVisual(file); }));
          } catch (const std::exception& failure) {
            throw std::runtime_error("无法导入 " + file.Name() + "。" + failure.what());
          }
        }
        auto document = co_await RunWorker([assets = std::move(assets), resources = context.Inputs()]() mutable {
          return CreateWorkbenchProject(std::move(assets), resources);
        });
        if (const auto current = context.document.Get(); current && current->HasUnsavedChanges())
          co_await SaveWorkbenchDocument(context);
        context.document = std::move(document);
        on_created();
      }});
}

std::string WorkbenchSeconds(double seconds, int precision) {
  std::ostringstream output;
  output << std::fixed << std::setprecision(precision) << seconds;
  return output.str();
}

std::string WorkbenchTimecode(double seconds) {
  const auto frames = std::llround(std::max(0.0, seconds) * 24);
  std::ostringstream output;
  output << std::setfill('0') << std::setw(2) << frames / 86400 << ':' << std::setw(2) << frames / 1440 % 60
         << ':' << std::setw(2) << frames / 24 % 60 << ':' << std::setw(2) << frames % 24;
  return output.str();
}

std::string WorkbenchTimelineTime(double seconds, bool fraction) {
  const auto time = std::llround(std::max(0.0, seconds) * 10.0);
  std::ostringstream output;
  output << std::setfill('0') << std::setw(2) << time / 600 << ':' << std::setw(2) << time / 10 % 60;
  if (fraction) output << '.' << time % 10;
  return output.str();
}

} // namespace avkit_preview
