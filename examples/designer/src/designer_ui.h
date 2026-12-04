#pragma once

#include <huxerui/huxerui.h>
#include <huxerui/avkit/timeline.h>
#include <huxerui/media_player.h>

#include "designer_model.h"

namespace designer {

enum class DialogPage {
  None, NewTemplate, AddComponent, EditComponent, LinkTransition, AddTransition, EditTransition,
  EditScript, EditProgram, FollowPerson, EditResourcePath, EditPagTransitionSlots, AddMaskSequence, EditMaskSequence, DeleteEntity, LeaveTemplate, Publish
};
enum class Tone { Quiet, Surface, Primary, Selected };

struct TrialPreview {
  std::shared_ptr<const huxerui::avkit::ProjectSnapshot> revision;
  std::shared_ptr<huxerui::avkit::TimelinePreviewSession> player;
  std::optional<huxerui::avkit::PreviewFrame> frame;
  std::optional<huxerui::File> recording;
  std::optional<huxerui::File> camera_input;
  std::optional<huxerui::File> output;
  std::shared_ptr<const huxerui::File> staging;
  std::vector<double> markers;
  std::vector<std::pair<double, float>> waveform;
  std::string issue;
  std::uint64_t request{};
  bool preparing{}, exporting{};
};

struct Context {
  huxerui::State<Studio> studio;
  huxerui::State<DialogPage> dialog;
  huxerui::ThemeSpec theme;
  bool compact{};
  huxerui::State<TrialPreview> preview;
  huxerui::TaskScope tasks;
  std::shared_ptr<huxerui::Resources> resources;
  std::shared_ptr<huxerui::FilePicker> picker;
  huxerui::AppDirectories directories;
  huxerui::media::MediaPlayer file_player;
};

huxerui::View DesignerRoot();
huxerui::View Label(std::string text, const Context& context, float size = 13.0F, bool muted = false,
                    bool strong = false);
huxerui::View Icon(huxerui::ImageResource icon, const Context& context, float size = 15.0F, bool muted = true);
huxerui::View Action(const Context& context, std::string label, std::function<void()> invoke,
                     Tone tone = Tone::Quiet, bool enabled = true, std::optional<huxerui::ImageResource> icon = {},
                     bool icon_only = false);
huxerui::ImageResource SampleImage(int asset);
void SelectObject(const Context& context, std::string key);
void CloseTrial(const Context& context);
void PrepareTrial(const Context& context, std::optional<huxerui::File> recording = {},
                  std::optional<huxerui::File> camera_input = {});
void PickTrialCameraInput(const Context& context);
void PickTrialMedia(const Context& context, std::string entity, bool audio);
void PickResourceFile(const Context& context, std::string key);
void PickScriptFile(const Context& context);
void PickEffectResource(const Context& context, huxerui::avkit::SceneTemplate::Resource::Kind kind);
void OpenProgramEditor(const Context& context, std::string key = {});
void OpenScriptEditor(const Context& context, std::string key = {});
void ReturnFromScriptEditor(const Context& context);
Assembly DisplayAssembly(const Context& context, const Studio& studio);
void SeekTrial(const Context& context, double seconds);
void ExportTrial(const Context& context);

[[huxerui::composable]] huxerui::View InputsPane(Context context, const Studio& studio);
[[huxerui::composable]] huxerui::View InspectorPane(Context context, const Studio& studio, const Assembly& assembly);
[[huxerui::composable]] huxerui::View DesignerDialog(Context context, const Studio& studio, DialogPage page);
[[huxerui::composable]] huxerui::View ComponentEditorDialog(Context context, const Studio& studio);
[[huxerui::composable]] huxerui::View ScriptEditorDialog(Context context, const Studio& studio);
[[huxerui::composable]] huxerui::View ProgramEditorDialog(Context context, const Studio& studio);
[[huxerui::composable]] huxerui::View Viewer(Context context, const Studio& studio, const Assembly& assembly);
[[huxerui::composable]] huxerui::View Timeline(Context context, const Studio& studio, const Assembly& assembly);
[[huxerui::composable]] huxerui::View LiveViewer(Context context, const Studio& studio);
std::vector<double> MotionKeyTimes(const Context& context, const Studio& studio, const Assembly& assembly);
[[huxerui::composable]] huxerui::View MotionControls(Context context, const Studio& studio, const Assembly& assembly);
[[huxerui::composable]] huxerui::View MotionCanvas(Context context, const Studio& studio, const Assembly& assembly,
                                                  huxerui::View picture);
[[huxerui::composable]] huxerui::View FollowPersonDialog(Context context, const Studio& studio);
void InstallCapture(huxerui::ApplicationContext& context);

} // namespace designer
