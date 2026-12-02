#pragma once

#include <vector>

#include <huxerui/avkit/file_movie.h>

namespace huxerui::avkit::detail {

/// @brief Decodes an audio track and extracts its local rhythmic attacks.
/// @param source Inspected audio track and original presentation interval.
/// @param policy Decoder policy for the independent audio cursor.
/// @param stop Cancels decoding or onset analysis.
std::vector<media::MediaTimestamp> AnalyzeBeats(const MovieAsset& source, CodecPolicy policy, std::stop_token stop);

} // namespace huxerui::avkit::detail
