#include "workbench_project.h"

#include <huxerui/avkit/asset_analysis.h>
#include <huxerui/avkit/resources.h>
#include <huxerui/avkit/template.h>
#include <huxerui/avkit/timeline.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <charconv>
#include <cmath>
#include <iterator>
#include <limits>
#include <numeric>
#include <sstream>
#include <stdexcept>
#include <utility>

namespace avkit_preview {
namespace {

using namespace huxerui;
using namespace huxerui::avkit;
using namespace huxerui::media;

double Seconds(MediaTimestamp time) { return double(time.ticks) / time.timescale; }

const AssetTrack& Track(const AssetSource& asset, TrackKind kind) {
  const auto match = std::ranges::find(asset.tracks, kind, &AssetTrack::kind);
  if (match == asset.tracks.end())
    throw std::invalid_argument(kind == TrackKind::Audio ? "所选素材没有音轨" : "所选素材没有视频轨");
  return *match;
}

MediaTimestamp Available(const AssetSource& asset, double limit, std::optional<TrackKind> only = {}) {
  for (const auto& track : asset.tracks) {
    if (only && track.kind != *only) continue;
    const auto range = track.presentation;
    limit = std::min(limit, Seconds(range.end) - Seconds(range.start));
  }
  // An even number of 24 fps frames also lands on the common 44.1 and 48 kHz PCM grids.
  auto ticks = static_cast<std::int64_t>(std::floor(limit * 12 + 1e-7));
  for (const auto& track : asset.tracks) {
    if (ticks <= 0) break;
    if (only && track.kind != *only) continue;
    const auto range = track.presentation;
    if (AddWorkbenchTime(range.start, {ticks, 12}).Compare(range.end) == 1) --ticks;
  }
  if (ticks <= 0) throw std::invalid_argument("The selected movie is too short");
  return {ticks, 12};
}

WorkbenchDocument NewDocument(PixelSize canvas, std::string title, const ResourceInputs& resources) {
  auto project = std::make_shared<Project>(canvas, resources);
  return {project, project->Snapshot(), {}, std::move(title)};
}

bool TrackAvailable(const TimelineTrack& track, TimeRange span) {
  return std::ranges::none_of(track.clips, [&](const TimelineClip& clip) {
    const auto range = clip.placement.timeline;
    return range.start.Compare(span.end) == -1 && span.start.Compare(range.end) == -1;
  });
}

struct TransitionCut {
  const TimelineTrack& track;
  std::size_t incoming;
  TimeRange range;
  const TransitionInstance* existing{};
};

std::optional<TransitionCut> FindTransitionCut(const ProjectSnapshot& project, ClipId outgoing) {
  const auto track = std::ranges::find(project.tracks, TrackKind::Video, &TimelineTrack::kind);
  if (track == project.tracks.end()) return {};
  const auto from = std::ranges::find(track->clips, outgoing, &TimelineClip::id);
  if (from == track->clips.end() || std::next(from) == track->clips.end()) return {};
  const auto to = std::next(from);
  const auto incoming = static_cast<std::size_t>(to - track->clips.begin());
  const auto* existing = [&]() -> const TransitionInstance* {
    const auto effect = std::ranges::find(project.transitions, outgoing, &TransitionInstance::from);
    return effect != project.transitions.end() && effect->to == to->id ? &*effect : nullptr;
  }();
  if (existing) return TransitionCut{*track, incoming, existing->spec.range, existing};

  const auto left = from->placement.timeline;
  const auto right = to->placement.timeline;
  if (left.end != right.start || from->destination != to->destination) return {};
  const auto left_start = from == track->clips.begin() ? Seconds(left.start) :
      std::max(Seconds(left.start), Seconds(std::prev(from)->placement.timeline.end));
  const auto right_end = std::next(to) == track->clips.end() ? Seconds(right.end) :
      std::min(Seconds(right.end), Seconds(std::next(to)->placement.timeline.start));
  // Use a shared frame grid for video and the supported audio clocks.
  const auto available = std::min(Seconds(left.end) - left_start, right_end - Seconds(right.start));
  const auto ticks = static_cast<std::int64_t>(std::floor(std::min(0.5, available * 0.5) * 12 + 1e-7));
  if (ticks < 2) return {};
  return TransitionCut{*track, incoming, {AddWorkbenchTime(left.end, {-ticks, 12}), left.end}};
}

} // namespace

MediaTimestamp AddWorkbenchTime(MediaTimestamp a, MediaTimestamp b) {
  const auto scale = std::lcm<std::uint64_t>(a.timescale, b.timescale);
  if (scale > std::numeric_limits<std::uint32_t>::max()) throw std::runtime_error("Incompatible media clocks");
  const auto first = a.Rescale(static_cast<std::uint32_t>(scale));
  const auto second = b.Rescale(static_cast<std::uint32_t>(scale));
  if (!first || !second ||
      (second->ticks > 0 && first->ticks > std::numeric_limits<std::int64_t>::max() - second->ticks) ||
      (second->ticks < 0 && first->ticks < std::numeric_limits<std::int64_t>::min() - second->ticks))
    throw std::runtime_error("Clip time exceeds the project range");
  return {first->ticks + second->ticks, first->timescale};
}

std::vector<MediaTimestamp> MapBeatPositions(const ClipTiming& clip, std::span<const MediaTimestamp> beats) {
  const auto& source = clip.source;
  const auto before = [](MediaTimestamp a, MediaTimestamp b) { return a.Compare(b) == -1; };
  std::vector<MediaTimestamp> mapped;
  auto first = std::ranges::lower_bound(beats, source.range.start, before);
  for (; first != beats.end() && before(*first, source.range.end); ++first) {
    const auto origin = source.reverse ? *first : source.range.start;
    const auto point = source.reverse ? source.range.end : *first;
    const auto at = AddWorkbenchTime(clip.timeline.start, AddWorkbenchTime(point, {-origin.ticks, origin.timescale}));
    if (before(at, clip.timeline.end)) mapped.push_back(at);
  }
  if (source.reverse) std::ranges::reverse(mapped);
  return mapped;
}

File WorkbenchDirectory(const File& base, std::string_view name) {
  File directory(base, name);
  if (!directory.IsDirectory() && !directory.CreateDirectories())
    throw std::runtime_error("Cannot create " + directory.Path());
  return directory;
}

File WorkbenchOutput(const File& base, std::string_view directory, std::string_view filename) {
  static std::atomic_uint64_t counter{};
  const auto now = std::chrono::system_clock::now().time_since_epoch().count();
  const auto key = std::to_string(now) + "-" + std::to_string(counter.fetch_add(1, std::memory_order_relaxed));
  return File(WorkbenchDirectory(WorkbenchDirectory(base, directory), key), filename);
}

std::vector<File> RecentWorkbenchProjects(const File& data) {
  const File directory(data, "Projects");
  if (!directory.IsDirectory()) return {};
  auto children = directory.ListChildren();
  if (!children.Succeeded()) throw std::runtime_error(children.Error().message);
  auto entries = std::move(children).Value();
  std::ranges::sort(entries, std::greater{}, &File::Name);
  std::vector<File> result;
  for (const auto& folder : entries) {
    auto docs = folder.ListChildren();
    if (!docs.Succeeded()) continue;
    for (const auto& file : docs.Value()) {
      if (file.Extension() == ".avkit" && file.IsFile()) result.push_back(file);
      if (result.size() >= 8) return result;
    }
  }
  return result;
}

WorkbenchDocument EmptyWorkbenchProject(const ResourceInputs& resources) {
  return NewDocument({640, 360}, "未命名项目", resources);
}

WorkbenchDocument CreateWorkbenchProject(std::vector<AssetSource> assets, const ResourceInputs& resources) {
  if (assets.empty()) throw std::invalid_argument("A new edit needs initial media");
  auto document = EmptyWorkbenchProject(resources);
  for (auto& asset : assets) AppendWorkbenchMovie(document, std::move(asset));
  document.project = std::make_shared<Project>(Project::FromSnapshot(*document.revision));
  document.revision = document.project->Snapshot();
  return document;
}

WorkbenchDocument OpenWorkbenchProject(const File& file, const ResourceInputs& resources) {
  auto project = std::make_shared<Project>(Project::Open(file, resources));
  return {project, project->Snapshot(), file, file.Stem(), project->CurrentRevision()};
}

std::vector<WorkbenchCaption> ReadWorkbenchCaptions(const File& file) {
  auto contents = file.ReadString();
  if (!contents.Succeeded()) throw std::runtime_error(contents.Error().message);
  const auto timestamp = [](std::string_view value) {
    const auto number = [&](std::size_t start, std::size_t count) {
      unsigned n{};
      const auto end = value.data() + start + count;
      const auto parsed = std::from_chars(value.data() + start, end, n);
      if (parsed.ec != std::errc{} || parsed.ptr != end) throw std::invalid_argument("SRT 时间格式无效");
      return n;
    };
    if (value.size() < 12 || value[2] != ':' || value[5] != ':' || value[8] != ',')
      throw std::invalid_argument("SRT 时间格式无效");
    const auto minutes = number(3, 2), seconds = number(6, 2);
    if (minutes >= 60 || seconds >= 60) throw std::invalid_argument("SRT 时间格式无效");
    return number(0, 2) * 3600.0 + minutes * 60.0 + seconds + number(9, 3) / 1000.0;
  };
  std::vector<WorkbenchCaption> captions;
  std::istringstream input(std::move(contents).Value());
  const auto line = [&input](std::string& value) {
    if (!std::getline(input, value)) return false;
    if (!value.empty() && value.back() == '\r') value.pop_back();
    return true;
  };
  for (std::string value; line(value);) {
    if (value.empty()) continue;
    if (value.find(" --> ") == std::string::npos && !line(value))
      throw std::invalid_argument("SRT 字幕缺少时间范围");
    const auto arrow = value.find(" --> ");
    if (arrow == std::string::npos) throw std::invalid_argument("SRT 字幕缺少时间范围");
    const auto time = std::string_view(value);
    WorkbenchCaption cue{timestamp(time.substr(0, arrow)), timestamp(time.substr(arrow + 5)), {}};
    while (line(value) && !value.empty()) {
      if (!cue.text.empty()) cue.text += '\n';
      cue.text += value;
    }
    if (cue.begin >= cue.end || cue.text.empty()) throw std::invalid_argument("SRT 字幕为空或时间范围无效");
    captions.push_back(std::move(cue));
  }
  std::ranges::stable_sort(captions, {}, &WorkbenchCaption::begin);
  return captions;
}

void AppendWorkbenchMovie(WorkbenchDocument& document, AssetSource asset) {
  const auto duration = asset.still_image ? asset.tracks.front().presentation.end : Available(asset, 24 * 60 * 60);
  const auto before = document.revision;
  const auto main = std::ranges::find(before->tracks, TrackKind::Video, &TimelineTrack::kind);
  const auto begin = main != before->tracks.end() && !main->clips.empty() ?
      main->clips.back().placement.timeline.end : MediaTimestamp{};
  const TimeRange timeline{begin, AddWorkbenchTime(begin, duration)};
  const auto audio = std::ranges::find_if(before->tracks, [&](const TimelineTrack& track) {
    return track.kind == TrackKind::Audio && TrackAvailable(track, timeline);
  });
  const auto still_image = asset.still_image;
  const auto video_source = Track(asset, TrackKind::Video);
  const auto audio_match = std::ranges::find(asset.tracks, TrackKind::Audio, &AssetTrack::kind);
  const auto audio_source = audio_match == asset.tracks.end() ? std::optional<AssetTrack>{} : *audio_match;
  const auto name = asset.file.Stem();
  document.revision = document.project->Edit([&](ProjectEdit& edit) {
    const auto id = edit.Import(std::move(asset));
    if (before->tracks.empty() && video_source.display_size) {
      const auto size = *video_source.display_size;
      edit.SetCanvasSize({std::max(2U, size.width & ~1U), std::max(2U, size.height & ~1U)});
    }
    const auto insert = [&](const AssetTrack& source, auto track) {
      const auto output = track == before->tracks.end() ? edit.AddTrack(source.kind) : track->id;
      const auto start = source.presentation.start;
      return edit.InsertClip(output, {{id, source.id, {start, AddWorkbenchTime(start, duration)}}, timeline});
    };
    const auto owner = still_image ?
        edit.InsertImage(main == before->tracks.end() ? edit.AddTrack(TrackKind::Video) : main->id, id, begin) :
        insert(video_source, main);
    if (audio_source) edit.BindAudio(insert(*audio_source, audio), owner);
  });
  if (before->Assets().empty()) document.title = name;
}

bool CanAddWorkbenchTransition(const ProjectSnapshot& project, ClipId outgoing) {
  return FindTransitionCut(project, outgoing).has_value();
}

std::optional<TimeRange> SetWorkbenchTransition(Project& project, ClipId outgoing, std::optional<ResourceRef> preset_key) {
  const auto before = project.Snapshot();
  const auto cut = FindTransitionCut(*before, outgoing);
  if (!cut) throw std::invalid_argument("请选择主轨上紧邻下一段的素材");
  if (!preset_key && !cut->existing) return {};
  const auto& clips = cut->track.clips;
  const auto& incoming = clips[cut->incoming];
  const auto& from = clips[cut->incoming - 1];
  const auto distance = [](MediaTimestamp end, MediaTimestamp start) {
    return AddWorkbenchTime(end, {-start.ticks, start.timescale});
  };
  const auto shift = preset_key ? (cut->existing ? MediaTimestamp{} : distance(cut->range.start, cut->range.end))
                                 : distance(from.placement.timeline.end, incoming.placement.timeline.start);
  const auto shift_range = [shift](TimeRange range) {
    return TimeRange{AddWorkbenchTime(range.start, shift), AddWorkbenchTime(range.end, shift)};
  };

  project.Edit([&](ProjectEdit& edit) {
    if (shift.ticks) {
      for (auto position = cut->incoming; position != clips.size(); ++position) {
        const auto& clip = clips[position];
        auto placement = clip.placement;
        placement.timeline = shift_range(placement.timeline);
        edit.SetClip(clip.id, std::move(placement));
        const auto effect = std::ranges::find(before->transitions, clip.id, &TransitionInstance::from);
        if (effect != before->transitions.end()) edit.SetTransitionRange(effect->id, shift_range(effect->spec.range));
      }
    }
    if (preset_key) {
      const auto preset = std::ranges::find(kWorkbenchTransitions, std::string_view(preset_key->key), &WorkbenchTransition::key);
      if (preset == kWorkbenchTransitions.end()) throw std::invalid_argument("Unknown transition preset");
      const auto script = preset->script ? std::optional{Script{*preset_key, ScriptKind::Transition}} : std::nullopt;
      edit.SetTransition(outgoing, incoming.id, cut->range, {RenderEffect{{preset->program}}, script});
    } else {
      edit.RemoveTransition(cut->existing->id);
    }
  });
  return preset_key ? std::optional{cut->range} : std::nullopt;
}

void InsertWorkbenchLayer(WorkbenchDocument& document, AssetSource asset, TrackKind kind, MediaTimestamp position,
                          bool include_original_audio) {
  const auto sound = std::ranges::find(asset.tracks, TrackKind::Audio, &AssetTrack::kind);
  const auto linked = kind == TrackKind::Video && include_original_audio && sound != asset.tracks.end()
      ? std::optional{*sound} : std::nullopt;
  const auto duration = Available(asset, 24 * 60 * 60, linked ? std::nullopt : std::optional{kind});
  const auto source = Track(asset, kind);
  const auto begin = position.Compare(document.revision->Range().end) == 1 ? document.revision->Range().end : position;
  const TimeRange timeline{begin, AddWorkbenchTime(begin, duration)};
  std::optional<TrackId> lane;
  std::array<bool, kWorkbenchInsetPositions.size()> occupied{};
  bool reserve_main = kind == TrackKind::Video;
  for (const auto& track : document.revision->tracks) {
    if (track.kind != kind) continue;
    if (std::exchange(reserve_main, false)) continue;
    if (!lane && TrackAvailable(track, timeline)) lane = track.id;
    if (kind == TrackKind::Video) {
      for (const auto& clip : track.clips) {
        const auto range = clip.placement.timeline;
        if (range.start.Compare(timeline.end) != -1 || timeline.start.Compare(range.end) != -1) continue;
        for (std::size_t i = 0; i < occupied.size(); ++i) {
          const auto corner = kWorkbenchInsetPositions[i];
          const auto rect = clip.destination;
          occupied[i] |= rect.x < corner.x + corner.width && corner.x < rect.x + rect.width &&
                         rect.y < corner.y + corner.height && corner.y < rect.y + rect.height;
        }
      }
    }
  }
  document.revision = document.project->Edit([&](ProjectEdit& edit) {
    const auto id = edit.Import(std::move(asset));
    const auto output = lane ? *lane : edit.AddTrack(kind);
    const auto clip = edit.InsertClip(output, {{id, source.id, {source.presentation.start, AddWorkbenchTime(source.presentation.start, duration)}},
                                                      timeline});
    if (kind == TrackKind::Video) {
      auto corner = std::ranges::find(occupied, false);
      const auto bounds = kWorkbenchInsetPositions[corner == occupied.end() ? 0 : corner - occupied.begin()];
      edit.SetLayout(clip, bounds);
      edit.SetClipFill(clip, true);
    }
    if (linked) {
      const auto lane = std::ranges::find_if(document.revision->tracks, [&](const TimelineTrack& track) {
        return track.kind == TrackKind::Audio && TrackAvailable(track, timeline);
      });
      const auto track = lane == document.revision->tracks.end() ? edit.AddTrack(TrackKind::Audio) : lane->id;
      const auto start = linked->presentation.start;
      const auto original = edit.InsertClip(track, {{id, linked->id, {start, AddWorkbenchTime(start, duration)}}, timeline});
      edit.BindAudio(original, clip);
    }
  });
}

std::optional<PixelSize> WorkbenchVideoSize(const ProjectSnapshot& project, const TimelineClip& clip) {
  const auto source = clip.placement.source;
  if (const auto* composition = project.FindComposition(source.asset)) return composition->scene.canvas_size;
  const auto asset = project.FindAsset(source.asset);
  if (!asset) return {};
  const auto track = std::ranges::find(asset->tracks, *source.track, &AssetTrack::id);
  return track == asset->tracks.end() ? std::nullopt : track->display_size;
}

Rect FitWorkbenchInset(Rect bounds, PixelSize canvas, std::optional<PixelSize> source) {
  return source ? FitCanvasAspect(bounds, canvas, {static_cast<float>(source->width), static_cast<float>(source->height)}) : bounds;
}

WorkbenchDocument MakeWorkbenchTemplate(const ResourceInputs& resources, const SceneTemplate& source,
                                        std::string title, std::vector<AssetSource> assets) {
  TemplateInputs inputs;
  for (auto& asset : assets) inputs.AddMedia(std::move(asset));
  auto project = std::make_shared<Project>(source.CreateProject(resources, inputs));
  return {project, project->Snapshot(), {}, std::move(title)};
}

namespace {

File TemplateChild(File directory, std::string_view relative_path) {
  while (!relative_path.empty()) {
    const auto slash = relative_path.find('/');
    directory = File(directory, relative_path.substr(0, slash));
    if (slash == std::string_view::npos) break;
    relative_path.remove_prefix(slash + 1);
  }
  return directory;
}

void StageTemplateFile(const File& root, const std::string& path, const RawAsset& asset) {
  const auto file = TemplateChild(root, path);
  if (file.IsFile()) return;
  const auto parent = file.Parent();
  if (!parent || (!parent->IsDirectory() && !parent->CreateDirectories()))
    throw std::runtime_error("无法创建模板素材目录 " + path);
  const auto pending = WorkbenchOutput(*parent, ".staging", file.Name());
  try {
    auto input = asset.OpenRead();
    auto output = pending.OpenWrite();
    if (!output.Succeeded()) throw std::runtime_error(output.Error().message);
    std::array<std::byte, 64 * 1024> buffer;
    const auto copied = input.CopyTo(output.Value(), buffer);
    if (!copied.Succeeded() || !copied.Value() ||
        !output.Value().Close().Succeeded() || (!pending.MoveTo(file) && !file.IsFile()))
      throw std::runtime_error("无法保存内置素材 " + path);
  } catch (...) {
    (void)pending.Delete();
    if (const auto directory = pending.Parent()) (void)directory->Delete();
    throw;
  }
  (void)pending.Delete();
  if (const auto directory = pending.Parent()) (void)directory->Delete();
}

} // namespace

ResourceInputs RegisterWorkbenchTemplatePackage(const SceneTemplate& source, const File& data, std::string_view bundle_path,
    std::span<const std::pair<std::string, RawAsset>> files, ResourceInputs inputs) {
  const auto root = TemplateChild(File(data, "TemplateMedia"), bundle_path);
  for (const auto& [path, asset] : files) StageTemplateFile(root, path, asset);
  return source.Register(root, std::move(inputs));
}

WorkbenchTemplateCandidate PrepareWorkbenchBeatCut(const ResourceInputs& resources, const SceneTemplate& source,
    std::vector<AssetSource> assets, const std::optional<File>& music,
    std::stop_token stop) {
  if (!source.beat_cut) throw std::invalid_argument("模板没有卡点配置");

  auto project = std::make_shared<Project>(source.scene.canvas_size, resources);
  TemplateInputs inputs;
  for (auto& asset : assets) inputs.AddMedia(std::move(asset));
  if (music) {
    auto audio = InspectTimelineAudio(*music);
    const auto track = audio.tracks.front().id;
    ResourceRef key;
    const auto media = project->Edit([&](ProjectEdit& edit) { key = edit.Import(std::move(audio)); });
    AssetAnalyzer analyzer;
    inputs.SetMedia(source.beat_cut->music_slot, key);
    inputs.SetMusicBeats({key, track, analyzer.AnalyzeBeats(*media, key, track, stop)});
  }
  return {project, source.PrepareEdit(*project, inputs)};
}

} // namespace avkit_preview
