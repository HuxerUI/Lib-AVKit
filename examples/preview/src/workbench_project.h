#pragma once

#include <array>
#include <memory>
#include <optional>
#include <span>
#include <stop_token>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <huxerui/avkit/project.h>

#include "app_resources.h"

namespace avkit_preview {

struct WorkbenchTransition {
  const char* key;
  const char* label;
  const char* program;
  std::optional<huxerui::RawResource> script;
  huxerui::ImageResource icon;
};

inline const std::array<WorkbenchTransition, 5> kWorkbenchTransitions{{
    {"transition/whip-pan", "甩镜", "builtin/whip-pan", std::nullopt, app::images::icons_transition_push},
    {"transition/zoom", "变焦穿越", "builtin/crossfade", app::raw::transitions_zoom_js, app::images::icons_transition_zoom},
    {"transition/diagonal", "对角扫入", "builtin/wipe", app::raw::transitions_diagonal_js, app::images::icons_transition_diagonal},
    {"transition/push", "弹性推屏", "builtin/wipe", app::raw::transitions_push_js, app::images::icons_transition_push},
    {"transition/page-turn", "翻页", "builtin/page-turn", app::raw::transitions_page_turn_js, app::images::icons_transition},
}};

struct WorkbenchCaption {
  double begin, end;
  std::string text;

  bool operator==(const WorkbenchCaption&) const = default;
};

struct WorkbenchDocument {
  std::shared_ptr<huxerui::avkit::Project> project;
  std::shared_ptr<const huxerui::avkit::ProjectSnapshot> revision;
  std::optional<huxerui::File> file;
  std::string title;
  std::optional<huxerui::avkit::RevisionId> saved_revision;

  bool HasUnsavedChanges() const { return saved_revision != project->CurrentRevision(); }

  bool operator==(const WorkbenchDocument&) const = default;
};

huxerui::media::MediaTimestamp AddWorkbenchTime(huxerui::media::MediaTimestamp time, huxerui::media::MediaTimestamp offset);

/// @brief Maps beats inside the clip's source trim to ascending project positions.
/// @param clip Source selection, trim, direction, and placement.
/// @param beats Ascending points on the source audio clock.
std::vector<huxerui::media::MediaTimestamp> MapBeatPositions(const huxerui::avkit::ClipTiming& clip,
    std::span<const huxerui::media::MediaTimestamp> beats);

inline constexpr std::array<huxerui::Rect, 4> kWorkbenchInsetPositions{{
    {0.61F, 0.06F, 0.33F, 0.33F}, {0.61F, 0.61F, 0.33F, 0.33F},
    {0.06F, 0.06F, 0.33F, 0.33F}, {0.06F, 0.61F, 0.33F, 0.33F},
}};

huxerui::File WorkbenchDirectory(const huxerui::File& base, std::string_view name);

huxerui::File WorkbenchOutput(const huxerui::File& base, std::string_view directory, std::string_view filename);

std::vector<huxerui::File> RecentWorkbenchProjects(const huxerui::File& data);

WorkbenchDocument EmptyWorkbenchProject(const huxerui::avkit::ResourceInputs& resources);

WorkbenchDocument CreateWorkbenchProject(std::vector<huxerui::avkit::AssetSource> assets,
                                         const huxerui::avkit::ResourceInputs& resources);

WorkbenchDocument OpenWorkbenchProject(const huxerui::File& file, const huxerui::avkit::ResourceInputs& resources);

std::vector<WorkbenchCaption> ReadWorkbenchCaptions(const huxerui::File& file);

void AppendWorkbenchMovie(WorkbenchDocument& document, huxerui::avkit::AssetSource asset);

bool CanAddWorkbenchTransition(const huxerui::avkit::ProjectSnapshot& project, huxerui::avkit::ClipId outgoing);

std::optional<huxerui::avkit::TimeRange> SetWorkbenchTransition(huxerui::avkit::Project& project,
    huxerui::avkit::ClipId outgoing, std::optional<huxerui::avkit::ResourceRef> preset_key);

void InsertWorkbenchLayer(WorkbenchDocument& document, huxerui::avkit::AssetSource asset,
                          huxerui::media::TrackKind kind, huxerui::media::MediaTimestamp position,
                          bool include_original_audio = false);

std::optional<huxerui::avkit::PixelSize> WorkbenchVideoSize(const huxerui::avkit::ProjectSnapshot& project,
                                                         const huxerui::avkit::TimelineClip& clip);

huxerui::Rect FitWorkbenchInset(huxerui::Rect bounds, huxerui::avkit::PixelSize canvas,
                                std::optional<huxerui::avkit::PixelSize> source);


WorkbenchDocument MakeWorkbenchTemplate(const huxerui::avkit::ResourceInputs& resources,
                                        const huxerui::avkit::SceneTemplate& source, std::string title,
                                        std::vector<huxerui::avkit::AssetSource> assets);

/// @brief Stages bundle files and registers their manifest in a copy of the workbench catalog.
/// @param source Parsed template manifest with validated relative paths.
/// @param data Application data directory. Staged media is retained for editable projects.
/// @param bundle_path Bundle directory relative to the workbench's template media directory.
/// @param files Relative paths and raw bundle assets resolved on the application thread.
/// @param inputs Shared workbench resources to retain when registering the package.
huxerui::avkit::ResourceInputs RegisterWorkbenchTemplatePackage(const huxerui::avkit::SceneTemplate& source,
    const huxerui::File& data, std::string_view bundle_path, std::span<const std::pair<std::string, huxerui::RawAsset>> files,
    huxerui::avkit::ResourceInputs inputs);

struct WorkbenchTemplateCandidate {
  std::shared_ptr<huxerui::avkit::Project> project;
  huxerui::avkit::PreparedEdit edit;
};

WorkbenchTemplateCandidate PrepareWorkbenchBeatCut(const huxerui::avkit::ResourceInputs& resources,
    const huxerui::avkit::SceneTemplate& source, std::vector<huxerui::avkit::AssetSource> assets,
    const std::optional<huxerui::File>& music,
    std::stop_token stop);

} // namespace avkit_preview
