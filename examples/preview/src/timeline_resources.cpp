#include "workbench_overlay.h"
#include "workbench_project.h"

#include <huxerui/avkit/edit_template.h>

#include <array>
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
    ResourceRef reference{std::move(key)};
    const TemplateClip primary{.slot = "主镜头", .source = {{}, {seconds, 1}}, .include_original_audio = true};
    TemplateClip second{.slot = "第二镜头", .source = {{}, {seconds, 1}}, .include_original_audio = !inset};
    EditTemplateRecipe recipe{reference, canvas, {primary.slot, second.slot}};
    recipe.placement = inset ? TemplatePlacement::Parallel : TemplatePlacement::Sequence;
    if (inset) {
      second.destination = {0.66F, 0.63F, 0.30F, 0.30F};
      recipe.tracks = {{TrackKind::Video, {primary}}, {TrackKind::Video, {second}}};
    } else {
      recipe.tracks = {{TrackKind::Video, {primary, second}}};
    }
    catalog.RegisterResource(std::move(reference), std::move(recipe));
  };
  add_template("stage-cut", {640, 360}, 6, false);
  add_template("portrait", {360, 640}, 5, false);
  add_template("picture-in-picture", {640, 360}, 6, true);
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
  return std::make_shared<const ResourceInputs>(std::move(catalog));
}

} // namespace avkit_preview
