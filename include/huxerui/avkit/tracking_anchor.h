#pragma once

/// @file
/// @brief Landmark observations, tracked identities, and authored spatial anchors.

#include <cstdint>
#include <optional>
#include <string>

#include <huxerui/geometry.h>

namespace huxerui::avkit::analysis {

/// @brief Landmark sets, with left and right from the subject's perspective.
/// Values are persisted in project documents.
enum class TrackedPart { Face = 0, LeftHand = 1, RightHand = 2, Body = 3 };

/// @brief One named observation in normalized oriented source coordinates.
struct Landmark {
  std::string name; ///< Semantic name, such as right_eye or wrist.
  Point position; ///< Position within the oriented visible image, with a top-left origin.
  std::optional<float> confidence; ///< Score in [0, 1] when supplied by the model.
};

/// @brief Runtime identity scoped to one source and analysis generation.
struct PersonTrackId {
  std::uint64_t value; ///< Associated subject identifier within the analysis run.

  bool operator==(const PersonTrackId&) const = default;
};

/// @brief Binds a sticker to semantic landmarks on the selected person.
struct TrackingAnchor {
  /// Detection landmark set used for both points.
  TrackedPart part;
  /// Origin landmark. If axis_point is present, the vector to it gives the direction and pixel scale.
  std::string point;
  /// Optional second landmark within the same part and person.
  std::optional<std::string> axis_point;

  bool operator==(const TrackingAnchor&) const = default;
};

} // namespace huxerui::avkit::analysis
