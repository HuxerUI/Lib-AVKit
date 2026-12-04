#include "designer_ui.h"

#include "designer_package.h"

#include <huxerui/avkit/asset_analysis.h>
#include <huxerui/avkit/asset_sampling.h>

#include <algorithm>
#include <cmath>
#include <numeric>
#include <stdexcept>

namespace designer {
namespace {

using namespace huxerui;
using namespace huxerui::avkit;
using media::MediaTimestamp;

double Seconds(MediaTimestamp timestamp) {
  return timestamp.timescale ? static_cast<double>(timestamp.ticks) / timestamp.timescale : 0.0;
}

Task<TrialPreview> BuildTrial(Studio studio, StagedPackage stage, const Resources& resources,
                               std::optional<File> recording, std::optional<File> camera_input) {
  struct Binding {
    std::string slot;
    File path;
    media::TrackKind kind;
    std::vector<std::string> short_entities;
  };
  std::vector<Binding> bindings;
  using media::TrackKind;
  if (recording) bindings.push_back({"recorded", *recording, TrackKind::Video});
  else {
    std::size_t visual_index{};
    for (const auto& slot : stage.scene_template.media_slots) {
      const auto path = TrialMediaPath(studio.session, slot.name);
      if (camera_input && slot.live) bindings.push_back({slot.name, *camera_input, slot.kind});
      else if (!path.empty()) bindings.push_back({slot.name, File(std::string(path)), slot.kind});
      else if (!slot.default_resource && slot.kind == TrackKind::Video) {
        const auto asset = SampleForSlot(studio.session, slot.name, visual_index);
        if (!asset) throw std::invalid_argument("缺少素材 · " + slot.name);
        const File sample(stage.root, "trial-" + std::to_string(visual_index + 1) + ".jpg");
        if (!co_await resources.GetImage(SampleImage(asset)).SaveAsync(sample))
          throw std::runtime_error("无法准备样片素材");
        bindings.push_back({slot.name, sample, slot.kind,
            visual_index == 1 && studio.session.test_case == TrialCase::Short ? slot.entity_keys : std::vector<std::string>{}});
      }
      if (slot.kind == TrackKind::Video) ++visual_index;
    }
  }
  co_return co_await RunWorker([stage = std::move(stage), bindings = std::move(bindings),
                                recorded = recording.has_value(), offline_camera = camera_input.has_value()]() mutable {
    auto& source = stage.scene_template;
    if (recorded) {
      const auto asset = InspectTimelineMovie(bindings.front().path);
      const auto video = std::ranges::find(asset.tracks, media::TrackKind::Video, &AssetTrack::kind);
      source = {};
      source.scene.canvas_size = video != asset.tracks.end() && video->display_size ? *video->display_size : PixelSize{640, 360};
      source.scene.AddEntity("recorded");
      source.scene.Assign("recorded", AudioMix{});
      source.media_slots.push_back({bindings.front().slot, {"recorded"}, media::TrackKind::Video});
    } else if (offline_camera) {
      for (auto& slot : source.media_slots) {
        if (!slot.live) continue;
        slot.live = false;
        for (const auto& entity : slot.entity_keys)
          if (!source.scene.Find<AudioMix>(entity)) source.scene.Assign(entity, AudioMix{});
      }
    }
    Project project(source.scene.canvas_size, stage.resources);
    TemplateInputs inputs;
    std::optional<MusicBeats> beat_grid = source.beat_cut ? source.beat_cut->preset : std::nullopt;
    AssetAnalyzer analyzer;
    for (const auto& binding : bindings) {
      auto asset = binding.kind == media::TrackKind::Audio ? InspectTimelineAudio(binding.path)
                                                          : InspectTimelineVisual(binding.path, {4, 1});
      if (source.beat_cut && source.beat_cut->music_slot == binding.slot) {
        const auto track = asset.tracks.front().id;
        ResourceRef reference;
        const auto revision = project.Edit([&](ProjectEdit& edit) { reference = edit.Import(std::move(asset)); });
        inputs.SetMedia(binding.slot, reference);
        beat_grid = MusicBeats{reference, track, analyzer.AnalyzeBeats(*revision, reference, track)};
        inputs.SetMusicBeats(*beat_grid);
      } else {
        inputs.SetMedia(binding.slot, std::move(asset));
      }
      if (source.beat_cut) for (const auto& key : binding.short_entities)
        if (!source.scene.Find<SourceTiming>(key)) source.scene.Assign(key, SourceTiming{{{}, {3, 5}}});
    }
    TrialPreview result;
    result.revision = source.PrepareEdit(project, inputs).Snapshot();
    if (!beat_grid) return result;
    for (const auto& track : result.revision->tracks) {
      if (track.kind != media::TrackKind::Audio) continue;
      const auto clip = std::ranges::find_if(track.clips, [&](const auto& item) {
        return item.placement.source.asset == beat_grid->source && item.placement.source.track == beat_grid->track;
      });
      if (clip == track.clips.end()) continue;
      const auto& range = clip->placement.source.range;
      const auto origin = Seconds(range.start);
      for (auto marker : beat_grid->times) {
        if (marker.Compare(range.start) >= 0 && marker.Compare(range.end) <= 0) result.markers.push_back(Seconds(marker) - origin);
      }
      try {
        AssetSampler sampler({}, CodecPolicy::Auto);
        const auto grid = sampler.ReadWaveform(*result.revision, {beat_grid->source, beat_grid->track, range, {1, 30}});
        for (std::size_t at = 0; grid.channels && at < grid.peaks.size(); at += grid.channels) {
          float height{};
          for (std::size_t channel = 0; channel < grid.channels; ++channel) {
            const auto& peak = grid.peaks[at + channel];
            height = std::max({height, std::abs(peak.minimum), std::abs(peak.maximum)});
          }
          const auto position = Seconds(grid.start) - origin + (at / grid.channels) * Seconds(grid.bucket_interval);
          if (position >= 0.0) result.waveform.emplace_back(position, height);
        }
      } catch (const std::exception& failure) { result.issue = std::string("波形不可用 · ") + failure.what(); }
      break;
    }
    return result;
  });
}

Task<File> RenderTrialMovie(std::shared_ptr<const ProjectSnapshot> revision, File destination,
                            std::shared_ptr<TimelinePreviewSession> player) {
  co_await RunWorker([revision = std::move(revision), destination, player = std::move(player)] {
    ExportProject(revision, destination, FileExportSettings::Sdr(revision->canvas_size), {.preview = player.get()});
  });
  co_return destination;
}

} // namespace

void CloseTrial(const Context& context) {
  const auto previous = context.preview.Get();
  context.preview = TrialPreview{.request = previous.request + 1};
  if (previous.player) previous.player->Close();
  if (previous.output) context.file_player.Clear();
}

void PrepareTrial(const Context& context, std::optional<File> recording, std::optional<File> camera_input) {
  CloseTrial(context);
  const auto request = context.preview.Get().request;
  const auto studio = context.studio.Get();
  context.preview.Update([&](auto& preview) {
    preview.preparing = true;
    preview.recording = recording;
    preview.camera_input = camera_input;
  });
  context.tasks.Launch([context, request, studio, recording = std::move(recording), camera_input = std::move(camera_input)]() -> Task<void> {
    try {
      auto stage = recording ? StagedPackage{{}, co_await MakeOutputDirectory(context.directories.cache_directory, "designer-review"), {}}
                             : co_await StagePackage(studio.Current(), *context.resources, context.directories.cache_directory);
      const auto files = std::shared_ptr<const File>(new File(stage.root), [](const File* folder) {
        (void)folder->DeleteRecursively();
        delete folder;
      });
      auto prepared = co_await BuildTrial(studio, std::move(stage), *context.resources, recording, camera_input);
      if (context.preview.Get().request != request) co_return;
      const auto revision = prepared.revision;
      prepared.request = request;
      prepared.preparing = true;
      prepared.recording = recording;
      prepared.camera_input = camera_input;
      prepared.staging = files;
      context.preview = std::move(prepared);
      context.studio.Update([](auto& state) { state.session.time = 0; });
      const auto size = revision->canvas_size;
      auto output = render::OpenPreviewTexture({2, 2});
      if (!output.Succeeded()) {
        const auto file = recording ? *recording : co_await RenderTrialMovie(revision, File(*files, "trial.mp4"), {});
        if (context.preview.Get().request != request) co_return;
        if (!context.file_player.Load(media::MediaSource(file))) throw std::runtime_error("无法打开试运行成片");
        context.preview.Update([&](auto& value) { value.output = file; value.preparing = false; });
        co_return;
      }
      std::move(output).Value()->Finish();
      const auto player = std::make_shared<TimelinePreviewSession>(revision, size, [context, request](PreviewFrame frame) {
        context.tasks.Post([state = context.preview, request, frame = std::move(frame)]() mutable {
          if (state.Get().request != request) return;
          try {
            if (frame.Commit()) state.Update([&](auto& current) { current.frame = std::move(frame); });
          } catch (const std::exception& error) {
            state.Update([&](auto& current) { current.issue = error.what(); });
          }
        });
      });
      context.preview.Update([&](auto& value) { value.player = player; value.preparing = false; });
    } catch (const std::exception& failure) {
      if (context.preview.Get().request == request) context.preview.Update([&](auto& current) {
        current.preparing = false;
        current.issue = failure.what();
      });
    }
  });
}

void PickTrialCameraInput(const Context& context) {
  const auto reference = context.studio.Get().Current().Template().reference;
  context.tasks.Launch([context, reference]() -> Task<void> {
    try {
      const auto selected = co_await context.picker->OpenFileAsync({"视频", {"mp4", "mov", "mkv", "webm", "avi", "ts"}});
      if (!selected || context.studio.Get().Capturing()) co_return;
      const auto source = co_await ImportMediaFile(*selected, context.directories.cache_directory);
      const auto studio = context.studio.Get();
      if (!studio.IsLive() || studio.Capturing() || studio.Current().Template().reference != reference) co_return;
      context.studio.Update([](auto& state) { state.session.capture = CapturePhase::Review; });
      PrepareTrial(context, {}, source);
    } catch (const std::exception& failure) {
      context.studio.Update([&](auto& value) { value.notice = failure.what(); });
    }
  });
}

void PickTrialMedia(const Context& context, std::string entity, bool audio) {
  const auto reference = context.studio.Get().Current().Template().reference;
  context.tasks.Launch([context, reference, entity = std::move(entity), audio]() -> Task<void> {
    try {
      FilePickerFilter filter = audio ? FilePickerFilter{"音频", {"m4a", "mp3", "wav", "aac", "flac", "ogg", "mp4"}}
          : FilePickerFilter{"视频和图片", {"mp4", "mov", "mkv", "webm", "avi", "ts", "png", "jpg", "jpeg"}};
      auto chosen = co_await context.picker->OpenFileAsync(std::move(filter));
      if (!chosen) co_return;
      const auto file = co_await ImportMediaFile(*chosen, context.directories.data_directory);
      const auto studio = context.studio.Get();
      if (studio.workspace != Workspace::Trial || studio.Current().Template().reference != reference) co_return;
      CloseTrial(context);
      context.studio.Update([&](auto& current) {
        auto& inputs = current.session.media;
        auto item = std::ranges::find(inputs, entity, &decltype(Session::media)::value_type::first);
        if (item == inputs.end()) inputs.emplace_back(entity, file.Path());
        else item->second = file.Path();
      });
    } catch (const std::exception& failure) {
      context.studio.Update([&](auto& current) { current.notice = failure.what(); });
    }
  });
}

void PickResourceFile(const Context& context, std::string key) {
  context.tasks.Launch([context, key = std::move(key)]() -> Task<void> {
    try {
      const auto document = context.studio.Get().Current();
      const auto& package = document.Template();
      const auto resource = std::ranges::find_if(package.resources, [&](const auto& entry) { return entry.reference.key == key; });
      if (resource == package.resources.end() || resource->kind == SceneTemplate::Resource::Kind::MaskSequence) co_return;
      const auto extension = resource->path.find_last_of("./");
      FilePickerFilter filter{"替换资源", extension == std::string::npos || resource->path[extension] == '/'
                                 ? std::vector<std::string>{}
                                            : std::vector<std::string>{resource->path.substr(extension + 1)}};
      if (package.beat_cut && package.beat_cut->preset && package.beat_cut->preset->source.key == key)
        filter = {"音频", {"m4a", "mp3", "wav", "aac", "flac", "ogg", "mp4"}};
      else if (package.cover && package.cover->key == key) filter = {"图片", {"png", "jpg", "jpeg"}};
      auto chosen = co_await context.picker->OpenFileAsync(std::move(filter));
      if (!chosen) co_return;
      const auto file = co_await ImportMediaFile(*chosen, context.directories.data_directory);
      context.studio.Update([&](auto& current) {
        const auto& active = current.Current();
        if (active.Template().reference != document.Template().reference) return;
        auto edited = active.Template();
        const auto destination = std::ranges::find_if(edited.resources, [&](const auto& entry) { return entry.reference.key == key; });
        if (destination == edited.resources.end()) return;
        const auto previous_path = destination->path;
        const auto dot = file.Name().find_last_of('.');
        if (dot != std::string::npos) {
          auto& path = destination->path;
          const auto extension = path.find_last_of("./");
          const auto suffix = file.Name().substr(dot);
          if (extension != path.npos && path[extension] == '.') path.replace(extension, path.npos, suffix);
          else path += suffix;
        }
        if (destination->path != previous_path && !IsPackagePathAvailable(active, destination->path))
          throw std::invalid_argument("替换后的包内路径已占用");
        if (edited.beat_cut) {
          const auto slot = std::ranges::find(edited.media_slots, edited.beat_cut->music_slot,
              &SceneTemplate::MediaSlot::name);
          if (slot != edited.media_slots.end() && slot->default_resource == destination->reference)
            edited.beat_cut->preset.reset();
        }
        current.CommitEdit(std::move(edited));
        auto& files = current.Current().resource_files;
        auto item = std::ranges::find(files, key, &decltype(Document::resource_files)::value_type::first);
        if (item == files.end()) files.emplace_back(key, file.Path());
        else item->second = file.Path();
        current.notice.clear();
      });
      CloseTrial(context);
    } catch (const std::exception& failure) {
      context.studio.Update([&](auto& current) { current.notice = failure.what(); });
    }
  });
}

Assembly DisplayAssembly(const Context& context, const Studio& studio) {
  auto result = Assemble(studio);
  const auto preview = context.preview.Get();
  if (studio.workspace == Workspace::Author && studio.Current().Template().beat_cut.has_value()) {
    try {
      const auto& cut = studio.Current().Template().beat_cut;
      if (cut && cut->preset) {
        const auto& times = cut->preset->times;
        const auto origin = times.empty() ? 0.0 : Seconds(times.front());
        for (auto time : times) result.markers.push_back(Seconds(time) - origin);
        std::size_t required{};
        for (const auto& clip : result.clips) required += static_cast<std::size_t>(clip.beats);
        if (result.markers.size() > required) {
          std::size_t first{};
          for (auto& clip : result.clips) {
            clip.start = result.markers[first];
            first += static_cast<std::size_t>(clip.beats);
            clip.end = result.markers[first];
          }
          result.duration = result.markers[first];
        }
      }
    } catch (const std::invalid_argument&) {}
  }
  if (studio.workspace != Workspace::Trial || !preview.revision) return result;
  const auto& revision = *preview.revision;
  result.duration = Seconds(revision.Range().end);
  result.issue = preview.issue;
  result.markers = preview.markers;
  result.waveform = preview.waveform;
  for (const auto& track : revision.tracks) {
    if (track.kind != media::TrackKind::Video) continue;
    for (const auto& clip : track.clips) {
      const auto found = std::ranges::find(result.clips, clip.name, &Clip::entity);
      if (found == result.clips.end() && (!studio.IsLive() || result.clips.empty())) continue;
      auto& shown = found == result.clips.end() ? result.clips.front() : *found;
      const auto range = clip.placement.timeline;
      shown.start = Seconds(range.start);
      shown.end = Seconds(range.end);
      const auto* slot = FindMediaSlot(studio.Current().Template(), clip.name);
      if (preview.recording || preview.camera_input || (slot && !TrialMediaPath(studio.session, slot->name).empty())) shown.asset = 0;
      if (studio.Current().Template().beat_cut) {
        auto first_beat = shown.start;
        auto next_cut = shown.end;
        for (const auto& transition : revision.transitions) {
          const auto center = std::midpoint(Seconds(transition.spec.range.start), Seconds(transition.spec.range.end));
          if (transition.to == clip.id) first_beat = center;
          if (transition.from == clip.id) next_cut = center;
        }
        shown.beats = static_cast<int>(std::ranges::count_if(result.markers, [&](double at) {
          return at >= first_beat - 1e-6 && at < next_cut - 1e-6;
        }));
      }
    }
  }
  return result;
}

void SeekTrial(const Context& context, double seconds) {
  const auto preview = context.preview.Get();
  const auto& player = preview.player;
  if (player) {
    player->Pause();
    player->Seek({std::llround(seconds * 1'000'000), 1'000'000});
  } else if (preview.output) {
    context.file_player.Pause();
    context.file_player.SeekTo(media::MediaTime{seconds});
  }
}

void ExportTrial(const Context& context) {
  const auto preview = context.preview.Get();
  if (!preview.revision || !preview.staging || preview.preparing || preview.exporting) return;
  context.preview.Update([](auto& current) { current.exporting = true; });
  context.tasks.Launch([context, preview]() -> Task<void> {
    try {
      auto output = preview.output;
      if (!output) {
        const auto folder = co_await MakeOutputDirectory(*preview.staging, "export");
        output = co_await RenderTrialMovie(preview.revision, File(folder, "trial.mp4"), preview.player);
      }
      if (context.preview.Get().request == preview.request &&
          co_await context.picker->SaveFileAsync(*output, {"试剪.mp4", {"MP4", {"mp4"}, {"video/mp4"}}}))
        context.studio.Update([](auto& value) { value.notice = "试剪成片已保存"; });
    } catch (const std::exception& failure) {
      context.studio.Update([&](auto& value) { value.notice = failure.what(); });
    }
    if (context.preview.Get().request == preview.request)
      context.preview.Update([](auto& current) { current.exporting = false; });
  });
}

} // namespace designer
