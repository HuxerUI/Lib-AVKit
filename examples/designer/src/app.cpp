#include "designer_ui.h"

#include <huxerui/avkit.h>

using namespace huxerui;

View App() {
  return designer::DesignerRoot();
}

const Application application{App, {
    .window = {.title = "AVKit Designer", .initial_size = {1100.0F, 810.0F},
               .minimum_size = Size{700.0F, 540.0F}, .chrome_mode = WindowChromeMode::Custom,
               .title_bar_height = 56.0F,
               .keyboard_avoidance = KeyboardAvoidance::Overlay},
    .viewport_breakpoints = {.medium_width = 550.0F, .expanded_width = 840.0F},
    .show_debug_overlay = false,
    .application_hooks = {huxerui::avkit::Install, huxerui::media::Install, designer::InstallCapture},
}};
