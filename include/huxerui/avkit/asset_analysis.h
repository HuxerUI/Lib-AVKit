#pragma once

/// @file
/// @brief Offline analysis of imported media and generation of editable person-follow motion.

#include <cstdint>
#include <memory>
#include <stop_token>
#include <vector>

#include <huxerui/avkit/codec.h>
#include <huxerui/avkit/component.h>

namespace huxerui::avkit {

struct ProjectSnapshot;

/// @brief One person's observations on a single picture. An empty set means that part was unavailable.
struct PersonLandmarks {
  /// Identity scoped to one LandmarkTrack.
  analysis::PersonTrackId person;
  /// Named observations in normalized oriented source coordinates, before mirroring or clip crop.
  std::vector<analysis::Landmark> body, face, left_hand, right_hand;
};

/// @brief Observations from one decoded picture, with its analyzed presentation interval.
struct LandmarkFrame {
  /// Original PTS of the observed picture, including pictures that start before the requested trim.
  media::MediaTimestamp pts;
  /// Half-open intersection of this picture's presentation interval and the requested source range.
  TimeRange source_range;
  /// People observed on this picture. Empty means no usable detections.
  std::vector<PersonLandmarks> people;
};

/// @brief Read-only analysis returned by AssetAnalyzer. Frames are stored in increasing source PTS order.
struct LandmarkTrack {
  ResourceRef asset; ///< Imported resource supplying the pictures.
  std::uint32_t track; ///< Video track identifier in that resource.
  TimeRange source_range; ///< Requested half-open interval on the source clock.
  Size display_size; ///< Visible source extent after applying orientation and pixel aspect ratio.
  std::vector<LandmarkFrame> frames;

  /// @brief Finds the picture covering a position on the source clock.
  /// @param source_time Requested position before any timeline time mapping.
  /// @return Borrowed frame, or null outside the analyzed interval or in a presentation gap.
  const LandmarkFrame* Sample(media::MediaTimestamp source_time) const;
};

/// @brief Selects an imported video interval and landmark sets to analyze.
struct LandmarkRequest {
  ResourceRef asset; ///< Imported resource in the supplied project snapshot.
  std::uint32_t track; ///< Video track identifier within that resource.
  TimeRange source_range; ///< Half-open source interval contained in the track's presentation range.
  /// Request Body with Face for multi-person face observations. Hand detection uses body regions.
  std::vector<analysis::TrackedPart> parts{analysis::TrackedPart::Body};
};

/// @brief Analyzes imported media on the caller's worker sequence, with independent decode cursors.
/// Each instance caches a bounded number of completed analyses.
class AssetAnalyzer {
public:
  /// @param policy Codec policy for audio analysis. Landmark inference uses software-decoded SDR I420 pictures.
  explicit AssetAnalyzer(CodecPolicy policy = CodecPolicy::Auto);

  ~AssetAnalyzer();

  AssetAnalyzer(const AssetAnalyzer&) = delete;
  AssetAnalyzer& operator=(const AssetAnalyzer&) = delete;

  /// @brief Produces source-time point tracks in presentation order, independently of clip placement.
  /// @param project Immutable revision supplying the imported source and configured ncnn models.
  /// @param request Video track, source interval, and landmark sets to observe.
  /// @param stop Cancels decoding or inference and discards partial work.
  /// @return Shared immutable track, reusable across consumers and edits that keep the same source and model inputs.
  /// @throws std::invalid_argument If the resource, track, interval, or requested parts are invalid.
  /// @throws std::runtime_error If model inputs are missing or the media cannot be analyzed.
  std::shared_ptr<const LandmarkTrack> AnalyzeLandmarks(const ProjectSnapshot& project, const LandmarkRequest& request,
                                                        std::stop_token stop = {});

  /// @brief Finds rhythmic attacks on the selected audio track.
  /// @param project Immutable revision containing the source.
  /// @param asset Imported audio resource.
  /// @param track Audio track identifier within that resource.
  /// @param stop Cancels decoding or analysis and discards partial work.
  /// @return Ascending source timestamps. Insufficient rhythmic evidence produces no markers.
  std::vector<media::MediaTimestamp> AnalyzeBeats(const ProjectSnapshot& project, const ResourceRef& asset,
                                                  std::uint32_t track, std::stop_token stop = {});

private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
};

/// @brief Selects a body from a landmark track and controls the generated framing.
struct PersonMotionOptions {
  media::MediaTimestamp at; ///< Selection timestamp on the project clock, inside the clip.
  Point subject; ///< Point on the intended subject in normalized oriented source coordinates.
  Point framing{0.5F, 0.5F}; ///< Desired torso position in normalized canvas coordinates.
  float zoom{1.25F}; ///< Requested magnification in [1, 8]. Canvas coverage may enlarge it further.
};

/// @brief Builds editable motion from an existing observation track without decoding or running inference.
/// @param project Immutable revision supplying clip layout, timing, and canvas extent.
/// @param clip Ordinary video clip that references the analyzed asset and track.
/// @param landmarks Body observations covering the clip's source trim, from the same source revision.
/// @param options Person selection and target framing.
/// @param stop Cancels motion generation without changing the project.
/// @return Clip-local animation ready for ProjectEdit::SetTransformAnimation, including on reversed clips.
/// @throws std::invalid_argument If the selection, clip, or supplied observations are incompatible.
TransformAnimation2D BuildPersonMotion(const ProjectSnapshot& project, ClipId clip, const LandmarkTrack& landmarks,
                                       const PersonMotionOptions& options, std::stop_token stop = {});

} // namespace huxerui::avkit
