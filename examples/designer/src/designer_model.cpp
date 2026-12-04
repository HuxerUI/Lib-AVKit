#include "designer_model.h"

#include "designer_package.h"

#include <algorithm>
#include <cmath>
#include <iomanip>
#include <map>
#include <set>
#include <sstream>
#include <utility>

namespace designer {

using namespace huxerui::avkit;

bool Document::IsCamera() const {
  return std::ranges::any_of(Template().media_slots, &SceneTemplate::MediaSlot::live);
}

const SceneTemplate::MediaSlot* FindMediaSlot(const SceneTemplate& source, std::string_view entity) {
  const auto slot = std::ranges::find_if(source.media_slots, [entity](const auto& candidate) {
    return std::ranges::find(candidate.entity_keys, entity) != candidate.entity_keys.end();
  });
  return slot == source.media_slots.end() ? nullptr : &*slot;
}

std::vector<TransitionCut> TransitionCuts(const SceneTemplate& source, std::string_view ignored) {
  std::vector<TransitionCut> cuts;
  if (source.placement != TemplatePlacement::Sequence && !source.beat_cut) return cuts;
  const auto& scene = source.scene;
  const auto roots = scene.EntityKeys();
  const auto append = [&](std::string_view track) {
    std::string_view previous;
    for (const auto key : scene.EntityKeys(track)) {
      const auto* slot = FindMediaSlot(source, key);
      if (!slot) {
        if (scene.Find<PagOverlay>(key) && !scene.EntityKeys(key).empty()) previous = {};
        continue;
      }
      if (slot->kind != huxerui::media::TrackKind::Video || slot->live ||
          (source.beat_cut && !scene.Find<BeatLength>(key))) continue;
      if (!previous.empty()) {
        const auto existing = std::ranges::find_if(roots, [&](const auto entity) {
          const auto linked = scene.TransitionSources(entity);
          return entity != ignored && linked && ((*linked)[0] == previous || (*linked)[1] == key);
        });
        if (existing == roots.end()) {
          cuts.push_back({std::string(previous), std::string(key), {}});
        } else {
          const auto linked = scene.TransitionSources(*existing);
          if ((*linked)[0] == previous && (*linked)[1] == key &&
              TransitionKindOf(scene, *existing) && scene.TransitionOverlap(*existing))
            cuts.push_back({std::string(previous), std::string(key), std::string(*existing)});
        }
      }
      previous = key;
    }
  };
  if (!source.beat_cut) append({});
  for (const auto key : roots) {
    const auto* track = scene.Find<huxerui::media::TrackKind>(key);
    if (track && *track == huxerui::media::TrackKind::Video) append(key);
  }
  return cuts;
}

std::optional<TransitionKind> TransitionKindOf(const SceneDefinition& scene, std::string_view key) {
  if (scene.Find<MaskTransition>(key)) return TransitionKind::Mask;
  if (scene.Find<PagTransition>(key)) return TransitionKind::Pag;
  const auto* script = scene.Find<Script>(key);
  if (scene.Find<RenderEffect>(key) || (script && script->kind == ScriptKind::Transition))
    return TransitionKind::Program;
  return std::nullopt;
}

void AssignTransition(SceneDefinition& scene, const std::string& entity, TransitionKind kind,
                      const ResourceRef& resource, float feather, bool inverted,
                      const ResourceRef& controller, const std::vector<ScalarParameter>& parameters) {
  if (kind != TransitionKind::Mask) scene.Remove<MaskTransition>(entity);
  if (kind != TransitionKind::Pag) scene.Remove<PagTransition>(entity);
  if (kind != TransitionKind::Program) scene.Remove<RenderEffect>(entity);
  if (kind != TransitionKind::Program || controller.key.empty()) scene.Remove<Script>(entity);
  switch (kind) {
    case TransitionKind::Mask: {
      const auto* current = scene.Find<MaskTransition>(entity);
      auto effect = current ? *current : MaskTransition{};
      effect.resource = resource;
      effect.feather = feather;
      effect.inverted = inverted;
      scene.Assign(entity, std::move(effect));
      break;
    }
    case TransitionKind::Pag:
      scene.Assign(entity, PagTransition{resource});
      break;
    case TransitionKind::Program: {
      scene.Assign(entity, RenderEffect{resource, parameters});
      if (!controller.key.empty()) {
        const auto* previous = scene.Find<Script>(entity);
        auto script = previous && previous->resource == controller ? *previous : Script{};
        script.resource = controller;
        script.kind = ScriptKind::Transition;
        scene.Assign(entity, std::move(script));
      }
      break;
    }
  }
}

std::vector<std::string_view> OverlayKeys(const SceneDefinition& scene) {
  std::vector<std::string_view> overlays;
  const auto collect = [&](auto&& self, std::string_view parent) -> void {
    for (const auto key : scene.EntityKeys(parent)) {
      if (scene.Find<PagOverlay>(key) || scene.Find<StillImageSource>(key)) overlays.push_back(key);
      self(self, key);
    }
  };
  collect(collect, {});
  return overlays;
}

std::string_view TrialMediaPath(const Session& session, std::string_view slot) {
  const auto entry = std::ranges::find(session.media, slot, &decltype(session.media)::value_type::first);
  return entry == session.media.end() ? std::string_view{} : entry->second;
}

int SampleForSlot(const Session& session, std::string_view slot, std::size_t visual_index) {
  const auto item = std::ranges::find(session.assets, slot, &decltype(session.assets)::value_type::first);
  if (item != session.assets.end()) return item->second;
  if (visual_index == 1 && session.test_case == TrialCase::Missing) return 0;
  return static_cast<int>(visual_index % 3 + 1);
}

std::string NewEntityKey(const SceneDefinition& scene, std::string_view prefix) {
  for (std::size_t count = 1;; ++count) {
    auto candidate = std::string(prefix) + "-" + std::to_string(count);
    if (!scene.ContainsEntity(candidate)) return candidate;
  }
}


bool Studio::Capturing() const {
  return session.capture == CapturePhase::Recording || session.capture == CapturePhase::Paused;
}

const Document* Studio::SavedCurrent() const {
  const auto& reference = Current().Template().reference;
  const auto match = std::ranges::find_if(saved, [&](const auto& document) {
    return document.Template().reference == reference;
  });
  return match == saved.end() ? nullptr : &*match;
}

bool Studio::CurrentDirty() const {
  const auto* previous = SavedCurrent();
  return !previous || Current() != *previous;
}

void Studio::Open(std::size_t index) {
  if (index >= documents.size()) return;
  current = index;
  workspace = Workspace::Author;
  panel = Panel::Preview;
  selected.clear();
  selected_entity.clear();
  transition_cut.clear();
  script_transition.reset();
  transition_script.clear();
  collapsed_entities.clear();
  collapsed_resource_folders.clear();
  resources = false;
  ResetSelection();
  history = {};
  session = {};
  notice.clear();
}

bool Studio::EnterTrial() {
  if (workspace != Workspace::Author || saving) return false;
  author_panel_ = panel;
  author_time_ = session.time;
  workspace = Workspace::Trial;
  panel = Panel::Preview;
  ResetTake();
  history.group.clear();
  notice.clear();
  return true;
}

bool Studio::ReturnToAuthor() {
  if (workspace != Workspace::Trial || Capturing()) return false;
  workspace = Workspace::Author;
  panel = author_panel_;
  ResetTake();
  session.time = author_time_;
  history.group.clear();
  notice.clear();
  return true;
}

bool Studio::LeaveTemplate(bool discard) {
  if (workspace != Workspace::Author || saving) return false;
  const auto* previous = SavedCurrent();
  if (!discard && (!previous || Current() != *previous)) return false;
  if (discard && previous) Current() = *previous;
  if (discard && !previous) {
    documents.erase(documents.begin() + current);
    current = documents.empty() ? 0 : std::min(current, documents.size() - 1);
  }
  workspace = Workspace::Library;
  history = {};
  notice.clear();
  return true;
}

void Studio::CommitEdit(SceneTemplate edited, std::string group) {
  auto next = std::make_shared<SceneTemplate>(std::move(edited));
  RecordEdit(next, std::move(group));
}

SceneTemplate& Studio::BeginEdit(std::string group) {
  auto next = std::make_shared<SceneTemplate>(Current().Template());
  RecordEdit(next, std::move(group));
  return *next;
}

void Studio::RecordEdit(std::shared_ptr<const SceneTemplate> next, std::string group) {
  if (group.empty() || group != history.group) history.past.push_back(Current());
  history.group = std::move(group);
  history.future.clear();
  notice.clear();
  Current().scene_template = std::move(next);
}

void Studio::NavigateHistory(bool redo) {
  auto& from = redo ? history.future : history.past;
  auto& to = redo ? history.past : history.future;
  if (from.empty()) return;
  to.push_back(Current());
  Current() = std::move(from.back());
  from.pop_back();
  ResetSelection();
  history.group.clear();
  notice.clear();
}

void Studio::ResetSelection() {
  if (resources) return;
  const auto& source = Current().Template();
  if (source.scene.ContainsEntity(selected)) return;
  selected.clear();
  for (const auto& slot : source.media_slots) {
    if (slot.kind != huxerui::media::TrackKind::Video || slot.entity_keys.empty()) continue;
    selected = slot.entity_keys.front();
    break;
  }
}

void Studio::ResetTake() {
  session.playing = false;
  session.capture = CapturePhase::Ready;
  session.time = 0.0;
  session.captured = 0.0;
}

Studio MakeStudio() {
  Studio result;
  result.documents = {MakeExample(TemplateKind::BeatCut), MakeExample(TemplateKind::Camera)};
  result.saved = result.documents;
  return result;
}

std::string Validate(const Document& document) {
  const auto& authored = document.Template();
  if (authored.name.empty()) return "填写模板名称";
  const auto size = authored.scene.canvas_size;
  if (size.width < 16 || size.height < 16 || size.width > 4096 || size.height > 4096 ||
      size.width % 2 || size.height % 2) return "画布宽高应为 16 至 4096 之间的偶数";
  std::set<std::string_view> slots;
  for (const auto& slot : authored.media_slots) {
    if (slot.name.empty()) return "填写媒体槽名称";
    if (!slots.insert(slot.name).second) return "媒体槽名称重复";
  }
  return {};
}

Assembly Assemble(const Studio& studio) {
  const auto& source = studio.Current().Template();
  const auto& session = studio.session;
  using huxerui::media::TrackKind;
  Assembly result;
  const bool live = studio.Current().IsCamera();
  const bool parallel = source.placement == TemplatePlacement::Parallel;
  std::size_t visual_index{};
  for (const auto& input : source.media_slots) {
    if (input.kind != TrackKind::Video) continue;
    const auto asset = live ? (session.camera == CameraSource::Front ? 3 : 1) : SampleForSlot(session, input.name, visual_index);
    const auto available = !asset ? 0.0 : visual_index == 1 && session.test_case == TrialCase::Short ? .6 : 4.0;
    for (const auto& key : input.entity_keys) {
      Clip clip{.entity = key, .available = available, .asset = asset};
      result.clips.push_back(std::move(clip));
    }
    if (!asset && !input.default_resource && result.issue.empty()) result.issue = "缺少素材 · " + input.name;
    ++visual_index;
  }
  if (source.placement == TemplatePlacement::Sequence || source.beat_cut) {
    std::map<std::string_view, std::size_t> scene_order;
    const auto visit = [&](auto&& visit, std::string_view parent) -> void {
      for (const auto key : source.scene.EntityKeys(parent)) {
        scene_order.emplace(key, scene_order.size());
        visit(visit, key);
      }
    };
    visit(visit, {});
    const auto order = [&](const Clip& clip) {
      const auto found = scene_order.find(clip.entity);
      return found == scene_order.end() ? scene_order.size() : found->second;
    };
    std::ranges::stable_sort(result.clips, {}, order);
  }
  const auto seconds = [](auto time) { return time.timescale ? double(time.ticks) / time.timescale : 0.0; };
  for (auto& clip : result.clips) {
    const auto* beats = source.scene.Find<BeatLength>(clip.entity);
    const auto* range = source.scene.Find<TimeRange>(clip.entity);
    clip.beats = beats ? static_cast<int>(beats->beats) : 0;
    clip.start = range ? seconds(range->start) : parallel || live ? 0.0 : result.duration;
    clip.end = range ? seconds(range->end) : clip.start + (beats ? clip.beats * .5 : clip.available);
    if (live) clip.end = session.capture == CapturePhase::Review ? session.captured : std::max(6.0, std::ceil(session.captured));
    result.duration = std::max(result.duration, clip.end);
  }
  return result;
}

std::string TimeLabel(double seconds) {
  const auto ticks = std::llround(std::max(0.0, seconds) * 100.0);
  std::ostringstream text;
  text << std::setfill('0') << std::setw(2) << ticks / 6000 << ':' << std::setw(2) << ticks / 100 % 60
       << '.' << std::setw(2) << ticks % 100;
  return text.str();
}

bool IsPackageMetadata(std::string_view path) {
  const auto slash = path.rfind('/');
  const auto name = slash == path.npos ? path : path.substr(slash + 1);
  return path == "template.json" || path == "designer-scene-drafts.v1" ||
         name == ".DS_Store" || name == "Thumbs.db";
}

bool IsPackagePath(std::string_view path) {
  if (path.find_first_of("\\:") != path.npos || path.find('\0') != path.npos) return false;
  for (std::size_t start = 0;;) {
    const auto slash = path.find('/', start);
    const auto part = path.substr(start, slash == path.npos ? path.npos : slash - start);
    if (part.empty() || part == "." || part == ".." || IsPackageMetadata(path.substr(0, slash))) return false;
    if (slash == path.npos) return true;
    start = slash + 1;
  }
}

bool IsPackagePathAvailable(const Document& document, std::string_view path) {
  if (!IsPackagePath(path)) return false;
  const auto inside = [](std::string_view child, std::string_view parent) {
    return child.size() > parent.size() && child.starts_with(parent) && child[parent.size()] == '/';
  };
  const auto conflicts = [&](std::string_view other, bool directory) {
    return !other.empty() && (other == path || inside(other, path) || (!directory && inside(path, other)));
  };
  return std::ranges::none_of(document.Template().resources, [&](const auto& entry) {
    return conflicts(entry.path, false);
  }) && std::ranges::none_of(document.package_entries, [&](const auto& entry) {
    return conflicts(entry.path, entry.local_file.empty());
  });
}

std::string SaveDrafts(const std::vector<Document>& documents) {
  std::ostringstream out;
  out << "AVKIT_DESIGNER 1 " << documents.size() << '\n';
  for (const auto& document : documents) {
    out << std::quoted(document.Template().ToJson()) << ' ' << document.resource_files.size()
        << ' ' << document.package_entries.size() << '\n';
    for (const auto& [key, path] : document.resource_files) out << std::quoted(key) << ' ' << std::quoted(path) << '\n';
    for (const auto& entry : document.package_entries)
      out << std::quoted(entry.path) << ' ' << std::quoted(entry.local_file) << '\n';
  }
  return out.str();
}

std::vector<Document> ReadDrafts(std::string_view data) {
  std::istringstream in{std::string(data)};
  std::string signature;
  unsigned version{};
  std::size_t count{};
  if (!(in >> signature >> version >> count) || signature != "AVKIT_DESIGNER" || version != 1 || count == 0 || count > 128)
    return {};
  std::vector<Document> documents(count);
  try {
    for (auto& document : documents) {
      std::string manifest;
      std::size_t files{};
      if (!(in >> std::quoted(manifest) >> files) || files > 4096) return {};
      std::string header;
      std::getline(in, header);
      std::istringstream entries(header);
      std::size_t package_entries{};
      if ((entries >> std::ws).peek() != std::char_traits<char>::eof() &&
          (!(entries >> package_entries) || package_entries > data.size())) return {};
      document.scene_template = std::make_shared<const SceneTemplate>(SceneTemplate::FromJson(manifest));
      document.resource_files.resize(files);
      for (auto& [key, path] : document.resource_files)
        if (!(in >> std::quoted(key) >> std::quoted(path))) return {};
      for (std::size_t index = 0; index < package_entries; ++index) {
        PackageEntry entry;
        if (!(in >> std::quoted(entry.path) >> std::quoted(entry.local_file)) || !IsPackagePath(entry.path)) return {};
        document.package_entries.push_back(std::move(entry));
      }
    }
  } catch (const std::invalid_argument&) { return {}; }
  return documents;
}

} // namespace designer
