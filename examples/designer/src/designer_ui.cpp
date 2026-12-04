#include "designer_ui.h"

#include "app_resources.h"
#include "designer_package.h"

#include <algorithm>
#include <chrono>
#include <exception>
#include <utility>

namespace designer {
namespace {

using namespace huxerui;

ThemeSpec Palette(bool dark) {
  auto theme = dark ? MaterialDarkThemeSpec() : MaterialLightThemeSpec();
  auto& color = theme.colors;
  const auto pick = [dark](Color light, Color night) { return dark ? night : light; };
  color.background = pick(Color::Rgb(246, 247, 244), Color::Rgb(23, 26, 24));
  color.surface = pick(Color::Rgb(251, 252, 249), Color::Rgb(28, 32, 29));
  color.surface_container = pick(Color::White(), Color::Rgb(35, 40, 36));
  color.surface_container_high = pick(Color::Rgb(235, 238, 232), Color::Rgb(37, 43, 39));
  color.surface_container_low = pick(Color::Rgb(231, 234, 228), Color::Rgb(16, 19, 16));
  color.outline = pick(Color::Rgb(220, 226, 217), Color::Rgb(52, 62, 54));
  color.on_surface = pick(Color::Rgb(32, 40, 33), Color::Rgb(238, 242, 236));
  color.on_surface_variant = pick(Color::Rgb(87, 100, 89), Color::Rgb(165, 178, 167));
  color.primary = pick(Color::Rgb(41, 90, 68), Color::Rgb(184, 232, 200));
  color.on_primary = pick(Color::White(), Color::Rgb(20, 39, 28));
  color.primary_container = pick(Color::Rgb(226, 239, 230), Color::Rgb(38, 59, 45));
  color.on_primary_container = color.primary;
  theme.shapes.small = 5.0F;
  theme.shapes.medium = 7.0F;
  return theme;
}

ThemeDefinition Controls(const ThemeSpec& tokens) {
  auto theme = MaterialThemeDefinition(tokens);
  const auto& color = tokens.colors;
  theme.Set(DividerStyle{.color = color.outline, .thickness = 1.0F});
  auto select = SelectStyle::Default();
  select.background = color.surface_container_low;
  select.foreground = color.on_surface;
  select.border = {color.outline, 1.0F};
  select.indicator = color.on_surface_variant;
  select.popup_background = color.surface_container;
  select.active_item_background = color.surface_container_high;
  select.selected_item_background = color.primary_container;
  select.trigger_padding = EdgeInsets::Symmetric(7.0F, 4.0F);
  select.minimum_width = 0.0F;
  select.minimum_height = 30.0F;
  select.indicator_size = 14.0F;
  select.corner_radii = CornerRadii{5.0F};
  theme.Set(select);
  auto field = TextFieldStyle::Default();
  field.variant = TextFieldVariant::Outlined;
  field.show_label = false;
  field.outlined.background = color.surface_container_low;
  field.outlined.border = color.outline;
  field.outlined.hovered_border = color.on_surface_variant;
  field.outlined.focused_border = color.primary;
  field.outlined.minimum_height = 30.0F;
  field.text_style = {.font = Font::System(13.0F), .foreground = color.on_surface};
  theme.Set(field);
  auto checkbox = CheckboxStyle::Default();
  checkbox.checked_background = color.primary;
  checkbox.checkmark = color.on_primary;
  checkbox.unchecked_border = {color.on_surface_variant, 1.0F};
  checkbox.size = 14.0F;
  theme.Set(checkbox);
  auto tabs = TabsStyle::Default();
  tabs.item_padding = EdgeInsets::Symmetric(8.0F, 6.0F);
  tabs.minimum_item_width = 44.0F;
  tabs.label_style = {.font = Font::System(13.0F), .foreground = color.on_surface_variant};
  tabs.selected_label = color.primary;
  tabs.disabled_label = color.on_surface_variant;
  tabs.disabled_label.alpha = 0.45F;
  tabs.indicator = color.primary;
  theme.Set(tabs);
  auto slider = SliderStyle::Default();
  slider.height = 30.0F;
  slider.track_height = 3.0F;
  slider.inactive_track = color.outline;
  slider.active_track = color.primary;
  slider.thumb = color.primary;
  theme.Set(slider);
  return theme;
}

void NavigateBack(const Context& context) {
  if (context.dialog.Get() != DialogPage::None) return;
  const auto studio = context.studio.Get();
  if (studio.workspace == Workspace::Trial && !context.preview.Get().exporting && !studio.Capturing()) {
    context.studio.Update([](auto& value) { value.ReturnToAuthor(); });
    CloseTrial(context);
  } else if (studio.workspace == Workspace::Author && !studio.saving) {
    if (studio.CurrentDirty()) {
      context.studio.Update([](auto& value) { value.notice.clear(); });
      context.dialog = DialogPage::LeaveTemplate;
    } else {
      context.studio.Update([](auto& value) { value.LeaveTemplate(); });
    }
  }
}

void RunTemplate(const Context& context) {
  const auto studio = context.studio.Get();
  if (studio.workspace != Workspace::Author || studio.saving || !Validate(studio.Current()).empty()) return;
  context.studio.Update([](auto& value) { value.EnterTrial(); });
  if (!studio.Current().IsCamera()) PrepareTrial(context);
}

[[huxerui::composable]]
View Toolbar(Context context, const Studio& studio, const std::function<void()>& save) {
  const auto menu = UseMenu();
  const auto menu_anchor = UseViewHandle();
  const bool library = studio.workspace == Workspace::Library;
  const bool trial = studio.workspace == Workspace::Trial;
  const bool can_go_back = !studio.saving && (!trial || (!studio.Capturing() && !context.preview.Get().exporting));
  const auto title = library ? std::string("模板库") : trial ? "试运行" :
                     studio.Current().Template().name.empty() ? "未命名模板" : studio.Current().Template().name;
  auto identity = Row {
    library ? View(Stack { Icon(app::images::icons_brand, context, 15.0F, false) }
        .With(Frame{.width = 27.0F, .height = 27.0F}, Align(HorizontalAlignment::Center, VerticalAlignment::Center),
            Background(context.theme.colors.primary_container), CornerRadius(7.0F))) :
        Action(context, trial ? "返回编排" : "返回模板库", [context] { NavigateBack(context); },
               Tone::Quiet, can_go_back, app::images::icons_chevron_left, true),
    Label(title, context, 17.0F, false, true).With(Frame{.min_width = 0.0F}, Grow()),
    !library && !trial && studio.CurrentDirty() ? View(Stack{View{}}.With(Frame{.width = 6.0F, .height = 6.0F},
        Background(Color::Rgb(198, 148, 62)), CornerRadius(3.0F), Semantics{.label = "未保存"})) : View{},
  }.With(Grow(), Spacing(8.0F), CrossAlign(CrossAxisAlignment::Center));
  View actions;
  if (library) {
    actions = Row {
      Action(context, "导入模板", [context] {
        context.tasks.Launch([context]() -> Task<void> {
          try {
            auto selected = co_await context.picker->OpenDirectoryAsync();
            if (!selected) co_return;
            auto document = co_await ImportPackage(*selected, context.directories.data_directory);
            context.studio.Update([&](auto& value) {
              auto& documents = value.documents;
              if (std::ranges::any_of(documents, [&](const auto& entry) { return entry.Template().reference == document.Template().reference; })) {
                auto copy = std::make_shared<avkit::SceneTemplate>(document.Template());
                const auto prefix = copy->reference.key.substr(0, 128);
                for (std::size_t index = documents.size() + 1;; ++index) {
                  copy->reference.key = prefix + "-import-" + std::to_string(index);
                  if (std::ranges::none_of(documents, [&](const auto& entry) { return entry.Template().reference == copy->reference; })) break;
                }
                document.scene_template = std::move(copy);
              }
              documents.push_back(std::move(document));
              if (value.workspace == Workspace::Library) value.Open(documents.size() - 1);
            });
          } catch (const std::exception& failure) {
            context.studio.Update([&](auto& value) { value.notice = failure.what(); });
          }
        });
      }, Tone::Surface, context.picker && context.picker->CanOpenDirectories()),
      Action(context, "新建模板", [context] { context.dialog = DialogPage::NewTemplate; }, Tone::Primary, true,
             context.compact ? std::nullopt : std::optional{app::images::icons_add}),
    }.With(Spacing(6.0F), CrossAlign(CrossAxisAlignment::Center));
  } else if (!trial) {
    const auto undo = [context] { context.studio.Update([](auto& value) { value.NavigateHistory(false); }); };
    const auto redo = [context] { context.studio.Update([](auto& value) { value.NavigateHistory(true); }); };
    const auto publish = [context] { context.dialog = DialogPage::Publish; };
    const auto run = Action(context, "试运行", [context] { RunTemplate(context); },
        context.compact ? Tone::Quiet : Tone::Primary, !studio.saving && Validate(studio.Current()).empty(),
        app::images::icons_play, context.compact);
    if (context.compact) {
      actions = Row {
        Row{Action(context, "更多模板操作", [context, menu, menu_anchor, undo, redo, save, publish] {
          const auto current = context.studio.Get();
          menu.Show(menu_anchor, {
            MenuItem("撤销", undo).Enabled(!current.history.past.empty()),
            MenuItem("重做", redo).Enabled(!current.history.future.empty()),
            MenuSection{},
            MenuItem("保存草稿", save).Enabled(!current.saving),
            MenuItem("发布检查", publish),
          });
        }, Tone::Quiet, true, app::images::icons_more_horizontal, true)}.With(menu_anchor),
        run,
      }.With(Spacing(2.0F), CrossAlign(CrossAxisAlignment::Center));
    } else {
      actions = Row {
        Action(context, "撤销", undo, Tone::Quiet, !studio.history.past.empty(), app::images::icons_undo, true),
        Action(context, "重做", redo, Tone::Quiet, !studio.history.future.empty(), app::images::icons_redo, true),
        Action(context, studio.saving ? "保存中" : "保存", save, Tone::Surface, !studio.saving),
        Action(context, "发布检查", publish, Tone::Surface),
        run,
      }.With(Spacing(6.0F), CrossAlign(CrossAxisAlignment::Center));
    }
  }
  if (context.compact)
    return Row { identity, actions }
        .With(Frame{.min_height = 52.0F}, Padding(EdgeInsets::Symmetric(10.0F, 4.0F)), Spacing(6.0F),
            Background(context.theme.colors.surface), CrossAlign(CrossAxisAlignment::Center));
  return WindowTitleBar { identity, actions }
      .With(Frame{.min_height = 56.0F}, Padding(EdgeInsets::Symmetric(14.0F, 4.0F)), Spacing(12.0F),
      CrossAlign(CrossAxisAlignment::Center), Background(context.theme.colors.surface));
}

View LeaveTemplatePrompt(Context context, const Studio& studio, const std::function<void()>& save) {
  const auto close = [context] { context.dialog = DialogPage::None; };
  return Column {
    Label("保存模板草稿？", context, 16.0F, false, true),
    Label("当前模板有未保存的修改。", context, 13.0F, true),
    studio.notice.empty() ? View{} : Text(studio.notice).Style(
        {.font = Font::System(13.0F), .foreground = context.theme.colors.error}),
    Divider(),
    Row {
      Action(context, "继续编辑", close, Tone::Quiet, !studio.saving),
      Spacer(),
      Action(context, "放弃修改", [context, close] {
        context.studio.Update([](auto& value) { value.LeaveTemplate(true); });
        close();
      }, Tone::Surface, !studio.saving),
      Action(context, studio.saving ? "保存中" : "保存并返回", save, Tone::Primary, !studio.saving),
    }.With(Spacing(6.0F), CrossAlign(CrossAxisAlignment::Center)),
  }.With(Frame{.width = context.compact ? 296.0F : 398.0F}, Padding(14.0F), Spacing(10.0F),
      Background(context.theme.colors.surface_container), CornerRadius(10.0F), CrossAlign(CrossAxisAlignment::Stretch));
}

[[huxerui::composable]]
View TemplateCover(Context context, const Document& document) {
  std::string cover_path;
  try {
    const auto& package = document.Template();
    if (package.cover) {
      const auto replacement = std::ranges::find(document.resource_files, package.cover->key,
          &decltype(document.resource_files)::value_type::first);
      if (replacement != document.resource_files.end()) cover_path = replacement->second;

    }
  } catch (const std::invalid_argument&) {}
  const auto cover = UseState(ImageAsset{});
  Lifecycle([tasks = context.tasks, cover, cover_path] {
    cover = ImageAsset{};
    TaskHandle read;
    if (!cover_path.empty()) read = tasks.Launch([cover, cover_path]() -> Task<void> {
      try {
        auto bytes = co_await File(cover_path).ReadBytesAsync();
        if (bytes.Succeeded()) cover = ImageAsset::FromEncoded(std::move(bytes).Value());
      }
      catch (const std::invalid_argument&) {}
    });
    return [read] { read.Cancel(); };
  }, cover_path);
  const auto image = cover.Get();
  return (image.HasValue() ? Image(image) : Image(SampleImage(document.IsCamera() ? 2 : 1)))
      .Fit(ImageFit::Cover).With(Frame{.height = 112.0F});
}

[[huxerui::composable]]
View Library(Context context, const Studio& studio) {
  std::vector<View> cards;
  for (std::size_t i = 0; i < studio.documents.size(); ++i) {
    const auto& document = studio.documents[i];
    const bool live = document.IsCamera();
    cards.push_back(Column {
      TemplateCover(context, document).Key(document.Template().reference.key),
      Column {
        Label(document.Template().name, context, 14.0F, false, true),
        Label(live ? "录制与剪辑" : "剪辑", context, 12.0F, true),
      }.With(Padding(10.0F), Spacing(3.0F), CrossAlign(CrossAxisAlignment::Stretch)),
    }.With(Frame{.width = context.compact ? 144.0F : 225.0F}, Background(context.theme.colors.surface),
        Border{context.theme.colors.outline, 1.0F}, CornerRadius(7.0F), ClipChildren{},
        Semantics{.role = SemanticRole::Button, .label = document.Template().name})
        .OnClick([context, i] {
          CloseTrial(context);
          context.studio.Update([&](auto& value) { value.Open(i); });
        }).Key(document.Template().reference.key));
  }
  return ScrollView(Flow(std::move(cards)).With(Spacing(12.0F), Padding(context.compact ? 10.0F : 18.0F)));
}

[[huxerui::composable]]
View StudioLayout(Context context, const Studio& studio, bool expanded) {
  const auto assembly = DisplayAssembly(context, studio);
  View content;
  if (context.compact) {
    const bool trial = studio.workspace == Workspace::Trial;
    auto tools = Tabs({"预览", trial ? "测试输入" : "实体与资源", trial ? "检查结果" : "检查器", "时序"},
        static_cast<std::size_t>(studio.panel)).OnChanged([context](std::size_t index) {
      context.studio.Update([&](auto& value) { value.panel = static_cast<Panel>(index); });
    });
    View lower;
    switch (studio.panel) {
      case Panel::Inputs: lower = InputsPane(context, studio); break;
      case Panel::Inspector: lower = InspectorPane(context, studio, assembly); break;
      case Panel::Timeline: lower = ScrollView(Timeline(context, studio, assembly)); break;
      case Panel::Preview: break;
    }
    const bool preview_only = studio.panel == Panel::Preview;
    auto viewer = Viewer(context, studio, assembly);
    View panels = Column {
      preview_only ? View{} : std::move(lower).With(Grow()),
      Divider(),
      std::move(tools).With(Background(context.theme.colors.surface)),
    }.With(CrossAlign(CrossAxisAlignment::Stretch), AvoidKeyboard{});
    content = Column {
      preview_only ? std::move(viewer).With(Grow())
                   : std::move(viewer).With(Frame{.height = studio.IsLive() ? 250.0F : 200.0F}),
      Divider(),
      preview_only ? std::move(panels) : std::move(panels).With(Grow()),
    }.With(CrossAlign(CrossAxisAlignment::Stretch));
  } else {
    auto inspector = InspectorPane(context, studio, assembly);
    content = Column {
      Row {
        InputsPane(context, studio).With(Frame{.width = expanded ? 206.0F : 186.0F}),
        Divider(Axis::Vertical),
        Viewer(context, studio, assembly).With(Grow()),
        expanded ? View(Divider(Axis::Vertical)) : View{},
        expanded ? std::move(inspector).With(Frame{.width = 280.0F}) : View{},
      }.With(Grow(), CrossAlign(CrossAxisAlignment::Stretch)),
      expanded ? View{} : std::move(inspector).With(Frame{.height = 206.0F}),
      Timeline(context, studio, assembly),
    }.With(CrossAlign(CrossAxisAlignment::Stretch));
  }
  return content;
}

[[huxerui::composable]]
View StudioView(ThemeSpec theme) {
  const auto viewport = UseViewportClass();
  const auto state = UseState(MakeStudio());
  const auto dialog = UseState(DialogPage::None);
  const auto preview = UseState(TrialPreview{});
  const auto file_player = media::UseMediaPlayer();
  const auto tasks = UseTaskScope();
  const auto directories = UseApplication().Directories();
  const auto resources = UseService<Resources>();
  const auto picker = UseService<FilePicker>();
  const File draft(directories.data_directory, "designer-scene-drafts.v1");
  Lifecycle([tasks, state, draft] {
    auto read = tasks.Launch([state, draft]() -> Task<void> {
      auto result = co_await draft.ReadStringAsync();
      if (!result.Succeeded()) co_return;
      auto documents = ReadDrafts(result.Value());
      if (documents.empty()) co_return;
      state.Update([&](auto& current) {
        if (current.Dirty()) return;
        const auto key = current.Current().Template().reference;
        const auto selected = std::ranges::find_if(documents, [&](const auto& item) { return item.Template().reference == key; });
        if (current.workspace != Workspace::Library && selected == documents.end()) return;
        current.current = selected == documents.end() ? 0 : static_cast<std::size_t>(selected - documents.begin());
        current.documents = std::move(documents);
        current.saved = current.documents;
        current.ResetSelection();
      });
    });
    return [read] { read.Cancel(); };
  });
  const auto studio = state.Get();
  const auto player = preview.Get().player;
  const auto file = preview.Get().output;
  Lifecycle([tasks, state, preview, player, file, file_player] {
    TaskHandle timer;
    if (player || file) timer = tasks.Launch([state, preview, player, file_player]() -> Task<void> {
      for (;;) {
        co_await Delay(std::chrono::milliseconds(55));
        const auto snapshot = state.Get();
        if (snapshot.workspace != Workspace::Trial) break;
        std::string error;
        double time{};
        bool playing{};
        if (player) {
          const auto status = player->Status();
          if (status.closed) break;
          error = status.error;
          time = status.pts.timescale ? double(status.pts.ticks) / status.pts.timescale : 0;
          playing = status.playing;
        } else {
          const auto status = file_player.Snapshot();
          if (status.error) error = status.error->message;
          time = status.progress.position.count();
          playing = status.status == media::MediaPlayerStatus::Playing;
        }
        if (!error.empty() && error != preview.Get().issue)
          preview.Update([&](auto& value) { value.issue = std::move(error); });
        if (snapshot.session.playing != playing || snapshot.session.time != time) state.Update([&](auto& value) {
          value.session.time = time;
          value.session.playing = playing;
        });
      }
    });
    return [timer, player] { timer.Cancel(); if (player) player->Close(); };
  }, player, file);
  const Context context{state, dialog, theme, viewport == ViewportClass::Compact, preview, tasks, resources, picker, directories, file_player};
  const auto save = [context, draft](bool return_to_library) {
    const auto& state = context.studio;
    auto snapshot = state.Get();
    if (snapshot.workspace != Workspace::Author || snapshot.saving) return;
    state.Update([](auto& value) { value.saving = true; value.notice.clear(); value.history.group.clear(); });
    context.tasks.Launch([context, draft, return_to_library, documents = std::move(snapshot.documents)]() mutable -> Task<void> {
      bool saved{};
      try { saved = co_await draft.WriteStringAsync(SaveDrafts(documents)); }
      catch (const std::exception&) {}
      bool left{};
      const auto leave = return_to_library && context.dialog.Get() == DialogPage::LeaveTemplate;
      context.studio.Update([&](auto& value) {
        value.saving = false;
        if (saved) {
          value.saved = std::move(documents);
          if (leave) left = value.LeaveTemplate();
        } else {
          value.notice = "无法保存草稿";
        }
      });
      if (left) context.dialog = DialogPage::None;
    });
  };
  const auto library = studio.workspace == Workspace::Library;
  const auto page = dialog.Get();
  View body = library ? Library(context, studio)
      : StudioLayout(context, studio, viewport == ViewportClass::Expanded);
  const auto issue = library ? std::string{} : Validate(studio.Current());
  const auto notice = issue.empty() ? studio.notice : issue;
  View root = Column {
    Toolbar(context, studio, [save] { save(false); }),
    Divider(),
    std::move(body).With(Grow()),
    !notice.empty() && page != DialogPage::LeaveTemplate ? View(Label(notice, context, 12.0F, true)
        .With(Padding(EdgeInsets::Symmetric(12.0F, 7.0F)), Background(theme.colors.surface))) : View{},
  }.With(Background(theme.colors.background), CrossAlign(CrossAxisAlignment::Stretch));
  if (!library) root = std::move(root).On<ViewEvents::BackRequested>([context] { NavigateBack(context); });
  if (page == DialogPage::None) return root;
  return std::move(root).With(Dialog{.visible = true, .content = [context, studio, page, save] {
    if (page == DialogPage::LeaveTemplate) return LeaveTemplatePrompt(context, studio, [save] { save(true); });
    if (page == DialogPage::EditComponent) return ComponentEditorDialog(context, studio);
    if (page == DialogPage::EditProgram) return ProgramEditorDialog(context, studio);
    if (page == DialogPage::FollowPerson) return FollowPersonDialog(context, studio);
    if (page == DialogPage::EditScript) {
      if (studio.script_transition)
        return DesignerDialog(context, studio, studio.script_transition->empty() ? DialogPage::AddTransition
                                                                                : DialogPage::EditTransition);
      return ScriptEditorDialog(context, studio);
    }
    return DesignerDialog(context, studio, page);
  }, .dismiss_on_cancel = !studio.saving || (page != DialogPage::LeaveTemplate &&
        page != DialogPage::AddMaskSequence && page != DialogPage::EditMaskSequence),
     .on_dismiss_request = [context, state, dialog] {
       const auto page = dialog.Get();
       const auto studio = state.Get();
       if (studio.saving && (page == DialogPage::LeaveTemplate ||
           page == DialogPage::AddMaskSequence || page == DialogPage::EditMaskSequence)) return;
       if (page == DialogPage::EditScript) {
         ReturnFromScriptEditor(context);
       } else {
         if (page == DialogPage::AddTransition || page == DialogPage::EditTransition)
           state.Update([](auto& value) { value.transition_cut.clear(); value.transition_script.clear(); });
         dialog = DialogPage::None;
       }
     }});
}

[[huxerui::composable]]
View StudioTheme() {
  const auto theme = Palette(UseSystemThemeBrightness() == ThemeBrightness::Dark);
  return Theme{Controls(theme), StudioView(theme)};
}

} // namespace

View DesignerRoot() { return StudioTheme(); }

View Label(std::string text, const Context& context, float size, bool muted, bool strong) {
  auto font = Font::System(size).WithWeight(strong ? FontWeight::SemiBold : FontWeight::Regular);
  return Text(std::move(text)).Style(TextStyle{.font = font,
      .foreground = muted ? context.theme.colors.on_surface_variant : context.theme.colors.on_surface})
      .LineLimit(1).Overflow(TextOverflow::Ellipsis);
}

View Icon(ImageResource icon, const Context& context, float size, bool muted) {
  return Image(icon).Tint(muted ? context.theme.colors.on_surface_variant : context.theme.colors.on_surface)
      .With(Frame{.width = size, .height = size});
}

View Action(const Context& context, std::string label, std::function<void()> invoke, Tone tone, bool enabled,
            std::optional<ImageResource> icon, bool icon_only) {
  const auto& color = context.theme.colors;
  const auto bg = tone == Tone::Primary ? color.primary : tone == Tone::Selected ? color.primary_container
                                        : tone == Tone::Surface ? color.surface_container : Color::Transparent();
  const auto ink = tone == Tone::Primary ? color.on_primary
                   : tone == Tone::Selected ? color.primary : color.on_surface;
  const auto minimum = context.compact ? 42.0F : 30.0F;
  const auto indication = Indication{.hover = IndicationLayer{
      .fill = tone == Tone::Primary ? bg : color.surface_container_high,
      .placement = IndicationPlacement::BehindContent}};
  ThemeDefinition style;
  View control;
  if (icon && icon_only) {
    style.Set(IconButtonStyle{.foreground = ink, .disabled_foreground = color.on_surface_variant,
        .icon_size = context.compact ? 20.0F : 18.0F, .minimum_interactive_size = minimum, .state_layer_size = minimum,
        .corner_radius = 6.0F, .indication = indication});
    control = IconButton(*icon, label);
  } else if (icon) {
    auto chip = ChipStyle::Default();
    chip.background = bg;
    chip.disabled_background = bg;
    chip.label_style = {.font = Font::System(13.0F), .foreground = ink};
    chip.disabled_label = color.on_surface_variant;
    chip.border = {tone == Tone::Surface ? color.outline : Color::Transparent(), 1.0F};
    chip.padding = EdgeInsets::Symmetric(8.0F, 3.0F);
    chip.minimum_height = minimum;
    chip.icon_size = 15.0F;
    chip.icon_spacing = 5.0F;
    chip.corner_radii = CornerRadii{6.0F};
    chip.indication = indication;
    style.Set(chip);
    control = Chip(*icon, label);
  } else {
    style.Set(ButtonStyle{.background = bg, .label_style = {.font = Font::System(13.0F), .foreground = ink},
        .disabled_background = bg, .disabled_label = color.on_surface_variant,
        .padding = EdgeInsets::Symmetric(8.0F, 3.0F), .minimum_height = minimum,
        .corner_radii = CornerRadii{6.0F}, .indication = indication});
    control = Button(label);
  }
  return Theme{style, std::move(control).OnClick(std::move(invoke)).With(Enabled(enabled),
      Border{!icon && tone == Tone::Surface ? color.outline : Color::Transparent(), 1.0F},
      Semantics{.role = SemanticRole::Button, .label = label, .selected = tone == Tone::Selected})};
}

ImageResource SampleImage(int asset) {
  if (asset == 2) return app::images::samples_dissolve;
  if (asset == 3) return app::images::samples_portrait;
  return app::images::samples_stage;
}

void SelectObject(const Context& context, std::string key) {
  context.studio.Update([&](auto& value) {
    value.selected = std::move(key);
    value.history.group.clear();
    if (context.compact && value.workspace == Workspace::Author) value.panel = Panel::Inspector;
  });
}

} // namespace designer
