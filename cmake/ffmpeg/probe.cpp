#include <exception>
#include <iostream>
#include <stdexcept>
#include <string>

#include <huxerui/avkit/file_movie.h>

int main(int argc, char** argv) {
  using namespace huxerui;
  using namespace huxerui::avkit;
  using namespace huxerui::media;

  if (argc > 2) {
    std::cerr << "Usage: avkit_ffmpeg_probe [movie]\n";
    return 2;
  }
  try {
    const CodecProviders providers{.software = CreateFFmpegCodecProvider()};
    auto settings = FileExportSettings::Sdr({64, 64});
    settings.policy = CodecPolicy::SoftwareOnly;
    const auto video = ProbeVideoExport(providers, settings);
    if (!video.Succeeded()) throw std::runtime_error(video.Error().message);

    AudioEncoderConfig audio_config;
    audio_config.input = {48000, AudioSampleFormat::S16, AudioPacking::Interleaved, AudioChannelLayout::Mono};
    const auto audio = providers.software->Probe(audio_config);
    if (!audio.Succeeded()) throw std::runtime_error(audio.Error().message);
    std::cout << "FFmpeg H.264 and AAC encoders opened\n";

    if (argc == 2) {
      const auto movie = ImportMovie(File(std::string(argv[1])));
      MovieReader reader(movie, providers, CodecPolicy::SoftwareOnly);
      if (!reader.ReadVideo()) throw std::runtime_error("FFmpeg did not decode a video frame");
      if (movie.HasAudio() && !reader.ReadAudio()) throw std::runtime_error("FFmpeg did not decode an audio block");
      std::cout << "FFmpeg decoded the supplied movie\n";
    }
  } catch (const std::exception& error) {
    std::cerr << error.what() << '\n';
    return 1;
  }
}
