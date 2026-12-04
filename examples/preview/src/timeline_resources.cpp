#include "workbench_overlay.h"
#include "workbench_project.h"

#include <huxerui/avkit/template.h>

#include <array>
#include <tuple>
#include <utility>

namespace avkit_preview {
namespace {

using namespace huxerui;
using namespace huxerui::avkit;
using namespace huxerui::media;

constexpr MediaTimestamp kClipMaskFrameInterval{5, 48};

} // namespace

std::shared_ptr<const ResourceInputs> LoadWorkbenchResources(const Resources& resources) {
  ResourceInputs catalog;
  const auto add_template = [&](std::string key, PixelSize canvas, std::int64_t seconds, bool inset) {
    SceneTemplate source;
    source.scene.canvas_size = canvas;
    source.placement = inset ? TemplatePlacement::Parallel : TemplatePlacement::Sequence;
    source.scene.AddEntity("main-track");
    source.scene.Assign("main-track", TrackKind::Video);
    source.scene.AddEntity("first", "main-track");
    if (inset) {
      source.scene.AddEntity("inset-track");
      source.scene.Assign("inset-track", TrackKind::Video);
    }
    source.scene.AddEntity("second", inset ? "inset-track" : "main-track");
    const SourceTiming timing{{{}, {seconds, 1}}};
    source.scene.Assign("first", timing);
    source.scene.Assign("second", timing);
    source.scene.Assign("first", AudioMix{});
    if (inset) source.scene.Assign("second", avkit::Transform2D{{0.66F, 0.63F}, {0.30F, 0.30F}});
    else source.scene.Assign("second", AudioMix{});
    source.media_slots = {{"主镜头", {"first"}}, {"第二镜头", {"second"}}};
    catalog.RegisterResource({std::move(key)}, std::move(source));
  };
  add_template("stage-cut", {640, 360}, 6, false);
  add_template("portrait", {360, 640}, 5, false);
  add_template("picture-in-picture", {640, 360}, 6, true);

  SceneTemplate beat_cut;
  beat_cut.scene.canvas_size = {640, 360};
  beat_cut.scene.AddEntity("main-track");
  beat_cut.scene.Assign("main-track", TrackKind::Video);
  for (const auto& [key, label, beats] : {std::tuple{"opening", "开场", 4U},
                                        std::tuple{"accent", "节奏切点", 2U}, std::tuple{"ending", "收尾", 4U}}) {
    beat_cut.scene.AddEntity(key, "main-track");
    beat_cut.scene.Assign(key, BeatLength{beats});
    beat_cut.media_slots.push_back({label, {key}});
  }
  beat_cut.scene.AddEntity("soundtrack");
  beat_cut.scene.Assign("soundtrack", TrackKind::Audio);
  beat_cut.scene.AddEntity("music", "soundtrack");
  const ResourceRef music{"music/beat-cut-v1"};
  beat_cut.media_slots.push_back({"bgm", {"music"}, TrackKind::Audio, music});
  MusicBeats preset{music, 1, {}};
  for (std::int64_t i = 0; i < 18; ++i) preset.times.push_back({i, 2});
  beat_cut.beat_cut = BeatCut{"bgm", std::move(preset)};
  catalog.RegisterResource({"beat-cut"}, std::move(beat_cut));

  const auto raw = [&](RawResource resource) { return resources.GetRawResource(resource); };
  for (const auto& transition : kWorkbenchTransitions)
    catalog.RegisterScript({transition.key}, raw(transition.script));
  const auto add_model = [&](const char* key, NcnnModelKind kind, RawResource parameters, RawResource weights) {
    const ResourceRef param{std::string(key) + "/param"}, bin{std::string(key) + "/weights"};
    catalog.RegisterResource(param, raw(parameters));
    catalog.RegisterResource(bin, raw(weights));
    catalog.ConfigureModel({key}, kind, param, bin);
  };
  add_model("yunet-face", NcnnModelKind::YuNetFace, app::raw::beauty_yunet_param, app::raw::beauty_yunet_bin);
  add_model("face-mesh", NcnnModelKind::MediaPipeFaceMesh, app::raw::beauty_face_mesh_param, app::raw::beauty_face_mesh_bin);
  for (const auto& sticker : kWorkbenchStickers) {
    catalog.RegisterResource({sticker.key}, raw(sticker.pag), PagMetadata{});
  }
  const ResourceRef font{"preview-sans"};
  catalog.RegisterResource(font, raw(app::raw::stickers_preview_sans_ttf));
  catalog.RegisterResource(kPreviewPointTextResource, raw(app::raw::stickers_point_text_pag), PagMetadata{
      .text_slots = {{kPreviewPointTextSlot, 0}}, .fit_text_to_canvas = true});
  catalog.RegisterResource({"pag-editable"}, raw(app::raw::stickers_editable_pag), PagMetadata{
      .text_slots = {{"title", 0}}, .image_slots = {{"icon", 0}}, .font = font});
  catalog.RegisterResource({"pag-crossfade"}, raw(app::raw::transitions_crossfade_pag), PagMetadata{
      .image_slots = {{"outgoing", 1}, {"incoming", 0}},
      .transition_slots = std::array<std::string, 2>{"outgoing", "incoming"}});

  SceneTemplate dissolve;
  dissolve.scene.canvas_size = {640, 360};
  dissolve.scene.AddEntity("双镜渐变");
  dissolve.scene.Assign("双镜渐变", PagOverlay{{"pag-crossfade"}});
  dissolve.scene.AddEntity("前景素材", "双镜渐变");
  dissolve.scene.Assign("前景素材", PagInputSlot{"outgoing"});
  dissolve.scene.AddEntity("后景素材", "双镜渐变");
  dissolve.scene.Assign("后景素材", PagInputSlot{"incoming"});
  dissolve.media_slots = {{"前景素材", {"前景素材"}}, {"后景素材", {"后景素材"}}};
  catalog.RegisterResource({"pag-dissolve"}, std::move(dissolve));

  catalog.RegisterResource({"pag-replacement-image"}, raw(app::raw::stickers_replacement_png));

  const ResourceRef window{"static-window"};
  const ResourceRef offset{"static-offset"};
  const ResourceRef corner{"sequence-corner"};
  catalog.RegisterResource(window, raw(app::raw::masks_static_window_png));
  catalog.RegisterResource(offset, raw(app::raw::masks_static_offset_png));
  catalog.RegisterResource(corner, raw(app::raw::masks_sequence_corner_png));
  catalog.RegisterResource({"clip-mask-sequence"}, MaskSequenceData{{{window}, {offset}, {corner}}, kClipMaskFrameInterval});

  const std::array wipe{app::raw::masks_wipe_0_png, app::raw::masks_wipe_1_png, app::raw::masks_wipe_2_png,
                        app::raw::masks_wipe_3_png, app::raw::masks_wipe_4_png, app::raw::masks_wipe_5_png,
                        app::raw::masks_wipe_6_png, app::raw::masks_wipe_7_png};
  MaskSequenceData frames;
  for (std::size_t index = 0; index < wipe.size(); ++index) {
    const ResourceRef reference{"wipe/" + std::to_string(index)};
    catalog.RegisterResource(reference, raw(wipe[index]));
    frames.frames.push_back({reference});
  }
  catalog.RegisterResource({"wipe"}, std::move(frames));

  SceneTemplate stage;
  stage.scene.canvas_size = {640, 360};
  stage.media_slots = {{.name = "主体视频", .entity_keys = {"subject"}, .live = true}};
  stage.scene.AddEntity("subject");
  stage.scene.Assign("subject", FaceBeauty{.smoothing = 0.25F});
  stage.scene.Assign("subject", VoiceEffect::Robot);
  const auto sticker = CaptureSticker(stage.scene.canvas_size);
  stage.scene.AddEntity("spark");
  stage.scene.Assign("spark", sticker.params.transform);
  stage.scene.Assign("spark", sticker.pag);
  catalog.RegisterResource(kStageSceneTemplate, std::move(stage));

  return std::make_shared<const ResourceInputs>(std::move(catalog));
}

} // namespace avkit_preview
