#include "designer_ui.h"

namespace designer {

void InstallCapture(huxerui::ApplicationContext&) {}

[[huxerui::composable]]
huxerui::View LiveViewer(Context context, const Studio&) {
  using namespace huxerui;
  return Column {
    Label("当前设备未提供相机合成接口", context, 13.0F, true),
    Action(context, "用视频试运行", [context] { PickTrialCameraInput(context); }, Tone::Surface, context.picker->CanOpenFiles()),
  }.With(Spacing(8.0F), MainAlign(MainAxisAlignment::Center), CrossAlign(CrossAxisAlignment::Center));
}

} // namespace designer
