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

struct CropPage {
  huxerui::avkit::ClipId clip;
  std::shared_ptr<const huxerui::avkit::ProjectSnapshot> preview;
  huxerui::Size source_size;
  std::optional<huxerui::avkit::SourceCrop> initial;
  bool still_image{};

  bool operator==(const CropPage&) const = default;
};

struct EditorMonitorViews {
  std::function<huxerui::View(const WorkbenchFrame&, bool current)> preview_controls;
  huxerui::View media;
  huxerui::View inspector;
  std::optional<CropPage> crop;
  huxerui::State<huxerui::avkit::SourceCrop> crop_draft;
  std::function<void(std::optional<huxerui::avkit::SourceCrop>)> commit_crop;
  std::function<void()> cancel_crop;
  std::shared_ptr<const huxerui::avkit::ProjectSnapshot> prepared_preview;
  std::function<bool()> finish_preview_edit;
  const char* back_label{"返回工作台"};
  huxerui::State<std::shared_ptr<huxerui::avkit::TimelinePreviewSession>> strip_preview;
  bool preview_only{};
};

[[huxerui::composable]] huxerui::View WorkbenchCropEditor(const CropPage& page,
    huxerui::State<huxerui::avkit::SourceCrop> draft, EditorTransport transport,
    std::optional<huxerui::avkit::PreviewFrame> frame, const huxerui::avkit::TimelinePreviewStatus& status,
    bool wide, std::shared_ptr<huxerui::avkit::TimelinePreviewSession> preview,
    std::function<void()> toggle_play, std::function<void()> pause,
    std::function<void(std::optional<huxerui::avkit::SourceCrop>)> commit, std::function<void()> cancel);

std::shared_ptr<const StripResult> UseEditorStrip(
    std::shared_ptr<const huxerui::avkit::ProjectSnapshot> project, StripViewport visible,
    std::shared_ptr<huxerui::avkit::TimelinePreviewSession> preview = {});

[[huxerui::composable]] huxerui::View EditorMonitor(WorkbenchContext context,
    std::shared_ptr<const huxerui::avkit::ProjectSnapshot> project, EditorTransport transport, bool wide,
    std::function<void()> back, std::function<void()> project_menu, EditorMonitorViews views,
    huxerui::State<std::optional<WorkbenchFrame>> presented,
    std::function<std::optional<WorkbenchDrag>()> preview_drag);

} // namespace avkit_preview
