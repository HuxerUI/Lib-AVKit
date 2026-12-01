#pragma once

#include "texture_bridge.h"

#include <cstring>

// Include the platform OpenGL declarations before this header.
namespace huxerui::avkit::render::detail {

class GlAnalysisReadback final : public BgfxAnalysisReadback {
public:
  ~GlAnalysisReadback() override {
    if (fence_) glDeleteSync(fence_);
    if (buffer_) glDeleteBuffers(1, &buffer_);
    if (framebuffer_) glDeleteFramebuffers(1, &framebuffer_);
  }

  bool Submit(std::uint64_t texture, PixelSize size) override {
    if (!framebuffer_) glGenFramebuffers(1, &framebuffer_);
    if (!buffer_) glGenBuffers(1, &buffer_);
    if (!framebuffer_ || !buffer_) return false;
    GLint previous_framebuffer{}, previous_buffer{};
    glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &previous_framebuffer);
    glGetIntegerv(GL_PIXEL_PACK_BUFFER_BINDING, &previous_buffer);
    glBindFramebuffer(GL_READ_FRAMEBUFFER, framebuffer_);
    glFramebufferTexture2D(GL_READ_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, static_cast<GLuint>(texture), 0);
    if (glCheckFramebufferStatus(GL_READ_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE) {
      glBindBuffer(GL_PIXEL_PACK_BUFFER, buffer_);
      const auto bytes = std::size_t(size.width) * size.height * 4;
      if (bytes_ != bytes) {
        glBufferData(GL_PIXEL_PACK_BUFFER, bytes, nullptr, GL_STREAM_READ);
        bytes_ = bytes;
      }
      constexpr GLenum pack_state[]{GL_PACK_ALIGNMENT, GL_PACK_ROW_LENGTH, GL_PACK_SKIP_PIXELS, GL_PACK_SKIP_ROWS};
      GLint previous_pack[4]{};
      for (std::size_t index = 0; index != 4; ++index) {
        glGetIntegerv(pack_state[index], &previous_pack[index]);
        glPixelStorei(pack_state[index], index == 0 ? 4 : 0);
      }
      glReadPixels(0, 0, size.width, size.height, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
      const auto error = glGetError();
      for (std::size_t index = 0; index != 4; ++index) glPixelStorei(pack_state[index], previous_pack[index]);
      if (error == GL_NO_ERROR) fence_ = glFenceSync(GL_SYNC_GPU_COMMANDS_COMPLETE, 0);
      else bytes_ = 0;
    }
    glFramebufferTexture2D(GL_READ_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, 0, 0);
    glBindFramebuffer(GL_READ_FRAMEBUFFER, previous_framebuffer);
    glBindBuffer(GL_PIXEL_PACK_BUFFER, previous_buffer);
    if (fence_) glFlush();
    return fence_ != nullptr;
  }

  Status TryCopy(std::span<std::byte> pixels) override {
    const auto state = glClientWaitSync(fence_, 0, 0);
    if (state == GL_TIMEOUT_EXPIRED) return Status::Pending;
    glDeleteSync(fence_);
    fence_ = nullptr;
    if (state == GL_WAIT_FAILED) return Status::Failed;
    if (pixels.empty()) return Status::Ready;
    GLint previous{};
    glGetIntegerv(GL_PIXEL_PACK_BUFFER_BINDING, &previous);
    glBindBuffer(GL_PIXEL_PACK_BUFFER, buffer_);
    const auto* data = glMapBufferRange(GL_PIXEL_PACK_BUFFER, 0, pixels.size(), GL_MAP_READ_BIT);
    if (data) std::memcpy(pixels.data(), data, pixels.size());
    const bool copied = data && glUnmapBuffer(GL_PIXEL_PACK_BUFFER);
    glBindBuffer(GL_PIXEL_PACK_BUFFER, previous);
    return copied ? Status::Ready : Status::Failed;
  }

private:
  GLuint framebuffer_{}, buffer_{};
  GLsync fence_{};
  std::size_t bytes_{};
};

} // namespace huxerui::avkit::render::detail
