#include "designer_ui.h"

#include "designer_package.h"

#include <huxerui/avkit/capture.h>

#include <chrono>
#include <stdexcept>
#include <utility>

namespace designer {
namespace {

using namespace huxerui;
using namespace huxerui::avkit;
using namespace std::chrono_literals;

Task<void> PermissionFor(ApplicationHandle app, Permission permission) {
  if (co_await app.CheckPermissionAsync(permission) != PermissionStatus::Granted &&
      co_await app.RequestPermissionAsync(permission) != PermissionStatus::Granted)
    throw std::runtime_error(permission == Permission::Camera ? "需要相机权限" : "需要麦克风权限");
}

Task<void> WaitForMicrophone(audio::AudioCaptureSession microphone) {
  const auto deadline = std::chrono::steady_clock::now() + 10s;
  while (std::chrono::steady_clock::now() < deadline) {
    const auto status = microphone.Status();
    if (status.error) throw std::runtime_error(status.error->message);
    if (status.state == audio::SessionState::Running && status.format) co_return;
    co_await Delay(40ms);
  }
  throw std::runtime_error("无法启动麦克风");
}

PixelSize OutputSize(CanvasRatio ratio) {
  switch (ratio) {
    case CanvasRatio::Portrait: return {720, 1280};
    case CanvasRatio::Landscape: return {1280, 720};
    case CanvasRatio::Square: return {720, 720};
  }
  return {720, 1280};
}

} // namespace

void InstallCapture(ApplicationContext& context) {
  camera::Install(context);
  audio::Install(context);
}

[[huxerui::composable]]
View LiveViewer(Context context, const Studio& studio) {
  const auto application = UseApplication();
  const auto tasks = UseTaskScope();
  const auto enabled = UseState(false);
  const auto opening = UseState(false);
  const auto microphone_active = UseState(false);
  const auto effects = UseState(std::shared_ptr<CaptureEffects>{});
  const auto error = UseState(std::string{});
  const auto operation = UseState(false);
  const auto active = effects.Get();
  const auto canvas = OutputSize(studio.session.ratio);
  const auto microphone = audio::UseAudioCapture({.active = microphone_active, .sample_rate = 48'000,
      .channel_layout = media::AudioChannelLayout::Mono, .pcm_processor = active ? active->Audio() : nullptr});
  const auto camera = camera::UseCamera({
      .facing = studio.session.camera == CameraSource::Rear ? camera::Facing::Back : camera::Facing::Front,
      .active = enabled.Get() && bool(active), .frame_processor_factory = active ? active->Video() : nullptr,
      .preferred_capture_pixel_width = 1280, .preferred_capture_pixel_height = 720, .preferred_capture_fps = 30});
  const auto status = camera.Status();
  const bool ready = status.state == camera::SessionState::Running && status.preview.has_value();
  const auto document = studio.Current();
  Lifecycle([=] {
    TaskHandle load;
    if (enabled.Get()) {
      opening = true;
      load = tasks.Launch([=]() -> Task<void> {
        try {
          auto package = co_await StagePackage(document, *context.resources, context.directories.cache_directory);
          effects = std::make_shared<CaptureEffects>(canvas, package.resources, package.scene_template, TemplateInputs{});
          error = std::string{};
        } catch (const std::exception& failure) { error = std::string(failure.what()); }
        opening = false;
      });
    }
    return [load] { load.Cancel(); };
  }, enabled.Get(), canvas, document);
  Lifecycle([=] {
    TaskHandle elapsed;
    if (status.recording_video) elapsed = tasks.Launch([camera, state = context.studio]() -> Task<void> {
      for (;;) {
        const auto duration = std::chrono::duration<double>(camera.RecordedDuration()).count();
        if (duration != state.Get().session.captured) state.Update([&](auto& value) {
          value.session.captured = duration;
          value.session.time = duration;
        });
        co_await Delay(50ms);
      }
    });
    return [elapsed] { elapsed.Cancel(); };
  }, status.recording_video);
  const auto open = [=] {
    if (opening.Get()) return;
    error = std::string{};
    opening = true;
    tasks.Launch([=]() -> Task<void> {
      try { co_await PermissionFor(application, Permission::Camera); enabled = true; }
      catch (const std::exception& failure) { error = std::string(failure.what()); }
      opening = false;
    });
  };
  const auto record = [=] {
    if (operation.Get()) {
      if (status.recording_video) camera.StopRecording();
      return;
    }
    if (!ready) return;
    operation = true;
    context.studio.Update([](auto& state) { state.ResetTake(); state.session.capture = CapturePhase::Recording; });
    tasks.Launch([=]() -> Task<void> {
      try {
        const auto folder = co_await MakeOutputDirectory(context.directories.cache_directory, "designer-recording");
        const File destination(folder, "take.mp4");
        auto input = std::optional<audio::AudioCaptureSession>{};
        if (studio.session.microphone == Microphone::Input) {
          co_await PermissionFor(application, Permission::Microphone);
          microphone_active = true;
          co_await WaitForMicrophone(microphone);
          input = microphone;
        }
        const auto result = co_await camera.RecordVideoAsync(destination, input);
        if (!result.Succeeded()) throw std::runtime_error(result.Error().message);
        microphone_active = false;
        const auto duration = std::chrono::duration<double>(camera.RecordedDuration()).count();
        context.studio.Update([&](auto& value) {
          value.session.capture = CapturePhase::Review;
          value.session.captured = duration;
          value.session.time = 0.0;
        });
        enabled = false;
        PrepareTrial(context, destination);
      } catch (const std::exception& failure) {
        microphone_active = false;
        error = std::string(failure.what());
        context.studio.Update([](auto& value) { value.ResetTake(); });
      }
      operation = false;
    });
  };
  const auto pause = [=] {
    if (!status.recording_video) return;
    if (status.recording_paused) camera.ResumeRecording();
    else camera.PauseRecording();
    context.studio.Update([&](auto& value) {
      value.session.capture = status.recording_paused ? CapturePhase::Recording : CapturePhase::Paused;
    });
  };
  const auto warning = status.error ? status.error->message : error.Get();
  View picture;
  if (ready) {
    picture = camera::CameraPreview(camera, {.fit = ImageFit::Contain,
        .mirror = studio.session.mirror ? camera::MirrorMode::Auto : camera::MirrorMode::Off}).With(Grow());
  } else {
    picture = Column {
      !warning.empty() ? Label(warning, context, 13.0F, true) : View{},
      Action(context, opening.Get() ? "正在准备相机" : "启用相机", open, Tone::Primary, !opening.Get()),
      Action(context, "用视频试运行", [context] { PickTrialCameraInput(context); }, Tone::Quiet,
             !opening.Get() && context.picker->CanOpenFiles()),
    }.With(Grow(), Spacing(8.0F), MainAlign(MainAxisAlignment::Center), CrossAlign(CrossAxisAlignment::Center));
  }
  const auto capture_title = status.recording_video ? "完成试录" : operation.Get() ? "正在准备" : "开始试录";
  return Column {
    picture,
    Divider(),
    Row {
      Label(TimeLabel(studio.session.captured), context, 11.0F, false, true).With(Grow()),
      Action(context, capture_title, record, Tone::Primary, ready && (!operation.Get() || status.recording_video)),
      Row {
        Spacer(),
        status.recording_video ? Action(context, status.recording_paused ? "继续" : "暂停", pause, Tone::Surface)
            : Action(context, "翻转", [context] {
              context.studio.Update([](auto& value) {
                value.session.camera = value.session.camera == CameraSource::Front ? CameraSource::Rear : CameraSource::Front;
              });
            }, Tone::Surface, ready),
      }.With(Grow(), CrossAlign(CrossAxisAlignment::Center)),
    }.With(Frame{.min_height = 58.0F}, Padding(EdgeInsets::Symmetric(11.0F, 4.0F)),
        Spacing(5.0F), CrossAlign(CrossAxisAlignment::Center)),
  }.With(Background(context.theme.colors.background), CrossAlign(CrossAxisAlignment::Stretch));
}

} // namespace designer
