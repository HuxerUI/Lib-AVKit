#include "designer_package.h"

#include "app_resources.h"
#include "designer_ui.h"
#include "transition_assets_resources.h"

#include <huxerui/avkit/asset_analysis.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cctype>
#include <chrono>
#include <cmath>
#include <filesystem>
#include <set>
#include <stdexcept>
#include <tuple>
#include <utility>

namespace designer {
namespace {

using namespace huxerui;
using namespace huxerui::avkit;
using media::TrackKind;

const ResourceRef kSoundtrack{"music/beat-cut-v1"};
constexpr auto kTextSlot = "text";
constexpr auto kPagDissolve = "designer/transition/pag-dissolve";
constexpr auto kMaskWipe = "designer/transition/mask-wipe";
const std::array kWipeFrames{
    transition_assets::raw::wipe_0_png, transition_assets::raw::wipe_1_png, transition_assets::raw::wipe_2_png,
    transition_assets::raw::wipe_3_png, transition_assets::raw::wipe_4_png, transition_assets::raw::wipe_5_png,
    transition_assets::raw::wipe_6_png, transition_assets::raw::wipe_7_png,
};

std::string WipeFrameKey(std::size_t index) {
  return std::string(kMaskWipe) + "/" + std::to_string(index);
}

std::string UniqueSuffix() {
  static std::atomic<unsigned> sequence;
  return std::to_string(std::chrono::system_clock::now().time_since_epoch().count()) + "-" +
         std::to_string(sequence.fetch_add(1, std::memory_order_relaxed));
}

std::string SafeName(std::string name) {
  for (char& character : name) {
    const auto c = static_cast<unsigned char>(character);
    if (c < 32 || std::string_view("/\\:*?\"<>|").find(character) != std::string_view::npos) character = '_';
  }
  if (name.empty() || name == "." || name == "..") name = "template";
  return name;
}

std::pair<std::string, std::string> Parts(std::string_view path) {
  const auto split = path.rfind('/');
  if (split == path.npos) return {{}, std::string(path)};
  return {std::string(path.substr(0, split)), std::string(path.substr(split + 1))};
}

Task<FileReference> DirectoryAt(FileReference root, std::string_view path) {
  while (!path.empty()) {
    const auto separator = path.find('/');
    auto next = co_await root.CreateDirectoryAsync(std::string(path.substr(0, separator)));
    if (!next.Succeeded()) throw std::runtime_error(next.Error().message);
    root = std::move(next).Value();
    if (separator == path.npos) break;
    path.remove_prefix(separator + 1);
  }
  co_return root;
}

bool IsLocalLink(const FileReference& entry) {
  const auto local = entry.AsFile();
  if (!local) return false;
  const auto path = local->Path();
  std::error_code error;
  return std::filesystem::is_symlink(std::filesystem::symlink_status(
      std::filesystem::path(std::u8string(path.begin(), path.end())), error));
}

Task<void> ImportEntries(const std::vector<FileReference>& entries, const File& root, const std::string& parent,
                         Document& document) {
  const auto& resources = document.Template().resources;
  std::set<std::string> names;
  for (const auto& entry : entries) {
    const auto name = entry.Name();
    const auto path = parent.empty() ? name : parent + "/" + name;
    if (IsPackageMetadata(path) || entry.Type() == FileType::Other || IsLocalLink(entry)) continue;
    if (name.find('/') != name.npos || !IsPackagePath(path) || !names.insert(name).second)
      throw std::invalid_argument("无效或重复的模板路径 · " + path);
    const auto destination = root.Resolve(path);
    if (entry.Type() == FileType::Directory) {
      if (!co_await destination.CreateDirectoriesAsync()) throw std::runtime_error("无法创建目录 · " + path);
      document.package_entries.push_back({path, {}});
      auto children = co_await entry.ListChildrenAsync();
      if (!children.Succeeded()) throw std::runtime_error(children.Error().message);
      co_await ImportEntries(children.Value(), root, path, document);
    } else {
      if (!co_await entry.ImportToAsync(destination)) throw std::runtime_error("无法导入模板文件 · " + path);
      const auto resource = std::ranges::find(resources, path, &SceneTemplate::Resource::path);
      if (resource == resources.end()) document.package_entries.push_back({path, destination.Path()});
      else document.resource_files.emplace_back(resource->reference.key, destination.Path());
    }
  }
}

void AddFile(SceneTemplate& package, std::string key, std::string path) {
  package.resources.push_back({{std::move(key)}, SceneTemplate::Resource::Kind::File, std::move(path)});
}

void AddPag(SceneTemplate& package, std::string key, std::string path, PagMetadata metadata = {}) {
  package.resources.push_back({{std::move(key)}, SceneTemplate::Resource::Kind::Pag, std::move(path), std::move(metadata)});
}

bool HasResource(const SceneTemplate& package, std::string_view key) {
  return std::ranges::any_of(package.resources, [key](const auto& entry) { return entry.reference.key == key; });
}

void AddOverlayResources(SceneTemplate& package, bool sticker) {
  if (sticker) {
    if (!HasResource(package, "spark")) AddPag(package, "spark", "assets/spark.pag");
  } else if (!HasResource(package, "point-text")) {
    if (!HasResource(package, "preview-sans")) AddFile(package, "preview-sans", "assets/preview_sans.ttf");
    AddPag(package, "point-text", "assets/point-text.pag",
        PagMetadata{.text_slots = {{kTextSlot, 0}}, .font = ResourceRef{"preview-sans"}, .fit_text_to_canvas = true});
    if (!HasResource(package, "font-license")) AddFile(package, "font-license", "assets/preview_sans_ofl.txt");
  }
}

RawResource BundledFile(std::string_view key) {
  using namespace app::raw;
  if (key == "spark") return template_spark_pag;
  if (key == "point-text") return template_point_text_pag;
  if (key == "preview-sans") return template_preview_sans_ttf;
  if (key == "font-license") return template_preview_sans_ofl_txt;
  if (key == "pag-license") return template_libpag_license_txt;
  if (key == kPagDissolve) return transition_assets::raw::crossfade_pag;
  for (std::size_t index = 0; index < kWipeFrames.size(); ++index)
    if (key == WipeFrameKey(index)) return kWipeFrames[index];
  if (key == kSoundtrack.key) return template_beat_cut_m4a;
  if (key == "yunet/param") return template_yunet_param;
  if (key == "yunet/weights") return template_yunet_bin;
  if (key == "yunet/license") return template_yunet_license_txt;
  if (key == "face-mesh/param") return template_face_mesh_param;
  if (key == "face-mesh/weights") return template_face_mesh_bin;
  if (key == "face-mesh/license") return template_face_mesh_license_txt;
  throw std::invalid_argument("No bundled content for resource " + std::string(key));
}

} // namespace

ResourceInputs OpenPackagePag(const Document& document, const Resources& resources,
                               const SceneTemplate::Resource& declaration) {
  ResourceInputs inputs;
  const auto local = std::ranges::find(document.resource_files, declaration.reference.key,
                                       &decltype(Document::resource_files)::value_type::first);
  if (local == document.resource_files.end())
    inputs.RegisterResource(declaration.reference, resources.GetRawResource(BundledFile(declaration.reference.key)),
                            declaration.pag);
  else
    inputs.RegisterResource(declaration.reference, File(local->second), declaration.pag);
  return inputs;
}

Task<std::vector<PagEditableSlot>> InspectPagSlots(ResourceInputs inputs, ResourceRef reference) {
#if defined(__EMSCRIPTEN__) && !defined(__EMSCRIPTEN_PTHREADS__)
  co_return inputs.InspectPagImageSlots(reference);
#else
  co_return co_await RunWorker(&ResourceInputs::InspectPagImageSlots, std::move(inputs), std::move(reference));
#endif
}

std::vector<SceneTemplate::Resource> BuiltinTransitionResources(TransitionKind kind) {
  using Resource = SceneTemplate::Resource;
  if (kind == TransitionKind::Pag) {
    return {{{kPagDissolve}, Resource::Kind::Pag, "transitions/dissolve.pag",
             PagMetadata{.image_slots = {{"outgoing", 1}, {"incoming", 0}},
                         .transition_slots = std::array<std::string, 2>{"outgoing", "incoming"}}}};
  }
  if (kind != TransitionKind::Mask) return {};

  std::vector<Resource> resources{{{kMaskWipe}, Resource::Kind::MaskSequence}};
  for (std::size_t index = 0; index < kWipeFrames.size(); ++index) {
    auto key = WipeFrameKey(index);
    resources.front().sequence.frames.push_back({{key}});
    resources.push_back({{std::move(key)}, Resource::Kind::File,
                         "transitions/wipe/wipe-" + std::to_string(index) + ".png"});
  }
  return resources;
}

void AddFaceModels(SceneTemplate& package) {
  if (std::ranges::none_of(package.models, [](const auto& model) { return model.kind == NcnnModelKind::YuNetFace; })) {
    if (!HasResource(package, "yunet/param")) AddFile(package, "yunet/param", "assets/yunet.param");
    if (!HasResource(package, "yunet/weights")) AddFile(package, "yunet/weights", "assets/yunet.bin");
    if (!HasResource(package, "yunet/license")) AddFile(package, "yunet/license", "assets/yunet_license.txt");
    package.models.push_back({{"yunet-face"}, NcnnModelKind::YuNetFace, {"yunet/param"}, {"yunet/weights"}});
  }
  if (std::ranges::none_of(package.models, [](const auto& model) { return model.kind == NcnnModelKind::MediaPipeFaceMesh; })) {
    if (!HasResource(package, "face-mesh/param")) AddFile(package, "face-mesh/param", "assets/face_mesh.param");
    if (!HasResource(package, "face-mesh/weights")) AddFile(package, "face-mesh/weights", "assets/face_mesh.bin");
    if (!HasResource(package, "face-mesh/license")) AddFile(package, "face-mesh/license", "assets/face_mesh_license.txt");
    package.models.push_back({{"face-mesh"}, NcnnModelKind::MediaPipeFaceMesh, {"face-mesh/param"}, {"face-mesh/weights"}});
  }
}

void AddPagEntity(SceneTemplate& package, std::string key, bool sticker) {
  auto& scene = package.scene;
  scene.AddEntity(key);
  scene.SetEntityLabel(key, sticker ? "PAG 贴纸" : "PAG 文字");
  AddOverlayResources(package, sticker);
  if (!HasResource(package, "pag-license")) AddFile(package, "pag-license", "assets/libpag-license.txt");
  auto pag = PagOverlay{{sticker ? "spark" : "point-text"}};
  if (!sticker) pag.replacements.texts.push_back({kTextSlot, package.name});
  scene.Assign(key, std::move(pag));
  scene.Assign(key, sticker ? OverlayRole::Sticker : OverlayRole::Text);
  scene.Assign(key, avkit::Transform2D{.translation = sticker ? Point{.685F, .245F} : Point{.175F, .685F},
                                      .scale = sticker ? Size{.15F, .15F} : Size{.65F, .23F}});
}

Document MakeExample(TemplateKind kind) {
  auto package = std::make_shared<SceneTemplate>();
  auto& scene = package->scene;
  const bool live = kind == TemplateKind::Camera;
  package->reference = {live ? "stage-scene" : "beat-cut"};
  package->name = live ? "舞台现场" : "卡点快剪";
  package->cover = ResourceRef{"cover"};
  AddFile(*package, "cover", "cover.jpg");
  scene.canvas_size = live ? PixelSize{720, 1280} : PixelSize{640, 360};
  if (live) {
    AddFaceModels(*package);
    scene.AddEntity("subject");
    scene.SetEntityLabel("subject", "相机主体");
    scene.Assign("subject", FaceBeauty{.smoothing = .25F});
    scene.Assign("subject", VoiceEffect::Robot);
    package->media_slots.push_back({"主体视频", {"subject"}, TrackKind::Video, {}, true});
    AddPagEntity(*package, "spark", true);
    scene.SetEntityLabel("spark", "星光贴纸");
  } else {
    scene.AddEntity("main-track");
    scene.SetEntityLabel("main-track", "主视频轨");
    scene.Assign("main-track", TrackKind::Video);
    for (const auto& [key, label, slot, beats] : {
        std::tuple{"opening", "开场镜头", "开场", 4U},
        std::tuple{"accent", "节奏切点", "节奏切点", 2U},
        std::tuple{"ending", "收尾镜头", "收尾", 4U}}) {
      scene.AddEntity(key, "main-track");
      scene.SetEntityLabel(key, label);
      scene.Assign(key, BeatLength{beats, true});
      if (beats == 2) scene.Assign(key, BeatMotion{});
      package->media_slots.push_back({slot, {key}, TrackKind::Video});
    }
    scene.AddEntity("soundtrack");
    scene.SetEntityLabel("soundtrack", "配乐轨");
    scene.Assign("soundtrack", TrackKind::Audio);
    scene.AddEntity("music", "soundtrack");
    scene.SetEntityLabel("music", "内置节奏");
    AddFile(*package, kSoundtrack.key, "assets/beat_cut.m4a");
    MusicBeats beats{kSoundtrack, 1, {}};
    for (std::int64_t index = 0; index < 18; ++index) beats.times.push_back({index, 2});
    package->beat_cut = BeatCut{"bgm", std::move(beats)};
    package->media_slots.push_back({"bgm", {"music"}, TrackKind::Audio, kSoundtrack});
  }
  return {std::move(package)};
}

namespace {

const SceneTemplate::Resource* ReplacedSoundtrack(const SceneTemplate& manifest, const Document& document) {
  const auto& beat_cut = manifest.beat_cut;
  if (!beat_cut || beat_cut->preset) return nullptr;
  const auto slot = std::ranges::find(manifest.media_slots, beat_cut->music_slot, &SceneTemplate::MediaSlot::name);
  if (slot == manifest.media_slots.end() || !slot->default_resource) return nullptr;
  if (std::ranges::find(document.resource_files, slot->default_resource->key,
      &decltype(document.resource_files)::value_type::first) == document.resource_files.end()) return nullptr;
  const auto resource = std::ranges::find(manifest.resources, *slot->default_resource, &SceneTemplate::Resource::reference);
  return resource == manifest.resources.end() ? nullptr : &*resource;
}

MusicBeats AnalyzeSoundtrack(File file, PixelSize canvas, ResourceRef resource, std::size_t shot_count) {
  auto audio = InspectTimelineAudio(file);
  const auto track = audio.tracks.front().id;
  Project project(canvas);
  ResourceRef input;
  const auto revision = project.Edit([&](ProjectEdit& edit) { input = edit.Import(std::move(audio)); });
  AssetAnalyzer analyzer;
  auto markers = analyzer.AnalyzeBeats(*revision, input, track);
  if (markers.size() <= shot_count) throw std::invalid_argument("替换配乐的有效拍点不足");
  return {std::move(resource), track, std::move(markers)};
}

} // namespace

Task<File> MakeOutputDirectory(File root, std::string prefix) {
  const File directory(root, SafeName(std::move(prefix)) + "-" + UniqueSuffix());
  if (!co_await directory.CreateDirectoriesAsync()) throw std::runtime_error("无法创建工作目录");
  co_return directory;
}

Task<StagedPackage> StagePackage(Document document, const Resources& resources, File cache) {
  if (auto issue = Validate(document); !issue.empty()) throw std::invalid_argument(issue);
  auto manifest = document.Template();
  (void)manifest.ToJson();
  const auto output = co_await MakeOutputDirectory(cache, "designer-package");
  std::exception_ptr failure;
  try {
    for (const auto& entry : manifest.resources) {
      if (entry.kind == SceneTemplate::Resource::Kind::MaskSequence) continue;
      const auto file = output.Resolve(entry.path);
      if (const auto parent = file.Parent(); !parent || !co_await parent->CreateDirectoriesAsync())
        throw std::runtime_error("无法创建模板资源目录");
      const auto replacement = std::ranges::find(document.resource_files, entry.reference.key, &decltype(document.resource_files)::value_type::first);
      bool copied{};
      if (replacement != document.resource_files.end()) copied = co_await File(replacement->second).CopyToAsync(file);
      else if (entry.reference.key == "cover") {
        const auto image = resources.GetImage(SampleImage(document.IsCamera() ? 2 : 1));
        copied = co_await image.SaveAsync(file);
      } else {
        auto bytes = resources.GetRawResource(BundledFile(entry.reference.key)).ReadBytes();
        copied = co_await file.WriteBytesAsync(std::move(bytes));
      }
      if (!copied) throw std::runtime_error("无法复制模板资源 " + entry.reference.key);
    }
    if (const auto* soundtrack = ReplacedSoundtrack(manifest, document)) {
      manifest.beat_cut->preset = co_await RunWorker(AnalyzeSoundtrack, output.Resolve(soundtrack->path),
          manifest.scene.canvas_size, soundtrack->reference,
          static_cast<std::size_t>(std::ranges::count_if(manifest.media_slots,
              [](const auto& slot) { return slot.kind == TrackKind::Video; })));
    }
    auto inputs = manifest.Register(output);
    if (!co_await File(output, "template.json").WriteStringAsync(manifest.ToJson()))
      throw std::runtime_error("无法写入模板清单");
    co_return StagedPackage{std::move(manifest), output, std::move(inputs), std::move(document.package_entries)};
  } catch (...) { failure = std::current_exception(); }
  (void)co_await output.DeleteRecursivelyAsync();
  std::rethrow_exception(failure);
}

Task<Document> ImportPackage(FileReference source, File data) {
  auto children = co_await source.ListChildrenAsync();
  if (!children.Succeeded()) throw std::runtime_error(children.Error().message);
  const auto& entries = children.Value();
  const auto is_manifest = [](const FileReference& entry) { return entry.Name() == "template.json"; };
  const auto entry = std::ranges::find_if(entries, is_manifest);
  if (std::ranges::count_if(entries, is_manifest) != 1 || entry->Type() != FileType::File || IsLocalLink(*entry))
    throw std::invalid_argument("模板目录需要一个 template.json 文件");
  auto manifest = co_await entry->ReadStringAsync();
  if (!manifest.Succeeded()) throw std::runtime_error(manifest.Error().message);
  Document document{std::make_shared<const SceneTemplate>(SceneTemplate::FromJson(manifest.Value()))};
  const auto& authored = document.Template();
  const auto target = co_await MakeOutputDirectory(std::move(data), "designer-import");
  std::exception_ptr failure;
  try {
    if (!co_await File(target, "template.json").WriteStringAsync(manifest.Value()))
      throw std::runtime_error("无法保存导入的模板清单");
    co_await ImportEntries(entries, target, {}, document);
    (void)authored.Register(target);
  } catch (...) { failure = std::current_exception(); }
  if (failure) {
    (void)co_await target.DeleteRecursivelyAsync();
    std::rethrow_exception(failure);
  }
  co_return document;
}

Task<void> ExportPackage(StagedPackage package, FileReference destination) {
  auto folder = co_await destination.CreateDirectoryAsync(SafeName(package.scene_template.reference.key) + "-" + UniqueSuffix());
  if (!folder.Succeeded()) throw std::runtime_error(folder.Error().message);
  for (const auto& entry : package.scene_template.resources) {
    if (entry.kind == SceneTemplate::Resource::Kind::MaskSequence) continue;
    const auto [parent, name] = Parts(entry.path);
    auto to = co_await DirectoryAt(folder.Value(), parent);
    auto result = co_await to.CopyFileFromAsync(package.root.Resolve(entry.path), name);
    if (!result.Succeeded()) throw std::runtime_error(result.Error().message);
  }
  for (const auto& entry : package.package_entries) {
    if (!IsPackagePath(entry.path)) throw std::invalid_argument("无效的模板路径 · " + entry.path);
    if (entry.local_file.empty()) {
      co_await DirectoryAt(folder.Value(), entry.path);
    } else {
      const auto [parent, name] = Parts(entry.path);
      auto to = co_await DirectoryAt(folder.Value(), parent);
      auto result = co_await to.CopyFileFromAsync(File(entry.local_file), name);
      if (!result.Succeeded()) throw std::runtime_error(result.Error().message);
    }
  }
  auto manifest = co_await folder.Value().CopyFileFromAsync(File(package.root, "template.json"), "template.json");
  if (!manifest.Succeeded()) throw std::runtime_error(manifest.Error().message);
}

Task<File> ImportMediaFile(FileReference source, File root) {
  const auto folder = co_await MakeOutputDirectory(std::move(root), "designer-media");
  const File destination(folder, SafeName(source.Name()));
  if (!co_await source.ImportToAsync(destination)) throw std::runtime_error("无法导入 " + source.Name());
  co_return destination;
}

namespace {

bool FrameNameLess(std::string_view a, std::string_view b) {
  const auto digit = [](unsigned char character) { return character >= '0' && character <= '9'; };
  const auto original_a = a;
  const auto original_b = b;
  const auto number = [&](std::string_view& value) {
    const auto end = std::ranges::find_if_not(value, digit);
    auto digits = value.substr(0, end - value.begin());
    value.remove_prefix(digits.size());
    digits.remove_prefix(std::min(digits.size(), digits.find_first_not_of('0')));
    return digits;
  };
  while (!a.empty() && !b.empty()) {
    if (digit(a.front()) && digit(b.front())) {
      const auto left = number(a), right = number(b);
      if (left.size() != right.size()) return left.size() < right.size();
      if (left != right) return left < right;
      continue;
    }
    if (a.front() != b.front()) return static_cast<unsigned char>(a.front()) < static_cast<unsigned char>(b.front());
    a.remove_prefix(1);
    b.remove_prefix(1);
  }
  return a.empty() != b.empty() ? a.empty() : original_a < original_b;
}

bool ResourceKeyAvailable(const SceneTemplate& manifest, const ResourceRef& reference) {
  return manifest.reference != reference &&
      std::ranges::none_of(manifest.resources, [&](const auto& entry) { return entry.reference == reference; }) &&
      std::ranges::none_of(manifest.models, [&](const auto& model) { return model.reference == reference; });
}

} // namespace

std::vector<MaskSequenceFrame> SortedMaskFrames(std::vector<FileReference> sources) {
  std::vector<MaskSequenceFrame> frames;
  frames.reserve(sources.size());
  for (auto& source : sources) frames.push_back({source.Name(), {}, std::move(source)});
  std::stable_sort(frames.begin(), frames.end(), [](const auto& a, const auto& b) { return FrameNameLess(a.name, b.name); });
  return frames;
}

Task<Document> SaveMaskSequence(Document document, ResourceRef sequence, bool editing, std::vector<MaskSequenceFrame> frames,
                                File data) {
  using Resource = SceneTemplate::Resource;
  auto manifest = document.Template();
  const auto existing = std::ranges::find(manifest.resources, sequence, &Resource::reference);
  if (frames.empty()) throw std::invalid_argument("请至少添加一帧 PNG");
  if (editing && (existing == manifest.resources.end() || existing->kind != Resource::Kind::MaskSequence))
    throw std::invalid_argument("找不到要编辑的遮罩序列");
  if (!editing && !ResourceKeyAvailable(manifest, sequence)) throw std::invalid_argument("已有同名资源");
  if (sequence.key.empty() || sequence.key.size() > 160 || sequence.key.find('\0') != std::string::npos)
    throw std::invalid_argument("请输入有效的序列名称");
  const auto original = editing ? static_cast<std::size_t>(existing - manifest.resources.begin()) : manifest.resources.size();
  const auto frame_interval = editing ? existing->sequence.frame_interval : media::MediaTimestamp{};

  std::optional<File> imported;
  std::string folder = "mask-frames";
  std::set<std::string> names;
  std::vector<MaskImage> images;
  std::exception_ptr failure;
  try {
    for (const auto& frame : frames) {
      if (!frame.source) {
        images.push_back(frame.image);
        continue;
      }
      if (!imported) {
        imported = co_await MakeOutputDirectory(data, "designer-masks");
        for (std::size_t suffix = 2; !IsPackagePathAvailable(document, folder); ++suffix)
          folder = "mask-frames-" + std::to_string(suffix);
      }
      auto name = SafeName(frame.name);
      const auto dot = name.rfind('.');
      const auto stem = name.substr(0, dot);
      name = stem + ".png";
      const auto folded = [](std::string value) {
        std::ranges::transform(value, value.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        return value;
      };
      for (std::size_t suffix = 2; !names.insert(folded(name)).second; ++suffix)
        name = stem + "-" + std::to_string(suffix) + ".png";
      const File local(*imported, name);
      if (!co_await frame.source->ImportToAsync(local)) throw std::runtime_error("无法导入 " + frame.name);

      ResourceRef key;
      for (std::size_t index = manifest.resources.size() + 1;; ++index) {
        key = {"mask-frame-" + std::to_string(index)};
        if (key != sequence && ResourceKeyAvailable(manifest, key)) break;
      }
      ResourceInputs inputs;
      inputs.RegisterResource(key, local);
      try {
#if defined(__EMSCRIPTEN__) && !defined(__EMSCRIPTEN_PTHREADS__)
        images.push_back(inputs.InspectMaskImage(key));
#else
        images.push_back(co_await RunWorker(&ResourceInputs::InspectMaskImage, std::move(inputs), key));
#endif
      } catch (const std::exception& error) {
        throw std::invalid_argument(frame.name + " · " + error.what());
      }
      manifest.resources.push_back({key, Resource::Kind::File, folder + "/" + name});
      document.resource_files.emplace_back(key.key, local.Path());
    }
    Resource declared{std::move(sequence), Resource::Kind::MaskSequence, {}, {},
                      MaskSequenceData(std::move(images), frame_interval)};
    if (editing) manifest.resources[original] = std::move(declared);
    else manifest.resources.push_back(std::move(declared));
    (void)manifest.ToJson();
    document.scene_template = std::make_shared<const SceneTemplate>(std::move(manifest));
    co_return document;
  } catch (...) { failure = std::current_exception(); }
  if (imported) (void)co_await imported->DeleteRecursivelyAsync();
  std::rethrow_exception(failure);
}

} // namespace designer
