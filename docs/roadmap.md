# Lib-AVKit Roadmap

Lib-AVKit serves three production workflows. Recording processes camera and microphone input in real time. Editing previews and exports an editable project. Templates assemble user assets into that same project model. The milestones below extend those workflows through a shared EntityX evaluation path and bgfx compositor. [Architecture and API contracts](architecture.md)

## Current baseline

| Area | Available today |
| --- | --- |
| Capture and output | The macOS and Android workbench supports camera preview, photos, recording with microphone audio, live voice effects, and pause and resume. Editing supports file import, playback, seek, and MP4 export. AVKit uses Lib-Media hardware codecs where available and FFmpeg for supported fallback paths. |
| Editing and templates | Projects support video, stills, picture-in-picture, linked and independent audio, titles, subtitles, and stickers. The workbench imports SRT subtitles. The timeline provides trim, split, reverse playback, crop and placement, thumbnails, and waveforms. Projects support undo and redo, saving and reopening, and media relinking. Template assembly produces an editable project. |
| Effects and resources | PAG text, stickers, and transitions use registered resources. Static and animated masks and transition feather keyframes are available. The compositor also has a depth occlusion operation for registered depth data. |
| Beauty and tracking | Single-face beauty includes smoothing, brightening, V-face, eye enlargement, and lipstick. The analysis pipeline has face, body, and hand tracking for anchored effects. |
| Portrait segmentation | MediaPipe Selfie Segmentation and optional PP-HumanSegV2-Lite cover different framing needs. Timeline clips can select models independently to produce `R8Unorm` foreground coverage for background replacement. |

[Project and timeline milestones](architecture.md#macos-timeline-and-edit-template-milestone) · [Face beauty](architecture.md#face-beauty) · [Portrait segmentation](architecture.md#ncnn-portrait-segmentation)

## Near-term production features

Prioritize automatic captions, beat detection, and proxy editing alongside the next face beauty and portrait background features. Prototype one offline model-driven stylization effect in parallel to exercise the generated-media workflow.

| Priority | Deliverable | Acceptance |
| --- | --- | --- |
| Next | **Automatic captions.** Transcribe source audio with timestamps and insert editable cues into the existing subtitle track. | Verify timestamp mapping after trim, split, and clip moves. Correct a cue, then compare playback, the reopened project, and export. Start with one selected audio source. |
| In progress | **Beat detection.** The editor supports beat markers and cut snapping. Beat-cut templates accept authored or analyzed markers and assemble editable shots against a soundtrack. Later effects can sample those markers on the media clock. | Map source beat times through the clip trim and placement. Assemble the same inputs twice and check that the cuts land on the same beats. |
| Next | **Proxy editing.** Generate or attach a lower-cost preview file for demanding clips. Switch between the proxy and original without changing project time, crop, or geometry. Export from the original. | Use the same large 4K clip on the reference Android device. Compare decode time, dropped frames, and audio underruns. Verify forward and backward seeks preserve the source-time mapping, even with variable frame rates. |
| Next | **Nose shaping, mouth width, and blush.** Start by narrowing the nose at the nostrils, then add mouth width and independently evaluated cheek color. Reuse the existing face mesh and image draw. Follow with chin length, face width, eye spacing, and eye makeup. | Sliders update recording and editor preview live. Check profile views, speech, blinks, and partial occlusion. Verify lipstick follows mouth shaping, background pixels outside the warp remain stable, and paused preview and export agree at the same source frame. |
| Next | **Portrait background tools.** Add blur and image replacement on the existing coverage path. Then improve mask edges and evaluate higher-quality matting and hair segmentation. Add hair coloring when a dedicated hair mask is available. | Compare motion, distant people, fine hair, and similar foreground and background colors. Verify alignment under crop, mirror, and picture-in-picture. In real time, an expired or missed result falls back for its own source. Offline export samples the requested frame. |
| Near term | **Color, filters, and motion.** Add basic color controls, registered LUTs, and filters. Add transform and opacity keyframes for clips and overlays, followed by clip speed controls and speed ramps. | Verify LUT interpolation, alpha handling, crop, and layer order. Check interpolation at keyframe boundaries and sample the same project time in sequential playback, seek, and export. Define how retiming affects linked audio, attached effects, and transitions. |
| Near term | **Audio finishing.** Extend gain, mute, fades, mixing, and robot voice with gain envelopes, equalization, noise reduction, loudness normalization, and BGM ducking. Add independent pitch and tempo controls. | Keep the project PCM clock continuous across clip boundaries, seeks, and effect changes. Compare loudness and duration after export and reimport. Check that ducking responds to speech and leaves music at its authored level during silence. |
| Near term | **Reusable presets and template controls.** Let users apply beauty and makeup presets, expose named template parameters, and let individual clips override template defaults. Use stable subject selection before enabling multi-person beauty. | Assemble the same inputs twice, save and reopen the project, and verify the same slot assignments, effects, and keyframes. Check undo and per-instance resource replacement. Test that beauty stays with the chosen person through crossings and occlusion. |

## Content analysis and smart editing

Store reusable analyses against the media resource and in source time. Map observations to project time through each clip's own trim, direction, and rate. Keep proposed cuts, generated cues, and reframing curves editable in the project. A relink to changed media invalidates the affected analysis.

| Milestone | Follow-up |
| --- | --- |
| **Transcript editing and localization** | Add word timestamps, speaker labels, transcript-based cuts, and suggestions for filler words and long pauses. Add subtitle translation, text-to-speech, and dubbing as editable subtitle or audio tracks. |
| **Shot analysis and automatic reframing** | Detect shot boundaries and reuse subject tracks to propose crop curves for vertical, square, and wide output. Preserve the selected subject through motion and allow manual corrections at any frame. |
| **Template-driven rough cuts** | Use beats, shot boundaries, speech pauses, and subject visibility to propose cuts and highlights. Start with one long-to-short template and keep its selected ranges editable after assembly. |
| **Dialogue and music tools** | Add voice isolation, dereverberation, and music edits that fit the target duration. Expose beat, pitch, and spectrum observations to effects through the same media clock. |

[Premiere transcript editing](https://helpx.adobe.com/premiere/desktop/edit-projects/edit-video-using-text-based-editing/overview-of-text-based-editing.html) · [CapCut Auto Cut](https://www.capcut.com/help/how-to-use-auto-cut) · [RenderEffect House audio effects](https://effecthouse.tiktok.com/latest/audio-effects)

## Motion analysis, restoration, and compositing

| Milestone | First usable slice and acceptance |
| --- | --- |
| **Video stabilization** | Analyze one shaky handheld shot and produce an editable stabilization transform with a crop that covers the image. Verify that scene cuts reset the estimate and that paused and exported frames use the same transform. |
| **Frame interpolation and restoration** | Add optical-flow interpolation after clip retiming is available. Test occlusion, rapid motion, and hard cuts. Evaluate temporal video denoising, deflicker, and upscaling as separate operations, starting with offline processing. |
| **General tracking and masking** | Extend tracking beyond anatomical landmarks. Start with point tracking for a label or blur mask, then add planar tracking for screen replacement and object tracking for editable masks. Add chroma key and object selection with mask refinement. Check that a lost track affects only the attached effect. |
| **Scene depth and camera tracking** | Connect a source of registered depth data to the existing depth occlusion operation. Keep relative depth separate from metric depth unless there is a calibrated conversion. Add a 3D camera solve after the model and anchor path works. Verify occlusion and camera projection against reference footage. |

[DaVinci Resolve restoration and tracking](https://www.blackmagicdesign.com/products/davinciresolve/studio) · [After Effects 3D camera tracking](https://helpx.adobe.com/in/after-effects/desktop/work-with-3d-composition/3d-camera-tracker-effect/tracking-3d-camera-movement.html)

## Model-driven effects and generative editing

The first implementation processes a short clip as a cancellable job outside the frame rendering loop. Register the finished output as a derived resource and retain the source media, source interval, model version, and parameters. Retain the seed when the provider exposes one. Apply or remove the result through an undoable project edit. Preview, seek, and export sample the same retained output.

| Milestone | First usable slice and acceptance |
| --- | --- |
| **Fixed-style portrait effects** | Start with single-subject cartoon stylization with strength and background preservation controls. Evaluate a GAN-based approach such as VToonify alongside suitable alternatives. Check identity, mouth movement, fine edges, partial occlusion, and flicker across frames. Consider live camera use after measuring end-to-end latency and device cost. |
| **Generative video editing** | Start with masked object removal and temporal background fill. Follow with selected-region replacement, relighting, and clip extension. Check that the result preserves unselected regions where intended and that source timing and audio remain synchronized. |
| **Generated assets and authoring** | Register generated stills, textures, short animations, sound effects, and voiceovers as ordinary resources. Expose the same assets to PAG, particles, and JS. Add visual authoring when the runtime contracts for effect parameters and event triggers are stable. |

[VToonify research](https://arxiv.org/abs/2209.11224) · [After Effects content-aware fill](https://helpx.adobe.com/in_hi/after-effects/desktop/remove-objects-from-your-videos/content-aware-fill.html) · [Premiere Generative Extend](https://helpx.adobe.com/premiere/desktop/edit-projects/edit-with-generative-ai/generative-extend-overview.html) · [RenderEffect House AI Editor](https://effecthouse.tiktok.com/learn/guides/ai-capabilities/ai-editor/)

## Interactive and spatial effects

These milestones share the existing resource catalog, media clock, and render plan. Develop particles and scripts as separate capabilities. A first mini-game can use both without depending on 3D or an avatar.

| Milestone | First usable slice | Dependencies and acceptance |
| --- | --- | --- |
| **Particles** | Add seeded 2D emitters using sprite resources, with spawn rate, lifetime, velocity, color, and blending. Support an emitter fixed to the canvas or attached to a face or hand anchor. | Evaluate emitter state in ECS and batch sprites in bgfx. Use a fixed simulation step and retain checkpoints where needed for seek. A burst at the same instance, seed, and media time must sample the same particle state during playback, seek, and export. Bound particle and draw counts on the reference mobile device. |
| **JavaScript frame effects and programmable transitions** | Use a resource-backed module to edit bound ECS components at the current media time or to drive a bgfx crossfade or directional wipe. A template can use the same module for its frame hook and transition hook. | Validate that playback, seek, and export produce the same result at matching times. Extend component and event bindings as effects need them. Profile the runtime budget on mobile and preserve authored values when a script fails. [JavaScript evaluation](architecture.md#javascript-evaluation) |
| **Mini-games** | Ship a camera mini-game such as catching falling objects with a tracked hand. Draw sprites and particles in the camera preview, show a score, and record the composed result. Start with one scene and one game mechanic. | Use a fixed-step simulation with timestamped input events. Give scripts explicit game state for live play. Capture records the played result. If a project supports editable replay, retain the inputs and seed so a seek can restore a checkpoint and replay to the target time. The host handles touch and device input, and AVKit evaluates game state and draws the scene. |
| **3D models and effects** | Import one textured 3D model and animation. Place it on a canvas or tracked anchor, then validate depth testing and occlusion against supplied depth data. Add skeletal animation and richer materials after the first scene works. | Keep the model, transform, animation, and anchor as independently usable ECS data. Render the 3D pass with bgfx and compose its color result in normal layer order. Verify projection under crop and mirror and compare animation and occlusion at matched timestamps in preview and export. |
| **Virtual avatars** | Drive a rigged model from tracked head motion and facial expressions. Add body pose and audio-driven lip sync once the face-driven path is stable. | Use the 3D and animation path. Associate face, body, and voice drive data with the same selected subject and media clock. Define confidence and neutral-pose fallback per channel. Test crossings, tracking loss, speech, re-entry, and audio/video synchronization. Start with one subject and one reference rig. |
| **Body shaping** | Start with leg length and leg width on single-person full-body footage. Extend to waist, arms, and hands as the relevant landmarks and local contours become reliable. | Use body landmarks and local foreground coverage to limit the warp. Cover or reconstruct exposed background where a warp reveals it. Test moving feet, straight edges, loose clothing, occlusion, and overlapping people. Reduce the effect when the required part cannot be confirmed. |

## Production readiness

- **Editing and UI.** Move reusable editor controls into the embeddable UI kit when their behavior is stable. Keep project edits, timing, resource resolution, hit testing, and frame publication in AVKit. The application owns layout, gestures, permissions, and asset selection.
- **Advanced timeline workflows.** Add compound clips, audio-synchronized multicam editing, and project interchange. Keep an explicit mapping between nested timeline time and source time.
- **Color and media delivery.** Add 10-bit and HDR color management, starting with an explicit HDR-to-SDR import path. Extend to HDR preview and export once transfer functions, matrix, range, and output metadata can be verified together. Reuse rendered intermediates through a cache keyed by the inputs, effect settings, and output profile.
- **Export and batch processing.** Add a cancellable batch queue over existing project and template export. Each job retains its own revision, resources, settings, and destination. Follow the renderer and encoder concurrency limits, and verify progress, failure recovery, cancellation, and output reimport.
- **Performance and platform coverage.** Use macOS and Android as initial acceptance targets for new workflows. Measure inference age and latency, GPU pass count and waits, texture handoffs, dropped video frames, and PCM underruns before and after each feature. Verify actual backend capabilities before claiming wider support.
- **Shared regression fixtures.** Reuse the same source PTS, resources, and settings when comparing paused preview and offline output. Include sequential playback, forward and backward seek, reverse clips, crop, mirror, and two instances of one source. Check the intended real-time fallback separately when analysis is late or unavailable.
