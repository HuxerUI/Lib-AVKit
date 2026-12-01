#pragma once

#include <entityx/Entity.h>
#include <huxerui/avkit/types.h>

namespace huxerui::avkit::detail {

/// The clip's video sampling position changed or its cursor was retired.
struct VideoSourceInvalidatedEvent {
  entityx::Entity clip;
  bool source_changed{};
};

/// Active transition sample published on the scene's evaluation sequence.
struct TransitionSampleEvent {
  entityx::Entity transition, from, to;
  media::MediaTimestamp at;
  double progress;
};

} // namespace huxerui::avkit::detail
