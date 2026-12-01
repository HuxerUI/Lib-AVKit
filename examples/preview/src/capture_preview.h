#pragma once

#include <functional>

#include <huxerui/file.h>
#include <huxerui/view.h>

namespace huxerui { class ApplicationContext; }

namespace avkit_preview {

struct WorkbenchContext;

void InstallPreviewCapture(huxerui::ApplicationContext& context);

[[huxerui::composable]] huxerui::View WorkbenchCapture(WorkbenchContext context, huxerui::State<bool> occupied,
    std::function<void()> back, std::function<void(huxerui::File)> add_movie, std::function<void()> import_movie);

} // namespace avkit_preview
