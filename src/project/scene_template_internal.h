#pragma once

#include <huxerui/avkit/template.h>

namespace huxerui::avkit::detail {

struct CaptureTemplate {
  std::string subject_name;
  FaceBeauty beauty;
  std::optional<VoiceEffect> voice;
  Overlays overlays;
};

CaptureTemplate ResolveCaptureTemplate(const ResourceInputs& resources, const SceneTemplate& source,
                                       const TemplateInputs& inputs);

/// @brief Validates the persistable PAG subtree and the tracks and trims of its bound media.
/// @param project Snapshot whose catalog supplies the composition's dependencies.
/// @param composition Bound PAG subtree belonging to a visual clip.
void ValidateComposition(const ProjectSnapshot& project, const CompositionData& composition);

} // namespace huxerui::avkit::detail
