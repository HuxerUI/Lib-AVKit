# AVKit Designer

AVKit Designer is an independent HuxerUI example for authoring camera and timeline templates.
It uses one document model and shared native views across macOS, Windows, Linux, iOS, Android, and Web.
The compact workspace keeps the viewer visible while the input, inspector, and timeline panels open on demand.
Desktop puts the template name and authoring actions in a custom title bar with platform window controls.

Run from this directory on any platform supported by the installed CLI and toolchain.

```sh
huxerui run macos
huxerui run android
huxerui run web
```

Open a template from the library, or create or import one to enter the authoring workspace. Use **Trial** in the
authoring toolbar to test the current draft, then return to the same authoring panel. Test media stays available for
the next run while that template is open. Returning to the library prompts you to save or discard unsaved changes.

Start from Stage Live, Beat Cut, or a blank template. The entity tree shows the authored hierarchy. Add a blank entity
or start with a track, input slot, or PAG overlay. Select an entity to change its label and parent, bind media, and
add, remove, or edit its components. Common fields are available directly in the inspector. **Advanced parameters
(JSON)** opens the complete v1 component value in CodeEditor with JSON highlighting. **Apply** validates the value
and records an undoable edit. A `FaceBeauty` component belongs to the selected source, so different clips can use
different settings.

Deleting an entity also removes its descendants and cleans up dependent slot and transition references.
Undo and redo restore the document revision, including its components and hierarchy. **Save draft** keeps local
authoring documents across launches. The inspector, trial, and publish flows all use the same `SceneTemplate`.

In **Resources**, use the add menu to import a JavaScript module or start with an `onTransition` example.
Open a script resource in CodeEditor to edit its source. In sequential and beat-cut templates, click the cut between
two video clips on the authoring timeline to add, edit, or remove its transition. Choose an animated mask sequence,
a PAG asset with outgoing and incoming image slots, or a programmable transition. The programmable inspector lists
built-in and imported transition programs, their scalar values and ordered pass inputs, and an optional JS controller.
The built-in choices include crossfade, directional wipe, and page-turn. Choose crossfade with a script for a JS-only
transition. Designer also includes a mask wipe and a PAG dissolve. The entity add menu supports choosing the adjacent pair.
Enter the requested overlap in milliseconds. Switching the effect preserves the linked clips and requested duration.
To add a custom PAG transition, import a PAG file from **Resources**, or register one already in the package directory.
Open **Configure transition layers** in the resource inspector and select two distinct editable image indices for the
outgoing and incoming shots. The bindings belong to the resource and are shared across cuts. Each cut keeps its own
requested duration.
For a custom mask transition, open **New PNG mask sequence** in **Resources** and select multiple PNG frames.
Each batch starts in numeric filename order. Select a frame to move it up or down or remove it from the sequence.
Designer reads the alpha channel when available and otherwise uses 8-bit grayscale. Register the sequence to make it
available in the timeline's mask transition selector. Editing the sequence keeps the same resource key and updates
every cut that uses it.

Use **Resources** to create or import an effect program (`.aveffect` or JSON), or to import a self-contained compiled
shader pack (`.avshader`). The program opens in CodeEditor. Declare the shader resource key on each pass, connect
picture sources by name, and map scalar program controls to the shader parameters. The transition selector accepts
programs with `from` and `to` picture inputs.

In a beat cut, the overlap is centered on the assigned cut beat. Short media handles shorten both sides equally, and a
missing handle gives a hard cut. The Trial inspector shows requested and actual durations for the assembled material.
Trial preview and export use the same assembled project. Edit explicit transition intervals through the component
inspector and the clip linking dialog.

Add **2D motion** (`TransformAnimation2D`) to a video or image entity to author keyframes. Use the playhead to place
keys and the inspector to set translation, zoom, rotation, interpolation, a scale anchor, and canvas coverage. Selected
clip keys appear on the timeline. In **Trial**, select the clip and pause playback to drag its picture on the canvas.
The motion inspector also works in Trial and stores edits on the template entity. A beat motion can be converted to
editable keys after assembly. On a real video clip, **Generate person-follow motion** opens an oriented source picture
for subject selection. Use body models already declared by the package or select the standard ncnn body-and-hand
model directory. Analysis is cancellable and writes the generated motion to the selected template entity. The stored
motion plays from its keyframes when the template is saved and opened again.

In **Trial**, use the included pictures or select local videos and images. A replacement soundtrack is analyzed before
`SceneTemplate::PrepareEdit` produces the editable project. The trial timeline shows the assembly result and, for beat cuts,
the matching beat markers and decoded waveform. Use the player to seek and play the composition or save a trial MP4.
Camera trial uses Lib-Camera and Lib-AudioCapture with the AVKit capture effects pipeline on macOS and Android.
The mobile workspace uses the same document and playback state as the desktop workspace.

In **Resources**, browse the template's directory tree. Files may live at the root or in any subdirectory. Register a
file to reference it from the scene, and edit its package path to move it without changing its resource key.
In **Publish**, select a writable destination directory. Designer preserves the directory structure and unregistered
files alongside the `template.json` v1 manifest. Open the generated directory from the template library to edit it again.
An AVKit application can call `SceneTemplate::FromJson` and then `SceneTemplate::Register` to load the template and its dependencies.

GPU preview and camera trial depend on the platform bridges exposed by AVKit. Trial playback can use a rendered MP4
on platforms where the export compositor is available without the shared preview texture. The Web build uses the
Emscripten version required by the pinned AVKit media SDKs. The example uses an arm64 iOS simulator by default;
override `ARCHS[sdk=iphonesimulator*]` in `platform/ios/Config/Local.xcconfig` for an Intel simulator.
