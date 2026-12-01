#pragma once

#include <huxerui/avkit/project.h>

namespace huxerui::avkit::detail {

/// Validates the authored data and returns its greatest object identifier, or zero for an empty project.
std::uint64_t ValidateProject(const ProjectSnapshot& snapshot);
const AssetSource& FindAsset(const ProjectSnapshot& snapshot, const ResourceRef& reference);
const AssetTrack& FindSourceTrack(const AssetSource& asset, std::uint32_t id);

} // namespace huxerui::avkit::detail
