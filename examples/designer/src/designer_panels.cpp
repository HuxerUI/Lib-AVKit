#include "designer_ui.h"

#include "app_resources.h"
#include "designer_package.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <charconv>
#include <cmath>
#include <iomanip>
#include <iterator>
#include <locale>
#include <map>
#include <sstream>
#include <utility>

namespace designer {
namespace {

using namespace huxerui;
using namespace huxerui::avkit;
using media::TrackKind;

View PaneHead(std::string title, const Context& context, View actions = {}) {
  return Row { Label(std::move(title), context, 13.0F, false, true).With(Grow()), std::move(actions) }
      .With(Padding(EdgeInsets::Symmetric(11.0F, 0.0F)), Frame{.min_height = 41.0F},
            CrossAlign(CrossAxisAlignment::Center), Background(context.theme.colors.surface));
}

View KeyValue(const Context& context, std::string key, std::string value) {
  return Row {
    Label(std::move(key), context, 12.0F, true).With(Frame{.min_width = 54.0F}),
    Label(std::move(value), context, 12.0F).With(Grow()),
  }.With(Spacing(8.0F), CrossAlign(CrossAxisAlignment::Center));
}

[[huxerui::composable]]
View Group(Context context, std::string name, std::vector<View> contents, View actions = {}, bool initially_open = true) {
  const auto expanded = UseState(initially_open);
  const auto open = expanded.Get();
  return Column {
    Row { Row {
      Icon(open ? app::images::icons_dropdown : app::images::icons_chevron_right, context, context.compact ? 18.0F : 16.0F),
      Label(name, context, 13.0F, false, true),
    }.With(Grow(), Padding(EdgeInsets::Symmetric(11.0F, 8.0F)), Spacing(6.0F), CrossAlign(CrossAxisAlignment::Center),
        Semantics{.role = SemanticRole::Button, .label = name}).OnClick([expanded] { expanded = !expanded.Get(); }),
      std::move(actions),
    }.With(Padding(EdgeInsets{.right = 5.0F}), CrossAlign(CrossAxisAlignment::Center)),
    open ? View(Column(std::move(contents)).With(Padding(EdgeInsets{.right = 11, .bottom = 11, .left = 11}),
        Spacing(7.0F), CrossAlign(CrossAxisAlignment::Stretch))) : View{},
    Divider(),
  }.With(CrossAlign(CrossAxisAlignment::Stretch)).Key(name);
}

View Field(const Context& context, std::string label, View control, bool vertical = false) {
  if (vertical)
    return Column { Label(std::move(label), context, 12.0F, true), control }
        .With(Spacing(4.0F), CrossAlign(CrossAxisAlignment::Stretch));
  return Row { Label(std::move(label), context, 12.0F, true).With(Frame{.min_width = 54.0F}), std::move(control).With(Grow()) }
      .With(Spacing(8.0F), CrossAlign(CrossAxisAlignment::Center));
}

View Choice(const Context& context, std::string label, std::vector<std::string> values, std::size_t index,
            std::function<void(std::size_t)> change, bool enabled = true, bool vertical = true) {
  auto select = Select(std::move(values), index, [context](const std::string& name) { return Label(name, context); })
      .Label(label).OnChanged(std::move(change)).With(Enabled(enabled));
  return Field(context, std::move(label), select, vertical);
}

[[huxerui::composable]]
View EditField(Context context, std::string label, const std::string& value, std::function<void(std::string)> change,
               std::string identity, bool vertical = false) {
  const auto input = UseState(TextEditingValue::FromText(value));
  Lifecycle([input, value] {
    if (input.Get().text != value) input = TextEditingValue::FromText(value);
  }, value);
  auto field = TextField(input).Label(label).MaxLength(96).OnChanged([input, change](const TextEditingValue& next) {
    input = next;
    if (!next.composition) change(next.text);
  });
  return Field(context, std::move(label), field, vertical).Key(std::move(identity));
}

int Number(std::string_view text, int fallback, int low, int high) {
  int value{};
  const auto stop = text.data() + text.size();
  const auto result = std::from_chars(text.data(), stop, value);
  return result.ec == std::errc{} && result.ptr == stop ? std::clamp(value, low, high) : fallback;
}

std::string_view FileName(std::string_view path) {
  const auto slash = path.rfind('/');
  return slash == path.npos ? path : path.substr(slash + 1);
}

TreeViewStyle OutlineStyle(const Context& context) {
  auto style = TreeViewStyle::Default();
  style.foreground = context.theme.colors.on_surface_variant;
  style.selected_background = context.theme.colors.primary_container;
  style.active_background = context.theme.colors.surface_container_high;
  style.focus_indicator = context.theme.colors.primary;
  style.indentation = context.compact ? 20.0F : 18.0F;
  style.indicator_size = context.compact ? 20.0F : 18.0F;
  style.item_padding = 6.0F;
  return style;
}

struct ResourceTreeItem {
  std::string name;
  bool directory{};
  std::vector<std::string> children;
};

View ResourceTree(Context context, const Studio& studio) {
  auto tree = std::make_shared<std::map<std::string, ResourceTreeItem>>();
  tree->try_emplace("");
  const auto add_directory = [&](auto&& add, std::string_view path) -> std::string {
    if (path.empty()) return {};
    auto key = "folder:" + std::string(path);
    if (!tree->try_emplace(key, ResourceTreeItem{std::string(FileName(path)), true}).second) return key;
    const auto slash = path.rfind('/');
    tree->at(add(add, slash == path.npos ? std::string_view{} : path.substr(0, slash))).children.push_back(key);
    return key;
  };
  const auto add_file = [&](std::string key, std::string_view path, std::string_view fallback) {
    const auto slash = path.rfind('/');
    const auto parent = add_directory(add_directory, slash == path.npos ? std::string_view{} : path.substr(0, slash));
    tree->try_emplace(key, ResourceTreeItem{std::string(path.empty() ? fallback : FileName(path))});
    tree->at(parent).children.push_back(std::move(key));
  };
  for (const auto& entry : studio.Current().package_entries) {
    if (entry.local_file.empty()) add_directory(add_directory, entry.path);
    else add_file("file:" + entry.path, entry.path, {});
  }
  for (const auto& entry : studio.Current().Template().resources)
    add_file("resource:" + entry.reference.key, entry.path, entry.reference.key);
  for (auto& [key, item] : *tree)
    std::ranges::sort(item.children, [&](const auto& a, const auto& b) {
      const auto& first = tree->at(a);
      const auto& second = tree->at(b);
      return first.directory != second.directory ? first.directory : first.name < second.name;
    });

  const auto row_height = context.compact ? 42.0F : 34.0F;
  const auto select = [context](const std::string& key) {
    if (!key.starts_with("folder:")) SelectObject(context, key);
  };
  return TreeView<std::string>(tree->at("").children, [context, tree, row_height](const std::string& key) {
    const auto& item = tree->at(key);
    return Row{Icon(item.directory ? app::images::icons_folder : app::images::icons_project, context, 15.0F),
               Label(item.name, context).With(Grow())}
        .With(Frame{.height = row_height}, Spacing(7.0F), CrossAlign(CrossAxisAlignment::Center)).Key(key);
  }, [tree, selected = studio.selected, collapsed = studio.collapsed_resource_folders](const std::string& key) {
    const auto& item = tree->at(key);
    return TreeItemInfo{.label = item.name, .expandable = !item.children.empty(),
        .expanded = !item.children.empty() && !collapsed.contains(key), .selected = key == selected};
  }).Children([tree](const std::string& key) { return tree->at(key).children; })
      .OnExpandedChanged([context](const std::string& key, bool expanded) {
        context.studio.Update([&](auto& studio) {
          if (expanded) studio.collapsed_resource_folders.erase(key);
          else studio.collapsed_resource_folders.insert(key);
        });
      }).OnSelectionChanged([select](const std::string& key, bool selected) {
        if (selected) select(key);
      }).OnActivated(select).Label("资源目录").ItemExtent(row_height)
      .DisclosureIcon(app::images::icons_chevron_right).Style(OutlineStyle(context));
}

std::string SelectedPackagePath(const Document& document, std::string_view selection) {
  if (selection.starts_with("resource:")) {
    const auto key = selection.substr(9);
    for (const auto& entry : document.Template().resources)
      if (entry.reference.key == key) return entry.path;
  } else if (selection.starts_with("file:")) {
    const auto path = selection.substr(5);
    const auto file = std::ranges::find(document.package_entries, path, &PackageEntry::path);
    if (file != document.package_entries.end() && !file->local_file.empty()) return file->path;
  }
  return {};
}

void RegisterFile(Studio& studio, std::string path, std::string local_file, SceneTemplate::Resource::Kind kind) {
  const auto& authored = studio.Current().Template();
  std::string key;
  for (std::size_t index = 1;; ++index) {
    key = "resource-" + std::to_string(index);
    if (key != authored.reference.key &&
        std::ranges::none_of(authored.resources, [&](const auto& entry) { return entry.reference.key == key; }) &&
        std::ranges::none_of(authored.models, [&](const auto& model) { return model.reference.key == key; })) break;
  }
  if (kind == SceneTemplate::Resource::Kind::Script) ResourceInputs{}.RegisterScript({key}, File(local_file));
  else if (kind == SceneTemplate::Resource::Kind::EffectProgram) (void)EffectProgramData::Load(File(local_file));
  else if (kind == SceneTemplate::Resource::Kind::Shader) (void)ShaderData::Load(File(local_file));
  auto next = authored;
  next.resources.push_back({{key}, kind, path});
  (void)next.ToJson();
  studio.CommitEdit(std::move(next));
  std::erase_if(studio.Current().package_entries, [&path](const auto& entry) { return entry.path == path; });
  studio.Current().resource_files.emplace_back(key, std::move(local_file));
  studio.selected = "resource:" + key;
}

void RegisterPackageFile(const Context& context, const std::string& path) {
  context.studio.Update([&](auto& studio) {
    const auto& document = studio.Current();
    const auto file = std::ranges::find(document.package_entries, path, &PackageEntry::path);
    if (file == document.package_entries.end() || file->local_file.empty()) return;
    const auto name = FileName(path);
    const auto dot = name.rfind('.');
    auto suffix = dot == name.npos ? std::string{} : std::string(name.substr(dot + 1));
    std::ranges::transform(suffix, suffix.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    using Kind = SceneTemplate::Resource::Kind;
    const auto kind = suffix == "js" || suffix == "mjs" ? Kind::Script : suffix == "pag" ? Kind::Pag
                    : suffix == "aveffect" ? Kind::EffectProgram : suffix == "avshader" ? Kind::Shader : Kind::File;
    try {
      RegisterFile(studio, path, file->local_file, kind);
    } catch (const std::exception& failure) {
      studio.notice = failure.what();
    }
  });
}

void PickPagFile(const Context& context) {
  const auto document = context.studio.Get().Current().Template().reference;
  context.tasks.Launch([context, document]() -> Task<void> {
    try {
      auto source = co_await context.picker->OpenFileAsync({"PAG", {"pag"}});
      if (!source) co_return;
      const auto file = co_await ImportMediaFile(*source, context.directories.data_directory);
      const ResourceRef probe{"pag"};
      ResourceInputs inputs;
      inputs.RegisterResource(probe, file, PagMetadata{});
      (void)co_await InspectPagSlots(std::move(inputs), probe);
      context.studio.Update([&](auto& studio) {
        if (studio.workspace != Workspace::Author || studio.Current().Template().reference != document) return;
        const auto name = file.Name();
        const auto stem = name.substr(0, name.rfind('.'));
        auto path = stem + ".pag";
        for (std::size_t suffix = 2; !IsPackagePathAvailable(studio.Current(), path); ++suffix)
          path = stem + "-" + std::to_string(suffix) + ".pag";
        const auto previous_selection = studio.selected;
        RegisterFile(studio, path, file.Path(), SceneTemplate::Resource::Kind::Pag);
        if (!studio.resources) studio.selected_entity = previous_selection;
        studio.resources = true;
        if (context.compact) studio.panel = Panel::Inspector;
      });
    } catch (const std::exception& failure) {
      context.studio.Update([&](auto& studio) {
        if (studio.workspace == Workspace::Author && studio.Current().Template().reference == document)
          studio.notice = failure.what();
      });
    }
  });
}

View TrialInputs(Context context, const Studio& studio) {
  const auto& session = studio.session;
  std::vector<View> rows;
  if (studio.IsLive()) {
    const bool enabled = !studio.Capturing();
    rows.push_back(Choice(context, "相机", {"前置相机", "后置相机"}, session.camera == CameraSource::Rear ? 1 : 0,
        [context](std::size_t index) {
          context.studio.Update([&](auto& value) { value.session.camera = static_cast<CameraSource>(index); value.ResetTake(); });
        }, enabled));
    rows.push_back(Choice(context, "麦克风", {"麦克风输入", "关闭"}, session.microphone == Microphone::Input ? 0 : 1,
        [context](std::size_t index) {
          context.studio.Update([&](auto& value) { value.session.microphone = static_cast<Microphone>(index); value.ResetTake(); });
        }, enabled));
    rows.emplace_back(Divider());
    rows.push_back(Choice(context, "输出比例", {"竖屏 9:16", "横屏 16:9", "方形 1:1"},
        static_cast<std::size_t>(session.ratio), [context](std::size_t index) {
          context.studio.Update([&](auto& value) { value.session.ratio = static_cast<CanvasRatio>(index); value.ResetTake(); });
        }, enabled));
    rows.emplace_back(Checkbox("镜像取景", session.mirror).OnChanged([context](bool checked) {
      context.studio.Update([&](auto& value) { value.session.mirror = checked; value.ResetTake(); });
    }).With(Enabled(enabled)));
  } else {
    rows.push_back(Choice(context, "测试场景", {"标准素材", "短素材", "缺少素材"}, static_cast<std::size_t>(session.test_case),
        [context](std::size_t index) {
          CloseTrial(context);
          context.studio.Update([&](auto& value) {
            value.session.test_case = static_cast<TrialCase>(index);
            value.session.assets.clear();
            value.ResetTake();
          });
        }));
    std::size_t visual_index{};
    for (const auto& slot : studio.Current().Template().media_slots) {
      const auto chosen = TrialMediaPath(session, slot.name);
      if (slot.kind == TrackKind::Video) {
        const auto asset = SampleForSlot(session, slot.name, visual_index++);
        if (!slot.default_resource) rows.push_back(Choice(context, slot.name,
            {"未选择", "舞台·全景", "舞台·近景", "舞台·侧景"}, static_cast<std::size_t>(asset), [context, key = slot.name](std::size_t id) {
              CloseTrial(context);
              context.studio.Update([&](auto& value) {
                std::erase_if(value.session.media, [&](const auto& item) { return item.first == key; });
                auto& samples = value.session.assets;
                const auto found = std::ranges::find(samples, key, &decltype(Session::assets)::value_type::first);
                if (found == samples.end()) samples.emplace_back(key, static_cast<int>(id));
                else found->second = static_cast<int>(id);
                value.ResetTake();
              });
            }).Key(slot.name));
      }
      rows.push_back(Action(context, chosen.empty() ? "选择 " + slot.name : File(std::string(chosen)).Name(),
          [context, name = slot.name, audio = slot.kind == TrackKind::Audio] { PickTrialMedia(context, name, audio); },
          Tone::Surface, context.picker->CanOpenFiles()).Key("media:" + slot.name));
    }
    rows.push_back(Action(context, "生成预览", [context] { PrepareTrial(context); }, Tone::Primary,
                          !context.preview.Get().preparing));
  }
  return Column {
    PaneHead("测试输入", context), Divider(),
    Column(std::move(rows)).With(Padding(11.0F), Spacing(9.0F), CrossAlign(CrossAxisAlignment::Stretch)),
  }.With(CrossAlign(CrossAxisAlignment::Stretch));
}

std::vector<std::string> EntityKeys(const SceneDefinition& scene) {
  std::vector<std::string> result;
  const auto collect = [&](auto&& self, std::string_view parent) -> void {
    for (const auto key : scene.EntityKeys(parent)) {
      result.emplace_back(key);
      self(self, key);
    }
  };
  collect(collect, {});
  return result;
}

void EditScene(const Context& context, std::string group, const std::function<void(SceneTemplate&)>& edit) {
  context.studio.Update([&](auto& state) {
    try {
      auto candidate = state.Current().Template();
      edit(candidate);
      state.CommitEdit(std::move(candidate), std::move(group));
    } catch (const std::invalid_argument& error) {
      state.notice = error.what();
    }
  });
}

void OpenComponent(const Context& context, std::string type, DialogPage page) {
  context.studio.Update([&](auto& state) {
    state.component = std::move(type);
    state.history.group.clear();
  });
  context.dialog = page;
}

enum class EntityPreset { Empty, VideoTrack, AudioTrack, VisualInput, AudioInput, Camera, Text, Sticker };

void AddEntity(const Context& context, EntityPreset preset, std::string label, std::string parent = {}) {
  context.studio.Update([&](auto& studio) {
    auto authored = studio.Current().Template();
    auto& scene = authored.scene;
    if (!parent.empty() && !scene.ContainsEntity(parent)) return;
    const auto key = NewEntityKey(scene, preset == EntityPreset::Text ? "text" : preset == EntityPreset::Sticker ? "sticker" : "entity");
    const bool visual = preset == EntityPreset::VisualInput;
    const bool audio = preset == EntityPreset::AudioInput;
    const bool live = preset == EntityPreset::Camera;
    if (preset == EntityPreset::Text || preset == EntityPreset::Sticker) {
      AddPagEntity(authored, key, preset == EntityPreset::Sticker);
      if (!parent.empty()) scene.ReparentEntity(key, parent);
    } else {
      const auto kind = audio || preset == EntityPreset::AudioTrack ? TrackKind::Audio : TrackKind::Video;
      if ((visual || audio) && parent.empty()) {
        const auto selected_parent = scene.ContainsEntity(studio.selected) ? scene.ParentKey(studio.selected) : std::string_view{};
        for (const auto candidate : scene.EntityKeys()) {
          const auto* track = scene.template Find<TrackKind>(candidate);
          if (!track || *track != kind) continue;
          if (parent.empty()) parent = candidate;
          if (candidate == studio.selected || candidate == selected_parent) {
            parent = candidate;
            break;
          }
        }
        if (parent.empty()) {
          parent = NewEntityKey(scene, visual ? "video-track" : "audio-track");
          scene.AddEntity(parent);
          scene.SetEntityLabel(parent, visual ? "视频轨道" : "音频轨道");
          scene.Assign(parent, kind);
        }
      }
      scene.AddEntity(key, parent);
      scene.SetEntityLabel(key, std::move(label));
      if (preset == EntityPreset::VideoTrack || preset == EntityPreset::AudioTrack) scene.Assign(key, kind);
      if (visual || audio || live) {
        auto slot = key;
        for (std::size_t suffix = 1; std::ranges::find(authored.media_slots, slot,
             &SceneTemplate::MediaSlot::name) != authored.media_slots.end(); ++suffix)
          slot = key + "-" + std::to_string(suffix);
        authored.media_slots.push_back({std::move(slot), {key}, kind, {}, live});
        if (authored.beat_cut && visual) scene.Assign(key, BeatLength{});
        if (authored.media_slots.size() == 1 && !authored.beat_cut && !live) authored.placement = TemplatePlacement::Sequence;
      }
    }
    studio.CommitEdit(std::move(authored));
    studio.collapsed_entities.erase(std::string{});
    studio.collapsed_entities.erase(parent);
    studio.selected = key;
    studio.resources = false;
    if (context.compact) studio.panel = Panel::Inspector;
  });
}

std::vector<MenuEntry> AddEntityItems(const Context& context, const SceneTemplate& authored, const std::string& parent = {}) {
  std::vector<MenuEntry> items;
  const auto item = [&](const char* label, EntityPreset preset) {
    items.emplace_back(MenuItem(label, [context, label, preset, parent] { AddEntity(context, preset, label, parent); }));
  };
  if (parent.empty()) {
    item("空实体", EntityPreset::Empty);
    items.emplace_back(MenuSection{});
    item("视频轨道", EntityPreset::VideoTrack);
    item("音频轨道", EntityPreset::AudioTrack);
    item("视频素材槽", EntityPreset::VisualInput);
    item("音频素材槽", EntityPreset::AudioInput);
    items.emplace_back(MenuSection{});
    item("相机主体", EntityPreset::Camera);
    item("PAG 文字", EntityPreset::Text);
    item("PAG 贴纸", EntityPreset::Sticker);
    items.emplace_back(MenuItem("转场", [context] {
      context.studio.Update([](auto& value) { value.transition_cut.clear(); value.transition_script.clear(); });
      context.dialog = DialogPage::AddTransition;
    }));
  } else if (const auto* track = authored.scene.Find<TrackKind>(parent)) {
    if (*track == TrackKind::Video) item("视频素材槽", EntityPreset::VisualInput);
    if (*track == TrackKind::Audio) item("音频素材槽", EntityPreset::AudioInput);
  } else if (const auto* slot = FindMediaSlot(authored, parent);
             slot && slot->kind == TrackKind::Video && !slot->live && !authored.scene.Find<PagInputSlot>(parent)) {
    item("PAG 文字", EntityPreset::Text);
    item("PAG 贴纸", EntityPreset::Sticker);
  }
  return items;
}

void RequestEntityDeletion(const Context& context, const std::string& key) {
  if (!context.studio.Get().Current().Template().scene.ContainsEntity(key)) return;
  SelectObject(context, key);
  context.dialog = DialogPage::DeleteEntity;
}

void ShowEntityMenu(const Context& context, const MenuHandle& menu, const std::string& key, Point position) {
  const auto studio = context.studio.Get();
  const auto& authored = studio.Current().Template();
  if (!key.empty() && !authored.scene.ContainsEntity(key)) return;
  auto children = AddEntityItems(context, authored, key);
  std::vector<MenuEntry> items;
  if (!children.empty()) items.emplace_back(MenuItem(key.empty() ? "添加实体" : "添加子实体", std::move(children)));
  if (!key.empty()) items.emplace_back(MenuItem("删除实体", [context, key] { RequestEntityDeletion(context, key); }));
  if (!items.empty()) menu.ShowAt(position, std::move(items));
}

[[huxerui::composable]]
View AddEntityMenu(Context context) {
  const auto menu = UseMenu();
  const auto anchor = UseViewHandle();
  auto trigger = Action(context, "添加实体", [context, menu, anchor] {
    const auto studio = context.studio.Get();
    menu.Show(anchor, AddEntityItems(context, studio.Current().Template()));
  }, Tone::Quiet, true, app::images::icons_add, true);
  return Row{std::move(trigger)}.With(anchor);
}

std::string OverlapLabel(double seconds) {
  const auto milliseconds = std::llround(seconds * 1000);
  if (seconds > 0 && milliseconds == 0) return "<1 ms";
  return std::to_string(milliseconds) + " ms";
}

double TransitionSeconds(media::MediaTimestamp timestamp) {
  return double(timestamp.ticks) / timestamp.timescale;
}

[[huxerui::composable]]
View TestResults(Context context, const Studio& studio, const Assembly& assembly) {
  const auto& source = studio.Current().Template();
  if (studio.IsLive()) {
    const auto slot = std::ranges::find(source.media_slots, true, &SceneTemplate::MediaSlot::live);
    const auto key = slot != source.media_slots.end() && !slot->entity_keys.empty() ? slot->entity_keys.front() : "";
    const auto* beauty = source.scene.Find<FaceBeauty>(key);
    const auto voice = source.scene.Find<VoiceEffect>(key) != nullptr;
    return Group(context, "录制检查", {
        KeyValue(context, "磨皮", beauty ? std::to_string(std::lround(beauty->smoothing * 100)) + "%" : "关闭"),
        KeyValue(context, "变声", studio.session.microphone == Microphone::Muted ? "关闭" : voice ? "机器人" : "原声"),
        KeyValue(context, "叠加层", std::to_string(OverlayKeys(source.scene).size())),
    });
  }
  auto issue = assembly.issue.empty() ? View{} : Text(assembly.issue).Style({
      .font = Font::System(12), .foreground = context.theme.colors.error}).With(Padding(11.0F));
  const auto preview = context.preview.Get();
  if (!preview.revision) {
    if (!assembly.issue.empty()) return issue;
    return Label(preview.preparing ? "正在组装" : "等待生成预览", context, 12.0F, true).With(Padding(11.0F));
  }
  std::vector<View> clips;
  for (const auto& clip : assembly.clips)
    if (source.scene.ContainsEntity(clip.entity))
      clips.push_back(KeyValue(context, std::string(source.scene.EntityLabel(clip.entity)),
          TimeLabel(clip.start) + "–" + TimeLabel(clip.end)));
  const auto find_clip = [&](std::string_view key) -> std::optional<ClipId> {
    for (const auto& track : preview.revision->tracks) {
      if (track.kind != TrackKind::Video) continue;
      const auto clip = std::ranges::find(track.clips, key, &TimelineClip::name);
      if (clip != track.clips.end()) return clip->id;
    }
    return std::nullopt;
  };
  std::vector<View> transitions;
  for (auto key : source.scene.EntityKeys()) {
    const auto requested = source.scene.TransitionOverlap(key);
    const auto link = source.scene.TransitionSources(key);
    if (!requested || !link) continue;
    const auto from = find_clip((*link)[0]);
    const auto to = find_clip((*link)[1]);
    if (!from || !to) continue;
    const auto& placed = preview.revision->transitions;
    const auto actual = std::ranges::find_if(placed, [&](const auto& transition) {
      return transition.from == *from && transition.to == *to;
    });
    const auto duration = actual == placed.end() ? "0 ms（硬切）" : OverlapLabel(
        TransitionSeconds(actual->spec.range.end) - TransitionSeconds(actual->spec.range.start));
    transitions.push_back(Column {
      Label(std::string(source.scene.EntityLabel((*link)[0])) + " → " + std::string(source.scene.EntityLabel((*link)[1])),
            context, 12.0F, false, true),
      KeyValue(context, "请求时长", OverlapLabel(TransitionSeconds(*requested))),
      KeyValue(context, "实际时长", duration),
    }.With(Spacing(4.0F), CrossAlign(CrossAxisAlignment::Stretch)).Key(std::string(key)));
  }
  return Column {
    std::move(issue),
    Group(context, "编排结果", std::move(clips)),
    transitions.empty() ? View{} : Group(context, "转场时长", std::move(transitions)),
  }.With(CrossAlign(CrossAxisAlignment::Stretch));
}

template<class T, class Edit>
void EditComponent(const Context& context, const std::string& key, std::string field, Edit edit) {
  EditScene(context, field.empty() ? std::string{} : key + ":" + field, [&](auto& package) {
    auto& scene = package.scene;
    if (const auto* value = scene.template Find<T>(key)) {
      auto next = *value;
      edit(next);
      scene.Assign(key, std::move(next));
    }
  });
}

std::string ComponentName(std::string_view type) {
  for (const auto& [name, label] : {std::pair{"TrackKind", "轨道类型"}, {"TimeRange", "时间范围"},
       {"SourceTiming", "素材时间"}, {"Transform2D", "位置与缩放"}, {"LayerCompositing", "混合与透明度"},
       {"SourceCrop", "裁剪"}, {"FaceBeauty", "美颜"}, {"BackgroundReplacement", "背景替换"},
       {"PortraitSegmentation", "人像分割"}, {"StaticMask", "静态遮罩"}, {"AnimatedMask", "动画遮罩"},
       {"PagOverlay", "PAG 叠加"}, {"PagInputSlot", "PAG 输入槽"}, {"StillImageSource", "图片素材"},
       {"AudioMix", "音量与混音"}, {"VoiceEffect", "变声"}, {"OverlayRole", "叠加层类型"},
       {"MaskTransition", "遮罩转场"}, {"PagTransition", "PAG 转场"}, {"Script", "脚本"}, {"BeatLength", "拍点时长"},
       {"RenderEffect", "渲染程序"}, {"EffectStack", "效果栈"}, {"TransformAnimation2D", "二维运镜"}, {"BeatMotion", "卡点运镜"}}) {
    if (type == name) return label;
  }
  return std::string(type);
}

View ParameterSlider(const Context& context, std::string label, float value, float minimum, float maximum,
                     std::string unit, std::function<void(float)> change) {
  const auto finish = [context] { context.studio.Update([](auto& studio) { studio.history.group.clear(); }); };
  return Column {
    Row { Label(label, context, 12.0F, true), Spacer(),
          Label(std::to_string(std::lround(value)) + unit, context, 12.0F) },
    Slider(std::clamp(value, minimum, maximum)).Range(minimum, maximum).Step(1.0F)
        .OnChanged(std::move(change)).OnCommitted([finish](float) { finish(); }).OnCanceled(finish).With(Semantics{.label = label}),
  }.With(CrossAlign(CrossAxisAlignment::Stretch));
}

[[huxerui::composable]]
View ComponentFields(Context context, const SceneDefinition& scene, std::string key, std::string type, bool initially_open) {
  const auto menu = UseMenu();
  const auto anchor = UseViewHandle();
  std::vector<View> fields;
  if (type == "FaceBeauty") {
    const auto& beauty = *scene.Find<FaceBeauty>(key);
    for (const auto& [label, member] : {std::pair{"磨皮", &FaceBeauty::smoothing}, {"美白", &FaceBeauty::brightening},
                                        {"V 脸", &FaceBeauty::v_face}, {"大眼", &FaceBeauty::eye_enlargement}}) {
      fields.push_back(ParameterSlider(context, label, beauty.*member * 100.0F, 0.0F, 100.0F, "%",
          [context, key, label, member](float next) {
            EditComponent<FaceBeauty>(context, key, label, [member, next](auto& value) { value.*member = next / 100.0F; });
          }));
    }
    fields.push_back(ParameterSlider(context, "口红浓度", beauty.lipstick.strength * 100.0F, 0.0F, 100.0F, "%",
        [context, key](float next) {
          EditComponent<FaceBeauty>(context, key, "lipstick", [next](auto& value) { value.lipstick.strength = next / 100.0F; });
        }));
  } else if (type == "BeatLength") {
    const auto& beats = *scene.Find<BeatLength>(key);
    fields.push_back(EditField(context, "拍数", std::to_string(beats.beats), [context, key, initial = beats.beats](std::string text) {
      const auto next = static_cast<std::uint32_t>(Number(text, static_cast<int>(initial), 1, 64));
      if (next != initial) EditComponent<BeatLength>(context, key, "beats", [next](auto& value) { value.beats = next; });
    }, key + "-beats"));
    fields.emplace_back(Checkbox("素材不足时缩短", beats.allow_shorten).OnChanged([context, key](bool allowed) {
      EditScene(context, {}, [&](auto& package) {
        auto value = *package.scene.template Find<BeatLength>(key);
        value.allow_shorten = allowed;
        package.scene.Assign(key, value);
      });
    }));
  } else if (type == "EffectStack") {
    const auto& entries = scene.Find<EffectStack>(key)->entries;
    const auto move = [context, key](std::size_t from, std::size_t to) {
      EditComponent<EffectStack>(context, key, {}, [from, to](auto& stack) {
        if (from < stack.entries.size() && to < stack.entries.size())
          std::swap(stack.entries[from], stack.entries[to]);
      });
    };
    for (std::size_t index = 0; index < entries.size(); ++index) {
      fields.push_back(Column {
        Label(entries[index].effect.program.key, context, 12.0F),
        Row {
          Action(context, "上移", [move, index] { if (index) move(index, index - 1); }, Tone::Quiet, index > 0),
          Action(context, "下移", [move, index] { move(index, index + 1); }, Tone::Quiet, index + 1 < entries.size()),
          Action(context, "移除", [context, key, index] {
            EditComponent<EffectStack>(context, key, {}, [index](auto& stack) {
              if (index < stack.entries.size()) stack.entries.erase(stack.entries.begin() + index);
            });
          }, Tone::Quiet),
        }.With(Spacing(4.0F)),
      }.With(Spacing(3.0F)));
    }
    fields.push_back(Choice(context, "添加效果", {"选择效果", "调色", "模糊"}, 0,
        [context, key](std::size_t index) {
          if (!index) return;
          EditComponent<EffectStack>(context, key, {}, [index](auto& stack) {
            stack.entries.push_back({.effect = RenderEffect{{index == 1 ? "builtin/color" : "builtin/blur"}}});
          });
        }, true, false));
  } else if (type == "TransformAnimation2D") {
    const auto studio = context.studio.Get();
    fields.push_back(MotionControls(context, studio, DisplayAssembly(context, studio)));
  } else if (type == "BeatMotion") {
    const auto& motion = *scene.Find<BeatMotion>(key);
    fields.push_back(ParameterSlider(context, "推进", motion.zoom * 100.0F, 100.0F, 200.0F, "%",
        [context, key](float next) {
          EditComponent<BeatMotion>(context, key, "zoom", [next](auto& value) {
            value.zoom = next / 100.0F;
            value.rebound = std::min(value.rebound, value.zoom);
          });
        }));
    fields.push_back(ParameterSlider(context, "回弹", motion.rebound * 100.0F, 100.0F, std::max(101.0F, motion.zoom * 100.0F), "%",
        [context, key](float next) {
          EditComponent<BeatMotion>(context, key, "rebound", [next](auto& value) {
            value.rebound = std::clamp(next / 100.0F, 1.0F, value.zoom);
          });
        }));
  } else if (type == "Transform2D") {
    const auto& transform = *scene.Find<avkit::Transform2D>(key);
    const auto integer = [&](std::string label, float current,
                             std::function<void(avkit::Transform2D&, float)> write, int low, int high) {
      return EditField(context, label, std::to_string(std::lround(current)), [context, key, label, current, write, low, high](std::string text) {
        const auto next = Number(text, static_cast<int>(std::lround(current)), low, high);
        if (next != std::lround(current))
          EditComponent<avkit::Transform2D>(context, key, label, [&](auto& value) { write(value, static_cast<float>(next)); });
      }, key + label);
    };
    fields.push_back(integer("横向 %", transform.translation.x * 100, [](auto& next, float x) { next.translation.x = x / 100; }, -200, 300));
    fields.push_back(integer("纵向 %", transform.translation.y * 100, [](auto& next, float y) { next.translation.y = y / 100; }, -200, 300));
    fields.push_back(integer("宽度 %", transform.scale.width * 100, [](auto& next, float x) { next.scale.width = x / 100; }, 1, 400));
    fields.push_back(integer("高度 %", transform.scale.height * 100, [](auto& next, float y) { next.scale.height = y / 100; }, 1, 400));
    fields.push_back(ParameterSlider(context, "旋转", transform.rotation_degrees, -360.0F, 360.0F, "°",
        [context, key](float next) {
          EditComponent<avkit::Transform2D>(context, key, "rotation", [next](auto& value) { value.rotation_degrees = next; });
        }));
  } else if (type == "LayerCompositing") {
    fields.push_back(ParameterSlider(context, "不透明度", scene.Find<LayerCompositing>(key)->opacity * 100.0F,
        0.0F, 100.0F, "%", [context, key](float next) {
          EditComponent<LayerCompositing>(context, key, "opacity", [next](auto& value) { value.opacity = next / 100.0F; });
        }));
  } else if (type == "AudioMix") {
    const auto& mix = *scene.Find<AudioMix>(key);
    fields.push_back(ParameterSlider(context, "音量", mix.gain * 100.0F, 0.0F, 200.0F, "%", [context, key](float next) {
      EditComponent<AudioMix>(context, key, "gain", [next](auto& value) { value.gain = next / 100.0F; });
    }));
    fields.emplace_back(Checkbox("静音", mix.muted).OnChanged([context, key](bool muted) {
      EditComponent<AudioMix>(context, key, "muted", [muted](auto& value) { value.muted = muted; });
    }));
  } else if (type == "PagOverlay") {
    const auto& pag = *scene.Find<PagOverlay>(key);
    fields.push_back(KeyValue(context, "资源", pag.resource.key));
    if (!pag.replacements.texts.empty()) {
      const auto text = pag.replacements.texts.front().text.value_or("");
      fields.push_back(EditField(context, "文本", text, [context, key, text](std::string value) {
        if (value != text) EditComponent<PagOverlay>(context, key, "text", [&](auto& next) {
          next.replacements.texts.front().text = std::move(value);
        });
      }, key + "-pag-text", true));
    }
  } else if (type == "VoiceEffect") {
    fields.push_back(KeyValue(context, "预设", "机器人"));
  } else if (type == "Script") {
    const auto& script = *scene.Find<Script>(key);
    fields.push_back(KeyValue(context, "脚本", script.resource.key));
    const auto studio = context.studio.Get();
    const auto available = std::ranges::any_of(studio.Current().Template().resources, [&](const auto& entry) {
      return entry.reference == script.resource && entry.kind == SceneTemplate::Resource::Kind::Script;
    });
    if (available) fields.push_back(Action(context, "编辑 JS 源码", [context, resource = script.resource.key] {
      OpenScriptEditor(context, resource);
    }, Tone::Surface));
  } else if (type == "TrackKind") {
    const auto track = *scene.Find<TrackKind>(key);
    fields.push_back(KeyValue(context, "类型", track == TrackKind::Video ? "视频" : "音频"));
  }
  const auto edit_json = [context, type] { OpenComponent(context, type, DialogPage::EditComponent); };
  const bool has_controls = !fields.empty();
  if (!has_controls) fields.push_back(Action(context, "编辑参数", edit_json, Tone::Surface));
  auto actions = Action(context, "组件操作", [context, key, type, menu, anchor, edit_json, has_controls] {
    std::vector<MenuEntry> entries;
    if (has_controls) entries.emplace_back(MenuItem("高级参数（JSON）", edit_json));
    entries.emplace_back(MenuItem("移除组件", [context, key, type] {
      EditScene(context, {}, [&](auto& authored) { authored.scene.RemoveComponent(key, type); });
    }));
    menu.Show(anchor, std::move(entries));
  }, Tone::Quiet, true, app::images::icons_more_horizontal, true);
  return Group(context, ComponentName(type), std::move(fields), Row{std::move(actions)}.With(anchor), initially_open);
}

[[huxerui::composable]]
View EntityFields(Context context, const SceneTemplate& source, std::string key) {
  const auto& scene = source.scene;
  const auto label = std::string(scene.EntityLabel(key));
  auto name = EditField(context, "名称", label, [context, key, label](std::string text) {
    if (text != label) EditScene(context, key + ":label", [&](auto& package) { package.scene.SetEntityLabel(key, std::move(text)); });
  }, key + "-label");
  std::vector<std::string> parents{""};
  std::vector<std::string> labels{"画布"};
  std::size_t selected{};
  for (const auto& candidate : EntityKeys(scene)) {
    bool descendant = false;
    for (auto ancestor = std::string_view(candidate); !ancestor.empty(); ancestor = scene.ParentKey(ancestor)) {
      if (ancestor == key) { descendant = true; break; }
    }
    if (descendant) continue;
    if (candidate == scene.ParentKey(key)) selected = parents.size();
    labels.emplace_back(scene.EntityLabel(candidate));
    parents.push_back(candidate);
  }
  std::vector<View> fields;
  fields.push_back(Group(context, "实体", {name, KeyValue(context, "键", key),
      Choice(context, "父实体", std::move(labels), selected, [context, key, parents = std::move(parents)](std::size_t index) {
        EditScene(context, {}, [&](auto& package) { package.scene.ReparentEntity(key, parents[index]); });
      }, true, false),
      Action(context, "删除实体", [context, key] { RequestEntityDeletion(context, key); }, Tone::Surface)}));
  if (const auto* slot = FindMediaSlot(source, key)) {
    auto slot_name = EditField(context, "槽名", slot->name, [context, key, old = slot->name](std::string text) {
      if (old == text || text.empty()) return;
      EditScene(context, key + ":slot", [&](auto& package) {
        auto& authored = package;
        const auto item = std::ranges::find(authored.media_slots, old, &SceneTemplate::MediaSlot::name);
        if (item == authored.media_slots.end()) return;
        if (std::ranges::find(authored.media_slots, text, &SceneTemplate::MediaSlot::name) != authored.media_slots.end())
          throw std::invalid_argument("媒体槽名称重复");
        item->name = text;
        if (authored.beat_cut && authored.beat_cut->music_slot == old) authored.beat_cut->music_slot = text;
      });
    }, key + "-slot-name");
    fields.push_back(Group(context, slot->live ? "实时输入槽" : "媒体槽",
        {slot_name, KeyValue(context, "输入", slot->live ? "相机 / 麦克风" : slot->kind == TrackKind::Video ? "视频或图片" : "音频")}));
  }
  if (!FindMediaSlot(source, key) && !scene.Find<TrackKind>(key)) {
    std::vector<std::string> names{"选择输入", "新建视频槽", "新建音频槽", "相机"};
    std::vector<std::string> existing;
    for (const auto& slot : source.media_slots) {
      if (slot.live) continue;
      names.push_back(slot.name);
      existing.push_back(slot.name);
    }
    fields.push_back(Group(context, "媒体输入", {Choice(context, "绑定", std::move(names), 0,
        [context, key, existing = std::move(existing)](std::size_t selection) {
          if (!selection) return;
          EditScene(context, {}, [&](auto& package) {
            auto& next = package;
            if (FindMediaSlot(next, key)) return;
            if (selection >= 4) {
              const auto slot = std::ranges::find(next.media_slots, existing[selection - 4], &SceneTemplate::MediaSlot::name);
              if (slot != next.media_slots.end()) slot->entity_keys.push_back(key);
              return;
            }
            auto name = key;
            for (std::size_t duplicate = 1; std::ranges::find(next.media_slots, name,
                 &SceneTemplate::MediaSlot::name) != next.media_slots.end(); ++duplicate)
              name = key + "-" + std::to_string(duplicate);
            next.media_slots.push_back({std::move(name), {key}, selection == 2 ? TrackKind::Audio : TrackKind::Video, {}, selection == 3});
          });
        }, true, false)}));
  }
  const auto* script = scene.Find<Script>(key);
  const auto transition = scene.TransitionSources(key);
  if (transition || scene.Find<MaskTransition>(key) || scene.Find<PagTransition>(key) ||
      (scene.Find<RenderEffect>(key) && !FindMediaSlot(source, key)) || (script && script->kind == ScriptKind::Transition)) {
    std::vector<View> links;
    if (transition) {
      links.push_back(KeyValue(context, "出场", std::string(scene.EntityLabel((*transition)[0]))));
      links.push_back(KeyValue(context, "入场", std::string(scene.EntityLabel((*transition)[1]))));
    }
    if (const auto overlap = scene.TransitionOverlap(key); overlap && TransitionKindOf(scene, key)) {
      links.push_back(KeyValue(context, "请求时长", OverlapLabel(TransitionSeconds(*overlap))));
      links.push_back(Action(context, "编辑转场", [context] {
        context.studio.Update([](auto& value) { value.transition_cut.clear(); value.transition_script.clear(); });
        context.dialog = DialogPage::EditTransition;
      }, Tone::Surface));
    } else {
      links.push_back(Action(context, "连接片段", [context] { context.dialog = DialogPage::LinkTransition; }, Tone::Surface));
    }
    fields.push_back(Group(context, "转场连接", std::move(links)));
  }
  const auto components = scene.ComponentTypes(key);
  for (std::size_t index = 0; index < components.size(); ++index) {
    const std::string type(components[index]);
    fields.push_back(ComponentFields(context, scene, key, type, index == 0).Key(type));
  }
  return Column(std::move(fields)).With(CrossAlign(CrossAxisAlignment::Stretch));
}

[[huxerui::composable]]
View CanvasFields(Context context, const SceneTemplate& package) {
  const auto name = EditField(context, "名称", package.name, [context, old = package.name](std::string value) {
    if (old != value) EditScene(context, "name", [&](auto& next) { next.name = std::move(value); });
  }, "template-name");
  const auto size = package.scene.canvas_size;
  std::vector<View> fields{name, KeyValue(context, "模板 key", package.reference.key)};
  for (const auto& [label, member] : {std::pair{"宽度", &PixelSize::width}, {"高度", &PixelSize::height}}) {
    const auto old = size.*member;
    fields.push_back(EditField(context, label, std::to_string(old), [context, old, label, member](std::string text) {
      const auto next = static_cast<std::uint32_t>(Number(text, static_cast<int>(old), 16, 4096));
      if (next != old)
        EditScene(context, label, [&](auto& authored) { authored.scene.canvas_size.*member = next; });
    }, label));
  }
  return Group(context, "模板", std::move(fields));
}

} // namespace

[[huxerui::composable]]
View InputsPane(Context context, const Studio& studio) {
  const auto menu = UseMenu();
  const auto resource_anchor = UseViewHandle();
  if (studio.workspace == Workspace::Trial) return ScrollView(TrialInputs(context, studio));
  const auto switch_side = [context](std::size_t tab) {
    context.studio.Update([&](auto& value) {
      if (tab == 1) {
        value.selected_entity = std::exchange(value.selected, {});
        value.resources = true;
        if (const auto& cover = value.Current().Template().cover) value.selected = "resource:" + cover->key;
      } else {
        value.selected = value.selected_entity;
        value.resources = false;
        if (!value.selected.empty()) value.ResetSelection();
      }
      value.history.group.clear();
    });
  };
  View content;
  if (studio.resources) {
    content = ResourceTree(context, studio);
  } else {
    const auto snapshot = studio.Current().scene_template;
    const auto name = [snapshot](const std::string& key) {
      return key.empty() ? std::string("画布") : std::string(snapshot->scene.EntityLabel(key));
    };
    const float row_height = context.compact ? 42.0F : 34.0F;
    content = TreeView<std::string>({std::string{}}, [context, snapshot, name, menu, row_height](const std::string& key) {
      const auto& scene = snapshot->scene;
      auto icon = app::images::icons_canvas;
      if (!key.empty()) {
        const auto* track = scene.Find<TrackKind>(key);
        const auto* input = FindMediaSlot(*snapshot, key);
        const auto* role = scene.Find<OverlayRole>(key);
        icon = input || track ? (input ? input->kind : *track) == TrackKind::Video ? app::images::icons_video : app::images::icons_audio
             : role && *role == OverlayRole::Text ? app::images::icons_captions
             : scene.Find<PagOverlay>(key) ? app::images::icons_sticker : app::images::icons_project;
      }
      const auto open_menu = [context, menu, key](Point position) { ShowEntityMenu(context, menu, key, position); };
      return Row { Icon(icon, context, 15.0F), Label(name(key), context, 13.0F).With(Grow()) }
          .With(Frame{.height = row_height}, Spacing(7.0F), CrossAlign(CrossAxisAlignment::Center), LongPressGesture{})
          .Key("entity:" + key).On<ViewEvents::ContextMenuRequested>(open_menu)
          .On<LongPressEvents::Ended>([open_menu](const LongPressEvent& event) { open_menu(event.window_position); });
    }, [snapshot, name, selected = studio.selected, collapsed = studio.collapsed_entities](const std::string& key) {
      const bool expandable = !snapshot->scene.EntityKeys(key).empty();
      return TreeItemInfo{.label = name(key), .expandable = expandable,
          .expanded = expandable && !collapsed.contains(key), .selected = key == selected};
    }).Children([snapshot](const std::string& key) {
      const auto keys = snapshot->scene.EntityKeys(key);
      return std::vector<std::string>(keys.begin(), keys.end());
    }).OnExpandedChanged([context](const std::string& key, bool expanded) {
      context.studio.Update([&](auto& value) {
        if (expanded) value.collapsed_entities.erase(key);
        else value.collapsed_entities.insert(key);
      });
    }).OnSelectionChanged([context](const std::string& key, bool selected) {
      if (selected) SelectObject(context, key);
    }).OnActivated([context](const std::string& key) { SelectObject(context, key); })
        .Label("实体树").ItemExtent(row_height)
        .DisclosureIcon(app::images::icons_chevron_right).Style(OutlineStyle(context));
  }
  return Column {
    Row {
      Tabs({"实体", "资源"}, studio.resources ? 1U : 0U).OnChanged(switch_side),
      Spacer(),
      !studio.resources ? AddEntityMenu(context) : View(Row{Action(context, "添加资源", [context, menu, resource_anchor] {
        menu.Show(resource_anchor, {
          MenuItem("导入 PAG 文件", [context] { PickPagFile(context); }).Enabled(context.picker && context.picker->CanOpenFiles()),
          MenuItem("新建 PNG 遮罩序列", [context] { context.dialog = DialogPage::AddMaskSequence; }),
          MenuItem("导入 JS 文件", [context] { PickScriptFile(context); }).Enabled(context.picker && context.picker->CanOpenFiles()),
          MenuItem("新建 JS 脚本", [context] { OpenScriptEditor(context); }),
          MenuItem("导入效果程序", [context] { PickEffectResource(context, SceneTemplate::Resource::Kind::EffectProgram); })
              .Enabled(context.picker && context.picker->CanOpenFiles()),
          MenuItem("导入 shader 包", [context] { PickEffectResource(context, SceneTemplate::Resource::Kind::Shader); })
              .Enabled(context.picker && context.picker->CanOpenFiles()),
          MenuItem("新建效果程序", [context] { OpenProgramEditor(context); }),
        });
      }, Tone::Quiet, true, app::images::icons_add, true)}.With(resource_anchor)),
    }.With(Frame{.min_height = 41.0F}, Padding(EdgeInsets::Symmetric(7.0F, 4.0F)), Spacing(3.0F),
        CrossAlign(CrossAxisAlignment::Center)),
    Divider(),
    std::move(content).With(Grow()),
  }.With(Background(context.theme.colors.surface), CrossAlign(CrossAxisAlignment::Stretch));
}

[[huxerui::composable]]
View InspectorPane(Context context, const Studio& studio, const Assembly& assembly) {
  if (studio.workspace == Workspace::Trial) return ScrollView(Column {
    MotionControls(context, studio, assembly),
    TestResults(context, studio, assembly),
  }.With(CrossAlign(CrossAxisAlignment::Stretch)));
  const auto& package = studio.Current().Template();
  const auto& scene = package.scene;
  if (!studio.resources && scene.ContainsEntity(studio.selected)) return Column {
    PaneHead(std::string(scene.EntityLabel(studio.selected)), context,
        Action(context, "添加组件", [context] { OpenComponent(context, {}, DialogPage::AddComponent); },
               Tone::Quiet, true, app::images::icons_add)),
    Divider(),
    ScrollView(EntityFields(context, package, studio.selected)).With(Grow()).Key(studio.selected),
  }.With(CrossAlign(CrossAxisAlignment::Stretch), Background(context.theme.colors.surface));
  if (studio.resources) {
    const auto key = studio.selected.starts_with("resource:") ? studio.selected.substr(9) : std::string{};
    const auto resource = std::ranges::find_if(package.resources, [&](const auto& entry) { return entry.reference.key == key; });
    const auto path = SelectedPackagePath(studio.Current(), studio.selected);
    const auto move = [context] { context.dialog = DialogPage::EditResourcePath; };
    if (resource == package.resources.end() && !path.empty()) return Column {
      PaneHead(std::string(FileName(path)), context), Divider(),
      Group(context, "包内文件", {
        KeyValue(context, "包内路径", path),
        Action(context, "登记为资源", [context, path] { RegisterPackageFile(context, path); }, Tone::Primary),
        Action(context, "修改包内路径", move, Tone::Surface),
      }),
    }.With(CrossAlign(CrossAxisAlignment::Stretch), Background(context.theme.colors.surface));
    return Column {
      PaneHead("资源", context), Divider(),
      resource == package.resources.end() ? View{} : View(ScrollView(Group(context, "声明", {KeyValue(context, "键", key),
          KeyValue(context, "包内路径", resource->path),
          resource->kind == SceneTemplate::Resource::Kind::EffectProgram ? Action(context, "编辑效果程序", [context, key] {
            OpenProgramEditor(context, key);
          }, Tone::Surface) : View{},
          resource->kind == SceneTemplate::Resource::Kind::Script ? Action(context, "编辑 JS 源码", [context, key] {
            OpenScriptEditor(context, key);
          }, Tone::Surface) : View{},
          resource->kind == SceneTemplate::Resource::Kind::Pag ? Action(context, "配置转场图层", [context] {
            context.dialog = DialogPage::EditPagTransitionSlots;
          }, Tone::Surface) : View{},
          resource->kind == SceneTemplate::Resource::Kind::MaskSequence ? Action(context, "编辑遮罩序列", [context] {
            context.dialog = DialogPage::EditMaskSequence;
          }, Tone::Surface) : View{},
          path.empty() ? View{} : Action(context, "修改包内路径", move, Tone::Surface),
          path.empty() ? View{} : Action(context, "替换资源", [context, key] { PickResourceFile(context, key); }, Tone::Surface,
                 context.picker && context.picker->CanOpenFiles())})).With(Grow())),
    }.With(CrossAlign(CrossAxisAlignment::Stretch));
  }
  return Column {PaneHead("画布", context), Divider(), ScrollView(CanvasFields(context, package)).With(Grow())}
      .With(CrossAlign(CrossAxisAlignment::Stretch), Background(context.theme.colors.surface));
}

namespace {

View DialogFrame(const Context& context, std::string title, View content, View actions,
                 std::function<void()> close, View remove = {}, bool can_close = true) {
  return Column {
    Label(std::move(title), context, 16.0F, false, true),
    Divider(),
    std::move(content),
    Divider(),
    Row { std::move(remove), Spacer(), Action(context, "返回", std::move(close), Tone::Surface, can_close), std::move(actions) }
        .With(Spacing(7.0F), CrossAlign(CrossAxisAlignment::Center)),
  }.With(Frame{.width = context.compact ? 292.0F : 418.0F}, Padding(14.0F), Spacing(11.0F),
      Background(context.theme.colors.surface_container), CornerRadius(10.0F),
      CrossAlign(CrossAxisAlignment::Stretch));
}

[[huxerui::composable]]
View MaskSequenceDialog(Context context, const Studio& studio, bool editing) {
  using Frames = std::vector<MaskSequenceFrame>;
  using Resource = SceneTemplate::Resource;
  const auto& manifest = studio.Current().Template();
  const auto key = editing && studio.selected.starts_with("resource:") ? studio.selected.substr(9) : std::string{};
  const auto original = std::ranges::find_if(manifest.resources, [&](const auto& entry) {
    return entry.reference.key == key && entry.kind == Resource::Kind::MaskSequence;
  });
  Frames initial;
  if (original != manifest.resources.end()) {
    for (const auto& frame : original->sequence.frames) {
      const auto asset = std::ranges::find(manifest.resources, frame.resource, &Resource::reference);
      const auto name = asset != manifest.resources.end() && !asset->path.empty()
          ? std::string(FileName(asset->path)) : frame.resource.key;
      initial.push_back({name, frame, std::nullopt});
    }
  }
  const auto frames = UseState(std::make_shared<const Frames>(std::move(initial)));
  const auto selection = UseState(std::size_t{});
  const auto name = UseState(TextEditingValue::FromText(key));
  const auto issue = UseState(std::string{});
  const auto picking = UseState(false);
  const auto tasks = UseTaskScope();
  const auto close = [context] { context.dialog = DialogPage::None; };
  const auto title = editing ? "编辑遮罩序列" : "新建 PNG 遮罩序列";
  if (editing && original == manifest.resources.end())
    return DialogFrame(context, title, Label("找不到遮罩序列", context, 13.0F), {}, close);

  const auto enabled = !studio.saving;
  const auto add = [context, tasks, frames, selection, picking, issue] {
    if (picking.Get()) return;
    picking = true;
    tasks.Launch([context, frames, selection, picking, issue]() -> Task<void> {
      try {
        auto picked = SortedMaskFrames(co_await context.picker->OpenFilesAsync({"PNG", {"png"}, {"image/png"}}));
        if (!picked.empty()) {
          auto next = std::make_shared<Frames>(*frames.Get());
          const auto first = next->size();
          next->insert(next->end(), std::make_move_iterator(picked.begin()), std::make_move_iterator(picked.end()));
          frames = std::move(next);
          selection = first;
          issue = std::string{};
        }
      } catch (const std::exception& error) { issue = error.what(); }
      picking = false;
    });
  };

  const auto ordered = frames.Get();
  const auto index = selection.Get();
  const auto frame_row = [context, ordered, index, selection, enabled](std::size_t position) {
    const auto& frame = (*ordered)[position];
    return Row {
      Label(std::to_string(position + 1), context, 12.0F, true).With(Frame{.min_width = 24.0F}),
      Label(frame.name, context).With(Grow()),
    }.With(Padding(EdgeInsets::Symmetric(8.0F, 2.0F)), CrossAlign(CrossAxisAlignment::Center), CornerRadius(5.0F),
        Background(position == index ? context.theme.colors.primary_container : context.theme.colors.surface_container_low),
        Focusable{}, Enabled(enabled), Semantics{.role = SemanticRole::Button, .label = frame.name})
        .OnClick([selection, position] { selection = position; }).Key(static_cast<std::uint64_t>(position));
  };
  const auto move = [frames, selection, issue, ordered, index](std::size_t destination) {
    if (index >= ordered->size() || destination >= ordered->size()) return;
    auto next = std::make_shared<Frames>(*ordered);
    std::swap((*next)[index], (*next)[destination]);
    frames = std::move(next);
    selection = destination;
    issue = std::string{};
  };
  const auto remove = [frames, selection, issue, ordered, index] {
    if (index >= ordered->size()) return;
    auto next = std::make_shared<Frames>(*ordered);
    next->erase(next->begin() + index);
    selection = next->empty() ? 0 : std::min(index, next->size() - 1);
    frames = std::move(next);
    issue = std::string{};
  };
  const auto sequence_name = name.Get().text;
  const auto content = Column {
    editing ? KeyValue(context, "名称", key) : Field(context, "名称", TextField(name).Label("序列名称").MaxLength(50)
        .OnChanged([name, issue](const TextEditingValue& value) {
          name = value;
          issue = std::string{};
        }).With(Enabled(enabled))),
    Row {
      Label(std::to_string(ordered->size()) + " 帧", context, 12.0F, true).With(Grow()),
      Action(context, "添加 PNG", add, Tone::Surface, enabled && !picking.Get() && context.picker && context.picker->CanOpenFiles()),
    }.With(CrossAlign(CrossAxisAlignment::Center)),
    ordered->empty() ? Label("选择要用作遮罩的 PNG 帧", context, 12.0F, true)
        : View(VirtualList(ordered->size(), frame_row).ItemExtent(context.compact ? 38.0F : 32.0F)
            .With(Frame{.height = context.compact ? 154.0F : 218.0F}, ScrollBar())),
    ordered->empty() ? View{} : View(Row {
      Action(context, "上移", [move, index] { if (index) move(index - 1); }, Tone::Surface, enabled && index > 0),
      Action(context, "下移", [move, index] { move(index + 1); }, Tone::Surface, enabled && index + 1 < ordered->size()),
      Action(context, "移除", remove, Tone::Surface, enabled),
    }.With(Spacing(6.0F), CrossAlign(CrossAxisAlignment::Center))),
    issue.Get().empty() ? View{} : Text(issue.Get()).Style({.font = Font::System(12.0F), .foreground = context.theme.colors.error}),
  }.With(Spacing(8.0F), CrossAlign(CrossAxisAlignment::Stretch));
  const auto apply = Action(context, studio.saving ? "正在登记…" : editing ? "应用" : "登记序列",
      [context, close, issue, ordered, editing, reference = ResourceRef{sequence_name}] {
        const auto studio = context.studio.Get();
        if (studio.saving) return;
        context.studio.Update([](auto& studio) { studio.saving = true; });
        issue = std::string{};
        context.tasks.Launch([context, close, issue, ordered, editing, reference, document = studio.Current()]() -> Task<void> {
          try {
            auto next = co_await SaveMaskSequence(document, reference, editing, *ordered, context.directories.data_directory);
            context.studio.Update([&](auto& studio) {
              studio.CommitEdit(*next.scene_template);
              studio.Current().resource_files = std::move(next.resource_files);
              studio.selected = "resource:" + reference.key;
              studio.resources = true;
              if (context.compact) studio.panel = Panel::Inspector;
            });
            close();
          } catch (const std::exception& error) { issue = error.what(); }
          context.studio.Update([](auto& studio) { studio.saving = false; });
        });
      }, Tone::Primary, enabled && !picking.Get() && !ordered->empty() && !sequence_name.empty());
  return DialogFrame(context, title, content, apply, close, {}, enabled).With(AvoidKeyboard{});
}

std::string BindPagSlot(PagMetadata& metadata, const PagEditableSlot& slot, std::size_t side) {
  if (metadata.transition_slots) {
    const auto& name = (*metadata.transition_slots)[side];
    const auto current = std::ranges::find(metadata.image_slots, name, &PagEditableSlot::name);
    if (current != metadata.image_slots.end() && current->editable_index == slot.editable_index) return name;
  }
  const auto existing = std::ranges::find(metadata.image_slots, slot.editable_index, &PagEditableSlot::editable_index);
  if (existing != metadata.image_slots.end()) return existing->name;
  auto name = slot.name;
  for (std::size_t suffix = 2; std::ranges::find(metadata.image_slots, name, &PagEditableSlot::name) !=
       metadata.image_slots.end(); ++suffix)
    name = slot.name + " (" + std::to_string(suffix) + ")";
  metadata.image_slots.push_back({name, slot.editable_index});
  return name;
}

[[huxerui::composable]]
View PagTransitionSlotsDialog(Context context, const Studio& studio) {
  const auto& document = studio.Current();
  const auto key = studio.selected.starts_with("resource:") ? studio.selected.substr(9) : std::string{};
  const auto& manifest = document.Template();
  const auto entry = std::ranges::find_if(manifest.resources, [&](const auto& item) {
    return item.reference.key == key && item.kind == SceneTemplate::Resource::Kind::Pag;
  });
  using Slots = std::vector<PagEditableSlot>;
  const auto slots = UseState(std::shared_ptr<const Slots>{});
  const auto chosen = UseState(std::array<std::optional<std::size_t>, 2>{});
  const auto issue = UseState(std::string{});
  const auto close = [context] { context.dialog = DialogPage::None; };
  Lifecycle([context, document, key, slots, issue] {
    const auto& resources = document.Template().resources;
    const auto entry = std::ranges::find_if(resources, [&](const auto& item) { return item.reference.key == key; });
    if (entry == resources.end()) return std::function<void()>{};
    const auto load = context.tasks.Launch([context, document, declaration = *entry, slots, issue]() -> Task<void> {
      try {
        auto inputs = OpenPackagePag(document, *context.resources, declaration);
        auto discovered = co_await InspectPagSlots(std::move(inputs), declaration.reference);
        slots = std::make_shared<const Slots>(std::move(discovered));
      } catch (const std::exception& failure) { issue = failure.what(); }
    });
    return std::function<void()>{[load] { load.Cancel(); }};
  }, manifest.reference.key, key);

  const auto title = "配置 PAG 转场图层";
  if (entry == manifest.resources.end())
    return DialogFrame(context, title, Label("找不到 PAG 资源", context, 13.0F), {}, close);
  const auto editable = slots.Get();
  if (!editable || editable->size() < 2) {
    const auto message = !issue.Get().empty() ? issue.Get() : editable
        ? "这份 PAG 需要至少两个独立的可替换图像图层才能用作转场" : "正在读取可替换图层";
    return DialogFrame(context, title, Label(message, context, 13.0F), {}, close);
  }

  std::vector<std::string> options{"选择图层"};
  for (const auto& slot : *editable) options.push_back(slot.name);
  auto selection = std::array<std::size_t, 2>{};
  const auto& metadata = entry->pag;
  for (std::size_t side = 0; side < selection.size(); ++side) {
    if (const auto pending = chosen.Get()[side]) {
      selection[side] = *pending;
    } else if (metadata.transition_slots) {
      const auto slot = std::ranges::find(metadata.image_slots, (*metadata.transition_slots)[side], &PagEditableSlot::name);
      if (slot == metadata.image_slots.end()) continue;
      const auto index = std::ranges::find(*editable, slot->editable_index, &PagEditableSlot::editable_index);
      if (index != editable->end()) selection[side] = 1 + static_cast<std::size_t>(index - editable->begin());
    }
  }
  const bool duplicate = selection[0] && selection[0] == selection[1];
  const auto select = [chosen](std::size_t side, std::size_t value) {
    chosen.Update([&](auto& selection) { selection[side] = value; });
  };
  auto content = Column {
    Label(entry->path, context, 12.0F, true),
    Choice(context, "出场图层", options, selection[0], [select](std::size_t index) { select(0, index); }),
    Choice(context, "入场图层", std::move(options), selection[1], [select](std::size_t index) { select(1, index); }),
    duplicate ? Label("出场与入场需要选择不同的图层", context, 12.0F) : View{},
  }.With(Spacing(9.0F), CrossAlign(CrossAxisAlignment::Stretch));
  auto apply = Action(context, "应用", [context, key, editable, selection, close] {
    EditScene(context, {}, [&](auto& package) {
      const auto entry = std::ranges::find_if(package.resources, [&](const auto& item) { return item.reference.key == key; });
      if (entry == package.resources.end()) return;
      auto& metadata = entry->pag;
      const auto outgoing = BindPagSlot(metadata, (*editable)[selection[0] - 1], 0);
      const auto incoming = BindPagSlot(metadata, (*editable)[selection[1] - 1], 1);
      metadata.transition_slots = std::array{outgoing, incoming};
    });
    close();
  }, Tone::Primary, selection[0] && selection[1] && !duplicate);
  return DialogFrame(context, title, content, apply, close);
}

std::string ProgramLabel(const ResourceRef& ref) {
  if (ref.key == "builtin/crossfade") return "淡化";
  if (ref.key == "builtin/wipe") return "方向擦除";
  if (ref.key == "builtin/page-turn") return "翻页";
  return ref.key;
}

bool IsTransitionProgram(const EffectProgramData& program) {
  return program.inputs.size() == 2 && std::ranges::find(program.inputs, "from") != program.inputs.end() &&
         std::ranges::find(program.inputs, "to") != program.inputs.end();
}

struct ProgramChoice {
  ResourceRef key;
  std::string path;
};

std::vector<ProgramChoice> TransitionPrograms(const Document& document) {
  std::vector<ProgramChoice> choices;
  for (const auto& key : EffectProgramData::BuiltinKeys())
    if (const auto* program = EffectProgramData::FindBuiltin(key); program && IsTransitionProgram(*program))
      choices.push_back({key});
  for (const auto& resource : document.Template().resources) {
    if (resource.kind != SceneTemplate::Resource::Kind::EffectProgram) continue;
    const auto file = std::ranges::find(document.resource_files, resource.reference.key,
                                        &decltype(Document::resource_files)::value_type::first);
    if (file != document.resource_files.end()) choices.push_back({resource.reference, file->second});
  }
  return choices;
}

const ResourceRef* AssignedTransitionResource(const SceneDefinition& scene, std::string_view key, TransitionKind kind) {
  if (kind == TransitionKind::Mask) {
    const auto* mask = scene.Find<MaskTransition>(key);
    return mask ? &mask->resource : nullptr;
  }
  if (kind == TransitionKind::Pag) {
    const auto* pag = scene.Find<PagTransition>(key);
    return pag ? &pag->resource : nullptr;
  }
  const auto* effect = scene.Find<RenderEffect>(key);
  return effect ? &effect->program : nullptr;
}

bool IsTransitionResource(const SceneTemplate::Resource& resource, TransitionKind kind) {
  using Kind = SceneTemplate::Resource::Kind;
  if (kind == TransitionKind::Mask) return resource.kind == Kind::MaskSequence && !resource.sequence.frames.empty();
  if (kind != TransitionKind::Pag || resource.kind != Kind::Pag || !resource.pag.transition_slots) return false;
  const auto& [outgoing, incoming] = *resource.pag.transition_slots;
  const auto from = std::ranges::find(resource.pag.image_slots, outgoing, &PagEditableSlot::name);
  const auto to = std::ranges::find(resource.pag.image_slots, incoming, &PagEditableSlot::name);
  return from != resource.pag.image_slots.end() && to != resource.pag.image_slots.end() &&
         from->editable_index >= 0 && to->editable_index >= 0 && from->editable_index != to->editable_index;
}

struct ProgramControls {
  ResourceRef key;
  std::shared_ptr<const EffectProgramData> data;
  std::string issue;
};

ProgramControls UseTransitionProgram(Context context, ProgramChoice choice) {
  const auto loaded = UseState(ProgramControls{});
  Lifecycle([context, choice, loaded] {
    TaskHandle task;
    loaded = ProgramControls{};
    if (!choice.path.empty()) task = context.tasks.Launch([choice, loaded]() -> Task<void> {
      try {
        const auto data = co_await RunWorker([file = File(choice.path)] {
          return std::make_shared<const EffectProgramData>(EffectProgramData::Load(file));
        });
        loaded = ProgramControls{choice.key, data,
            IsTransitionProgram(*data) ? std::string{} : "转场程序需要 from 和 to 两个输入"};
      } catch (const std::exception& error) {
        loaded = ProgramControls{choice.key, {}, error.what()};
      }
    });
    return [task] { task.Cancel(); };
  }, choice.key.key, choice.path);
  if (const auto* builtin = EffectProgramData::FindBuiltin(choice.key))
    return {choice.key, std::make_shared<const EffectProgramData>(*builtin), {}};
  if (!choice.key.key.empty() && choice.path.empty()) return {choice.key, {}, "找不到效果程序资源"};
  const auto result = loaded.Get();
  return result.key == choice.key ? result : ProgramControls{choice.key};
}

[[huxerui::composable]]
View TransitionDialog(Context context, const Studio& studio, bool editing) {
  const auto& document = studio.Current();
  const auto& authored = document.Template();
  const auto& scene = authored.scene;
  const auto key = editing ? studio.selected : std::string{};
  const bool fixed_cut = !studio.transition_cut.empty();
  const auto linked = editing ? scene.TransitionSources(key) : std::nullopt;
  const auto stored_overlap = editing ? scene.TransitionOverlap(key) : std::nullopt;
  const auto stored_duration = stored_overlap
      ? std::to_string(std::llround(TransitionSeconds(*stored_overlap) * 1000)) : "300";
  const auto* mask = editing ? scene.Find<MaskTransition>(key) : nullptr;

  const auto cut_choice = UseState(std::optional<std::size_t>{});
  const auto kind_choice = UseState(std::optional<TransitionKind>{});
  const auto resource_choice = UseState(ResourceRef{});
  const auto script_choice = UseState(std::optional<ResourceRef>{});
  const auto overrides = UseState(std::vector<std::pair<std::string, std::string>>{});
  const auto duration_input = UseState(TextEditingValue::FromText(stored_duration));
  const auto feather = UseState(mask ? mask->feather : MaskTransition{}.feather);
  const auto inverted = UseState(mask && mask->inverted);
  const auto issue = UseState(std::string{});

  if (context.dialog.Get() == DialogPage::EditScript) return ScriptEditorDialog(context, studio);

  const auto close = [context] {
    context.studio.Update([](auto& value) { value.transition_cut.clear(); value.transition_script.clear(); });
    context.dialog = DialogPage::None;
  };
  View remove;
  if (linked) {
    remove = Action(context, "移除转场", [context, key, close] {
      context.studio.Update([&](auto& state) {
        auto next = state.Current().Template();
        const auto sources = next.scene.TransitionSources(key);
        if (!sources) return;
        const std::string incoming((*sources)[1]);
        next.RemoveEntity(key);
        state.CommitEdit(std::move(next));
        state.selected = incoming;
        state.resources = false;
      });
      close();
    }, Tone::Surface);
  }
  const auto title = editing ? "编辑转场" : "添加转场";
  auto cuts = TransitionCuts(authored, key);
  std::erase_if(cuts, [&](const auto& cut) {
    return !cut.transition.empty() || (fixed_cut && cut.to != studio.transition_cut);
  });
  if (cuts.empty()) {
    return DialogFrame(context, title, Label(authored.placement == TemplatePlacement::Sequence || authored.beat_cut
        ? "请先添加同一轨道上的两段相邻素材" : "自动重叠转场可用于顺序编排和卡点模板", context, 13.0F),
        {}, close, std::move(remove));
  }

  const auto existing_cut = std::ranges::find_if(cuts, [&](const auto& cut) {
    return linked && cut.from == (*linked)[0] && cut.to == (*linked)[1];
  });
  const auto default_cut = existing_cut == cuts.end() ? 0 : static_cast<std::size_t>(existing_cut - cuts.begin());
  const auto cut_index = std::min(cut_choice.Get().value_or(default_cut), cuts.size() - 1);
  const auto& cut = cuts[cut_index];
  std::vector<std::string> cut_labels;
  for (const auto& candidate : cuts)
    cut_labels.push_back(std::string(scene.EntityLabel(candidate.from)) + " → " + std::string(scene.EntityLabel(candidate.to)));

  constexpr std::array kinds{TransitionKind::Mask, TransitionKind::Pag, TransitionKind::Program};
  const auto stored_kind = TransitionKindOf(scene, key).value_or(TransitionKind::Mask);
  const auto kind = kind_choice.Get().value_or(studio.transition_script.empty() ? stored_kind : TransitionKind::Program);
  const auto kind_index = static_cast<std::size_t>(std::ranges::find(kinds, kind) - kinds.begin());
  const std::array labels{"遮罩序列", "PAG 素材", "效果程序"};
  const auto preset = BuiltinTransitionResources(kind);
  const auto preset_name = kind == TransitionKind::Mask ? "内置扫场" : "内置叠化";
  const auto can_add_preset = !preset.empty() && std::ranges::all_of(preset, [&](const auto& item) {
    return authored.reference != item.reference &&
        std::ranges::none_of(authored.resources, [&](const auto& entry) { return entry.reference == item.reference; }) &&
        std::ranges::none_of(authored.models, [&](const auto& model) { return model.reference == item.reference; }) &&
        (item.path.empty() || IsPackagePathAvailable(document, item.path));
  });
  std::vector<const SceneTemplate::Resource*> resources;
  std::vector<std::string> resource_labels;
  for (const auto& entry : authored.resources) {
    if (!IsTransitionResource(entry, kind)) continue;
    resources.push_back(&entry);
    if (!preset.empty() && entry.reference == preset.front().reference) resource_labels.emplace_back(preset_name);
    else resource_labels.push_back(kind == TransitionKind::Pag ? entry.path : entry.reference.key);
  }
  if (can_add_preset) {
    resources.push_back(&preset.front());
    resource_labels.emplace_back(preset_name);
  }
  const auto* assigned = AssignedTransitionResource(scene, key, kind);
  auto desired = resource_choice.Get();
  if (desired.key.empty() && assigned) desired = *assigned;
  const auto selected = std::ranges::find_if(resources, [&](const auto* entry) { return entry->reference == desired; });
  const auto resource_index = selected == resources.end() ? 0 : static_cast<std::size_t>(selected - resources.begin());

  const auto program_choices = TransitionPrograms(document);
  const auto program_key = desired.key.empty() ? ResourceRef{"builtin/crossfade"} : desired;
  const auto selected_program = std::ranges::find(program_choices, program_key, &ProgramChoice::key);
  const auto program_index = selected_program == program_choices.end() ? 0U
      : static_cast<std::size_t>(selected_program - program_choices.begin());
  const auto program = UseTransitionProgram(context, kind == TransitionKind::Program
      ? (selected_program == program_choices.end() ? ProgramChoice{program_key} : *selected_program)
      : ProgramChoice{});
  const auto* authored_effect = scene.Find<RenderEffect>(key);
  auto parameters = authored_effect && authored_effect->program == program_key ? authored_effect->parameters
                                                                                : std::vector<ScalarParameter>{};
  const auto values = overrides.Get();
  bool valid_parameters = true;
  for (const auto& [name, text] : values) {
    std::istringstream input(text);
    input.imbue(std::locale::classic());
    float number{};
    if (!(input >> number) || (input >> std::ws).peek() != std::char_traits<char>::eof() || !std::isfinite(number)) {
      valid_parameters = false;
      continue;
    }
    const auto found = std::ranges::find(parameters, name, &ScalarParameter::name);
    if (found == parameters.end()) parameters.push_back({name, number});
    else found->value = number;
  }
  std::erase_if(parameters, [&](const ScalarParameter& parameter) {
    return program.data && std::ranges::find(program.data->parameters, parameter.name,
        &EffectProgramData::Parameter::name) == program.data->parameters.end();
  });

  const auto* authored_script = scene.Find<Script>(key);
  const auto controller = studio.transition_script.empty()
      ? script_choice.Get().value_or(authored_script ? authored_script->resource : ResourceRef{})
      : ResourceRef{studio.transition_script};
  std::vector<View> fields;
  if (fixed_cut) fields.push_back(KeyValue(context, "连接片段", cut_labels[cut_index]));
  else fields.push_back(Choice(context, "连接片段", std::move(cut_labels), cut_index,
                              [cut_choice](std::size_t index) { cut_choice = index; }));
  fields.push_back(Choice(context, "转场类型", {"遮罩", "PAG", "可编程"}, kind_index,
      [kind_choice, resource_choice, overrides, context, kinds](std::size_t index) {
        kind_choice = kinds[index];
        resource_choice = ResourceRef{};
        overrides = std::vector<std::pair<std::string, std::string>>{};
        context.studio.Update([](auto& value) { value.transition_script.clear(); });
      }));
  if (kind == TransitionKind::Program) {
    std::vector<ResourceRef> programs;
    std::vector<std::string> names;
    for (const auto& choice : program_choices) {
      programs.push_back(choice.key);
      names.push_back(ProgramLabel(choice.key));
    }
    if (selected_program == program_choices.end()) {
      programs.insert(programs.begin(), program_key);
      names.insert(names.begin(), program_key.key + "（资源不可用）");
    }
    fields.push_back(Choice(context, "效果程序", std::move(names), program_index,
        [programs = std::move(programs), resource_choice, overrides](std::size_t index) {
          resource_choice = programs[index];
          overrides = std::vector<std::pair<std::string, std::string>>{};
        }));
    if (program.data && program.issue.empty()) {
      for (const auto& param : program.data->parameters) {
        const auto current = std::ranges::find(parameters, param.name, &ScalarParameter::name);
        auto value = current == parameters.end() ? ScalarParameter{param.name, param.default_value} : *current;
        if (!value.keys.empty()) {
          fields.push_back(KeyValue(context, param.name, "由参数关键帧控制"));
          continue;
        }
        const auto changed = std::ranges::find(values, param.name, &std::pair<std::string, std::string>::first);
        std::ostringstream formatted;
        formatted.imbue(std::locale::classic());
        formatted << std::setprecision(7) << value.value;
        fields.push_back(EditField(context, param.name, changed == values.end() ? formatted.str() : changed->second,
            [overrides, name = param.name](std::string text) {
              overrides.Update([&](auto& values) {
                const auto found = std::ranges::find(values, name, &std::pair<std::string, std::string>::first);
                if (found == values.end()) values.emplace_back(name, std::move(text));
                else found->second = std::move(text);
              });
            }, program_key.key + ":param:" + param.name));
      }
      std::vector<View> steps;
      for (const auto& pass : program.data->passes) {
        std::string inputs;
        for (const auto& slot : pass.inputs) {
          if (!inputs.empty()) inputs += " · ";
          inputs += slot.slot + " ← " + slot.source;
        }
        steps.push_back(Column { KeyValue(context, pass.name, pass.shader.key),
            Label(std::move(inputs), context, 11.0F, true) }.With(CrossAlign(CrossAxisAlignment::Stretch)));
      }
      fields.push_back(Group(context, "渲染步骤", std::move(steps), {}, false));
    } else {
      fields.push_back(Label(program.issue.empty() ? "等待载入效果程序" : program.issue, context, 12.0F, true));
    }
    std::vector<ResourceRef> scripts{{}};
    std::vector<std::string> script_names{"无"};
    for (const auto& entry : authored.resources) if (entry.kind == SceneTemplate::Resource::Kind::Script) {
      scripts.push_back(entry.reference);
      script_names.push_back(entry.reference.key);
    }
    auto selected_script = std::ranges::find(scripts, controller);
    if (selected_script == scripts.end()) {
      scripts.push_back(controller);
      script_names.push_back(controller.key + "（资源不可用）");
    }
    const auto index = static_cast<std::size_t>(std::ranges::find(scripts, controller) - scripts.begin());
    fields.push_back(Choice(context, "控制脚本", std::move(script_names), index,
        [script_choice, context, scripts = std::move(scripts)](std::size_t choice) {
          script_choice = scripts[choice];
          context.studio.Update([](auto& value) { value.transition_script.clear(); });
        }));
    fields.push_back(Row {
      Action(context, controller.key.empty() ? "新建 JS" : "编辑 JS",
          [context, controller] { OpenScriptEditor(context, controller.key); }, Tone::Surface),
      Action(context, "导入 JS", [context] { PickScriptFile(context); }, Tone::Surface,
          context.picker && context.picker->CanOpenFiles()),
    }.With(Spacing(6.0F)));
  } else if (resources.empty()) {
    fields.push_back(Label(kind == TransitionKind::Mask ? "模板中没有可用的遮罩序列"
        : "模板中没有配置出场和入场图层的 PAG 素材", context, 12.0F, true));
  } else {
    std::vector<ResourceRef> references;
    for (const auto* entry : resources) references.push_back(entry->reference);
    fields.push_back(Choice(context, labels[kind_index], std::move(resource_labels), resource_index,
        [context, references = std::move(references), resource_choice](std::size_t index) {
          resource_choice = references[index];
          context.studio.Update([](auto& value) { value.transition_script.clear(); });
        }));
    if (kind == TransitionKind::Mask) {
      if (mask && !mask->feather_keys.empty()) fields.push_back(Label("羽化由关键帧控制", context, 12.0F, true));
      else fields.push_back(Field(context, "羽化", Slider(feather.Get() * 100.0F).Range(0.0F, 100.0F).Step(1.0F)
          .OnChanged([feather](float value) { feather = value / 100.0F; }).With(Semantics{.label = "羽化"})));
      fields.push_back(Checkbox("反转遮罩", inverted.Get()).OnChanged([inverted](bool value) { inverted = value; }));
    } else {
      const auto& [outgoing, incoming] = *resources[resource_index]->pag.transition_slots;
      fields.push_back(KeyValue(context, "图层", outgoing + " → " + incoming));
    }
  }

  const auto text = duration_input.Get().text;
  int duration{};
  const auto end = text.data() + text.size();
  const auto parsed = std::from_chars(text.data(), end, duration);
  const bool same_duration = stored_overlap && text == stored_duration;
  const auto overlap = same_duration ? *stored_overlap : media::MediaTimestamp{duration, 1000};
  const bool valid_duration = same_duration || (parsed.ec == std::errc{} && parsed.ptr == end && duration > 0);
  fields.push_back(Field(context, "时长 (ms)", TextField(duration_input).Label("转场时长（毫秒）").MaxLength(10)
      .OnChanged([duration_input](const TextEditingValue& value) { duration_input = value; })));
  if (!valid_parameters) fields.push_back(Label("请输入有效的效果参数", context, 12.0F));
  if (!issue.Get().empty()) fields.push_back(Label(issue.Get(), context, 12.0F));

  const auto resource = kind == TransitionKind::Program ? program_key
      : resources.empty() ? ResourceRef{} : resources[resource_index]->reference;
  const bool valid_resource = kind == TransitionKind::Program ? program.data && program.issue.empty() && valid_parameters &&
      (controller.key.empty() || std::ranges::any_of(authored.resources, [&](const auto& entry) {
        return entry.kind == SceneTemplate::Resource::Kind::Script && entry.reference == controller;
      })) : !resources.empty();
  const auto add_preset = can_add_preset && resource == preset.front().reference;
  auto apply = Action(context, editing ? "应用" : "添加",
      [context, key, editing, fixed_cut, cut, kind, resource, preset = add_preset ? preset : std::vector<SceneTemplate::Resource>{},
       overlap, feather, inverted, issue, close, controller, parameters] {
        bool applied = false;
        context.studio.Update([&](auto& state) {
          try {
            auto next = state.Current().Template();
            auto& scene = next.scene;
            const auto entity = editing ? key : NewEntityKey(scene, "transition");
            if (!editing) {
              scene.AddEntity(entity);
              scene.SetEntityLabel(entity, "转场");
            } else if (scene.EntityLabel(entity) == "JS 转场" && kind != TransitionKind::Program) {
              scene.SetEntityLabel(entity, "转场");
            }
            next.resources.insert(next.resources.end(), preset.begin(), preset.end());
            AssignTransition(scene, entity, kind, resource, feather.Get(), inverted.Get(), controller, parameters);
            scene.SetTransition(entity, cut.from, cut.to, overlap);
            state.CommitEdit(std::move(next));
            state.selected = entity;
            state.resources = false;
            if (context.compact && !fixed_cut) state.panel = Panel::Inspector;
            applied = true;
          } catch (const std::exception& failure) { issue = failure.what(); }
        });
        if (applied) close();
      }, Tone::Primary, valid_duration && valid_resource);
  const auto content = ScrollView(Column(std::move(fields)).With(Spacing(9.0F),
      CrossAlign(CrossAxisAlignment::Stretch))).With(Frame{.max_height = context.compact ? 390.0F : 510.0F});
  return DialogFrame(context, title, content, std::move(apply), close, std::move(remove)).With(AvoidKeyboard{});
}

} // namespace

[[huxerui::composable]]
View DesignerDialog(Context context, const Studio& studio, DialogPage page) {
  if (page == DialogPage::AddTransition || page == DialogPage::EditTransition)
    return TransitionDialog(context, studio, page == DialogPage::EditTransition);
  if (page == DialogPage::EditPagTransitionSlots) return PagTransitionSlotsDialog(context, studio);
  if (page == DialogPage::AddMaskSequence || page == DialogPage::EditMaskSequence)
    return MaskSequenceDialog(context, studio, page == DialogPage::EditMaskSequence);

  const auto name = UseState(TextEditingValue::FromText("未命名模板"));
  const auto kind = UseState(std::size_t{});
  const auto manifest = UseState(false);
  const auto outgoing = UseState(std::size_t{0});
  const auto incoming = UseState(std::size_t{1});
  const auto exporting = UseState(false);
  const auto publish_error = UseState(std::string{});
  const auto close = [context] { context.dialog = DialogPage::None; };
  const auto issue = Validate(studio.Current());
  const auto& authored = studio.Current().Template();
  const auto key = studio.selected;
  const auto editor = UseState(TextEditingValue{});
  const auto search = UseState(TextEditingValue{});
  const auto package_path = page == DialogPage::EditResourcePath ? SelectedPackagePath(studio.Current(), key) : std::string{};
  Lifecycle([editor, page, package_path] {
    if (page == DialogPage::EditResourcePath) editor = TextEditingValue::FromText(package_path);
  }, page, key, package_path);
  const auto kinds = SceneDefinition::ComponentTypes();
  std::string title;
  View content;
  View actions;
  if (page == DialogPage::NewTemplate) {
    title = "新建模板";
    content = Column {
      Field(context, "模板名称", TextField(name).Label("模板名称").MaxLength(55).OnChanged(
          [name](const TextEditingValue& value) { name = value; })),
      Choice(context, "模板类型", {"卡点剪辑", "实时录制", "空白模板"}, kind.Get(), [kind](std::size_t index) { kind = index; }, true, false),
    }.With(Spacing(9.0F), CrossAlign(CrossAxisAlignment::Stretch));
    actions = Action(context, "创建", [context, name, kind, close] {
      auto document = kind.Get() < 2 ? MakeExample(static_cast<TemplateKind>(kind.Get())) : Document{};
      auto package = document.scene_template ? std::make_shared<SceneTemplate>(document.Template()) : std::make_shared<SceneTemplate>();
      package->name = name.Get().text;
      if (kind.Get() == 2) package->scene.canvas_size = {640, 360};
      context.studio.Update([&](auto& value) {
        if (value.documents.size() >= 128) return;
        for (std::size_t index = value.documents.size() + 1;; ++index) {
          package->reference = {"template-" + std::to_string(index)};
          if (std::ranges::none_of(value.documents, [&](const auto& item) { return item.Template().reference == package->reference; })) break;
        }
        document.scene_template = std::move(package);
        value.documents.push_back(std::move(document));
        value.Open(value.documents.size() - 1);
      });
      close();
    }, Tone::Primary, !name.Get().text.empty() && studio.documents.size() < 128);
  } else if (page == DialogPage::AddComponent) {
    title = "添加组件";
    const auto assigned = authored.scene.ComponentTypes(key);
    const auto* media = FindMediaSlot(authored, key);
    const auto query = search.Get().text;
    std::vector<View> choices;
    for (const auto type : kinds) {
      if (std::ranges::find(assigned, type) != assigned.end()) continue;
      if (type == "RenderEffect" && media) continue;
      if (type == "EffectStack" && (!media || media->live || media->kind != TrackKind::Video ||
                                    authored.scene.Find<PagInputSlot>(key))) continue;
      if (type == "TransformAnimation2D" && authored.scene.Find<BeatMotion>(key)) continue;
      if (type == "BeatMotion" && authored.scene.Find<TransformAnimation2D>(key)) continue;
      const auto name = ComponentName(type);
      const auto code = std::ranges::search(type, query, [](unsigned char a, unsigned char b) {
        return std::tolower(a) == std::tolower(b);
      });
      if (!query.empty() && name.find(query) == std::string::npos && code.empty()) continue;
      auto row = Row {
        Label(name, context, 13.0F).With(Frame{.width = 104.0F}),
        Label(std::string(type), context, 12.0F, true).With(Grow()),
      }.With(Frame{.min_height = context.compact ? 40.0F : 32.0F}, Padding(EdgeInsets::Symmetric(10.0F, 4.0F)),
          Spacing(9.0F), CrossAlign(CrossAxisAlignment::Center), CornerRadius(5.0F), Focusable{},
          Indication{.hover = IndicationLayer{.fill = context.theme.colors.surface_container_high,
                                             .placement = IndicationPlacement::BehindContent}},
          Semantics{.role = SemanticRole::Button, .label = name + " · " + std::string(type)});
      choices.push_back(std::move(row).OnClick([context, key, type, close] {
        EditScene(context, {}, [&](auto& package) {
          auto& scene = package.scene;
          scene.AssignComponentJson(key, type, scene.ComponentJson(key, type));
          if (type == "FaceBeauty") AddFaceModels(package);
        });
        close();
      }).With(Enabled(authored.scene.ContainsEntity(key))).Key(std::string(type)));
    }
    if (choices.empty()) choices.push_back(Label(query.empty() ? "当前实体已添加全部组件" : "没有匹配的组件", context, 12.0F, true));
    content = Column {
      TextField(search).Label("搜索组件").Placeholder("搜索组件名称或类型")
          .OnChanged([search](const TextEditingValue& value) { search = value; }).Key("component-search"),
      ScrollView(Column(std::move(choices)).With(Spacing(2.0F), CrossAlign(CrossAxisAlignment::Stretch)))
          .With(Frame{.height = 232.0F}),
    }.With(Spacing(8.0F), CrossAlign(CrossAxisAlignment::Stretch));
  } else if (page == DialogPage::LinkTransition) {
    title = "连接转场";
    std::vector<std::string> keys, labels;
    for (const auto& slot : authored.media_slots) {
      if (slot.kind != TrackKind::Video || slot.live) continue;
      for (const auto& candidate : slot.entity_keys) {
        if (candidate == key || !authored.scene.ContainsEntity(candidate)) continue;
        keys.push_back(candidate);
        labels.emplace_back(authored.scene.EntityLabel(candidate));
      }
    }
    content = keys.size() < 2 ? Label("需要两个视频片段", context, 12.0F, true) : View(Column {
      Choice(context, "出场", labels, outgoing.Get(), [outgoing](std::size_t index) { outgoing = index; }),
      Choice(context, "入场", labels, incoming.Get(), [incoming](std::size_t index) { incoming = index; }),
    }.With(Spacing(8.0F), CrossAlign(CrossAxisAlignment::Stretch)));
    actions = Action(context, "连接", [context, key, keys, outgoing, incoming, close] {
      EditScene(context, {}, [&](auto& package) {
        package.scene.SetTransition(key, keys[outgoing.Get()], keys[incoming.Get()], package.scene.TransitionOverlap(key));
      });
      close();
    }, Tone::Primary, outgoing.Get() < keys.size() && incoming.Get() < keys.size() && outgoing.Get() != incoming.Get());
  } else if (page == DialogPage::EditResourcePath) {
    title = "修改包内路径";
    const auto path = editor.Get().text;
    const auto available = !package_path.empty() && package_path != path &&
                           IsPackagePathAvailable(studio.Current(), path);
    content = Column {
      Field(context, "包内路径", TextField(editor).Label("包内路径").OnChanged(
          [editor](const TextEditingValue& value) { editor = value; })),
      !available && package_path != path ? Label("路径无效或已占用", context, 12.0F, true) : View{},
    }.With(Spacing(6.0F), CrossAlign(CrossAxisAlignment::Stretch));
    actions = Action(context, "应用", [context, key, path, package_path, reference = authored.reference, close] {
      context.studio.Update([&](auto& studio) {
        const auto& document = studio.Current();
        if (document.Template().reference != reference || SelectedPackagePath(document, key) != package_path ||
            !IsPackagePathAvailable(document, path)) return;
        auto& edited = studio.BeginEdit();
        if (key.starts_with("resource:")) {
          const auto entry = std::ranges::find_if(edited.resources, [&](const auto& resource) {
            return resource.reference.key == std::string_view(key).substr(9);
          });
          entry->path = path;
        } else {
          auto& entries = studio.Current().package_entries;
          const auto entry = std::ranges::find(entries, package_path, &PackageEntry::path);
          entry->path = path;
          studio.selected = "file:" + path;
        }
      });
      close();
    }, Tone::Primary, available);
  } else if (page == DialogPage::DeleteEntity) {
    title = "删除实体";
    const auto exists = authored.scene.ContainsEntity(key);
    const auto parent = exists ? std::string(authored.scene.ParentKey(key)) : std::string{};
    content = Column {
      exists ? Label(std::string(authored.scene.EntityLabel(key)), context, 14.0F, false, true) : View{},
      Label("同时移除子实体、槽位引用和相关转场。", context, 13.0F, true),
    }.With(Spacing(5.0F), CrossAlign(CrossAxisAlignment::Stretch));
    actions = Action(context, "删除", [context, key, parent, close] {
      EditScene(context, {}, [&](auto& package) { package.RemoveEntity(key); });
      context.studio.Update([&](auto& state) { state.selected = parent; });
      close();
    }, Tone::Primary, exists);
  } else {
    title = "发布检查";
    const auto& data = studio.Current();
    std::string manifest_text, manifest_error;
    try { manifest_text = data.Template().ToJson(); }
    catch (const std::exception& failure) { manifest_error = failure.what(); }
    const auto package_error = manifest_error.empty() ? issue : manifest_error;
    content = Column {
      Label(data.Template().name, context, 15.0F, false, true),
      Label(data.Template().reference.key + "/template.json · v1", context, 11.0F, true),
      Divider(),
      KeyValue(context, "实体", std::to_string(EntityKeys(authored.scene).size())),
      KeyValue(context, "清单格式", package_error.empty() ? "v1" : package_error),
      !publish_error.Get().empty() ? Label(publish_error.Get(), context, 12.0F) : View{},
      Action(context, manifest.Get() ? "收起模板清单" : "查看模板清单", [manifest] { manifest = !manifest.Get(); },
             Tone::Surface, !manifest_text.empty()),
      manifest.Get() ? View(ScrollView(Text(manifest_text).Style({.font = Font::Monospace(11.0F),
          .foreground = context.theme.colors.on_surface})).With(Frame{.height = 160.0F},
          Background(context.theme.colors.surface_container_low), CornerRadius(5.0F))) : View{},
    }.With(Spacing(9.0F), CrossAlign(CrossAxisAlignment::Stretch));
    actions = Action(context, exporting.Get() ? "正在导出" : "导出模板包", [context, data, exporting, publish_error, close] {
      if (exporting.Get()) return;
      exporting = true;
      publish_error = std::string{};
      context.tasks.Launch([context, data, exporting, publish_error, close]() -> Task<void> {
        try {
          auto directory = co_await context.picker->OpenDirectoryAsync(true);
          if (directory) {
            auto stage = co_await StagePackage(data, *context.resources, context.directories.cache_directory);
            const auto source = stage.root;
            co_await ExportPackage(std::move(stage), *directory);
            (void)co_await source.DeleteRecursivelyAsync();
            context.studio.Update([](auto& value) { value.notice = "模板包已导出"; });
            close();
          }
        } catch (const std::exception& failure) { publish_error = std::string(failure.what()); }
        exporting = false;
      });
    }, Tone::Primary, package_error.empty() && !exporting.Get() && context.picker->CanOpenDirectories(true));
  }
  return DialogFrame(context, std::move(title), std::move(content), std::move(actions), close);
}

} // namespace designer
