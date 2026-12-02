#include "audio_system.h"

#include <algorithm>
#include <cstring>

#include "ecs/scene_evaluation.h"
#include "media/timeline_audio_source.h"
#include "support/audio_effects.h"
#include "support/media_time.h"

namespace huxerui::avkit::detail {
namespace {

using media::AudioFrame;
using media::AudioFormat;

struct ClipEnvelope {
  std::int64_t begin, end;
  std::int64_t fade_in, fade_out, voice_begin;
  float gain;
  bool robot;

  double Volume(std::int64_t frame, std::uint32_t rate) const {
    const auto in = fade_in ? std::min(1.0, double(frame - begin) / fade_in) : 1.0;
    const auto out = fade_out ? std::min(1.0, double(end - frame - 1) / fade_out) : 1.0;
    const auto effect = robot ? RobotVoiceGain(frame - voice_begin, rate) : 1.0;
    return gain * std::min(in, out) * effect;
  }
};

bool Robot(entityx::Entity entity) {
  const auto effect = entity.component<VoiceEffect>();
  return effect && *effect == VoiceEffect::Robot;
}

void Mix(std::span<std::int64_t> out, std::span<const std::byte> bytes, const AudioFormat& format,
         std::int64_t at, const ClipEnvelope& envelope, bool reverse) {
  const auto channels = format.ChannelCount();
  const auto frames = bytes.size() / (channels * sizeof(std::int16_t));
  for (std::size_t frame = 0; frame < frames; ++frame) {
    const auto gain = envelope.Volume(at + frame, format.sample_rate);
    const auto source = reverse ? frames - 1 - frame : frame;
    for (std::size_t channel = 0; channel < channels; ++channel) {
      const auto offset = (source * channels + channel) * sizeof(std::int16_t);
      std::int16_t value;
      std::memcpy(&value, bytes.data() + offset, sizeof(value));
      out[frame * channels + channel] += std::lround(value * gain);
    }
  }
}

} // namespace

void AudioSystem::update(entityx::EntityManager& entities, entityx::EventManager&, entityx::TimeDelta) {
  auto root = SceneRoot(entities);
  auto block = root.component<AudioBlockEvaluation>();
  const auto sources = root.component<const TimelineServices>();
  const auto& format = block->format;
  const auto start = ExactTicks(block->start, format.sample_rate), end = start + block->samples;
  const auto channels = format.ChannelCount();
  const auto live = entities.entities_with_components<LivePcmInput>();
  if (!sources && live.begin() != live.end()) {
    auto first = *live.begin();
    auto next = live.begin();
    ++next;
    if (next == live.end() && IsEnabled(first) && !Robot(first)) {
      const auto& pcm = first.component<LivePcmInput>()->frame;
      if (pcm.pts == block->start && pcm.sample_count == block->samples && pcm.format == format) {
        block->output = pcm;
        return;
      }
    }
  }

  std::vector<std::int64_t> sum(std::size_t(block->samples) * channels);
  if (sources) {
    entities.each<MediaSource, TimeRange, SourceTiming, AudioMix>([&](entityx::Entity clip,
        const MediaSource& media, const TimeRange& range, const SourceTiming& timing, const AudioMix& mix) {
      if (!IsEnabled(clip) || !media.audio_track) return;
      const auto& track = *media.audio_track;
      const auto begin = AtScale(range.start, format.sample_rate).ticks;
      const auto finish = AtScale(range.end, format.sample_rate).ticks;
      auto from = std::max(start, begin), to = std::min(end, finish);
      const bool in_composition = clip.has_component<CompositionMember>();
      if (in_composition) {
        const auto owner = clip.component<const SpatialParent>()->entity;
        if (!owner || !IsEnabled(owner)) return;
        const auto& bounds = *owner.component<const TimeRange>();
        from = std::max(from, AtScale(bounds.start, format.sample_rate).ticks);
        to = std::min(to, AtScale(bounds.end, format.sample_rate).ticks);
      }
      if (from >= to || mix.muted || !mix.gain) return;
      const auto& movie = sources->movie(media.resource);
      const TimeRange source{Add(timing.trim.start, track.source_offset), Add(timing.trim.end, track.source_offset)};
      auto sampling = track.sampling_range.value_or(source);
      if (in_composition) {
        sampling.start = std::max(sampling.start, movie.audio_range.start, Before);
        sampling.end = std::min(sampling.end, movie.audio_range.end, Before);
        if (!Before(sampling.start, sampling.end)) return;
      }
      ValidateMediaTrack(track.track, sampling, movie, media::TrackKind::Audio);
      const auto trim = AtScale(sampling.start, movie.pcm.sample_rate).ticks;
      const auto length = AtScale(sampling.end, movie.pcm.sample_rate).ticks - trim;
      if (length <= 0) return;

      // Keep resampling and voice phase on the original clock when a cut changes the visible bounds.
      const auto skipped = timing.reverse ? Difference(sampling.end, source.end) : Difference(source.start, sampling.start);
      const auto sample_start = Difference(range.start, skipped);
      const auto sample_end = Add(sample_start, Difference(sampling.end, sampling.start));
      const auto sample_begin = AtScale(sample_start, format.sample_rate).ticks;
      const auto sample_finish = AtScale(sample_end, format.sample_rate).ticks;
      if (in_composition) {
        from = std::max(from, sample_begin);
        to = std::min(to, sample_finish);
        if (from >= to) return;
      }
      const auto fade_begin = AtScale(Difference(range.start, mix.fade_in_elapsed), format.sample_rate).ticks;
      const auto fade_end = AtScale(Add(range.end, mix.fade_out_remaining), format.sample_rate).ticks;
      const ClipEnvelope envelope{fade_begin, fade_end, AtScale(mix.fade_in, format.sample_rate).ticks,
                                  AtScale(mix.fade_out, format.sample_rate).ticks, sample_begin, mix.gain, Robot(clip)};
      auto at = from;
      sources->audio.Read(clip, track, movie, format, trim, length, sample_finish - sample_begin,
          timing.reverse, from - sample_begin, to - from, block->stop, [&](auto bytes, bool reverse) {
        Mix(std::span(sum).subspan(std::size_t(at - start) * channels), bytes, format, at, envelope, reverse);
        at += bytes.size() / (channels * sizeof(std::int16_t));
      });
    });
    sources->audio.FinishBlock();
  }

  entities.each<LivePcmInput>([&](entityx::Entity input, const LivePcmInput& pcm) {
    if (!IsEnabled(input)) return;
    const auto& frame = pcm.frame;
    if (frame.pts != block->start || frame.sample_count != block->samples || frame.format != format)
      throw std::invalid_argument("Live PCM must match the current audio block");
    Mix(sum, frame.planes.front().AsBytes(), format, start, {0, end, 0, 0, 0, 1.0F, Robot(input)}, false);
  });
  auto samples = std::make_shared<std::vector<std::int16_t>>(sum.size());
  std::ranges::transform(sum, samples->begin(), [](const auto value) {
    return static_cast<std::int16_t>(std::clamp<std::int64_t>(value, -32768, 32767));
  });
  block->output = {format, {start, format.sample_rate}, block->samples,
                   {BufferReference(std::as_bytes(std::span(*samples)), samples)}};
}

AudioFrame EvaluateAudioBlock(RenderScene& scene, MediaTimestamp start, std::uint32_t samples, AudioFormat format, std::stop_token stop) {
  auto root = scene.Root();
  auto block = root.assign<AudioBlockEvaluation>(start, samples, format);
  struct Release {
    entityx::Entity root;

    ~Release() { root.remove<AudioBlockEvaluation>(); }
  } release{root};
  block->stop = stop;
  scene.RunPhase(SceneSystemPhase::BeforeAudio, stop);
  scene.RunPhase(SceneSystemPhase::Audio, stop);
  return std::move(block->output);
}

} // namespace huxerui::avkit::detail
