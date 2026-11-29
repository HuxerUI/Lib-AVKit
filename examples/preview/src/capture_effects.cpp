#include "capture_effects.h"

#include "workbench_overlay.h"
#include "ecs/project_scene.h"
#include "ecs/system/scene_systems.h"
#include "render/bgfx/backend.h"
#include "render/render_iteration.h"
#include "support/audio_effects.h"
#include "support/media_time.h"

#include <huxerui/avkit/timeline.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <future>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <thread>
#include <utility>

namespace avkit_preview {
namespace {

using namespace huxerui;
using namespace huxerui::avkit;
using namespace huxerui::avkit::render;
namespace scene_detail = huxerui::avkit::detail;
namespace render_detail = huxerui::avkit::render::detail;
using FrameResult = camera::CameraResult<camera::PreviewOutput>;

media::VideoRotation CameraRotation(camera::PreviewRotation rotation) {
  switch (rotation) {
    case camera::PreviewRotation::R0: return media::VideoRotation::None;
    case camera::PreviewRotation::R90: return media::VideoRotation::Clockwise90;
    case camera::PreviewRotation::R180: return media::VideoRotation::Clockwise180;
    case camera::PreviewRotation::R270: return media::VideoRotation::Clockwise270;
  }
  throw std::invalid_argument("Unknown camera rotation");
}

class CaptureFrameProcessor {
public:
  CaptureFrameProcessor(PixelSize size, std::shared_ptr<const ResourceCatalog> resources,
                        std::shared_ptr<const std::atomic_bool> sticker)
      : target_{size, PixelFormat::Rgba8Unorm}, resources_(std::move(resources)), sticker_(std::move(sticker)),
        worker_([this](std::stop_token stop) { Run(stop); }) {}

  FrameResult Process(const camera::PreviewOutput& input, std::chrono::nanoseconds time) {
    std::future<FrameResult> result;
    {
      const std::lock_guard lock(mutex_);
      pending_.emplace(Request{input, time});
      result = pending_->result.get_future();
    }
    pending_frame_.notify_one();
    // Camera retains the source until the callback returns. Keep bgfx on its own sequence.
    return result.get();
  }

private:
  struct Request {
    camera::PreviewOutput input;
    std::chrono::nanoseconds time;
    std::promise<FrameResult> result;
  };

  void Run(std::stop_token stop) {
    render_detail::RunRenderIteration([&] {
      std::unique_ptr<TimelineRenderer> renderer;
      std::unique_ptr<PreviewTexture> output;
      std::optional<avkit::RenderScene> scene;
      entityx::Entity camera_layer, sticker_layer;
      std::optional<std::chrono::nanoseconds> origin;
      std::optional<media::MediaTimestamp> previous;
      while (render_detail::RunRenderIteration([&] {
        std::optional<Request> request;
        {
          std::unique_lock lock(mutex_);
          if (!pending_frame_.wait(lock, stop, [&] { return pending_.has_value(); })) return false;
          request = std::exchange(pending_, std::nullopt);
        }
        try {
          if (!renderer) {
            renderer = TimelineRenderer::Open(target_, stop);
            if (!renderer) {
              request->result.set_value(FrameResult::Success(request->input));
              return false;
            }
            output = render_detail::OpenCameraFrameTexture(target_.size);
            scene.emplace(resources_);
            scene_detail::InstallCaptureSystems(*scene);
            camera_layer = scene->Entities().create();
            camera_layer.assign<LayerStyle>(0, Blend::Replace);
            sticker_layer = scene->Entities().create();
            scene_detail::ProjectOverlay(sticker_layer, CaptureSticker(target_.size), std::nullopt, 1);
          }
          const auto& input = request->input;
          if (!origin || request->time < *origin) {
            origin = request->time;
            previous.reset();
          }
          const media::MediaTimestamp time{(request->time - *origin).count(), 1'000'000'000};
          const auto step = previous && previous->Compare(time) == -1
              ? std::optional{scene_detail::Difference(time, *previous)} : std::nullopt;
          previous = time;
          const bool show_sticker = sticker_->load(std::memory_order_relaxed);
          if (show_sticker && sticker_layer.has_component<HiddenLayer>()) sticker_layer.remove<HiddenLayer>();
          if (!show_sticker && !sticker_layer.has_component<HiddenLayer>()) sticker_layer.assign<HiddenLayer>();
          camera_layer.replace<CameraFrameGeometry>(input.crop, CameraRotation(input.rotation), input.mirrored);
          camera_layer.assign<render::Texture>(renderer->ImportTexture(*input.texture));
          const auto plan = scene->Evaluate({time, target_, step});
          camera_layer.remove<render::Texture>();
          const auto published = renderer->PublishPreview(*output, renderer->Draw({.pts = time, .plan = plan}));
          if (!published.Succeeded()) throw std::runtime_error(published.Error().message);
          request->result.set_value(FrameResult::Success({.texture = output->Texture()}));
          return true;
        } catch (const std::exception& error) {
          request->result.set_value(FrameResult::Failure({camera::CameraErrorCode::CaptureFailed, error.what()}));
          return false;
        }
      })) {}
      if (output) output->Finish();
      return true;
    });
  }

  ImageInfo target_;
  std::shared_ptr<const ResourceCatalog> resources_;
  std::shared_ptr<const std::atomic_bool> sticker_;
  std::mutex mutex_;
  std::condition_variable_any pending_frame_;
  std::optional<Request> pending_;
  std::jthread worker_;
};

class RobotVoiceProcessor final : public audio::PcmProcessor {
public:
  RobotVoiceProcessor(const media::AudioFormat& format, std::shared_ptr<const std::atomic_bool> enabled)
      : rate_(format.sample_rate), channels_(format.ChannelCount()), enabled_(std::move(enabled)) {}

  audio::PcmTiming Timing() const noexcept override { return audio::PcmTiming::CaptureTime; }

  audio::CaptureResult<void> Process(std::span<const std::int16_t> pcm) override {
    if (pcm.empty()) return audio::CaptureResult<void>::Success();
    auto& output = output_.emplace(pcm.begin(), pcm.end());
    if (enabled_->load(std::memory_order_relaxed)) {
      for (std::size_t index = 0; index < pcm.size(); index += channels_) {
        const auto gain = scene_detail::RobotVoiceGain(samples_ + index / channels_, rate_);
        for (std::size_t channel = 0; channel < channels_; ++channel)
          output[index + channel] = static_cast<std::int16_t>(
              std::clamp(std::lround(pcm[index + channel] * gain), -32768L, 32767L));
      }
    }
    samples_ += pcm.size() / channels_;
    return audio::CaptureResult<void>::Success();
  }

  audio::CaptureResult<std::optional<audio::PcmBlock>> TryRead() override {
    return audio::CaptureResult<std::optional<audio::PcmBlock>>::Success(std::exchange(output_, std::nullopt));
  }

  audio::CaptureResult<void> Finish() override { return audio::CaptureResult<void>::Success(); }

private:
  std::uint32_t rate_, channels_;
  std::shared_ptr<const std::atomic_bool> enabled_;
  std::optional<audio::PcmBlock> output_;
  std::int64_t samples_{};
};

} // namespace

CaptureEffects::CaptureEffects(PixelSize size, std::shared_ptr<const ResourceCatalog> resources, bool sticker, bool robot)
    : sticker_(std::make_shared<std::atomic_bool>(sticker)), robot_(std::make_shared<std::atomic_bool>(robot)),
      video_(std::make_shared<const camera::FrameProcessorFactory>(
          [size, resources = std::move(resources), enabled = sticker_](std::uint32_t, std::uint32_t) {
            auto processor = std::make_shared<CaptureFrameProcessor>(size, resources, enabled);
            return [processor](const camera::PreviewOutput& input, std::chrono::nanoseconds time) {
              return processor->Process(input, time);
            };
          })),
      audio_(std::make_shared<const audio::PcmProcessorFactory>([enabled = robot_](const media::AudioFormat& format) {
        return std::make_unique<RobotVoiceProcessor>(format, enabled);
      })) {}

void CaptureEffects::SetEnabled(bool sticker, bool robot) const {
  sticker_->store(sticker, std::memory_order_relaxed);
  robot_->store(robot, std::memory_order_relaxed);
}

} // namespace avkit_preview
