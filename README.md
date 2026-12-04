# Lib-AVKit

Lib-AVKit is a C++20 audio and video post-processing library for HuxerUI. It provides an editable timeline, EntityX scene evaluation, GPU compositing, file codecs, vision analysis, and PAG animation. [Architecture](docs/architecture.md) · [Roadmap](docs/roadmap.md)

## Library

Link `HuxerUI::AVKit` for project editing, ECS evaluation, file media, GPU compositing, PAG animation, vision analysis, and the application hook. Libraries and applications can call the project, scene, timeline, and compositor APIs independently through this target.

Core and the media orchestration use public HuxerUI and Lib-Media types. The file profile accepts SDR video in MP4, MOV, Matroska, WebM, MPEG-TS, and AVI. Supported codecs depend on the container and the available decoders. The workbench integrates file editing on macOS and Android. The recording workbench is available on macOS and Android. [File profile](docs/architecture.md#macos-file-media-milestone) [Platform plan](docs/architecture.md#external-video-frames)

AVKit-owned formats and resource manifests use version 1 during pre-release development. The workbench saves and opens the current v1 `.avkit` layout. [Project persistence](docs/architecture.md#macos-timeline-and-edit-template-milestone)

## Repository layout

| Path | Contents |
| --- | --- |
| `include/huxerui/` | Public cross-platform C++ headers. |
| `src/` | Shared project, ECS, analysis, media, and rendering code. `render/bgfx/` contains the compositor and shared shader sources. |
| `platform/` | Platform texture bridges, graphics context setup, and packaging files. |
| `cmake/` | Target and dependency setup. `AVKitBgfx.cmake` selects the renderer, shader profile, and platform sources. |
| `models/` | Versioned model assets with checksums and upstream licenses. |
| `examples/preview/` | HuxerUI workbench in `src/` and platform adapters in `platform/`. |

In documentation and identifiers, use *platform* for platform adapters, capabilities, and storage. Use *system* for operating-system services and scheduling or when referring to an ECS system. Reserve *native* for terms such as JNI declarations and handles. Name a concrete type when it is known, such as a Metal texture or an FFmpeg frame.

## Build

Use CMake 3.21 or newer and a HuxerUI SDK or source checkout selected through `HUXERUI_HOME`. The build uses the pinned Lib-Media Git revision by default. Set `AVKIT_LIB_MEDIA_SOURCE_DIR` to use a local checkout.

Each platform builds the same library with its own platform adapters. FFmpeg and PAG use HuxerUI prebuilt SDKs. ncnn and bgfx are built from pinned sources.

```sh
cmake -S . -B build/avkit
cmake --build build/avkit --target huxerui_avkit
```

For HuxerUI's iOS Xcode integration, add the generated `huxerui-ios/avkit-link-<configuration>.rsp` to the app's linker flags alongside the framework response file. CMake consumers receive the dependencies through `HuxerUI::AVKit`. See the [iOS workbench configuration](examples/preview/platform/ios/Config/Base.xcconfig).

### FFmpeg SDK

CMake selects a [HuxerUI FFmpeg SDK](https://github.com/HuxerUI/ffmpeg-sdk) package for the active target from the pinned release index, verifies its checksum and extracts it in the build directory. Set `AVKIT_FFMPEG_SDK_ROOT` to use a local package or a directory of packages extracted into their SDK target subdirectories. Configure one Apple architecture per build directory. Windows uses the Visual Studio x64 toolchain.

```sh
cmake -S . -B build/ffmpeg-debug -DCMAKE_BUILD_TYPE=Debug
cmake --build build/ffmpeg-debug --config Debug --target avkit_ffmpeg_probe
```

In CLion select `avkit_ffmpeg_probe` as the run target. It opens the software H.264 and AAC encoders and, when given a movie path, decodes the first video frame and audio block. Windows stages the linked runtime DLLs next to the probe.

### PAG SDK

AVKit uses the [HuxerUI PAG SDK](https://github.com/HuxerUI/pag-sdk). CMake selects and verifies the pinned package for the active target. Set `AVKIT_PAG_SDK_ROOT` to use a local extracted package or a parent directory containing extracted SDKs grouped by target name.

The macOS and iOS adapters use Metal. Android shares OpenGL ES textures through EGL. Web uses WebGL 2 and initializes the browser runtime when the Emscripten module starts. Windows and Linux transfer the transition sides through pixels to accommodate the compositors' graphics APIs. Linux uses Fontconfig for system font fallback and requires its development headers.

On Android, CMake supplies the PAG native libraries and Gradle supplies the matching Java runtime JAR from the pinned PAG SDK release. The preview initializes it before starting native playback. For a local Android SDK override, set `AVKIT_PAG_SDK_ROOT` in the environment before invoking Gradle so both build steps select the same SDK.

### Preview workbench

The workbench requires HuxerUI SDK 0.5.5 or a matching source checkout. CMake fetches Lib-Haptics at the revision pinned in `examples/preview/CMakeLists.txt` for editor feedback.

For capture on macOS and Android, CMake fetches Lib-AudioCapture and Lib-Camera at the revisions pinned in `CMakeLists.txt`, or reuses their existing HuxerUI targets. The recording page supports JPEG photos, microphone audio, live voice processing, pause and resume, and saving a copy. AVKit's bgfx compositor applies the sticker and Camera records the result.

The macOS workbench supports file editing, export, PAG, and ncnn. [File workflow](docs/architecture.md#macos-file-media-milestone)

Open **Templates → AVKit 运镜样片 · 红袖 → 打开模板** for a 30-second editable project. Its v1 scene manifest declares the media, shader, program, and JavaScript controller as packaged resources. Three transitions use a custom Metal and OpenGL ES shader with two live pictures. The JavaScript controller drives both cameras during each overlap. At 3.5 seconds a silk fold bends the pictures, at 13.5 seconds three facets hand off the dancer's turn, and at 19.5 seconds a rotating iris follows the raised sleeve. Transform keys and an independent foreground track provide the framing and parallax between cuts. The footage is [Traditional Chinese Dance in Gubei by Codas](https://commons.wikimedia.org/wiki/File:Traditional_chinese_dance_in_Gubei.webm), filmed in Gubei Water Town, Beijing. The video was transcoded and muted, the cover and foreground were cropped from the source, and the demo trims and reframes the footage. The footage, cover, foreground, and audiovisual demo adaptation are licensed under [CC BY-SA 4.0](https://creativecommons.org/licenses/by-sa/4.0/).

Music is [Imperial China Cinematic by Shane Ivers](https://www.silvermansound.com/free-music/imperial-china-cinematic), licensed under [CC BY 4.0](https://creativecommons.org/licenses/by/4.0/). The 30-second edit starts with flute and plucked strings, then brings in the drums at the silk fold. The excerpt was trimmed, tempo-aligned from 100 to 120 BPM with pitch preserved, level-adjusted, and faded.

```sh
cmake -S examples/preview -B build/preview
cmake --build build/preview --target example_av_kit
open build/preview/example_av_kit.app
```

The Android workbench imports files in the file profile, plays and seeks the timeline, and exports BT.709 H.264/AAC MP4 through the system file picker. Lib-Media handles platform decoding and passes bgfx GLES composites to the MediaCodec AVC encoder surface. On a recoverable video encoder failure, export restarts from the beginning with FFmpeg and publishes the finalized MP4. Android export uses FFmpeg AAC-LC so the MP4 edit list carries exact priming and padding.

Android SDK packages contain static FFmpeg libraries for each ABI. For a local set of packages, extract them to target directories such as `android-arm64-v8a` and `android-x86_64` under `AVKIT_FFMPEG_SDK_ROOT`. An individual package can be used for a single-ABI build.

```sh
huxerui run android --abi arm64-v8a
```

All supported platforms build the bgfx compositor. Cross builds compile the pinned `shaderc` for the host with the host C++ toolchain. Set `AVKIT_BGFX_SHADERC` to reuse an existing host executable built from the same revision. The compositor uses Metal on macOS and iOS, OpenGL ES 3 on Android, WebGL 2 on Web, and D3D11 for Windows builds hosted on Windows. Other Windows builds use Vulkan. Linux uses OpenGL for a current compatible GDK/EGL context and Vulkan for independent rendering. Linux builds use GTK, epoxy, EGL, X11, and XCB development headers. [Render API](include/huxerui/avkit/render.h)

Open a `TimelinePreviewSession` with the initial project, physical texture size, and a frame callback. Use `Play`, `Pause`, and `Seek` to control playback. Commit each prepared `PreviewFrame` on the UI sequence, and update its selection geometry when `Commit()` returns true. `ExportProject` evaluates the same project at the requested output size and can borrow the associated preview's renderer reservation. Both use the project revision’s resources and model configuration and accept the same ECS extension hook. AVKit selects Lib-Media or FFmpeg from the preview options or export settings' `CodecPolicy`. [Timeline API](include/huxerui/avkit/timeline.h)

For independent processing, sample a `TimelineSampler`, evaluate a `RenderScene`, or construct a `RenderPlan` directly. Use `TimelineSampler::Open` to bind timeline sampling to the GPU device, or call `ImportTexture` for an external GPU texture. Pass the resulting plan to `Draw`. It uploads retained CPU pixels as needed and produces a retained GPU result. Publish that image through a reusable `PreviewTexture` or transfer it to the selected encoder with `EncoderFrame`. Platform decoder textures that cannot be shared can be retried through FFmpeg at the same source timestamp. [ECS API](include/huxerui/avkit/scene.h) · [Sampling API](include/huxerui/avkit/timeline.h) · [Compositor API](include/huxerui/avkit/render.h)

`ProjectEdit::Import` inspects and registers local movies, PNG or JPEG stills, and audio files. `ProjectEdit::InsertImage` defaults to three seconds and accepts a duration override. The image remains a still in the project. `SceneTemplate` declares shared capture effects, overlays, and timed editorial scenes. `TemplateInputs` supplies media and text. `SceneTemplate::PrepareEdit` returns the same `PreparedEdit` used by project transactions. [Project API](include/huxerui/avkit/project.h) · [Template API](include/huxerui/avkit/template.h)

On macOS and Android, `CaptureEffects` supplies a Camera frame processor factory and an AudioCapture PCM processor factory. Update canvas overlays and voice settings on the same handle during capture. AVKit evaluates and composites the camera scene and applies duration-preserving voice processing. Camera synchronizes the processed audio and video and writes the MP4. The application owns permissions, device selection, preview layout, destination selection, and saving a composed still. [Capture API](include/huxerui/avkit/capture.h) · [Capture example](examples/preview/src/capture_avkit_device.cpp)

Register effects, fonts, masks, templates, and model files with `ResourceInputs` when creating or opening a project. `ConfigureModel` selects a supported ncnn graph contract. AVKit owns inference and loads the requested model from the project resources. [Resource inputs](include/huxerui/avkit/resources.h) · [Inference configuration](docs/architecture.md#inference-configuration)

Portrait background replacement uses [MediaPipe Selfie Segmentation](models/mediapipe/selfie-segmentation) by default. Clips can select the optional [PP-HumanSegV2-Lite](models/paddle/pp-humansegv2-lite) pack independently. [Model selection](docs/architecture.md#ncnn-portrait-segmentation)
