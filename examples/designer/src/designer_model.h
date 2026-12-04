#pragma once

#include <huxerui/avkit/template.h>

#include <cstddef>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace designer {

enum class Workspace { Library, Author, Trial };
enum class Panel { Preview, Inputs, Inspector, Timeline };
enum class TemplateKind { BeatCut, Camera };
enum class TrialCase { Standard, Short, Missing };
enum class CapturePhase { Ready, Recording, Paused, Review };
enum class CameraSource { Front, Rear, Unavailable };
enum class Microphone { Input, Muted, Denied };
enum class CanvasRatio { Portrait, Landscape, Square };
enum class TransitionKind { Mask, Pag, Program };

struct PackageEntry {
  /// Path relative to the template directory.
  std::string path;
  /// Local copy of the file. Empty for a directory.
  std::string local_file;

  bool operator==(const PackageEntry&) const = default;
};

struct Document {
  std::shared_ptr<const huxerui::avkit::SceneTemplate> scene_template;
  /// Local sources for packaged files. Missing entries use the included example assets.
  std::vector<std::pair<std::string, std::string>> resource_files;
  /// Package directories and files that have not been registered as resources.
  std::vector<PackageEntry> package_entries;

  const huxerui::avkit::SceneTemplate& Template() const { return *scene_template; }
  bool IsCamera() const;
  bool operator==(const Document&) const = default;
};

struct History {
  std::vector<Document> past, future;
  std::string group;
};

struct Session {
  TrialCase test_case{TrialCase::Standard};
  CameraSource camera{CameraSource::Front};
  Microphone microphone{Microphone::Input};
  CanvasRatio ratio{CanvasRatio::Portrait};
  bool mirror{true}, show_beats{true}, fill{}, playing{};
  CapturePhase capture{CapturePhase::Ready};
  double time{}, captured{};
  /// Sample choices keyed by media slot. Zero leaves a slot empty.
  std::vector<std::pair<std::string, int>> assets;
  /// Local trial imports keyed by media slot.
  std::vector<std::pair<std::string, std::string>> media;
};

struct Studio {
  std::vector<Document> documents;
  std::vector<Document> saved;
  std::size_t current{1};
  Workspace workspace{Workspace::Library};
  Panel panel{Panel::Preview};
  std::string selected{"subject"}, selected_entity, component, script_resource, program_resource;
  /// Incoming clip key when a transition dialog was opened from a specific cut.
  std::string transition_cut;
  /// Cut inspector to restore after creating a script. An empty key represents a new transition.
  std::optional<std::string> script_transition;
  /// Script newly supplied by the transition inspector's import or editor.
  std::string transition_script;
  std::set<std::string> collapsed_entities;
  std::set<std::string> collapsed_resource_folders;
  bool resources{}, saving{};
  std::string notice;
  History history;
  Session session;

  const Document& Current() const { return documents[current]; }
  Document& Current() { return documents[current]; }
  bool Dirty() const { return documents != saved; }
  bool CurrentDirty() const;
  bool IsLive() const { return Current().IsCamera() && workspace == Workspace::Trial; }
  bool Capturing() const;
  void Open(std::size_t index);
  bool EnterTrial();
  bool ReturnToAuthor();
  bool LeaveTemplate(bool discard = false);
  huxerui::avkit::SceneTemplate& BeginEdit(std::string group = {});
  void CommitEdit(huxerui::avkit::SceneTemplate edited, std::string group = {});
  void ResetSelection();
  void NavigateHistory(bool redo);
  void ResetTake();

private:
  const Document* SavedCurrent() const;
  void RecordEdit(std::shared_ptr<const huxerui::avkit::SceneTemplate> next, std::string group);

  Panel author_panel_{Panel::Preview};
  double author_time_{};
};

struct Clip {
  std::string entity;
  double start{}, end{}, available{};
  int asset{}, beats{};
};

struct TransitionCut {
  std::string from, to;
  /// Authored transition entity. Empty for an available cut.
  std::string transition;
};

struct Assembly {
  std::vector<Clip> clips;
  double duration{};
  std::vector<double> markers;
  std::vector<std::pair<double, float>> waveform;
  std::string issue;
};

Studio MakeStudio();
const huxerui::avkit::SceneTemplate::MediaSlot* FindMediaSlot(const huxerui::avkit::SceneTemplate& source,
                                                             std::string_view entity);
std::vector<TransitionCut> TransitionCuts(const huxerui::avkit::SceneTemplate& source,
                                         std::string_view ignored = {});
std::optional<TransitionKind> TransitionKindOf(const huxerui::avkit::SceneDefinition& scene, std::string_view key);
void AssignTransition(huxerui::avkit::SceneDefinition& scene, const std::string& entity, TransitionKind kind,
                      const huxerui::avkit::ResourceRef& resource, float feather, bool inverted,
                      const huxerui::avkit::ResourceRef& controller,
                      const std::vector<huxerui::avkit::ScalarParameter>& parameters);
std::vector<std::string_view> OverlayKeys(const huxerui::avkit::SceneDefinition& scene);
std::string_view TrialMediaPath(const Session& session, std::string_view slot);
int SampleForSlot(const Session& session, std::string_view slot, std::size_t visual_index);
std::string NewEntityKey(const huxerui::avkit::SceneDefinition& scene, std::string_view prefix);
bool IsPackageMetadata(std::string_view path);
bool IsPackagePath(std::string_view path);
bool IsPackagePathAvailable(const Document& document, std::string_view path);

std::string Validate(const Document& document);
Assembly Assemble(const Studio& studio);
std::string TimeLabel(double seconds);
std::string SaveDrafts(const std::vector<Document>& documents);
std::vector<Document> ReadDrafts(std::string_view data);

} // namespace designer
