#pragma once

#include <memory>

#include <entityx/entityx.h>

#include "ecs/scene_events.h"

namespace huxerui::avkit::detail {

/// @brief Resolves face-relative GPU parameters for the visible sources with beauty enabled.
class FaceBeautySystem final : public entityx::System<FaceBeautySystem>, public entityx::Receiver<FaceBeautySystem> {
public:
  FaceBeautySystem();

  ~FaceBeautySystem() override;

  void configure(entityx::EntityManager& entities, entityx::EventManager& events) override;

  void update(entityx::EntityManager& entities, entityx::EventManager& events, entityx::TimeDelta delta) override;

  void receive(const VideoSourceInvalidatedEvent& event);

private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
};

} // namespace huxerui::avkit::detail
