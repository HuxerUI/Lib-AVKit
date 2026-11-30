#pragma once

/// @file
/// @brief File codec selection policy and negotiated frame information.

#include <optional>

#include <huxerui/media_codec.h>

namespace huxerui::avkit {

/// @brief Implementation reported by a provider for an exact configuration.
enum class CodecImplementation { Hardware, Software, Unknown };

/// @brief Provider selection policy for file sessions.
enum class CodecPolicy {
  Auto,          ///< Prefer platform codecs and fall back to software when applicable.
  SoftwareOnly,  ///< Use FFmpeg software codecs.
};

/// @brief Storage and pixel layout accepted or delivered by a video codec session.
struct VideoFrameContract {
  /// CPU planes or platform-backed frames.
  media::VideoStorage storage;
  /// Exact plane layout or opaque platform format.
  media::VideoPixelFormat layout;

  bool operator==(const VideoFrameContract&) const = default;
};

/// @brief A provider's implementation and, for video, its frame contract.
struct CodecNegotiation {
  /// Hardware, software, or an unknown implementation for this configuration.
  CodecImplementation implementation;
  /// Accepted video encoder input or delivered video decoder output. Empty for audio.
  std::optional<VideoFrameContract> video;
  bool allow_sequence_handoff{}; ///< The open session can be handed to a different sequence between calls.
};

} // namespace huxerui::avkit
