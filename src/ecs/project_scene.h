#pragma once

#include <huxerui/avkit/project.h>
#include <huxerui/avkit/scene.h>

namespace huxerui::avkit::detail {

/// @brief Installs the authored components of a still image overlay.
/// @param layer New entity receiving the overlay components.
/// @param overlay Image source, visibility interval, and placement to project.
/// @param order Draw order within the scene.
void ProjectOverlay(entityx::Entity layer, const ImageOverlayInstance& overlay, std::int32_t order);

/// @brief Installs the authored components of a PAG overlay.
/// @param layer New entity receiving the overlay components.
/// @param overlay PAG source, replacements, visibility interval, and placement to project.
/// @param order Draw order within the scene.
void ProjectOverlay(entityx::Entity layer, const PagOverlayInstance& overlay, std::int32_t order);

/// @brief Projects a validated snapshot into the scene used by the timeline systems.
/// @param scene Destination ECS scene.
/// @param project Revision supplying the clip, overlay, and transition entities.
void ProjectTimeline(RenderScene& scene, const ProjectSnapshot& project);

} // namespace huxerui::avkit::detail
