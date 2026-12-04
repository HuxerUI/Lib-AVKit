#include "project_internal.h"

#include "project/effect_resources.h"
#include "project/resource_catalog.h"

#include <iomanip>
#include <limits>
#include <locale>
#include <sstream>
#include <stdexcept>

#include "support/staged_output.h"

namespace huxerui::avkit {
namespace {

constexpr unsigned kProjectFormatVersion = 1;

using media::TrackKind;

template<class T>
T Read(std::istream& input) {
  T value{};
  if (!(input >> value)) throw std::runtime_error("Invalid project document");
  return value;
}

void Tag(std::istream& input, std::string_view tag) {
  if (Read<std::string>(input) != tag) throw std::runtime_error("Invalid project record");
}

std::string Text(std::istream& input) {
  std::string value;
  if (!(input >> std::ws) || input.peek() != '"' || !(input >> std::quoted(value)))
    throw std::runtime_error("Invalid quoted project string");
  return value;
}

TrackKind ReadKind(std::istream& input) {
  const auto kind = Read<char>(input);
  if (kind == 'v') return TrackKind::Video;
  if (kind == 'a') return TrackKind::Audio;
  throw std::runtime_error("Invalid project track kind");
}

char Kind(TrackKind kind) { return kind == TrackKind::Video ? 'v' : 'a'; }

media::MediaTimestamp ReadTime(std::istream& input) { return {Read<std::int64_t>(input), Read<std::uint32_t>(input)}; }

TimeRange ReadRange(std::istream& input) { return {ReadTime(input), ReadTime(input)}; }

void Put(std::ostream& output, media::MediaTimestamp value) { output << value.ticks << ' ' << value.timescale; }

void Put(std::ostream& output, TimeRange value) {
  Put(output, value.start);
  output << ' ';
  Put(output, value.end);
}

Rect ReadRect(std::istream& input) {
  return {Read<float>(input), Read<float>(input), Read<float>(input), Read<float>(input)};
}

void Put(std::ostream& output, Rect value) {
  output << value.x << ' ' << value.y << ' ' << value.width << ' ' << value.height;
}

Color ReadColor(std::istream& input) {
  return {Read<float>(input), Read<float>(input), Read<float>(input), Read<float>(input)};
}

void Put(std::ostream& output, Color color) {
  output << color.red << ' ' << color.green << ' ' << color.blue << ' ' << color.alpha;
}

ResourceRef ReadResource(std::istream& input) { return {Text(input)}; }

void Put(std::ostream& output, const ResourceRef& resource) {
  output << std::quoted(resource.key);
}

void PutSlots(std::ostream& output, const std::vector<PagEditableSlot>& slots) {
  output << ' ' << slots.size();
  for (const auto& slot : slots) output << ' ' << std::quoted(slot.name) << ' ' << slot.editable_index;
}

std::vector<PagEditableSlot> ReadSlots(std::istream& input) {
  std::vector<PagEditableSlot> slots;
  for (auto count = Read<std::size_t>(input); count; --count)
    slots.push_back({Text(input), Read<int>(input)});
  return slots;
}

void PutComposition(std::ostream& output, const CompositionData& data);

CompositionData ReadComposition(std::istream& input);

void PutResources(std::ostream& output, const ResourceCatalog& resources, const File& destination) {
  for (const auto& [key, data] : resources.Entries()) {
    if (const auto* composition = dynamic_cast<const CompositionData*>(data.get())) {
      output << "composition ";
      Put(output, key);
      PutComposition(output, *composition);
    } else if (const auto* script = dynamic_cast<const ScriptData*>(data.get())) {
      output << "script_source ";
      Put(output, key);
      output << ' ' << std::quoted(script->source) << '\n';
    } else if (const auto* shader = dynamic_cast<const ShaderData*>(data.get())) {
      output << "shader_data ";
      Put(output, key);
      output << ' ' << std::quoted(detail::EncodeShader(*shader)) << '\n';
    } else if (const auto* program = dynamic_cast<const EffectProgramData*>(data.get())) {
      output << "effect_program ";
      Put(output, key);
      output << ' ' << std::quoted(program->ToJson()) << '\n';
    } else if (const auto file = resources.FindLocalFile(key); file && !resources.FindMedia(key)) {
      if (*file == destination) throw std::invalid_argument("A project document cannot replace a resource file");
      const auto* metadata = resources.Find<PagMetadata>(key);
      output << (metadata ? "pag_file " : "resource_file ");
      Put(output, key);
      output << ' ' << std::quoted(file->Path());
      if (metadata) {
        PutSlots(output, metadata->text_slots);
        PutSlots(output, metadata->image_slots);
        output << ' ';
        Put(output, metadata->font.value_or(ResourceRef{}));
        output << ' ' << metadata->transition_slots.has_value();
        if (metadata->transition_slots)
          output << ' ' << std::quoted((*metadata->transition_slots)[0]) << ' ' << std::quoted((*metadata->transition_slots)[1]);
        output << ' ' << metadata->fit_text_to_canvas;
      }
      output << '\n';
    } else if (const auto* sequence = dynamic_cast<const MaskSequenceData*>(data.get())) {
      output << "mask_sequence ";
      Put(output, key);
      output << ' ';
      Put(output, sequence->frame_interval);
      output << ' ' << sequence->frames.size();
      for (const auto& frame : sequence->frames) {
        output << ' ';
        Put(output, frame.resource);
        output << ' ' << static_cast<unsigned>(frame.channel);
      }
      output << '\n';
    } else if (const auto* model = dynamic_cast<const detail::NcnnModelResource*>(data.get())) {
      output << "ncnn_model ";
      Put(output, key);
      output << ' ' << static_cast<unsigned>(model->kind) << ' ';
      Put(output, model->parameters);
      output << ' ';
      Put(output, model->weights);
      output << '\n';
    }
  }
}

void ReadResources(std::istream& input, ResourceCatalog& resources) {
  for (auto tag = Read<std::string>(input); tag != "end"; tag = Read<std::string>(input)) {
    auto key = ReadResource(input);
    if (tag == "composition") {
      resources.Register(std::move(key), ReadComposition(input));
    } else if (tag == "script_source") {
      resources.Register(std::move(key), ScriptData(Text(input)));
    } else if (tag == "shader_data") {
      resources.Register(std::move(key), detail::DecodeShader(Text(input)));
    } else if (tag == "effect_program") {
      resources.Register(std::move(key), EffectProgramData::FromJson(Text(input)));
    } else if (tag == "resource_file") {
      resources.Register(std::move(key), File(Text(input)));
    } else if (tag == "pag_file") {
      auto file = File(Text(input));
      PagMetadata metadata;
      metadata.text_slots = ReadSlots(input);
      metadata.image_slots = ReadSlots(input);
      if (auto font = ReadResource(input); !font.key.empty()) metadata.font = std::move(font);
      if (Read<bool>(input)) metadata.transition_slots = std::array{Text(input), Text(input)};
      metadata.fit_text_to_canvas = Read<bool>(input);
      resources.Register(std::move(key), std::move(file), std::move(metadata));
    } else if (tag == "mask_sequence") {
      MaskSequenceData sequence;
      sequence.frame_interval = ReadTime(input);
      for (auto count = Read<std::size_t>(input); count; --count) {
        auto frame = ReadResource(input);
        sequence.frames.push_back({std::move(frame), static_cast<MaskChannel>(Read<unsigned>(input))});
      }
      resources.Register(std::move(key), std::move(sequence));
    } else if (tag == "ncnn_model") {
      const auto kind = static_cast<NcnnModelKind>(Read<unsigned>(input));
      auto parameters = ReadResource(input);
      auto weights = ReadResource(input);
      resources.Register(std::move(key), detail::NcnnModelResource{kind, std::move(parameters), std::move(weights)});
    } else {
      throw std::runtime_error("Invalid project resource record");
    }
  }
}

bool ReadExtension(std::istream& input) {
  input >> std::ws;
  if (input.peek() != '@') return false;
  input.get();
  return true;
}

char InterpolationCode(Interpolation value) {
  constexpr std::string_view codes = "hliob";
  return codes.at(static_cast<std::size_t>(value));
}

Interpolation ReadInterpolation(std::istream& input) {
  constexpr std::string_view codes = "hliob";
  const auto kind = codes.find(Read<char>(input));
  if (kind == codes.npos) throw std::runtime_error("Invalid keyframe interpolation");
  return static_cast<Interpolation>(kind);
}

void PutParameters(std::ostream& output, const std::vector<ScalarParameter>& parameters) {
  output << ' ' << parameters.size() << '\n';
  for (const auto& parameter : parameters) {
    output << "param " << std::quoted(parameter.name) << ' ' << parameter.value << ' ' << parameter.keys.size() << '\n';
    for (const auto& key : parameter.keys) {
      output << "key ";
      Put(output, key.time);
      output << ' ' << key.value << ' ' << InterpolationCode(key.interpolation) << '\n';
    }
  }
}

std::vector<ScalarParameter> ReadParameters(std::istream& input) {
  std::vector<ScalarParameter> parameters;
  const auto count = Read<std::size_t>(input);
  if (count > 32) throw std::runtime_error("Too many effect parameters");
  for (std::size_t i = 0; i != count; ++i) {
    Tag(input, "param");
    ScalarParameter parameter{Text(input), Read<float>(input)};
    for (auto keys = Read<std::size_t>(input); keys; --keys) {
      Tag(input, "key");
      const auto time = ReadTime(input);
      const auto value = Read<float>(input);
      const auto interpolation = ReadInterpolation(input);
      parameter.keys.push_back({time, value, interpolation});
    }
    parameters.push_back(std::move(parameter));
  }
  return parameters;
}

void PutScript(std::ostream& output, const Script& script) {
  Put(output, script.resource);
  PutParameters(output, script.parameters);
}

Script ReadScript(std::istream& input, ResourceRef resource, ScriptKind kind) {
  return {std::move(resource), kind, ReadParameters(input)};
}

void PutEffect(std::ostream& output, const RenderEffect& effect) {
  Put(output, effect.program);
  PutParameters(output, effect.parameters);
}

RenderEffect ReadEffect(std::istream& input, ResourceRef program) {
  return {std::move(program), ReadParameters(input)};
}

void PutMotion(std::ostream& output, const TransformAnimation2D& motion) {
  output << "motion ";
  Put(output, motion.offset);
  output << ' ' << motion.scale_anchor.x << ' ' << motion.scale_anchor.y << ' ' << motion.cover_canvas
         << ' ' << motion.keys.size() << '\n';
  for (const auto& key : motion.keys) {
    const auto& value = key.value;
    output << "pose ";
    Put(output, key.time);
    output << ' ' << InterpolationCode(key.interpolation) << ' '
           << value.translation.x << ' ' << value.translation.y << ' '
           << value.scale.width << ' ' << value.scale.height << ' ' << value.rotation_degrees << ' '
           << value.pivot.x << ' ' << value.pivot.y << '\n';
  }
}

TransformAnimation2D ReadMotion(std::istream& input) {
  TransformAnimation2D motion{{}, ReadTime(input), {Read<float>(input), Read<float>(input)}, Read<bool>(input)};
  for (auto count = Read<std::size_t>(input); count; --count) {
    Tag(input, "pose");
    const auto time = ReadTime(input);
    const auto interpolation = ReadInterpolation(input);
    const Transform2D value{{Read<float>(input), Read<float>(input)}, {Read<float>(input), Read<float>(input)},
                            Read<float>(input), {Read<float>(input), Read<float>(input)}};
    motion.keys.push_back({time, value, interpolation});
  }
  return motion;
}

void PutAnimationOffset(std::ostream& output, media::MediaTimestamp offset) {
  if (!offset.ticks) return;
  output << " @ ";
  Put(output, offset);
}

void PutBackground(std::ostream& output, const BackgroundReplacementSpec& effect) {
  Put(output, effect.color);
  if (const auto* model = std::get_if<PortraitSegmentation>(&effect.mask)) {
    output << " p " << std::quoted(model->model_id);
  } else if (const auto* mask = std::get_if<StaticMask>(&effect.mask)) {
    output << " s ";
    Put(output, mask->image.resource);
    output << ' ' << (mask->image.channel == MaskChannel::Alpha ? 'a' : 'g') << ' ' << mask->inverted;
  } else {
    const auto& animation = std::get<AnimatedMask>(effect.mask);
    output << " a ";
    Put(output, animation.resource);
    output << ' ' << (animation.playback == AnimationPlayback::Loop ? 'l' : 'h') << ' ' << animation.inverted;
    PutAnimationOffset(output, animation.animation_offset);
  }
}

BackgroundReplacementSpec ReadBackground(std::istream& input) {
  BackgroundReplacementSpec effect{ReadColor(input)};
  switch (Read<char>(input)) {
    case 'p': effect.mask = PortraitSegmentation{Text(input)}; break;
    case 's': {
      auto resource = ReadResource(input);
      const auto channel = Read<char>(input);
      if (channel != 'g' && channel != 'a') throw std::runtime_error("Invalid static mask channel");
      effect.mask = StaticMask{{std::move(resource), channel == 'a' ? MaskChannel::Alpha : MaskChannel::Grayscale},
                               Read<bool>(input)};
      break;
    }
    case 'a': {
      auto resource = ReadResource(input);
      const auto playback = Read<char>(input);
      if (playback != 'h' && playback != 'l') throw std::runtime_error("Invalid animated mask playback mode");
      AnimatedMask mask{std::move(resource), playback == 'l' ? AnimationPlayback::Loop : AnimationPlayback::HoldLast,
                        Read<bool>(input)};
      if (ReadExtension(input)) mask.animation_offset = ReadTime(input);
      effect.mask = std::move(mask);
      break;
    }
    default: throw std::runtime_error("Invalid background mask source");
  }
  return effect;
}

void PutReplacements(std::ostream& output, const PagReplacements& replacements) {
  output << ' ' << replacements.texts.size();
  for (const auto& text : replacements.texts) {
    output << ' ' << std::quoted(text.slot) << ' ' << text.text.has_value();
    if (text.text) output << ' ' << std::quoted(*text.text);
    output << ' ' << text.font.has_value();
    if (text.font) { output << ' '; Put(output, *text.font); }
    output << ' ' << text.size_scale.has_value();
    if (text.size_scale) output << ' ' << *text.size_scale;
    for (const auto& color : {text.foreground, text.background}) {
      output << ' ' << color.has_value();
      if (color) { output << ' '; Put(output, *color); }
    }
  }
  output << ' ' << replacements.images.size();
  for (const auto& image : replacements.images) {
    output << ' ' << std::quoted(image.slot) << ' ';
    Put(output, image.image);
  }
}

PagReplacements ReadReplacements(std::istream& input) {
  PagReplacements replacements;
  for (auto count = Read<std::size_t>(input); count; --count) {
    PagTextReplacement text{Text(input)};
    if (Read<bool>(input)) text.text = Text(input);
    if (Read<bool>(input)) text.font = ReadResource(input);
    if (Read<bool>(input)) text.size_scale = Read<float>(input);
    if (Read<bool>(input)) text.foreground = ReadColor(input);
    if (Read<bool>(input)) text.background = ReadColor(input);
    replacements.texts.push_back(std::move(text));
  }
  for (auto count = Read<std::size_t>(input); count; --count)
    replacements.images.push_back({Text(input), ReadResource(input)});
  return replacements;
}

void PutComposition(std::ostream& output, const CompositionData& data) {
  const auto& scene = data.scene;
  const auto root = scene.EntityKeys().front();
  const auto& pag = *scene.Find<PagOverlay>(root);
  output << ' ' << std::quoted(std::string(root)) << ' ';
  Put(output, pag.resource);
  output << ' ' << scene.canvas_size.width << ' ' << scene.canvas_size.height << ' ';
  Put(output, data.duration);
  PutReplacements(output, pag.replacements);
  const auto children = scene.EntityKeys(root);
  output << ' ' << children.size() << '\n';
  for (const auto key : children) {
    const auto* slot = scene.Find<PagInputSlot>(key);
    const auto* media = scene.Find<MediaSource>(key);
    output << "input " << std::quoted(std::string(key)) << ' ' << std::quoted(slot ? slot->name : std::string{}) << ' ';
    Put(output, *scene.Find<TimeRange>(key));
    output << ' ' << bool(media) << ' ';
    Put(output, media ? media->resource : scene.Find<StillImageSource>(key)->resource);
    if (media) {
      const auto& timing = *scene.Find<SourceTiming>(key);
      output << ' ';
      Put(output, timing.trim);
      output << ' ' << timing.reverse;
      if (slot) output << ' ' << *media->video_track;
      output << ' ' << media->audio_track.has_value();
      if (const auto& audio = media->audio_track) {
        output << ' ' << audio->track << ' ';
        Put(output, audio->source_offset);
      }
    }
    const auto* mix = scene.Find<AudioMix>(key);
    output << ' ' << bool(mix);
    if (mix) {
      output << ' ' << mix->gain << ' ' << mix->muted << ' ';
      Put(output, mix->fade_in);
      output << ' ';
      Put(output, mix->fade_out);
    }
    const auto* voice = scene.Find<VoiceEffect>(key);
    output << ' ' << (voice ? static_cast<int>(*voice) : 0) << '\n';
  }
}

CompositionData ReadComposition(std::istream& input) {
  CompositionData data;
  auto& scene = data.scene;
  const auto root = Text(input);
  scene.AddEntity(root);
  PagOverlay pag{ReadResource(input)};
  scene.canvas_size = {Read<std::uint32_t>(input), Read<std::uint32_t>(input)};
  data.duration = ReadTime(input);
  pag.replacements = ReadReplacements(input);
  pag.playback = AnimationPlayback::HoldLast;
  scene.Assign(root, std::move(pag));
  for (auto count = Read<std::size_t>(input); count; --count) {
    Tag(input, "input");
    const auto key = Text(input);
    const auto slot = Text(input);
    scene.AddEntity(key, root);
    if (!slot.empty()) scene.Assign(key, PagInputSlot{slot});
    scene.Assign(key, ReadRange(input));
    const auto timed = Read<bool>(input);
    auto resource = ReadResource(input);
    if (timed) {
      MediaSource media{std::move(resource)};
      scene.Assign(key, SourceTiming{ReadRange(input), Read<bool>(input)});
      if (!slot.empty()) media.video_track = Read<std::uint32_t>(input);
      if (Read<bool>(input)) media.audio_track = AudioTrack{Read<std::uint32_t>(input), ReadTime(input)};
      scene.Assign(key, std::move(media));
    } else {
      scene.Assign(key, StillImageSource{std::move(resource)});
    }
    if (Read<bool>(input)) scene.Assign(key, AudioMix{Read<float>(input), Read<bool>(input), ReadTime(input), ReadTime(input)});
    const auto voice = Read<int>(input);
    if (voice == static_cast<int>(VoiceEffect::Robot)) scene.Assign(key, VoiceEffect::Robot);
    else if (voice != 0) throw std::runtime_error("Invalid PAG input voice effect");
  }
  return data;
}

std::optional<std::uint32_t> ReadClipTrack(std::istream& input) {
  if ((input >> std::ws).peek() != '-') return Read<std::uint32_t>(input);
  if (Read<std::string>(input) != "-") throw std::runtime_error("Invalid composition track marker");
  return {};
}

void PutOverlayContent(std::ostream& output, const ImageOverlayInstance& overlay) {
  output << "s ";
  Put(output, overlay.image.resource);
}

void PutOverlayContent(std::ostream& output, const PagOverlayInstance& overlay) {
  output << "p " << static_cast<unsigned>(overlay.role) << ' ';
  Put(output, overlay.pag.resource);
  output << ' ' << (overlay.pag.playback == AnimationPlayback::Loop ? 'l' : 'h');
  PutReplacements(output, overlay.pag.replacements);
  PutAnimationOffset(output, overlay.pag.animation_offset);
}

template<class Overlay>
void PutOverlay(std::ostream& output, const Overlay& overlay) {
  const auto& params = overlay.params;
  const auto& transform = params.transform;
  output << overlay.id.value << ' ';
  Put(output, params.range);
  output << ' ';
  Put(output, Rect{transform.translation.x, transform.translation.y, transform.scale.width, transform.scale.height});
  output << ' ' << transform.rotation_degrees << ' ' << transform.pivot.x << ' ' << transform.pivot.y << ' '
         << params.opacity << ' ' << params.anchor.has_value();
  if (const auto& anchor = params.anchor) {
    output << ' ' << static_cast<int>(anchor->part) << ' ' << std::quoted(anchor->point)
           << ' ' << std::quoted(anchor->axis_point.value_or(""));
  }
  output << ' ' << params.depth.has_value();
  if (params.depth) output << ' ' << params.depth->meters;
  if (!params.name.empty()) output << " @ " << std::quoted(params.name);
  output << ' ';
  PutOverlayContent(output, overlay);
  output << '\n';
}

void ReadOverlay(std::istream& input, Overlays& overlays) {
  const InstanceId id{Read<std::uint64_t>(input)};
  OverlayParams params;
  params.range = ReadRange(input);
  const auto rect = ReadRect(input);
  params.transform = {{rect.x, rect.y}, {rect.width, rect.height}, Read<float>(input),
                      {Read<float>(input), Read<float>(input)}};
  params.opacity = Read<float>(input);
  if (Read<bool>(input)) {
    const auto part = static_cast<analysis::TrackedPart>(Read<int>(input));
    auto point = Text(input);
    auto axis = Text(input);
    params.anchor = analysis::TrackingAnchor{part, std::move(point),
                                            axis.empty() ? std::nullopt : std::optional{std::move(axis)}};
  }
  if (Read<bool>(input)) params.depth = OcclusionDepth{Read<float>(input)};
  if (ReadExtension(input)) params.name = Text(input);
  const auto kind = Read<char>(input);
  if (kind == 's') {
    overlays.Add(ImageOverlayInstance{id, std::move(params), {ReadResource(input)}});
    return;
  }
  if (kind != 'p') throw std::runtime_error("Invalid overlay content");
  const auto role = static_cast<OverlayRole>(Read<unsigned>(input));
  auto resource = ReadResource(input);
  const auto playback = Read<char>(input);
  if (playback != 'l' && playback != 'h') throw std::runtime_error("Invalid overlay animation playback mode");
  PagOverlay pag{std::move(resource), ReadReplacements(input),
                 playback == 'l' ? AnimationPlayback::Loop : AnimationPlayback::HoldLast};
  if (ReadExtension(input)) pag.animation_offset = ReadTime(input);
  overlays.Add(PagOverlayInstance{id, std::move(params), std::move(pag), role});
}

void RequireIo(IoResult<void> result) {
  if (!result.Succeeded()) throw std::runtime_error(result.Error().message);
}

} // namespace

void Project::Save(const File& destination) const {
  std::ostringstream output;
  output.imbue(std::locale::classic());
  output << std::setprecision(std::numeric_limits<float>::max_digits10);
  const auto& project = *Snapshot();
  output << "AVKIT_PROJECT " << kProjectFormatVersion << '\n';
  output << "canvas " << project.canvas_size.width << ' ' << project.canvas_size.height << '\n';
  const auto revision = CurrentRevision();
  output << "revision " << revision.value << ' ' << next_id_;
  if (latest_revision_ != revision) output << " @ " << latest_revision_.value;
  output << '\n';
  const auto media = project.Assets();
  output << "assets " << media.size() << '\n';
  for (const auto& [key, asset] : media) {
    output << "asset ";
    Put(output, key);
    output << ' ' << std::quoted(asset->file.Path()) << ' ' << asset->tracks.size() << ' ' << asset->still_image << '\n';
    for (const auto& track : asset->tracks) {
      output << "source " << track.id << ' ' << Kind(track.kind) << ' ';
      Put(output, track.presentation);
      const auto size = track.display_size.value_or(PixelSize{});
      output << ' ' << size.width << ' ' << size.height;
      output << '\n';
    }
  }
  output << "tracks " << project.tracks.size() << '\n';
  for (const auto& track : project.tracks) {
    output << "track " << track.id.value << ' ' << Kind(track.kind) << ' ' << track.clips.size() << '\n';
    for (const auto& clip : track.clips) {
      const auto& placement = clip.placement;
      output << "clip " << clip.id.value << ' ';
      Put(output, placement.source.asset);
      output << ' ';
      if (placement.source.track) output << *placement.source.track;
      else output << '-';
      output << ' ';
      Put(output, placement.source.range);
      output << ' ';
      Put(output, placement.timeline);
      output << ' ';
      Put(output, clip.destination);
      output << ' ' << clip.stickers.Size() << ' ' << placement.source.reverse << ' ' << clip.background.has_value();
      if (clip.background) {
        output << ' ';
        PutBackground(output, *clip.background);
      }
      output << ' ' << clip.source_crop.has_value();
      if (const auto& crop = clip.source_crop) {
        output << ' ';
        Put(output, crop->area);
        output << ' ' << crop->mirrored;
        if (crop->rotation_degrees) output << " @ " << crop->rotation_degrees;
      }
      output << ' ' << clip.audio_of.value_or(ClipId{}).value << ' ' << clip.audio_mix.gain << ' '
             << clip.audio_mix.muted << ' ';
      Put(output, clip.audio_mix.fade_in);
      output << ' ';
      Put(output, clip.audio_mix.fade_out);
      output << ' ' << clip.fill << ' ' << clip.rotation_degrees << ' '
             << (clip.voice_effect ? static_cast<int>(*clip.voice_effect) : 0);
      if (clip.sampling_range || clip.audio_mix.fade_in_elapsed.ticks || clip.audio_mix.fade_out_remaining.ticks ||
          clip.beauty != FaceBeauty{}) {
        output << " @ " << clip.sampling_range.has_value() << ' ';
        if (clip.sampling_range) {
          Put(output, *clip.sampling_range);
          output << ' ';
        }
        Put(output, clip.audio_mix.fade_in_elapsed);
        output << ' ';
        Put(output, clip.audio_mix.fade_out_remaining);
        if (clip.beauty != FaceBeauty{}) {
          output << " @ " << clip.beauty.smoothing << ' ' << clip.beauty.v_face;
          const bool shaped_eyes = clip.beauty.eye_enlargement != 0;
          if (clip.beauty.lipstick != Lipstick{} || clip.beauty.brightening != 0 || shaped_eyes) {
            output << " @ " << clip.beauty.lipstick.strength << ' ';
            Put(output, clip.beauty.lipstick.color);
            if (clip.beauty.brightening != 0 || shaped_eyes) {
              output << " @ " << clip.beauty.brightening;
              if (shaped_eyes) output << " @ " << clip.beauty.eye_enlargement;
            }
          }
        }
      }
      if (!clip.name.empty()) output << " name " << std::quoted(clip.name);
      output << '\n';
      if (!clip.motion.keys.empty()) PutMotion(output, clip.motion);
      if (!clip.effects.entries.empty()) {
        output << "effects " << clip.effects.entries.size() << '\n';
        for (const auto& instance : clip.effects.entries) {
          output << "effect " << instance.id.value << ' ';
          Put(output, instance.range);
          output << ' ';
          Put(output, instance.offset);
          output << ' ';
          PutEffect(output, instance.effect);
        }
      }
      clip.stickers.ForEach([&](const auto& sticker) {
        output << "sticker ";
        PutOverlay(output, sticker);
      });
    }
  }
  output << "transitions " << project.transitions.size() << '\n';
  for (const auto& transition : project.transitions) {
    const auto& spec = transition.spec;
    output << "transition " << transition.id.value << ' ' << transition.from.value << ' ' << transition.to.value << ' ';
    Put(output, spec.range);
    if (const auto* mask = std::get_if<MaskTransition>(&spec.effect)) {
      output << " m ";
      Put(output, mask->resource);
      output << ' ' << mask->feather << ' ' << mask->inverted << ' ' << mask->feather_keys.size() << '\n';
      for (const auto& key : mask->feather_keys) {
        output << "feather ";
        Put(output, key.time);
        output << ' ' << key.value << ' ' << InterpolationCode(key.interpolation) << '\n';
      }
    } else if (const auto* program = std::get_if<ProgramTransition>(&spec.effect)) {
      output << " e ";
      PutEffect(output, program->effect);
      output << "controller " << program->script.has_value();
      if (program->script) {
        output << ' ';
        PutScript(output, *program->script);
      } else {
        output << '\n';
      }
    } else {
      output << " p ";
      Put(output, std::get<PagTransition>(spec.effect).resource);
      output << '\n';
    }
  }
  output << "overlays " << project.overlays.Size() << '\n';
  project.overlays.ForEach([&](const auto& overlay) {
    output << "overlay ";
    PutOverlay(output, overlay);
  });
  if (!project.scripts.empty()) {
    output << "@ scripts " << project.scripts.size() << '\n';
    for (const auto& script : project.scripts) {
      output << "script " << script.id.value << ' ' << script.targets.size() << ' ';
      PutScript(output, script.script);
      for (const auto& target : script.targets) {
        const auto clip = target.AsClip();
        output << "target " << (clip ? 'c' : 'o') << ' ' << (clip ? clip->value : target.AsOverlay()->value) << '\n';
      }
    }
  }
  PutResources(output, *project.resources_, destination);
  output << "end\n";
  if (!output) throw std::runtime_error("Cannot serialize the project");
  for (const auto& [key, asset] : media) {
    if (asset->file == destination) throw std::invalid_argument("A project document cannot replace an asset");
  }
  const auto serialized = output.str();
  detail::StagedOutput stage(destination);
  auto stream = stage.TakeStream();
  RequireIo(stream.WriteAt(0, std::as_bytes(std::span(serialized))));
  RequireIo(stream.Close());
  stage.Publish(destination, true);
}

Project Project::Open(const File& source, const ResourceInputs& inputs) {
  auto text = source.ReadString();
  if (!text.Succeeded()) throw std::runtime_error(text.Error().message);
  std::istringstream input(std::move(text).Value());
  input.imbue(std::locale::classic());
  Tag(input, "AVKIT_PROJECT");
  if (Read<unsigned>(input) != kProjectFormatVersion) throw std::runtime_error("Unsupported project document version");
  ProjectSnapshot project;
  Tag(input, "canvas");
  project.canvas_size = {Read<std::uint32_t>(input), Read<std::uint32_t>(input)};
  Tag(input, "revision");
  const RevisionId revision{Read<std::uint64_t>(input)};
  const auto next_id = Read<std::uint64_t>(input);
  const RevisionId latest_revision{ReadExtension(input) ? Read<std::uint64_t>(input) : revision.value};
  if (!next_id || latest_revision.value < revision.value) throw std::runtime_error("Invalid project history counters");
  Tag(input, "assets");
  auto resources = std::make_shared<ResourceCatalog>();
  for (auto count = Read<std::size_t>(input); count; --count) {
    Tag(input, "asset");
    auto resource = ReadResource(input);
    AssetSource asset{File(Text(input)), {}};
    const auto track_count = Read<std::size_t>(input);
    asset.still_image = Read<bool>(input);
    for (auto tracks = track_count; tracks; --tracks) {
      Tag(input, "source");
      AssetTrack track{Read<std::uint32_t>(input), ReadKind(input), ReadRange(input)};
      const PixelSize size{Read<std::uint32_t>(input), Read<std::uint32_t>(input)};
      if (size.width || size.height) track.display_size = size;
      asset.tracks.push_back(track);
    }
    resources->Register(std::move(resource), std::move(asset));
  }
  Tag(input, "tracks");
  for (auto count = Read<std::size_t>(input); count; --count) {
    Tag(input, "track");
    TimelineTrack track{{Read<std::uint64_t>(input)}, ReadKind(input), {}};
    for (auto clips = Read<std::size_t>(input); clips; --clips) {
      Tag(input, "clip");
      TimelineClip clip{{Read<std::uint64_t>(input)},
          {{ReadResource(input), ReadClipTrack(input), ReadRange(input)}, ReadRange(input)},
          ReadRect(input), {}};
      const auto sticker_count = Read<std::size_t>(input);
      clip.placement.source.reverse = Read<bool>(input);
      if (Read<bool>(input)) clip.background = ReadBackground(input);
      if (Read<bool>(input)) {
        SourceCrop crop{ReadRect(input), Read<bool>(input)};
        if (ReadExtension(input)) crop.rotation_degrees = Read<float>(input);
        clip.source_crop = crop;
      }
      const auto owner = Read<std::uint64_t>(input);
      if (owner) clip.audio_of = ClipId{owner};
      clip.audio_mix = {Read<float>(input), Read<bool>(input), ReadTime(input), ReadTime(input)};
      clip.fill = Read<bool>(input);
      clip.rotation_degrees = Read<float>(input);
      const auto voice = Read<int>(input);
      if (voice == static_cast<int>(VoiceEffect::Robot)) clip.voice_effect = VoiceEffect::Robot;
      else if (voice != 0) throw std::runtime_error("Invalid voice effect");
      if (ReadExtension(input)) {
        if (Read<bool>(input)) clip.sampling_range = ReadRange(input);
        clip.audio_mix.fade_in_elapsed = ReadTime(input);
        clip.audio_mix.fade_out_remaining = ReadTime(input);
        if (ReadExtension(input)) {
          clip.beauty = {Read<float>(input), Read<float>(input)};
          if (ReadExtension(input)) {
            clip.beauty.lipstick.strength = Read<float>(input);
            clip.beauty.lipstick.color = ReadColor(input);
            if (ReadExtension(input)) {
              clip.beauty.brightening = Read<float>(input);
              if (ReadExtension(input)) clip.beauty.eye_enlargement = Read<float>(input);
            }
          }
        }
      }
      if ((input >> std::ws).peek() == 'n') {
        Tag(input, "name");
        clip.name = Text(input);
      }
      if ((input >> std::ws).peek() == 'm') {
        Tag(input, "motion");
        clip.motion = ReadMotion(input);
      }
      if ((input >> std::ws).peek() == 'e') {
        Tag(input, "effects");
        for (auto count = Read<std::size_t>(input); count; --count) {
          Tag(input, "effect");
          const InstanceId id{Read<std::uint64_t>(input)};
          const auto range = ReadRange(input);
          const auto offset = ReadTime(input);
          clip.effects.entries.push_back({id, range, ReadEffect(input, ReadResource(input)), offset});
        }
      }
      for (auto stickers = sticker_count; stickers; --stickers) {
        Tag(input, "sticker");
        ReadOverlay(input, clip.stickers);
      }
      track.clips.push_back(std::move(clip));
    }
    project.tracks.push_back(std::move(track));
  }
  Tag(input, "transitions");
  for (auto count = Read<std::size_t>(input); count; --count) {
    Tag(input, "transition");
    TransitionInstance transition{{Read<std::uint64_t>(input)}, {Read<std::uint64_t>(input)}, {Read<std::uint64_t>(input)},
                                  {ReadRange(input)}};
    const auto kind = Read<char>(input);
    if (kind != 'm' && kind != 'p' && kind != 'e') throw std::runtime_error("Invalid transition effect");
    auto resource = ReadResource(input);
    if (kind == 'p') {
      transition.spec.effect = PagTransition{std::move(resource)};
    } else if (kind == 'e') {
      ProgramTransition program{ReadEffect(input, std::move(resource))};
      Tag(input, "controller");
      if (Read<bool>(input)) program.script = ReadScript(input, ReadResource(input), ScriptKind::Transition);
      transition.spec.effect = std::move(program);
    } else {
      MaskTransition mask{std::move(resource), Read<float>(input), Read<bool>(input)};
      for (auto keys = Read<std::size_t>(input); keys; --keys) {
        Tag(input, "feather");
        const auto at = ReadTime(input);
        const auto value = Read<float>(input);
        const auto interpolation = ReadInterpolation(input);
        mask.feather_keys.push_back({at, value, interpolation});
      }
      transition.spec.effect = std::move(mask);
    }
    project.transitions.push_back(std::move(transition));
  }
  Tag(input, "overlays");
  for (auto count = Read<std::size_t>(input); count; --count) {
    Tag(input, "overlay");
    ReadOverlay(input, project.overlays);
  }
  if (ReadExtension(input)) {
    Tag(input, "scripts");
    for (auto count = Read<std::size_t>(input); count; --count) {
      Tag(input, "script");
      const InstanceId id{Read<std::uint64_t>(input)};
      const auto targets = Read<std::size_t>(input);
      if (targets > 256) throw std::runtime_error("Too many script targets");
      ProjectScript script{id, ReadScript(input, ReadResource(input), ScriptKind::Frame)};
      for (std::size_t i = 0; i != targets; ++i) {
        Tag(input, "target");
        const auto kind = Read<char>(input);
        const auto value = Read<std::uint64_t>(input);
        if (kind != 'c' && kind != 'o') throw std::runtime_error("Invalid JavaScript target");
        script.targets.push_back(kind == 'c' ? EditTarget::ForClip({value}) : EditTarget::ForOverlay({value}));
      }
      project.scripts.push_back(std::move(script));
    }
  }
  ReadResources(input, *resources);
  if (const auto& supplied = detail::ResourceAccess::Catalog(inputs)) {
    auto combined = std::make_shared<ResourceCatalog>(*supplied);
    combined->Restore(*resources);
    project.resources_ = std::move(combined);
  } else {
    project.resources_ = std::move(resources);
  }
  if ((input >> std::ws).peek() != std::char_traits<char>::eof()) throw std::runtime_error("Unexpected project data");
  return Project(std::move(project), revision, next_id, latest_revision);
}

} // namespace huxerui::avkit
