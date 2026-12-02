#include "audio_beats.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <span>
#include <stdexcept>

#include "support/cancellation.h"
#include "support/media_time.h"

namespace huxerui::avkit::detail {
namespace {

// The energy envelope uses a 10 ms grid, keeping only a few hundred bytes per second of audio.
constexpr std::uint32_t kHopsPerSecond = 100;
constexpr std::int64_t kShortestBeat = 28, kLongestBeat = 100;

struct Onset {
  std::int64_t hop;
  float strength;
};

std::vector<float> ReadNovelty(const MovieAsset& source, CodecPolicy policy, std::stop_token stop) {
  const auto rate = source.pcm.sample_rate;
  const auto channels = source.pcm.ChannelCount();
  if (rate < kHopsPerSecond || !channels || channels > 8)
    throw std::invalid_argument("Beat analysis requires a supported PCM sample rate and channel layout");
  std::uint32_t phase = 0;
  const auto next_hop = [&] {
    phase += rate % kHopsPerSecond;
    const auto count = rate / kHopsPerSecond + phase / kHopsPerSecond;
    phase %= kHopsPerSecond;
    return count;
  };
  auto hop = next_hop();
  const auto first = AtScale(source.audio_range.start, rate).ticks;
  const auto end = AtScale(source.audio_range.end, rate).ticks;
  MovieReader reader(source, media::TrackKind::Audio, {first, rate}, policy);
  const auto low_pass = 1.0F - std::exp(-1131.0F / rate);
  std::array<float, 8> low{};
  std::array<float, 2> previous{};
  std::vector<float> novelty;
  float bass = 0, treble = 0;
  std::uint32_t samples = 0;
  const auto finish = [&] {
    const auto scale = 1.0F / (samples * channels);
    const std::array energy{std::log1p(24 * std::sqrt(bass * scale)),
                            std::log1p(24 * std::sqrt(treble * scale))};
    novelty.push_back(0.65F * std::max(0.0F, energy[0] - previous[0]) +
                      0.35F * std::max(0.0F, energy[1] - previous[1]));
    previous = energy;
    samples = 0;
    bass = treble = 0;
    hop = next_hop();
  };
  while (const auto frame = reader.ReadAudio(stop)) {
    const auto pts = AtScale(frame->pts, rate).ticks;
    const auto count = std::clamp<std::int64_t>(end - pts, 0, frame->sample_count);
    const auto bytes = frame->planes.front().AsBytes();
    for (std::int64_t i = 0; i < count; ++i) {
      for (std::size_t channel = 0; channel < channels; ++channel) {
        std::int16_t pcm;
        std::memcpy(&pcm, bytes.data() + (i * channels + channel) * sizeof(pcm), sizeof(pcm));
        const auto sample = pcm / 32768.0F;
        low[channel] += low_pass * (sample - low[channel]);
        const auto high = sample - low[channel];
        bass += low[channel] * low[channel];
        treble += high * high;
      }
      if (++samples == hop) finish();
    }
    if (pts + count >= end) break;
  }
  if (samples) finish();
  return novelty;
}

std::vector<Onset> FindOnsets(std::span<const float> novelty, std::stop_token stop) {
  constexpr std::int64_t neighborhood = 12, separation = 10;
  std::vector<Onset> attacks;
  const auto size = static_cast<std::int64_t>(novelty.size());
  for (std::int64_t at = 0; at < size; ++at) {
    if (!(at % 256)) CheckCancelled(stop);
    const auto peak = novelty[at];
    if (peak < 0.045F || (at && novelty[at - 1] >= peak) || (at + 1 < size && novelty[at + 1] > peak)) continue;
    float sum = 0, max = 0;
    const auto first = std::max<std::int64_t>(0, at - neighborhood);
    const auto end = std::min(size, at + neighborhood + 1);
    for (auto i = first; i < end; ++i) {
      sum += novelty[i];
      max = std::max(max, novelty[i]);
    }
    if (peak < 0.30F * max || peak < 2.4F * sum / (end - first)) continue;
    auto begin = at;
    while (begin > first && begin > at - 3 && novelty[begin - 1] >= 0.15F * peak) --begin;
    if (!attacks.empty() && begin - attacks.back().hop < separation) {
      if (peak > attacks.back().strength) attacks.back() = {begin, peak};
    } else {
      attacks.push_back({begin, peak});
    }
  }
  return attacks;
}

std::int64_t EstimatePeriod(std::span<const Onset> attacks, std::int64_t center) {
  constexpr std::int64_t radius = 220;
  std::array<float, kLongestBeat + 1> support{};
  const auto first = std::ranges::lower_bound(attacks, center - radius, {}, &Onset::hop);
  for (auto a = first; a != attacks.end() && a->hop < center + radius; ++a) {
    for (auto b = a + 1; b != attacks.end() && b->hop <= a->hop + kLongestBeat; ++b) {
      const auto distance = b->hop - a->hop;
      const auto locality = 1.0F - 0.6F * std::min(1.0F, float(std::abs((a->hop + b->hop) / 2 - center)) / radius);
      for (auto lag = std::max(kShortestBeat, distance - 2); lag <= std::min(kLongestBeat, distance + 2); ++lag) {
        const auto match = 1.0F - 0.25F * std::abs(lag - distance);
        support[lag] += match * locality * a->strength * b->strength;
      }
    }
  }
  const auto score = [&](std::int64_t lag) {
    // A recurring double interval also supports the shorter pulse when attacks occur on it.
    const auto doubled = 2 * lag <= kLongestBeat ? support[2 * lag] : 0.0F;
    return support[lag] + 0.35F * std::min(support[lag], doubled);
  };
  auto best = kShortestBeat;
  for (auto lag = kShortestBeat + 1; lag <= kLongestBeat; ++lag)
    if (score(lag) > score(best)) best = lag;
  return support[best] > 0 ? best : 0;
}

void TrackPassage(std::span<const Onset> attacks, std::vector<std::int64_t>& beats, std::stop_token stop) {
  if (attacks.size() < 3) return;
  struct Path {
    float score;
    std::size_t previous;
  };
  std::vector<Path> paths;
  paths.reserve(attacks.size());
  std::size_t last = 0;
  for (std::size_t i = 0; i < attacks.size(); ++i) {
    CheckCancelled(stop);
    const auto& attack = attacks[i];
    const auto period = EstimatePeriod(attacks, attack.hop);
    const auto reward = 0.65F + std::min(1.0F, attack.strength);
    Path best{reward, i};
    for (auto j = i; period && j > 0;) {
      --j;
      const auto distance = attack.hop - attacks[j].hop;
      if (distance > 2 * kLongestBeat) break;
      if (distance < kShortestBeat) continue;
      const auto steps = distance > 1.5F * period ? 2 : 1;
      const auto error = std::abs(float(distance) / (steps * period) - 1);
      if (error > 0.40F) continue;
      const auto score = paths[j].score + reward - 2.2F * error - (steps - 1) * 0.45F;
      if (score > best.score) best = {score, j};
    }
    paths.push_back(best);
    if (best.score > paths[last].score) last = i;
  }
  const auto offset = beats.size();
  for (;;) {
    beats.push_back(attacks[last].hop);
    const auto previous = paths[last].previous;
    if (previous == last) break;
    last = previous;
  }
  if (beats.size() - offset < 3) beats.resize(offset);
  else std::reverse(beats.begin() + offset, beats.end());
}

} // namespace

std::vector<media::MediaTimestamp> AnalyzeBeats(const MovieAsset& source, CodecPolicy policy, std::stop_token stop) {
  const auto attacks = FindOnsets(ReadNovelty(source, policy, stop), stop);
  std::vector<std::int64_t> beats;
  std::size_t first = 0;
  for (std::size_t i = 1; i <= attacks.size(); ++i) {
    if (i < attacks.size() && attacks[i].hop - attacks[i - 1].hop <= 2 * kLongestBeat) continue;
    TrackPassage(std::span(attacks).subspan(first, i - first), beats, stop);
    first = i;
  }
  std::vector<media::MediaTimestamp> times;
  times.reserve(beats.size());
  for (const auto hop : beats) {
    const auto at = Add(source.audio_range.start, {hop, kHopsPerSecond});
    if (Before(at, source.audio_range.end)) times.push_back(at);
  }
  return times;
}

} // namespace huxerui::avkit::detail
