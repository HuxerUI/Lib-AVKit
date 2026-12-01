#pragma once

namespace huxerui::avkit::render::detail {

/// Mean probe difference above which geometry from an older picture is no longer usable.
inline constexpr float kFaceReferenceCutThreshold = 0.125F;
inline constexpr float kFaceReferenceChromaWeight = 0.30F;

} // namespace huxerui::avkit::render::detail
