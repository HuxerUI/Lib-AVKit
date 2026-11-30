#pragma once

#include "workbench.h"
#include "timeline_strip.h"
#include <huxerui/avkit/timeline.h>

namespace avkit_preview {

struct CanvasGuides {
  std::optional<float> x, y;
  bool rotating{}, angle_snapped{};

  bool operator==(const CanvasGuides&) const = default;
};

struct WorkbenchDrag {
  /// Stable project target for this gesture.
  huxerui::avkit::EditTarget target;
  /// Transform delta in normalized project canvas coordinates.
  huxerui::avkit::Affine2D delta;
  /// Alignment feedback for the same drag position.
  CanvasGuides guides;

  bool operator==(const WorkbenchDrag&) const = default;
};

struct WorkbenchFrame {
  huxerui::avkit::PreviewFrame preview;
  /// Transient edit sampled into this frame, if the user is dragging an overlay.
  std::optional<WorkbenchDrag> drag;

  bool operator==(const WorkbenchFrame& other) const {
    return preview.texture == other.preview.texture && preview.sequence == other.preview.sequence;
  }
};


bool HasWorkbenchMedia();

huxerui::avkit::AssetSource ReadWorkbenchVisual(const huxerui::File& file);


huxerui::avkit::AssetSource ReadWorkbenchMusic(const huxerui::File& file);

huxerui::View WorkbenchVideoPicture(std::shared_ptr<huxerui::ExternalTexture> texture);

std::function<void()> ObserveWorkbenchMagnification(
    huxerui::WindowHandle window, std::function<bool(huxerui::Point, double)> magnify);
struct EditorTransport {
  huxerui::State<double> position;
  huxerui::State<std::optional<double>> seek;
  huxerui::State<bool> scrubbing;
};

struct EditorMonitorViews {
  std::function<huxerui::View(const WorkbenchFrame&, bool current)> preview_controls;
  huxerui::View media;
  huxerui::View inspector;
};

std::shared_ptr<const StripResult> UseEditorStrip(
    std::shared_ptr<const huxerui::avkit::ProjectSnapshot> project, StripViewport visible);

[[huxerui::composable]] huxerui::View EditorMonitor(WorkbenchContext context,
    std::shared_ptr<const huxerui::avkit::ProjectSnapshot> project, EditorTransport transport, bool wide,
    std::function<void()> back, std::function<void()> project_menu, EditorMonitorViews views,
    huxerui::State<std::optional<WorkbenchFrame>> presented,
    std::function<std::optional<WorkbenchDrag>()> preview_drag);

} // namespace avkit_preview
