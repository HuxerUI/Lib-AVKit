#include <pag/decoder.h>
#include <pag/pag.h>

#include <cstring>
#include <deque>
#include <limits>
#include <memory>

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavutil/mem.h>
}

namespace huxerui::avkit::detail {
namespace {

template<class T, void (*Free)(T**)> struct AvDelete {
  void operator()(T* value) const noexcept { Free(&value); }
};

using Codec = std::unique_ptr<AVCodecContext, AvDelete<AVCodecContext, avcodec_free_context>>;
using Frame = std::unique_ptr<AVFrame, AvDelete<AVFrame, av_frame_free>>;
using Packet = std::unique_ptr<AVPacket, AvDelete<AVPacket, av_packet_free>>;
using pag::DecoderResult;

class PagVideoDecoder final : public pag::SoftwareDecoder {
public:
  bool onConfigure(const std::vector<pag::HeaderData>& headers, std::string mime, int width, int height) override {
    if (mime != "video/avc" || width <= 0 || height <= 0 || !frame_) return false;
    const auto* decoder = avcodec_find_decoder(AV_CODEC_ID_H264);
    if (!decoder) return false;
    codec_.reset(avcodec_alloc_context3(decoder));
    if (!codec_) return false;
    width_ = width;
    height_ = height;
    codec_->thread_count = 1;
    std::size_t length = 0;
    for (const auto& header : headers) {
      if (!header.data || !header.length || header.length > std::numeric_limits<int>::max() - length) return false;
      length += header.length;
    }
    if (length) {
      codec_->extradata = static_cast<std::uint8_t*>(av_mallocz(length + AV_INPUT_BUFFER_PADDING_SIZE));
      if (!codec_->extradata) return false;
      codec_->extradata_size = static_cast<int>(length);
      auto* out = codec_->extradata;
      for (const auto& header : headers) {
        std::memcpy(out, header.data, header.length);
        out += header.length;
      }
    }
    return avcodec_open2(codec_.get(), decoder, nullptr) >= 0;
  }

  DecoderResult onSendBytes(void* bytes, std::size_t length, std::int64_t timestamp) override {
    if (!bytes || !length || length > std::numeric_limits<int>::max() || draining_) return DecoderResult::Error;
    Packet packet(av_packet_alloc());
    if (!packet || av_new_packet(packet.get(), static_cast<int>(length)) < 0) return DecoderResult::Error;
    std::memcpy(packet->data, bytes, length);
    packet->pts = timestamp;
    pending_.push_back(std::move(packet));
    return DecoderResult::Success;
  }

  DecoderResult onDecodeFrame() override {
    for (;;) {
      const auto status = avcodec_receive_frame(codec_.get(), frame_.get());
      if (status >= 0) return DecoderResult::Success;
      if (status == AVERROR_EOF) return DecoderResult::TryAgainLater;
      if (status != AVERROR(EAGAIN)) return DecoderResult::Error;
      if (!pending_.empty()) {
        if (avcodec_send_packet(codec_.get(), pending_.front().get()) < 0) return DecoderResult::Error;
        pending_.pop_front();
      } else if (draining_ && !end_sent_) {
        if (avcodec_send_packet(codec_.get(), nullptr) < 0) return DecoderResult::Error;
        end_sent_ = true;
      } else {
        return DecoderResult::TryAgainLater;
      }
    }
  }

  DecoderResult onEndOfStream() override {
    draining_ = true;
    return DecoderResult::Success;
  }

  void onFlush() override {
    pending_.clear();
    avcodec_flush_buffers(codec_.get());
    av_frame_unref(frame_.get());
    draining_ = end_sent_ = false;
  }

  std::unique_ptr<pag::YUVBuffer> onRenderFrame() override {
    if (frame_->width < width_ || frame_->height < height_ ||
        (frame_->format != AV_PIX_FMT_YUV420P && frame_->format != AV_PIX_FMT_YUVJ420P)) return {};
    auto output = std::make_unique<pag::YUVBuffer>();
    for (int plane = 0; plane < 3; ++plane) {
      output->data[plane] = frame_->data[plane];
      output->lineSize[plane] = frame_->linesize[plane];
    }
    return output;
  }

private:
  Codec codec_;
  Frame frame_{av_frame_alloc()};
  std::deque<Packet> pending_;
  int width_{}, height_{};
  bool draining_{}, end_sent_{};
};

class PagVideoDecoderFactory final : public pag::SoftwareDecoderFactory {
  std::unique_ptr<pag::SoftwareDecoder> createSoftwareDecoder() override {
    return std::make_unique<PagVideoDecoder>();
  }
};

} // namespace

void ConfigurePagVideoDecoder() {
  static PagVideoDecoderFactory factory;
  static const bool registered = (pag::PAGVideoDecoder::RegisterSoftwareDecoderFactory(&factory), true);
  (void)registered;
}

} // namespace huxerui::avkit::detail
