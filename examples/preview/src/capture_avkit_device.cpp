#include "capture_device.h"

#include "workbench_overlay.h"

#include <huxerui/avkit/capture.h>
#include <huxerui/avkit/template.h>

#include <algorithm>
#include <chrono>
#include <optional>
#include <stdexcept>
#include <utility>
#include <vector>

namespace avkit_preview {
namespace {

using namespace huxerui;
using namespace huxerui::avkit;
using namespace std::chrono_literals;

Task<void> WaitForMicrophone(audio::AudioCaptureSession microphone) {
  const auto deadline = std::chrono::steady_clock::now() + 10s;
  for (;;) {
    const auto status = microphone.Status();
    if (status.error) throw std::runtime_error(status.error->message);
    if (status.state == audio::SessionState::Running && status.format) co_return;
    if (std::chrono::steady_clock::now() >= deadline) throw std::runtime_error("Microphone did not publish its PCM format");
    co_await Delay(40ms);
  }
}

} // namespace

CaptureDevice UseCaptureDevice(State<bool> robot, State<bool> sticker, FaceBeauty beauty) {
  const auto application = UseApplication();
  const auto tasks = UseTaskScope();
  const auto resources = UseService<Resources>();
  const auto canvas = UseState(UseViewportClass() == ViewportClass::Compact ? PixelSize{360, 640} : PixelSize{640, 360}).Get();
  const auto effect_state = UseState(std::shared_ptr<CaptureEffects>{});
  const auto elapsed = UseState(std::chrono::microseconds{});
  const auto camera_active = UseState(false);
  const auto facing = UseState(std::optional<camera::Facing>{});
  const auto can_flip = UseState(false);
  const auto microphone_active = UseState(false);
  const auto startup_error = UseState(std::string{});
  const auto effects = effect_state.Get();

  const auto microphone = audio::UseAudioCapture({.active = microphone_active, .sample_rate = 48'000,
      .channel_layout = media::AudioChannelLayout::Mono, .pcm_processor = effects ? effects->Audio() : nullptr});
  const auto camera = camera::UseCamera({.facing = facing.Get(), .active = bool(effects) && camera_active.Get(),
      .frame_processor_factory = effects ? effects->Video() : nullptr, .preferred_capture_pixel_width = 1280,
      .preferred_capture_pixel_height = 720, .preferred_capture_fps = 30});
  const auto status = camera.Status();

  Lifecycle([=] {
    try {
      const auto catalog = LoadWorkbenchResources(*resources);
      auto stage = SceneTemplate::FromResource(*catalog, kStageSceneTemplate);
      stage.scene.Assign(stage.media_slots.front().entity_keys.front(), beauty);
      auto capture_effects = std::make_shared<CaptureEffects>(canvas, *catalog, stage, TemplateInputs{});
      Overlays overlays;
      if (sticker.Get()) {
        overlays.Add(CaptureSticker(canvas));
      }
      capture_effects->SetOverlays(std::move(overlays));
      capture_effects->SetVoiceEffect(robot.Get() ? std::optional{VoiceEffect::Robot} : std::nullopt);
      effect_state = std::move(capture_effects);
    } catch (const std::exception& error) {
      startup_error = std::string(error.what());
      return;
    }
    tasks.Launch([=]() -> Task<void> {
      try {
        co_await RequestCapturePermission(application, Permission::Camera);
      } catch (const std::exception& error) {
        startup_error = std::string(error.what());
        co_return;
      }
      camera_active = true;
      const auto devices = co_await camera::EnumerateDevicesAsync();
      if (!devices.Succeeded()) co_return;
      const auto has = [&](camera::Facing position) {
        return std::ranges::any_of(devices.Value(), [position](const auto& device) { return device.facing == position; });
      };
      can_flip = has(camera::Facing::Front) && has(camera::Facing::Back);
    });
    tasks.Launch([camera, elapsed]() -> Task<void> {
      for (;;) {
        const auto duration = camera.RecordedDuration();
        if (duration != elapsed.Get()) elapsed = duration;
        co_await Delay(60ms);
      }
    });
  });

  const bool robot_enabled = robot.Get(), sticker_enabled = sticker.Get();
  Lifecycle([=] {
    if (!effects) return;
    Overlays overlays;
    if (sticker_enabled) overlays.Add(CaptureSticker(canvas));
    effects->SetOverlays(std::move(overlays));
    effects->SetVoiceEffect(robot_enabled ? std::optional{VoiceEffect::Robot} : std::nullopt);
  }, effects, sticker_enabled, robot_enabled);
  Lifecycle([effects, beauty] {
    if (effects) effects->SetFaceBeauty(beauty);
  }, effects, beauty);

  const bool ready = status.state == camera::SessionState::Running && status.preview.has_value();
  return {
    .preview = ready ? camera::CameraPreview(camera, {.fit = ImageFit::Contain, .mirror = camera::MirrorMode::Off}).With(Grow()) : View{},
    .canvas = canvas,
    .ready = ready,
    .recording = status.recording_video,
    .paused = status.recording_paused,
    .sticker_available = true,
    .can_flip = can_flip.Get(),
    .seconds = std::chrono::duration<double>(elapsed.Get()).count(),
    .error = status.error ? status.error->message : startup_error.Get(),
    .photo = [camera](File destination) -> Task<void> {
      const auto preview = camera.Status().preview;
      if (!preview) throw std::runtime_error("相机未就绪");
      auto image = co_await preview->texture->SnapshotAsync();
      if (!image || !co_await image->SaveAsync(std::move(destination), {.format = ImageFormat::Jpeg}))
        throw std::runtime_error("无法保存合成照片");
    },
    .record = [=](File destination) -> Task<void> {
      co_await RequestCapturePermission(application, Permission::Microphone);
      microphone_active = true;
      struct StopMicrophone {
        State<bool> active;
        ~StopMicrophone() { active = false; }
      } stop{microphone_active};
      co_await WaitForMicrophone(microphone);
      const auto result = co_await camera.RecordVideoAsync(std::move(destination), microphone);
      if (!result.Succeeded()) throw std::runtime_error(result.Error().message);
    },
    .pause = [camera](bool paused) { if (paused) camera.PauseRecording(); else camera.ResumeRecording(); },
    .stop = [camera] { camera.StopRecording(); },
    .flip = [camera, facing] {
      const auto status = camera.Status();
      if (status.state != camera::SessionState::Running || status.recording_video) return;
      facing = status.actual_facing == camera::Facing::Front ? camera::Facing::Back : camera::Facing::Front;
    },
  };
}

} // namespace avkit_preview
