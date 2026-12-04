#include "designer_ui.h"

#include "designer_package.h"

#include <huxerui/avkit/asset_analysis.h>
#include <huxerui/avkit/asset_sampling.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <stdexcept>

namespace designer {
namespace {

using namespace huxerui;
namespace avkit = huxerui::avkit;
using media::MediaTimestamp;

constexpr double kKeyTolerance = 0.0005;

double Seconds(MediaTimestamp value) {
  return double(value.ticks) / value.timescale;
}

MediaTimestamp Time(double value) {
  return {std::llround(value * 1000000), 1000000};
}

const avkit::TimelineClip* FindTrialClip(const avkit::ProjectSnapshot& revision, std::string_view key) {
  for (const auto& track : revision.tracks) {
    if (track.kind != media::TrackKind::Video) continue;
    const auto found = std::ranges::find(track.clips, key, &avkit::TimelineClip::name);
    if (found != track.clips.end()) return &*found;
  }
  return nullptr;
}

struct MotionSelection {
  std::string key;
  double begin{}, end{};
  avkit::TransformAnimation2D motion;
  bool beat{}, video{};
};

std::optional<MotionSelection> SelectMotion(const Context& context, const Studio& studio, const Assembly& assembly) {
  const auto& source = studio.Current().Template();
  const auto slot = FindMediaSlot(source, studio.selected);
  if (!slot || slot->live || slot->kind != media::TrackKind::Video) return std::nullopt;
  const auto& key = studio.selected;
  const auto& scene = source.scene;
  const auto beat = scene.Find<avkit::BeatMotion>(key) != nullptr;
  if (studio.workspace == Workspace::Trial) {
    const auto preview = context.preview.Get();
    if (!preview.revision) return std::nullopt;
    const auto* clip = FindTrialClip(*preview.revision, key);
    if (!clip) return std::nullopt;
    const auto& range = clip->placement.timeline;
    const auto asset = preview.revision->FindAsset(clip->placement.source.asset);
    return MotionSelection{key, Seconds(range.start), Seconds(range.end), clip->motion, beat,
                           asset && !asset->still_image && clip->placement.source.track.has_value()};
  }
  const auto found = std::ranges::find(assembly.clips, key, &Clip::entity);
  if (found == assembly.clips.end()) return std::nullopt;
  const auto* motion = scene.Find<avkit::TransformAnimation2D>(key);
  return MotionSelection{key, found->start, found->end, motion ? *motion : avkit::TransformAnimation2D{}, beat};
}

double LocalTime(const MotionSelection& selection, double at) {
  return std::clamp(at - selection.begin, 0.0, std::max(0.0, selection.end - selection.begin));
}

double LocalKeyTime(const avkit::TransformAnimation2D& motion, const avkit::Keyframe<avkit::Transform2D>& key) {
  return Seconds(key.time) - Seconds(motion.offset);
}

auto KeyAt(avkit::TransformAnimation2D& motion, double local) {
  return std::ranges::find_if(motion.keys, [&](const auto& key) {
    return std::abs(LocalKeyTime(motion, key) - local) <= kKeyTolerance;
  });
}

void JumpToMotionTime(const Context& context, double at) {
  context.studio.Update([&](auto& studio) { studio.session.time = at; studio.session.playing = false; });
  SeekTrial(context, at);
}

void ApplyMotion(const Context& context, std::string key, avkit::TransformAnimation2D motion,
                 std::string group = {}) {
  const auto studio = context.studio.Get();
  const auto preview = context.preview.Get();
  auto next = studio.Current().Template();
  if (!next.scene.ContainsEntity(key)) return;
  try {
    auto revision = preview.revision;
    const auto* previous = next.scene.Find<avkit::TransformAnimation2D>(key);
    if (previous && *previous == motion && !next.scene.Find<avkit::BeatMotion>(key)) return;
    if (studio.workspace == Workspace::Trial) {
      if (!revision || preview.preparing || preview.exporting) return;
      const auto* clip = FindTrialClip(*revision, key);
      if (!clip) return;
      auto project = avkit::Project::FromSnapshot(*revision);
      revision = project.Edit([id = clip->id, &motion](avkit::ProjectEdit& edit) { edit.SetTransformAnimation(id, motion); });
    }
    next.scene.Remove<avkit::BeatMotion>(key);
    next.scene.Assign(key, std::move(motion));
    context.studio.Update([&](auto& current) {
      current.CommitEdit(std::move(next), std::move(group));
      current.session.playing = false;
    });
    if (studio.workspace != Workspace::Trial) return;
    if (!preview.player) {
      PrepareTrial(context, preview.recording, preview.camera_input);
      return;
    }
    preview.player->Pause();
    const auto max_time = std::max(0.0, Seconds(revision->Range().end) - 0.00001);
    preview.player->ApplyProject(revision, Time(std::clamp(studio.session.time, 0.0, max_time)));
    context.preview.Update([&](auto& current) { current.revision = std::move(revision); });
  } catch (const std::exception& failure) {
    context.studio.Update([&](auto& current) { current.notice = failure.what(); });
  }
}

void EditMotionKey(const Context& context, std::string_view key, double local,
                   const std::function<void(avkit::Keyframe<avkit::Transform2D>&)>& edit, std::string group = {}) {
  const auto studio = context.studio.Get();
  const auto* existing = studio.Current().Template().scene.Find<avkit::TransformAnimation2D>(key);
  auto motion = existing ? *existing : avkit::TransformAnimation2D{};
  const auto found = KeyAt(motion, local);
  if (found != motion.keys.end()) {
    edit(*found);
  } else {
    avkit::Keyframe<avkit::Transform2D> sample{Time(local + Seconds(motion.offset)), motion.Sample(Time(local)),
                                            avkit::Interpolation::EaseInOut};
    edit(sample);
    const auto before = std::ranges::lower_bound(motion.keys, sample.time,
        [](auto a, auto b) { return a.Compare(b) < 0; }, &avkit::Keyframe<avkit::Transform2D>::time);
    motion.keys.insert(before, std::move(sample));
  }
  ApplyMotion(context, std::string(key), std::move(motion), std::move(group));
}

View MotionSlider(Context context, const std::string& key, double local, std::string name,
                  float amount, float minimum, float maximum, std::function<void(avkit::Transform2D&, float)> change) {
  return Column {
    Label(name + " " + std::to_string(std::lround(amount)), context, 12.0F, true),
    Slider(std::clamp(amount, minimum, maximum)).Range(minimum, maximum).Step(1.F)
        .OnChanged([context, key, local, name, change](float number) {
          EditMotionKey(context, key, local, [&](auto& frame) { change(frame.value, number); }, key + ":" + name);
        }).On<ViewEvents::Pointer>([context](const PointerEvent& event) {
          if (event.type == PointerEventType::Up || event.type == PointerEventType::Cancel)
            context.studio.Update([](auto& studio) { studio.history.group.clear(); });
        }).With(Semantics{.label = name}),
  }.With(CrossAlign(CrossAxisAlignment::Stretch)).Key(name);
}

Rect PictureBounds(Size outer, float aspect, bool cover = false) {
  const auto width = cover ? std::max(outer.width, outer.height * aspect) : std::min(outer.width, outer.height * aspect);
  const auto height = width / aspect;
  return {(outer.width - width) / 2, (outer.height - height) / 2, width, height};
}

struct MeasurePicture {
  class Extension;
  std::shared_ptr<Rect> picture;
  float aspect;
  bool cover{};
};

class MeasurePicture::Extension final : public NodeExtension {
public:
  Extension(ViewNode&, MeasurePicture config) : config_(std::move(config)) {}
  void Update(ViewNode&, MeasurePicture config) { config_ = std::move(config); }

  PaintInvalidation PrepareGeometry(ViewNode& node, TextMeasurer&) override {
    const auto bounds = node.Bounds();
    *config_.picture = PictureBounds({bounds.width, bounds.height}, config_.aspect, config_.cover);
    return PaintInvalidation::None;
  }

private:
  MeasurePicture config_;
};

} // namespace

std::vector<double> MotionKeyTimes(const Context& context, const Studio& studio, const Assembly& assembly) {
  std::vector<double> result;
  if (const auto selected = SelectMotion(context, studio, assembly)) {
    for (const auto& key : selected->motion.keys) {
      const auto at = selected->begin + LocalKeyTime(selected->motion, key);
      if (at >= selected->begin && at <= selected->end) result.push_back(at);
    }
  }
  return result;
}

[[huxerui::composable]]
View MotionControls(Context context, const Studio& studio, const Assembly& assembly) {
  const auto selection = SelectMotion(context, studio, assembly);
  const auto preview = context.preview.Get();
  if (!selection || (studio.workspace == Workspace::Trial && (preview.preparing || preview.exporting))) return {};
  const auto& key = selection->key;
  const auto local = LocalTime(*selection, studio.session.time);
  auto motion = selection->motion;
  const auto current = KeyAt(motion, local);
  const auto pose = current == motion.keys.end() ? motion.Sample(Time(local)) : current->value;
  const auto interpolation = current == motion.keys.end() ? avkit::Interpolation::EaseInOut : current->interpolation;
  const auto marks = MotionKeyTimes(context, studio, assembly);
  const auto previous = std::ranges::lower_bound(marks, studio.session.time - kKeyTolerance);
  const auto following = std::ranges::upper_bound(marks, studio.session.time + kKeyTolerance);
  std::vector<View> rows;
  rows.push_back(Row {
    Label("运镜", context, 13.0F, false, true), Spacer(),
    Label("片段内 " + TimeLabel(local), context, 11.0F, true),
  }.With(CrossAlign(CrossAxisAlignment::Center)));
  if (selection->beat) {
    rows.push_back(Label("当前由配乐拍点生成运镜", context, 12.0F, true));
    if (studio.workspace == Workspace::Trial) rows.push_back(Action(context, "转为手工关键帧",
        [context, key, motion] { ApplyMotion(context, key, motion); }, Tone::Surface));
  } else {
    rows.push_back(Row {
      Action(context, "上个关键帧", [context, at = previous != marks.begin() ? *(previous - 1) : 0.0] {
        JumpToMotionTime(context, at);
      }, Tone::Quiet, previous != marks.begin()),
      Action(context, "下个关键帧", [context, at = following != marks.end() ? *following : 0.0] {
        JumpToMotionTime(context, at);
      }, Tone::Quiet, following != marks.end()),
      current == motion.keys.end() ? Action(context, "加关键帧",
          [context, key, local] { EditMotionKey(context, key, local, [](auto&) {}); }, Tone::Surface)
          : Action(context, "删关键帧", [context, key, local, motion]() mutable {
            const auto selected = KeyAt(motion, local);
            if (selected == motion.keys.end()) return;
            motion.keys.erase(selected);
            ApplyMotion(context, key, std::move(motion));
          }, Tone::Surface),
    }.With(Spacing(4.0F)));
    const auto zoom = pose.scale.width * 100;
    rows.push_back(MotionSlider(context, key, local, "缩放 %", zoom, 5, 400,
        [](auto& value, float number) { value.scale = {number / 100, number / 100}; }));
    rows.push_back(MotionSlider(context, key, local, "旋转 °", pose.rotation_degrees, -180, 180,
        [](auto& value, float number) { value.rotation_degrees = number; }));
    rows.push_back(MotionSlider(context, key, local, "横移 %", pose.translation.x * 100, -100, 100,
        [](auto& value, float number) { value.translation.x = number / 100; }));
    rows.push_back(MotionSlider(context, key, local, "纵移 %", pose.translation.y * 100, -100, 100,
        [](auto& value, float number) { value.translation.y = number / 100; }));
    rows.push_back(Select(std::vector<std::string>{"保持", "线性", "缓入", "缓出", "缓入缓出"},
        static_cast<std::size_t>(interpolation), [context](const std::string& text) { return Label(text, context); })
        .Label("关键帧缓动").OnChanged([context, key, local](std::size_t index) {
      EditMotionKey(context, key, local, [index](auto& frame) { frame.interpolation = static_cast<avkit::Interpolation>(index); });
    }));
    rows.push_back(Checkbox("覆盖画布", motion.cover_canvas).OnChanged([context, key, motion](bool enabled) mutable {
      motion.cover_canvas = enabled;
      ApplyMotion(context, key, std::move(motion));
    }));
    for (const auto axis : {Axis::Horizontal, Axis::Vertical}) {
      const auto horizontal = axis == Axis::Horizontal;
      rows.push_back(Row {
        Label(horizontal ? "缩放锚点 X" : "缩放锚点 Y", context, 12.0F, true),
        Slider((horizontal ? motion.scale_anchor.x : motion.scale_anchor.y) * 100).Range(0, 100).Step(1.F)
            .OnChanged([context, key, motion, horizontal](float amount) mutable {
              (horizontal ? motion.scale_anchor.x : motion.scale_anchor.y) = amount / 100;
              ApplyMotion(context, key, motion, key + (horizontal ? ":anchor-x" : ":anchor-y"));
            }).On<ViewEvents::Pointer>([context](const PointerEvent& event) {
              if (event.type == PointerEventType::Up || event.type == PointerEventType::Cancel)
                context.studio.Update([](auto& studio) { studio.history.group.clear(); });
            }).With(Grow()),
      }.With(Spacing(6.0F), CrossAlign(CrossAxisAlignment::Center)));
    }
  }
  if (selection->video) rows.push_back(Action(context, "生成跟人运镜", [context, at = studio.session.time,
      begin = selection->begin, end = selection->end] {
    JumpToMotionTime(context, std::clamp(at, begin, std::max(begin, end - 0.001)));
    context.dialog = DialogPage::FollowPerson;
  }, Tone::Surface));
  return Column(std::move(rows)).With(Padding(8.0F), Spacing(6.0F), CrossAlign(CrossAxisAlignment::Stretch));
}

[[huxerui::composable]]
View MotionCanvas(Context context, const Studio& studio, const Assembly& assembly, View picture) {
  const auto measured = UseState(std::make_shared<Rect>());
  const auto selected = SelectMotion(context, studio, assembly);
  const auto preview = context.preview.Get();
  if (!selected || selected->beat || selected->motion.keys.empty() || !preview.player ||
      studio.session.playing || studio.session.time < selected->begin || studio.session.time >= selected->end ||
      preview.exporting) return picture;
  const auto canvas = preview.revision->canvas_size;
  const auto local = LocalTime(*selected, studio.session.time);
  const auto key = selected->key;
  const auto content = measured.Get();
  const auto finish = [context](const DragEvent&) { context.studio.Update([](auto& state) { state.history.group.clear(); }); };
  auto result = picture;
  return std::move(result).With(MeasurePicture{content, float(canvas.width) / canvas.height, studio.session.fill},
                                 DragGesture{})
      .On<DragEvents::Changed>([context, key, local, content](const DragEvent& event) {
        if (content->width <= 0 || content->height <= 0 || !content->Contains(event.origin)) return;
        EditMotionKey(context, key, local, [&](auto& frame) {
          frame.value.translation.x += event.delta.x / content->width;
          frame.value.translation.y += event.delta.y / content->height;
        }, key + ":canvas-pan");
      }).On<DragEvents::Ended>(finish).On<DragEvents::Canceled>(finish);
}

namespace {

using BodyModel = std::pair<avkit::NcnnModelKind, const char*>;
constexpr std::array<BodyModel, 4> kBodyModels{{
    {avkit::NcnnModelKind::PersonDetector, "mp_persondet"},
    {avkit::NcnnModelKind::BodyLandmarks, "mp_pose"},
    {avkit::NcnnModelKind::PalmDetector, "mp_palmdet"},
    {avkit::NcnnModelKind::HandLandmarks, "mp_handpose"},
}};

bool HasModel(const avkit::SceneTemplate& source, avkit::NcnnModelKind kind) {
  return std::ranges::find(source.models, kind, &avkit::SceneTemplate::Model::kind) != source.models.end();
}

struct BodyPack {
  avkit::ResourceInputs inputs;
  std::shared_ptr<const File> staging;
};

Task<BodyPack> PickBodyPack(const Context& context, std::shared_ptr<const avkit::SceneTemplate> source) {
  const auto selected = co_await context.picker->OpenDirectoryAsync();
  if (!selected) co_return BodyPack{};
  auto directory = co_await selected->ListChildrenAsync();
  if (!directory.Succeeded()) throw std::runtime_error(directory.Error().message);
  const auto root = co_await MakeOutputDirectory(context.directories.cache_directory, "designer-body");
  BodyPack result;
  result.staging = std::shared_ptr<const File>(new File(root), [](const File* folder) {
    (void)folder->DeleteRecursively();
    delete folder;
  });
  for (const auto& [kind, name] : kBodyModels) {
    if (HasModel(*source, kind)) continue;
    const avkit::ResourceRef model{"designer/person-motion/" + std::string(name)};
    const avkit::ResourceRef param{model.key + "/parameters"}, weights{model.key + "/weights"};
    for (const auto& [key, extension] : {std::pair{param, ".ncnn.param"}, {weights, ".ncnn.bin"}}) {
      const auto file = std::string(name) + extension;
      const auto found = std::ranges::find_if(directory.Value(), [&](const auto& entry) { return entry.Name() == file; });
      if (found == directory.Value().end() || found->Type() != FileType::File)
        throw std::invalid_argument("人体模型目录缺少 " + file);
      const auto local = root.Resolve(file);
      if (!co_await found->ImportToAsync(local)) throw std::runtime_error("无法读取人体模型 " + file);
      result.inputs.RegisterResource(key, local);
    }
    result.inputs.ConfigureModel(model, kind, param, weights);
  }
  co_return result;
}

avkit::Thumbnail ReadSubjectPicture(std::stop_token stop, const avkit::ProjectSnapshot& project,
                                   const avkit::TimelineClip& clip, MediaTimestamp at, avkit::MakeThumbnail thumbnail) {
  const auto& placement = clip.placement;
  const auto& source = placement.source;
  const auto asset = project.FindAsset(source.asset);
  if (!asset || asset->still_image || !source.track) throw std::invalid_argument("跟人运镜需要视频素材");
  const auto track = std::ranges::find(asset->tracks, *source.track, &avkit::AssetTrack::id);
  if (track == asset->tracks.end()) throw std::invalid_argument("视频轨道不可用");
  const auto extent = track->display_size.value_or(avkit::PixelSize{640, 360});
  const auto ratio = 420.F / float(std::max(extent.width, extent.height));
  const avkit::PixelSize size{std::max(1U, std::uint32_t(std::lround(extent.width * ratio))),
                             std::max(1U, std::uint32_t(std::lround(extent.height * ratio)))};
  const auto end = Time(Seconds(at) + 0.000002);
  const auto range = avkit::MapClipToSource(placement, {at, end.Compare(placement.timeline.end) > 0 ? placement.timeline.end : end});
  const auto source_time = source.reverse ? Time((Seconds(range.start) + Seconds(range.end)) / 2) : range.start;
  avkit::AssetSampler sampler(std::move(thumbnail), avkit::CodecPolicy::SoftwareOnly);
  auto strip = sampler.ReadThumbnails(project, {source.asset, source.track, {source_time}, size}, stop);
  if (strip.empty() || !strip.front()) throw std::runtime_error("无法读取用于选人的源画面");
  return std::move(*strip.front());
}

struct SelectSubject {
  class Extension;
  State<std::optional<Point>> subject;
  float aspect;
};

class SelectSubject::Extension final : public NodeExtension {
public:
  Extension(ViewNode&, SelectSubject config) : config_(std::move(config)) {}
  void Update(ViewNode&, SelectSubject config) { config_ = std::move(config); }

  PointerResult OnPointer(ViewNode& node, const PointerEvent& event) override {
    if (event.type == PointerEventType::Down) {
      if (pointer_ || event.changed_button == PointerButton::Secondary) return PointerResult::Ignored;
      pointer_ = event.pointer_id;
      origin_ = event.position;
      return PointerResult::Capture;
    }
    if (pointer_ != event.pointer_id) return PointerResult::Ignored;
    if (event.type == PointerEventType::Up || event.type == PointerEventType::Cancel) pointer_.reset();
    if (event.type == PointerEventType::Up && std::hypot(event.position.x - origin_.x, event.position.y - origin_.y) < 12.F) {
      const auto outer = node.Bounds();
      const auto image = PictureBounds({outer.width, outer.height}, config_.aspect);
      if (image.width > 0 && image.height > 0 && image.Contains(event.position))
        config_.subject = Point{(event.position.x - image.x) / image.width, (event.position.y - image.y) / image.height};
    }
    return PointerResult::Handled;
  }

private:
  SelectSubject config_;
  std::optional<std::int64_t> pointer_;
  Point origin_;
};

} // namespace

[[huxerui::composable]]
View FollowPersonDialog(Context context, const Studio& studio) {
  const auto sample = UseState(std::optional<avkit::Thumbnail>{});
  const auto subject = UseState(std::optional<Point>{});
  const auto zoom = UseState(125.F);
  const auto error = UseState(std::string{});
  const auto analyzing = UseState(false);
  const auto pack = UseState(BodyPack{});
  const auto selection_task = UseState(std::make_shared<TaskHandle>());
  const auto analysis_task = UseState(std::make_shared<TaskHandle>());
  const auto worker = UseState(std::make_shared<WorkerSequence>()).Get();
  const auto analyzer = UseState(std::make_shared<avkit::AssetAnalyzer>()).Get();
  const auto preview = context.preview.Get();
  const auto revision = preview.revision;
  const auto key = studio.selected;
  const auto document = studio.Current().scene_template;
  const auto clip = revision ? FindTrialClip(*revision, key) : nullptr;
  const auto clip_id = clip ? clip->id : avkit::ClipId{};
  const auto source = clip && clip->placement.source.track
      ? std::optional{avkit::LandmarkRequest{clip->placement.source.asset, *clip->placement.source.track,
                                           clip->placement.source.range}}
      : std::nullopt;
  auto selection_time = clip ? Time(std::clamp(studio.session.time, Seconds(clip->placement.timeline.start),
      std::max(Seconds(clip->placement.timeline.start), Seconds(clip->placement.timeline.end) - .001))) : MediaTimestamp{};
  if (clip && selection_time.Compare(clip->placement.timeline.start) < 0)
    selection_time = clip->placement.timeline.start;
  const bool using_pack = std::ranges::all_of(kBodyModels, [&](const auto& model) { return HasModel(*document, model.first); });
  Lifecycle([context, sample, subject, error, worker, revision, stage = preview.staging, key, selection_time] {
    sample = std::optional<avkit::Thumbnail>{};
    subject = std::optional<Point>{};
    error = std::string{};
    const auto* selected = revision ? FindTrialClip(*revision, key) : nullptr;
    TaskHandle task;
    if (selected) {
      task = context.tasks.Launch([sample, error, worker, revision, stage, selected = *selected,
                                  selection_time, thumbnail = avkit::OpenCanvasThumbnailSource()]() -> Task<void> {
        try {
          sample = std::optional{co_await worker->Run(
              [revision, stage, selected, selection_time, thumbnail](std::stop_token stop) {
                return ReadSubjectPicture(stop, *revision, selected, selection_time, thumbnail);
              })};
        } catch (const std::exception& failure) { error = failure.what(); }
      });
    } else error = "请先在试运行时间线上选择一段视频";
    return [task] { task.Cancel(); };
  }, preview.request, key, selection_time.ticks, selection_time.timescale);
  Lifecycle([pick = selection_task.Get(), analyze = analysis_task.Get()] {
    return [pick, analyze] { pick->Cancel(); analyze->Cancel(); };
  });
  const auto close = [context] { context.dialog = DialogPage::None; };
  const auto import_pack = [context, document, pack, error, selection_task] {
    selection_task.Get()->Cancel();
    *selection_task.Get() = context.tasks.Launch([context, document, pack, error]() -> Task<void> {
      try {
        auto models = co_await PickBodyPack(context, document);
        if (models.staging) {
          pack = std::move(models);
          error = std::string{};
        }
      } catch (const std::exception& failure) { error = failure.what(); }
    });
  };
  const auto run = [context, document, worker, analyzer, revision, request = preview.request,
                    clip_id, source, selection_time, key, subject, zoom, pack, error, analyzing, analysis_task] {
    const auto selected = subject.Get();
    if (!source || !selected || !revision || analyzing.Get()) return;
    analyzing = true;
    error = std::string{};
    *analysis_task.Get() = context.tasks.Launch([context, document, worker, analyzer, revision, request, clip_id, key,
        source = *source,
        models = pack.Get(), options = avkit::PersonMotionOptions{selection_time, *selected, {.5F, .5F}, zoom.Get() / 100},
        error, analyzing]() -> Task<void> {
      try {
        auto motion = co_await worker->Run([analyzer, revision, models, clip_id, source, options](std::stop_token stop) {
          auto input = revision;
          if (models.staging) {
            auto project = avkit::Project::FromSnapshot(*revision);
            input = project.Edit([&](avkit::ProjectEdit& edit) { edit.RegisterResources(models.inputs); });
          }
          const auto landmarks = analyzer->AnalyzeLandmarks(*input, source, stop);
          return avkit::BuildPersonMotion(*input, clip_id, *landmarks, options, stop);
        });
        const auto studio = context.studio.Get();
        const auto current = context.preview.Get();
        if (context.dialog.Get() != DialogPage::FollowPerson || studio.Current().scene_template != document ||
            studio.selected != key || current.request != request || current.revision != revision) co_return;
        ApplyMotion(context, key, std::move(motion));
        context.dialog = DialogPage::None;
      } catch (const std::exception& failure) { error = failure.what(); }
      analyzing = false;
    });
  };
  const auto thumbnail = sample.Get();
  const auto point = subject.Get();
  View picture;
  if (thumbnail) {
    const float aspect = float(thumbnail->size.width) / thumbnail->size.height;
    picture = Canvas([thumbnail = *thumbnail, point, aspect, color = context.theme.colors.primary](PaintContext& paint, Size size) {
      const auto rect = PictureBounds(size, aspect);
      std::visit([&](const auto& image) { paint.DrawImage(image, rect); }, thumbnail.image);
      if (!point) return;
      const Point center{rect.x + rect.width * point->x, rect.y + rect.height * point->y};
      paint.DrawLine({center.x - 7, center.y}, {center.x + 7, center.y}, color, StrokeStyle{.width = 2});
      paint.DrawLine({center.x, center.y - 7}, {center.x, center.y + 7}, color, StrokeStyle{.width = 2});
    }).With(Frame{.height = context.compact ? 168.F : 248.F}, SelectSubject{subject, aspect},
            PointerCursor(PointerCursorKind::Crosshair), Semantics{.label = "选择跟随人物"});
  } else if (error.Get().empty()) {
    picture = Label("正在读取源画面", context, 12.F, true);
  }
  return Column {
    Label("跟人运镜", context, 16.F, false, true),
    Label("在源画面点选人物", context, 12.F, true),
    std::move(picture),
    Row { Label("缩放 " + std::to_string(std::lround(zoom.Get())) + "%", context, 12.F),
      Slider(zoom.Get()).Range(100, 250).Step(1).OnChanged([zoom](float amount) { zoom = amount; }).With(Grow()),
    }.With(Spacing(8.F), CrossAlign(CrossAxisAlignment::Center)),
    !using_pack ? Action(context, pack.Get().staging ? "已加载模型 · 重新选择" : "选择 ncnn 人体模型目录",
        import_pack, Tone::Surface, context.picker && context.picker->CanOpenDirectories() && !analyzing.Get()) : View{},
    error.Get().empty() ? View{} : Label(error.Get(), context, 12.F),
    Row { Spacer(), Action(context, analyzing.Get() ? "取消" : "返回", close, Tone::Surface),
      Action(context, analyzing.Get() ? "分析中" : "生成并应用", run, Tone::Primary,
          point.has_value() && (using_pack || pack.Get().staging) && !analyzing.Get()),
    }.With(Spacing(8.F), CrossAlign(CrossAxisAlignment::Center)),
  }.With(Frame{.width = context.compact ? 308.F : 480.F}, Padding(13.F), Spacing(8.F),
         Background(context.theme.colors.surface), CornerRadius(9.F), CrossAlign(CrossAxisAlignment::Stretch));
}

} // namespace designer
