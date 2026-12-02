#include <huxerui/avkit/capture.h>
#include <huxerui/avkit/render.h>

#include "ecs/project_scene.h"
#include "ecs/system/scene_systems.h"
#include "media/timeline_internal.h"
#include "project/scene_template_internal.h"
#include "render/bgfx/backend.h"
#include "render/render_iteration.h"
#include "support/audio_effects.h"
#include "support/face_beauty.h"
#include "support/media_time.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <future>
#include <limits>
#include <mutex>
#include <set>
#include <stdexcept>
#include <thread>
#include <utility>

namespace huxerui::avkit {

namespace {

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

} // namespace

struct CaptureEffects::Impl {
  class FrameProcessor;
  class VoiceProcessor;

  auto VisualSettings() {
    const std::lock_guard lock(mutex);
    return std::pair{overlays, beauty};
  }

  std::mutex mutex;
  std::shared_ptr<const Overlays> overlays = std::make_shared<const Overlays>();
  FaceBeauty beauty;
  std::string subject_name;
  std::atomic<std::optional<VoiceEffect>> voice{};
};

class CaptureEffects::Impl::FrameProcessor {
public:
  FrameProcessor(PixelSize size, const ResourceInputs& resources, std::shared_ptr<Impl> impl)
      : target_{size, render::PixelFormat::Rgba8Unorm}, resources_(resources), impl_(std::move(impl)),
        worker_([this](std::stop_token stop) { Run(stop); }) {}

  FrameResult Process(const camera::PreviewOutput& input, std::chrono::nanoseconds time) {
    std::future<FrameResult> result;
    {
      const std::lock_guard lock(mutex_);
      if (error_) return FrameResult::Failure(*error_);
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
    render::detail::RunRenderIteration([&] {
      std::unique_ptr<render::Compositor> renderer;
      std::unique_ptr<render::PreviewTexture> output;
      std::optional<RenderScene> scene;
      entityx::Entity camera_layer;
      std::vector<entityx::Entity> overlay_layers;
      std::shared_ptr<const Overlays> active_overlays;
      std::optional<std::chrono::nanoseconds> origin;
      std::optional<media::MediaTimestamp> previous;
      while (render::detail::RunRenderIteration([&] {
        std::optional<Request> request;
        {
          std::unique_lock lock(mutex_);
          if (!pending_frame_.wait(lock, stop, [&] { return pending_.has_value(); })) return false;
          request = std::exchange(pending_, std::nullopt);
        }
        try {
          if (!renderer) {
            renderer = render::Compositor::Open(target_, stop);
            if (!renderer) throw std::runtime_error("Camera compositor opening was cancelled");
            output = render::detail::OpenCameraFrameTexture(target_.size);
            scene.emplace(resources_);
            scene->Root().assign<detail::SceneRenderDevice>(detail::CompositorAccess::Device(*renderer));
            detail::InstallCaptureSystems(*scene);
            camera_layer = scene->CreateEntity({.name = impl_->subject_name});
            camera_layer.assign<LayerCompositing>(0, render::Blend::Replace);
          }
          auto [overlays, beauty] = impl_->VisualSettings();
          if (active_overlays != overlays) {
            for (auto layer : overlay_layers) scene->Destroy(layer);
            overlay_layers.clear();
            std::int32_t order = 0;
            overlays->ForEach([&](const auto& overlay) {
              auto layer = scene->CreateEntity();
              detail::ProjectOverlay(layer, overlay, ++order);
              overlay_layers.push_back(layer);
            });
            active_overlays = std::move(overlays);
          }
          if (!origin || request->time < *origin) {
            origin = request->time;
            previous.reset();
          }
          const media::MediaTimestamp time{(request->time - *origin).count(), 1'000'000'000};
          const auto step = previous && previous->Compare(time) == -1
              ? std::optional{detail::Difference(time, *previous)} : std::nullopt;
          previous = time;
          const auto& input = request->input;
          if (!input.texture) throw std::invalid_argument("Camera frame has no texture");
          camera_layer.replace<CameraFrameGeometry>(input.crop, CameraRotation(input.rotation), input.mirrored);
          camera_layer.assign<render::Texture>(renderer->ImportTexture(*input.texture));
          camera_layer.replace<FaceBeauty>(beauty);
          const auto plan = scene->Evaluate({time, target_, step}, stop);
          camera_layer.remove<render::Texture>();
          const auto published = renderer->PublishPreview(*output, renderer->Draw(*plan));
          if (!published.Succeeded()) throw std::runtime_error(published.Error().message);
          request->result.set_value(FrameResult::Success({.texture = output->Texture()}));
          return true;
        } catch (const std::exception& failure) {
          const std::lock_guard lock(mutex_);
          error_.emplace(camera::CameraErrorCode::CaptureFailed, failure.what());
          request->result.set_value(FrameResult::Failure(*error_));
          return false;
        }
      })) {}
      if (output) output->Finish();
      return true;
    });
  }

  render::ImageInfo target_;
  ResourceInputs resources_;
  std::shared_ptr<Impl> impl_;
  std::mutex mutex_;
  std::condition_variable_any pending_frame_;
  std::optional<Request> pending_;
  std::optional<camera::CameraError> error_;
  std::jthread worker_;
};

class CaptureEffects::Impl::VoiceProcessor final : public audio::PcmProcessor {
public:
  VoiceProcessor(const media::AudioFormat& format, std::shared_ptr<Impl> impl)
      : rate_(format.sample_rate), channels_(format.ChannelCount()), impl_(std::move(impl)) {}

  audio::PcmTiming Timing() const noexcept override { return audio::PcmTiming::CaptureTime; }

  audio::CaptureResult<void> Process(std::span<const std::int16_t> pcm) override {
    if (pcm.empty()) return audio::CaptureResult<void>::Success();
    auto& output = output_.emplace(pcm.begin(), pcm.end());
    if (impl_->voice.load(std::memory_order_relaxed) == VoiceEffect::Robot) {
      for (std::size_t index = 0; index < pcm.size(); index += channels_) {
        const auto gain = detail::RobotVoiceGain(samples_ + index / channels_, rate_);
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
  std::shared_ptr<Impl> impl_;
  std::optional<audio::PcmBlock> output_;
  std::int64_t samples_{};
};

CaptureEffects::CaptureEffects(PixelSize size, const ResourceInputs& resources)
    : impl_(std::make_shared<Impl>()),
      video_(std::make_shared<const camera::FrameProcessorFactory>(
          [size, resources = resources, impl = impl_](std::uint32_t, std::uint32_t) {
            auto processor = std::make_shared<Impl::FrameProcessor>(size, resources, impl);
            return [processor](const camera::PreviewOutput& input, std::chrono::nanoseconds time) {
              return processor->Process(input, time);
            };
          })),
      audio_(std::make_shared<const audio::PcmProcessorFactory>([impl = impl_](const media::AudioFormat& format) {
        return std::make_unique<Impl::VoiceProcessor>(format, impl);
      })) {
  if (!size.width || !size.height) throw std::invalid_argument("Capture effects need a positive canvas size");
}

CaptureEffects::CaptureEffects(PixelSize size, const ResourceInputs& resources, const SceneTemplate& source,
                               const TemplateInputs& inputs)
    : CaptureEffects(size, resources) {
  auto resolved = detail::ResolveCaptureTemplate(resources, source, inputs);
  impl_->subject_name = std::move(resolved.subject_name);
  SetOverlays(std::move(resolved.overlays));
  SetFaceBeauty(resolved.beauty);
  SetVoiceEffect(resolved.voice);
}

void CaptureEffects::SetOverlays(Overlays overlays) const {
  if (overlays.Size() > std::numeric_limits<std::int32_t>::max())
    throw std::invalid_argument("Too many capture overlays");
  std::set<std::uint64_t> ids;
  overlays.ForEach([&](const auto& overlay) {
    if (!overlay.id.value || !ids.insert(overlay.id.value).second)
      throw std::invalid_argument("Capture overlays need unique, nonzero instance IDs");
    if (overlay.params.anchor || overlay.params.depth)
      throw std::invalid_argument("Capture overlays require canvas placement");
  });
  const std::lock_guard lock(impl_->mutex);
  if (*impl_->overlays != overlays)
    impl_->overlays = std::make_shared<const Overlays>(std::move(overlays));
}

void CaptureEffects::SetVoiceEffect(std::optional<VoiceEffect> effect) const {
  impl_->voice.store(effect, std::memory_order_relaxed);
}

void CaptureEffects::SetFaceBeauty(FaceBeauty beauty) const {
  if (!detail::ValidFaceBeauty(beauty)) throw std::invalid_argument("Invalid capture beauty settings");
  const std::lock_guard lock(impl_->mutex);
  impl_->beauty = beauty;
}

} // namespace huxerui::avkit
