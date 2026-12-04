#pragma once

#include <array>
#include <memory>
#include <optional>
#include <span>
#include <stop_token>
#include <string>
#include <string_view>
#include <vector>

#include <huxerui/avkit/project.h>

#include "app_resources.h"

namespace avkit_preview {

struct WorkbenchTransition {
  const char* key;
  const char* label;
  huxerui::RawResource script;
  huxerui::ImageResource icon;
};

inline const std::array<WorkbenchTransition, 3> kWorkbenchTransitions{{
    {"transition/zoom", "变焦穿越", app::raw::transitions_zoom_js, app::images::icons_transition_zoom},
    {"transition/diagonal", "对角扫入", app::raw::transitions_diagonal_js, app::images::icons_transition_diagonal},
    {"transition/push", "弹性推屏", app::raw::transitions_push_js, app::images::icons_transition_push},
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
    huxerui::avkit::ClipId outgoing, std::optional<huxerui::avkit::ResourceRef> script);

void InsertWorkbenchLayer(WorkbenchDocument& document, huxerui::avkit::AssetSource asset,
                          huxerui::media::TrackKind kind, huxerui::media::MediaTimestamp position,
                          bool include_original_audio = false);

std::optional<huxerui::avkit::PixelSize> WorkbenchVideoSize(const huxerui::avkit::ProjectSnapshot& project,
                                                         const huxerui::avkit::TimelineClip& clip);

huxerui::Rect FitWorkbenchInset(huxerui::Rect bounds, huxerui::avkit::PixelSize canvas,
                                std::optional<huxerui::avkit::PixelSize> source);


WorkbenchDocument MakeWorkbenchTemplate(const huxerui::avkit::ResourceInputs& resources,
                                        const huxerui::avkit::ResourceRef& reference, std::string title,
                                        std::vector<huxerui::avkit::AssetSource> assets);

struct WorkbenchTemplateCandidate {
  std::shared_ptr<huxerui::avkit::Project> project;
  huxerui::avkit::PreparedEdit edit;
};

WorkbenchTemplateCandidate PrepareWorkbenchBeatCut(huxerui::avkit::ResourceInputs resources,
    const huxerui::avkit::ResourceRef& reference, std::vector<huxerui::avkit::AssetSource> assets,
    const huxerui::File& data, const huxerui::RawAsset& builtin_music, const std::optional<huxerui::File>& music,
    std::stop_token stop);

} // namespace avkit_preview
