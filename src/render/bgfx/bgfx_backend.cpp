#include "render/bgfx/backend.h"

#include <map>
#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <deque>
#include <limits>
#include <span>
#include <stdexcept>
#include <utility>

#include "render_lease.h"
#include "render/face_beauty_reference.h"
#include "render/render_passes.h"
#include "texture_bridge.h"
#include "support/geometry.h"
#include "avkit_fs_composite.h"
#include "avkit_fs_masked_blend.h"
#include "avkit_vs_composite.h"
#include "avkit_fs_effect.h"
#include "avkit_vs_effect.h"
#if defined(__APPLE__)
#include <TargetConditionals.h>
#endif

namespace huxerui::avkit::render {

namespace {

using detail::Draw;
using detail::PassImageSlot;
using detail::PassRequest;
using detail::RenderPasses;
using detail::TextureAccess;
using detail::TextureBacking;
using detail::IsColorImageFormat;

static_assert(BGFX_CONFIG_MULTITHREADED == 0, "The bgfx compositor requires inline submission");

constexpr std::uint64_t kSamplerFlags =
    BGFX_SAMPLER_U_CLAMP | BGFX_SAMPLER_V_CLAMP | BGFX_SAMPLER_POINT;
constexpr std::uint32_t kCoverageSamplerFlags = BGFX_SAMPLER_U_CLAMP | BGFX_SAMPLER_V_CLAMP;
const detail::CompositeShaders kCompositeShaders{avkit_vs_composite, avkit_fs_composite, avkit_fs_masked_blend,
                                                  avkit_vs_effect, avkit_fs_effect};

std::optional<ShaderTarget> ActiveShaderProfile() {
  switch (bgfx::getRendererType()) {
    case bgfx::RendererType::Metal:
#if defined(__APPLE__) && TARGET_OS_IPHONE
      return ShaderTarget::MetalIOS;
#else
      return ShaderTarget::MetalMacOS;
#endif
    case bgfx::RendererType::OpenGLES:
#if defined(__EMSCRIPTEN__)
      return ShaderTarget::WebGL;
#else
      return ShaderTarget::GLESAndroid;
#endif
    case bgfx::RendererType::Direct3D11: return ShaderTarget::D3D11;
    case bgfx::RendererType::Vulkan: return ShaderTarget::Vulkan;
    case bgfx::RendererType::OpenGL: return ShaderTarget::OpenGL;
    default: return std::nullopt;
  }
}
class BgfxContext {
public:
  explicit BgfxContext(const bgfx::Init& init) {
    if (!bgfx::init(init)) {
      throw std::runtime_error("Could not initialize the bgfx renderer selected for this platform");
    }
  }

  ~BgfxContext() { bgfx::shutdown(); }

  BgfxContext(const BgfxContext&) = delete;

  BgfxContext& operator=(const BgfxContext&) = delete;
};

bgfx::TextureFormat::Enum BgfxFormat(PixelFormat format) {
  switch (format) {
    case PixelFormat::Rgba8Unorm: return bgfx::TextureFormat::RGBA8;
    case PixelFormat::Bgra8Unorm: return bgfx::TextureFormat::BGRA8;
    case PixelFormat::R8Unorm: return bgfx::TextureFormat::R8;
    case PixelFormat::R32Float: return bgfx::TextureFormat::R32F;
  }
  throw std::invalid_argument("Unsupported bgfx texture format");
}

std::size_t RowBytes(ImageInfo image) {
  const auto width = std::size_t(image.size.width);
  return image.format == PixelFormat::R8Unorm ? width : width * 4;
}

bgfx::TextureHandle CreateTexture(ImageInfo image, std::uint64_t flags,
                                  const bgfx::Memory* memory = nullptr, std::uint64_t external = 0) {
  return bgfx::createTexture2D(static_cast<std::uint16_t>(image.size.width),
                              static_cast<std::uint16_t>(image.size.height), false, 1,
                              BgfxFormat(image.format), flags | kSamplerFlags, memory, external);
}

template<class Handle> void Destroy(Handle handle) {
  if (bgfx::isValid(handle)) bgfx::destroy(handle);
}

struct Vertex {
  float x, y, z, u, v;
};

bgfx::VertexBufferHandle CreateQuad() {
  const Vertex vertices[] = {
      {-1.0F, +1.0F, 0.0F, 0.0F, 0.0F},
      {-1.0F, -1.0F, 0.0F, 0.0F, 1.0F},
      {+1.0F, +1.0F, 0.0F, 1.0F, 0.0F},
      {+1.0F, -1.0F, 0.0F, 1.0F, 1.0F},
  };
  bgfx::VertexLayout layout;
  layout.begin()
      .add(bgfx::Attrib::Position, 3, bgfx::AttribType::Float)
      .add(bgfx::Attrib::TexCoord0, 2, bgfx::AttribType::Float)
      .end();
  return bgfx::createVertexBuffer(bgfx::copy(vertices, sizeof(vertices)), layout);
}

struct ClipQuad {
  std::array<float, 4> destination;
  std::array<float, 4> off_diagonal{};
};

ClipQuad Destination(const Draw& draw) {
  const auto& map = draw.local_to_target;
  const auto x = float(2.0 * map.translate_x + map.m11 + map.m21 - 1.0);
  const auto y = float(1.0 - 2.0 * map.translate_y - map.m12 - map.m22);
  return {{x, y, map.m11, map.m22}, {-map.m21, -map.m12, 0, 0}};
}

struct Target {
  std::shared_ptr<const TextureBacking> storage;
  bgfx::TextureHandle texture = BGFX_INVALID_HANDLE;
  bgfx::FrameBufferHandle framebuffer = BGFX_INVALID_HANDLE;
  PixelSize size;
};

enum class Transfer : std::uint8_t { Identity, Bt709ToSrgb, SrgbToBt709 };

struct UploadedTexture final : TextureBacking {
  explicit UploadedTexture(bgfx::TextureHandle handle) : handle(handle) {}

  bgfx::TextureHandle handle;
};

struct TransferTextureStorage final : TextureBacking {
  TransferTextureStorage(std::shared_ptr<const TextureBacking> texture, Transfer transfer)
      : texture(std::move(texture)), transfer(transfer) {}
  std::shared_ptr<const TextureBacking> texture;
  Transfer transfer;
};

void DestroyTarget(const Target& target) {
  Destroy(target.framebuffer);
  Destroy(target.texture);
}

struct Job {
  RenderTicket ticket;
  PassRequest request;
  const Target* target;
  bool ready{};
  bool failed{};
};

struct AnalysisJob {
  std::shared_ptr<detail::PendingAnalysisImage> result;
  Texture source;
  SourceSampling sampling;
  PixelSize size;
};

class BgfxBackend final : public RenderBackend {
public:
  BgfxBackend(ImageInfo image, const bgfx::Init& init, detail::BgfxRenderLease lease,
              std::unique_ptr<detail::BgfxTextureBridge> bridge, std::size_t output_slots)
      : lease_(std::move(lease)), image_(image), bridge_(std::move(bridge)), targets_(output_slots), context_(init) {}

  void Initialize(const detail::CompositeShaders& shaders) {
    if (!FitsDevice(image_.size)) {
      throw std::invalid_argument("The output dimensions exceed the bgfx texture limit");
    }

    const auto load = [](std::span<const std::uint8_t> shader) {
      return bgfx::createShader(bgfx::copy(shader.data(), static_cast<std::uint32_t>(shader.size())));
    };
    auto vertex = load(shaders.vertex);
    auto fragment = load(shaders.fragment);
    auto masked_fragment = load(shaders.masked_fragment);
    if (!bgfx::isValid(vertex) || !bgfx::isValid(fragment) || !bgfx::isValid(masked_fragment)) {
      Destroy(vertex);
      Destroy(fragment);
      Destroy(masked_fragment);
      throw std::runtime_error("Could not load the bgfx composite shaders");
    }
    program_ = bgfx::createProgram(vertex, fragment);
    masked_program_ = bgfx::createProgram(vertex, masked_fragment);
    Destroy(vertex);
    Destroy(fragment);
    Destroy(masked_fragment);
    effect_vertex_ = load(shaders.effect_vertex);
    auto effect_fragment = load(shaders.effect_fragment);
    if (bgfx::isValid(effect_vertex_) && bgfx::isValid(effect_fragment))
      builtin_effect_ = bgfx::createProgram(effect_vertex_, effect_fragment);
    Destroy(effect_fragment);
    for (std::size_t slot = 0; slot < effect_samplers_.size(); ++slot)
      effect_samplers_[slot] = bgfx::createUniform(("s_effect" + std::to_string(slot)).c_str(), bgfx::UniformType::Sampler);
    effect_frame_ = bgfx::createUniform("u_effect_frame", bgfx::UniformType::Vec4);
    effect_size_ = bgfx::createUniform("u_effect_size", bgfx::UniformType::Vec4);
    effect_params_ = bgfx::createUniform("u_effect_params", bgfx::UniformType::Vec4, 4);
    effect_color_ = bgfx::createUniform("u_effect_color", bgfx::UniformType::Vec4, 4);
    effect_uv_ = bgfx::createUniform("u_effect_uv", bgfx::UniformType::Vec4, 8);
    sampler_ = bgfx::createUniform("s_source", bgfx::UniformType::Sampler);
    incoming_sampler_ = bgfx::createUniform("s_incoming", bgfx::UniformType::Sampler);
    mask_sampler_ = bgfx::createUniform("s_mask", bgfx::UniformType::Sampler);
    depth_sampler_ = bgfx::createUniform("s_depth", bgfx::UniformType::Sampler);
    face_sampler_ = bgfx::createUniform("s_face_source", bgfx::UniformType::Sampler);
    input_flips_ = bgfx::createUniform("u_input_flips", bgfx::UniformType::Vec4);
    input_color_ = bgfx::createUniform("u_input_color", bgfx::UniformType::Vec4);
    mask_parameters_ = bgfx::createUniform("u_mask_parameters", bgfx::UniformType::Vec4);
    mask_region_ = bgfx::createUniform("u_mask_region", bgfx::UniformType::Vec4);
    sampling_ = bgfx::createUniform("u_sampling", bgfx::UniformType::Vec4, 6);
    occlusion_ = bgfx::createUniform("u_occlusion", bgfx::UniformType::Vec4, 5);
    beauty_ = bgfx::createUniform("u_face_beauty", bgfx::UniformType::Vec4, 8);
    eye_warp_ = bgfx::createUniform("u_eye_warp", bgfx::UniformType::Vec4, 3);
    eye_reference_ = bgfx::createUniform("u_eye_reference", bgfx::UniformType::Vec4, 11);
    skin_brightening_ = bgfx::createUniform("u_skin_brightening", bgfx::UniformType::Vec4, 13);
    face_reference_ = bgfx::createUniform("u_face_reference", bgfx::UniformType::Vec4, 13);
    lipstick_ = bgfx::createUniform("u_lipstick", bgfx::UniformType::Vec4, 22);
    lip_tracking_ = bgfx::createUniform("u_lip_tracking", bgfx::UniformType::Vec4, 12);
    destination_ = bgfx::createUniform("u_destination", bgfx::UniformType::Vec4);
    off_diagonal_ = bgfx::createUniform("u_off_diagonal", bgfx::UniformType::Vec4);
    top_left_ = CreateQuad();
    if (!bgfx::isValid(builtin_effect_) || !bgfx::isValid(effect_frame_) || !bgfx::isValid(effect_size_) ||
        !bgfx::isValid(effect_params_) || !bgfx::isValid(effect_color_) || !bgfx::isValid(effect_uv_) ||
        !std::ranges::all_of(effect_samplers_, [](auto handle) { return bgfx::isValid(handle); }) ||
        !bgfx::isValid(program_) || !bgfx::isValid(masked_program_) || !bgfx::isValid(sampler_) ||
        !bgfx::isValid(incoming_sampler_) || !bgfx::isValid(mask_sampler_) || !bgfx::isValid(input_flips_) ||
        !bgfx::isValid(input_color_) || !bgfx::isValid(mask_parameters_) || !bgfx::isValid(mask_region_) || !bgfx::isValid(destination_) ||
        !bgfx::isValid(off_diagonal_) || !bgfx::isValid(top_left_) || !bgfx::isValid(sampling_) ||
        !bgfx::isValid(depth_sampler_) || !bgfx::isValid(occlusion_) || !bgfx::isValid(beauty_) ||
        !bgfx::isValid(face_sampler_) || !bgfx::isValid(face_reference_) || !bgfx::isValid(skin_brightening_) ||
        !bgfx::isValid(eye_warp_) || !bgfx::isValid(eye_reference_) ||
        !bgfx::isValid(lipstick_) || !bgfx::isValid(lip_tracking_)) {
      throw std::runtime_error("Could not create the composite program or quad");
    }

    const auto format = BgfxFormat(image_.format);
    if (!bgfx::isTextureValid(0, false, 1, format, BGFX_TEXTURE_RT)) {
      throw std::invalid_argument("The renderer does not support the composite target format");
    }
    if (!bridge_) {
      completion_ = CreateReadback({1, 1});
      if (!bgfx::isValid(completion_)) throw std::runtime_error("Could not allocate the completion texture");
    }
    for (auto& target : targets_) InitializeOutput(target);
  }

  bool PrepareEffectShader(const std::shared_ptr<const ShaderData>& shader) {
    for (auto it = custom_shaders_.begin(); it != custom_shaders_.end();) {
      if (it->second.source.expired()) {
        Destroy(it->second.program);
        it = custom_shaders_.erase(it);
      } else ++it;
    }
    if (const auto found = custom_shaders_.find(shader.get()); found != custom_shaders_.end())
      return bgfx::isValid(found->second.program);
    if (custom_shaders_.size() >= 32 || shader->inputs.size() > bgfx::getCaps()->limits.maxTextureSamplers) return false;
    const auto profile = ActiveShaderProfile();
    const auto binary = std::ranges::find_if(shader->binaries, [&](const auto& candidate) { return candidate.profile == profile; });
    auto handle = bgfx::ProgramHandle{bgfx::kInvalidHandle};
    if (binary != shader->binaries.end()) {
      const auto load = [](const Bytes& bytes) {
        return bgfx::createShader(bgfx::copy(bytes.data(), static_cast<std::uint32_t>(bytes.size())));
      };
      const auto vertex = binary->vertex.empty() ? effect_vertex_ : load(binary->vertex);
      const auto fragment = load(binary->fragment);
      if (bgfx::isValid(vertex) && bgfx::isValid(fragment)) handle = bgfx::createProgram(vertex, fragment);
      Destroy(fragment);
      if (!binary->vertex.empty()) Destroy(vertex);
    }
    custom_shaders_.emplace(shader.get(), CustomShader{shader, handle});
    return bgfx::isValid(handle);
  }

  void ReserveOutputSlots(PixelSize size, std::size_t count) {
    // Auxiliary extents allocate reusable targets on demand as outputs are leased.
    if (size != image_.size) return;
    auto primary = static_cast<std::size_t>(std::ranges::count(targets_, image_.size, &Target::size));
    while (primary < count) {
      AppendOutput(image_);
      ++primary;
    }
  }

  ~BgfxBackend() override {
    for (std::size_t index = 0; index <= offscreen_targets_.size(); ++index)
      bgfx::resetView(static_cast<bgfx::ViewId>(index));
    for (const auto& [index, storage] : uploads_) Destroy(bgfx::TextureHandle{index});
    for (const auto& target : targets_) DestroyTarget(target);
    for (const auto& target : offscreen_targets_) DestroyTarget(target);
    if (async_analysis_) async_analysis_->result->finished = true;
    analysis_transfer_.reset();
    DestroyTarget(async_analysis_target_);
    DestroyTarget(analysis_target_);
    Destroy(analysis_readback_);
    Destroy(completion_);
    Destroy(top_left_);
    Destroy(sampler_);
    Destroy(incoming_sampler_);
    Destroy(mask_sampler_);
    Destroy(depth_sampler_);
    Destroy(face_sampler_);
    Destroy(input_flips_);
    Destroy(input_color_);
    Destroy(mask_parameters_);
    Destroy(mask_region_);
    Destroy(sampling_);
    Destroy(occlusion_);
    Destroy(beauty_);
    Destroy(eye_warp_);
    Destroy(eye_reference_);
    Destroy(skin_brightening_);
    Destroy(face_reference_);
    Destroy(lipstick_);
    Destroy(lip_tracking_);
    Destroy(destination_);
    Destroy(off_diagonal_);
    Destroy(masked_program_);
    for (const auto& [key, shader] : custom_shaders_) Destroy(shader.program);
    Destroy(builtin_effect_);
    Destroy(effect_vertex_);
    for (auto handle : effect_samplers_) Destroy(handle);
    Destroy(effect_frame_);
    Destroy(effect_size_);
    Destroy(effect_params_);
    Destroy(effect_color_);
    Destroy(effect_uv_);
    Destroy(program_);
    if (bridge_) {
      bgfx::frame(BGFX_FRAME_FLUSH);
      bridge_->ReleaseOutputResources();
    }
  }

  SubmitResult SubmitPasses(const PassRequest& request) {
    if (job_) return SubmitResult::Success(std::nullopt);
    RetireUploads();
    if (!ValidPlan(request)) return SubmitResult::Failure({RenderErrorCode::InvalidPlan, "Invalid composite passes or inputs"});
    for (const auto& input : request.image_inputs) {
      if (!input.Alpha() || !CanSample(input)) {
        return SubmitResult::Failure({RenderErrorCode::InvalidFrame, "Invalid input surface or texture device"});
      }
    }
    for (const auto& input : request.data_inputs) {
      const auto format = input.Info().format;
      if (format != PixelFormat::R8Unorm && format != PixelFormat::R32Float)
        return SubmitResult::Failure({RenderErrorCode::InvalidFrame, "Expected a coverage or metric depth surface"});
      if (format == PixelFormat::R32Float && !SupportsDepthTexture())
        return SubmitResult::Failure({RenderErrorCode::Unsupported, "The renderer cannot sample an R32Float texture"});
      if (!CanSample(input))
        return SubmitResult::Failure({RenderErrorCode::InvalidFrame, "Invalid data surface or texture device"});
    }
    const auto size = request.plan->target.size;
    auto found = std::ranges::find_if(targets_, [&](const auto& target) {
      return target.size == size && target.storage.use_count() == 1;
    });
    if (found == targets_.end() && size != image_.size) {
      found = std::ranges::find_if(targets_, [&](const auto& target) {
        return target.size != image_.size && target.storage.use_count() == 1;
      });
      if (found == targets_.end() && targets_.size() + std::max(offscreen_targets_.size(), request.plan->offscreen_passes.size()) >=
          bgfx::getCaps()->limits.maxFrameBuffers)
        return SubmitResult::Failure({RenderErrorCode::OutOfMemory, "Too many leased composite framebuffers"});
      if (found == targets_.end()) {
        AppendOutput(request.plan->target);
        found = std::prev(targets_.end());
      } else {
        Target target;
        try {
          InitializeOutput(target, request.plan->target);
        } catch (...) {
          DestroyTarget(target);
          throw;
        }
        DestroyTarget(*found);
        *found = std::move(target);
      }
    }
    if (found == targets_.end()) return SubmitResult::Success(std::nullopt);
    const RenderTicket ticket{next_ticket_++};
    job_.emplace(Job{ticket, request, &*found});
    return SubmitResult::Success(ticket);
  }

  void Pump() override {
    if (!job_ || job_->ready) return;
    job_->failed = !Encode(*job_);
    const bool analysis_encoded = !job_->failed && EncodeQueuedAnalysis();
    if (job_->failed || bridge_) {
      bgfx::frame(BGFX_FRAME_FLUSH);
      if (bridge_) bridge_->WaitForCompletion();
    } else {
      // A one-pixel readback fences the offscreen writes without downloading the output image.
      std::array<std::byte, 4> pixel{};
      ReadTexture(job_->target->texture, completion_, {1, 1}, pixel.data(),
                  static_cast<bgfx::ViewId>(job_->request.plan->offscreen_passes.size() + 1));
    }
    if (analysis_encoded) StartAnalysisTransfer();
    job_->ready = true;
  }

  TakeResult TryTake(RenderTicket ticket) override {
    if (!job_ || job_->ticket != ticket) {
      return TakeResult::Failure({RenderErrorCode::InvalidTicket, "Unknown render ticket"});
    }
    if (!job_->ready) return TakeResult::Success(std::nullopt);
    if (job_->failed) {
      job_.reset();
      return TakeResult::Failure({RenderErrorCode::OutOfMemory, "Could not prepare composite textures"});
    }
    auto output = TextureAccess::Make(job_->request.plan->target, TargetOrigin(), job_->target->storage);
    job_.reset();
    return TakeResult::Success(std::move(output));
  }

  detail::ImportedTexture ImportTexture(const ExternalTexture& texture, const media::VideoFormat* decoded_format) override {
    if (!bridge_) {
      return detail::ImportedTexture::Failure({RenderErrorCode::Unsupported, "No external GPU texture bridge is available"});
    }
    auto input = bridge_->Acquire(texture);
    if (!input.Succeeded()) return input;
    auto& image = input.Value();
    if (!CanSample(image)) {
      return detail::ImportedTexture::Failure({RenderErrorCode::Unsupported, "The GPU image cannot be sampled by this renderer"});
    }
    if (decoded_format && bridge_->SamplesBt709Signal(*decoded_format)) {
      auto storage = std::make_shared<TransferTextureStorage>(TextureAccess::Backing(image), Transfer::Bt709ToSrgb);
      image = TextureAccess::Make(image.Info(), image.Origin(), std::move(storage), image.Alpha());
    }
    return input;
  }

  Result<Texture, RenderError> UploadTexture(const ImagePixels& pixels) override {
    using R = Result<Texture, RenderError>;
    if (!pixels.Validate() || !FitsDevice(pixels.info.size))
      return R::Failure({RenderErrorCode::InvalidFrame, "Invalid pixel rows or texture dimensions"});
    if (!bgfx::isTextureValid(0, false, 1, BgfxFormat(pixels.info.format), BGFX_TEXTURE_NONE))
      return R::Failure({RenderErrorCode::Unsupported, "Unsupported texture upload format"});
    RetireUploads();
    const auto row_bytes = RowBytes(pixels.info);
    const auto size = std::uint64_t(row_bytes) * pixels.info.size.height;
    if (size > std::numeric_limits<std::uint32_t>::max())
      return R::Failure({RenderErrorCode::OutOfMemory, "Texture upload exceeds the bgfx buffer limit"});
    const auto* memory = bgfx::alloc(static_cast<std::uint32_t>(size));
    const auto bytes = pixels.bytes.AsBytes();
    for (std::size_t row = 0; row < pixels.info.size.height; ++row)
      std::memcpy(memory->data + row * row_bytes, bytes.data() + row * pixels.row_bytes, row_bytes);
    const auto handle = CreateTexture(pixels.info, BGFX_TEXTURE_NONE, memory);
    if (!bgfx::isValid(handle))
      return R::Failure({RenderErrorCode::OutOfMemory, "Could not allocate the uploaded texture"});
    try {
      auto storage = std::make_shared<UploadedTexture>(handle);
      uploads_.emplace(handle.idx, storage);
      return R::Success(TextureAccess::Make(pixels.info, pixels.origin, std::move(storage), pixels.alpha));
    } catch (...) {
      Destroy(handle);
      throw;
    }
  }

  bool HasCompletedOutput(const Texture& surface) const { return FindTarget(surface) != nullptr; }


  Texture CreateInteropTexture(ImageInfo image) {
    if (!bridge_ || !IsColorImageFormat(image.format)) throw std::runtime_error("No compatible bgfx interop texture bridge");
    auto storage = bridge_->CreateOutput(image);
    if (!storage) throw std::runtime_error("Cannot create a bgfx interop texture");
    return TextureAccess::Make(image, TargetOrigin(), std::move(storage));
  }

  std::uint64_t InteropTexture(const Texture& image) const {
    return bridge_ ? bridge_->GetTexture(image) : 0;
  }

  detail::EncoderPicture Encode(const Texture& surface, const media::VideoEncoderConfig& config,
                                media::MediaTimestamp pts, std::optional<media::MediaTimestamp> duration) {
    if (surface.Info() != image_ || !FindTarget(surface)) {
      return detail::EncoderPicture::Failure({RenderErrorCode::InvalidFrame, "Expected a completed output lease"});
    }
    using R = detail::EncoderPicture;
    if (!bridge_) return R::Failure({RenderErrorCode::Unsupported, "No external GPU texture bridge is available"});
    if (!bridge_->ExpectsBt709Signal(config)) return bridge_->Encode(surface, config, pts, duration);

    if (!encoder_transfer_) {
      encoder_transfer_ = std::make_shared<RenderPasses>(RenderPasses{image_, {Draw{PassImageSlot::Input(0), Blend::Replace}}, {}});
    }
    auto storage = std::make_shared<TransferTextureStorage>(TextureAccess::Backing(surface), Transfer::SrgbToBt709);
    auto input = TextureAccess::Make(surface.Info(), surface.Origin(), std::move(storage), AlphaMode::Opaque);
    const auto submitted = SubmitPasses({encoder_transfer_, {std::move(input)}, {}});
    if (!submitted.Succeeded() || !submitted.Value())
      return R::Failure({RenderErrorCode::Unsupported, "Cannot submit the GPU encoder color conversion"});
    Pump();
    auto converted = TryTake(*submitted.Value());
    if (!converted.Succeeded() || !converted.Value())
      return R::Failure({RenderErrorCode::Unsupported, "Cannot complete the GPU encoder color conversion"});
    return bridge_->Encode(*converted.Value(), config, pts, duration);
  }

  Result<BufferReference, RenderError> ReadPixels(const Texture& surface) {
    using ResultType = Result<BufferReference, RenderError>;
    const auto* target = FindTarget(surface);
    if (!target) return ResultType::Failure({RenderErrorCode::InvalidFrame, "Expected a completed output lease"});
    const auto size = std::uint64_t(target->size.width) * target->size.height * 4;
    if (size > std::numeric_limits<std::size_t>::max()) {
      return ResultType::Failure({RenderErrorCode::OutOfMemory, "Readback size exceeds addressable memory"});
    }
    auto pixels = std::make_shared<std::vector<std::byte>>(static_cast<std::size_t>(size));
    const auto staging = CreateReadback(target->size);
    if (!bgfx::isValid(staging)) {
      return ResultType::Failure({RenderErrorCode::Unsupported, "Could not allocate a readback texture"});
    }
    ReadTexture(target->texture, staging, target->size, pixels->data(), 0);
    Destroy(staging);
    return ResultType::Success(BufferReference(*pixels, pixels));
  }

  std::optional<ImagePixels> ReadAnalysis(const Texture& input, SourceSampling sampling, PixelSize size) {
    if (job_ || !CanSample(input) || !IsColorImageFormat(input.Info().format) || !FitsDevice(size) ||
        size.width > 640 || size.height > 640)
      return std::nullopt;
    if (analysis_size_ != size) {
      DestroyTarget(analysis_target_);
      Destroy(analysis_readback_);
      analysis_target_ = {};
      analysis_size_ = {};
      analysis_readback_ = CreateReadback(size);
      analysis_target_.texture = CreateTexture({size, image_.format}, BGFX_TEXTURE_RT);
      if (!bgfx::isValid(analysis_readback_) || !bgfx::isValid(analysis_target_.texture)) return std::nullopt;
      analysis_target_.framebuffer = bgfx::createFrameBuffer(1, &analysis_target_.texture, false);
      if (!bgfx::isValid(analysis_target_.framebuffer)) return std::nullopt;
      analysis_size_ = size;
    }
    auto pixels = std::make_shared<Bytes>(std::size_t(size.width) * size.height * 4);
    if (!EncodeAnalysisSample(0, analysis_target_, input, sampling, size)) return std::nullopt;
    bgfx::frame(BGFX_FRAME_FLUSH);
    ReadTexture(analysis_target_.texture, analysis_readback_, size, pixels->data(), 0);
    return ImagePixels{{size, image_.format}, BufferReference(*pixels, pixels), std::size_t(size.width) * 4,
                       TargetOrigin(), AlphaMode::Premultiplied};
  }

  std::shared_ptr<detail::PendingAnalysisImage> QueueAnalysis(const Texture& input, SourceSampling sampling,
                                                             PixelSize size) {
    if (async_analysis_ || !bridge_ || !input.Alpha() || !CanSample(input) || !FitsDevice(size) ||
        size.width > 640 || size.height > 640) return {};
    if (!analysis_transfer_) {
      if (analysis_transfer_unavailable_) return {};
      analysis_transfer_ = bridge_->CreateAnalysisReadback();
      if (!analysis_transfer_) {
        analysis_transfer_unavailable_ = true;
        return {};
      }
    }
    async_analysis_.emplace(AnalysisJob{std::make_shared<detail::PendingAnalysisImage>(), input, sampling, size});
    return async_analysis_->result;
  }

  void PollAnalysis() {
    if (!async_analysis_) return;
    auto& request = *async_analysis_;
    if (request.source) {
      if (request.result.use_count() == 1) async_analysis_.reset();
      return;
    }
    using Status = detail::BgfxAnalysisReadback::Status;
    const bool wanted = request.result.use_count() > 1;
    const auto status = analysis_transfer_->TryCopy(wanted ? std::span<std::byte>(*analysis_bytes_) : std::span<std::byte>{});
    if (status == Status::Pending) return;
    if (status == Status::Ready && wanted) {
      const auto size = request.size;
      request.result->pixels = ImagePixels{{size, PixelFormat::Rgba8Unorm},
          BufferReference(*analysis_bytes_, analysis_bytes_), std::size_t(size.width) * 4,
          TargetOrigin(), AlphaMode::Premultiplied};
    }
    FinishAnalysis();
  }

private:
  void FinishAnalysis() {
    async_analysis_->result->finished = true;
    async_analysis_.reset();
  }

  bool EncodeQueuedAnalysis() {
    if (!async_analysis_ || !async_analysis_->source) return false;
    const auto view = job_->request.plan->offscreen_passes.size() + 1;
    if (async_analysis_->result.use_count() == 1 || view >= bgfx::getCaps()->limits.maxViews) {
      FinishAnalysis();
      return false;
    }
    auto& request = *async_analysis_;
    try {
      if (async_analysis_size_ != request.size) {
        DestroyTarget(async_analysis_target_);
        async_analysis_target_ = {};
        async_analysis_size_ = {};
        InitializeOutput(async_analysis_target_, {request.size, PixelFormat::Rgba8Unorm});
        async_analysis_size_ = request.size;
      }
      if (EncodeAnalysisSample(static_cast<bgfx::ViewId>(view), async_analysis_target_,
                               request.source, request.sampling, request.size)) return true;
    } catch (const std::exception&) {
      // Analysis is optional when the device cannot allocate or import the downsample target.
    }
    FinishAnalysis();
    return false;
  }

  bool EncodeAnalysisSample(bgfx::ViewId view, const Target& output, const Texture& input,
                            SourceSampling sampling, PixelSize size) {
    const PassRequest request{{}, {input}, {}};
    const auto* target = FindTarget(input);
    const auto* upload = FindUpload(input);
    const auto handle = target ? target->texture : upload ? upload->handle :
        CreateTexture(input.Info(), BGFX_TEXTURE_NONE, nullptr, BridgeTexture(input));
    if (!bgfx::isValid(handle)) return false;
    const Draw sample{.image_slot = PassImageSlot::Input(0), .blend = Blend::Replace, .source_sampling = sampling};
    EncodePass(view, output.framebuffer, std::span(&sample, 1), request, std::span(&handle, 1), size);
    if (!target && !upload) Destroy(handle);
    return true;
  }

  void StartAnalysisTransfer() {
    auto& request = *async_analysis_;
    request.source = {};
    const ImageInfo info{request.size, PixelFormat::Rgba8Unorm};
    const auto native = BridgeTexture(TextureAccess::Make(info, TargetOrigin(), async_analysis_target_.storage));
    try {
      const auto bytes = std::size_t(request.size.width) * request.size.height * 4;
      if (!analysis_bytes_ || analysis_bytes_.use_count() > 1)
        analysis_bytes_ = std::make_shared<Bytes>(bytes);
      else
        analysis_bytes_->resize(bytes);
      if (native && analysis_transfer_->Submit(native, request.size)) return;
    } catch (const std::exception&) {
      // A transfer allocation failure keeps the original frame available for presentation.
    }
    FinishAnalysis();
  }

  void InitializeOutput(Target& target) {
    InitializeOutput(target, image_);
  }

  void AppendOutput(ImageInfo image) {
    auto& target = targets_.emplace_back();
    try {
      InitializeOutput(target, image);
    } catch (...) {
      DestroyTarget(target);
      targets_.pop_back();
      throw;
    }
  }

  void InitializeOutput(Target& target, ImageInfo image) {
    target.size = image.size;
    target.storage = bridge_ ? bridge_->CreateOutput(image) : std::make_shared<TextureBacking>();
    const auto handle = bridge_
        ? bridge_->GetTexture(TextureAccess::Make(image, TargetOrigin(), target.storage)) : 0;
    if (bridge_ && handle == 0) throw std::runtime_error("Could not import the platform render target");
    target.texture = CreateTexture(image, BGFX_TEXTURE_RT, nullptr, handle);
    if (!bgfx::isValid(target.texture)) throw std::runtime_error("Could not allocate a bgfx render target");
    target.framebuffer = bgfx::createFrameBuffer(1, &target.texture, false);
    if (!bgfx::isValid(target.framebuffer)) throw std::runtime_error("Could not create the offscreen framebuffer");
  }

  RowOrigin TargetOrigin() const {
    return bgfx::getCaps()->originBottomLeft ? RowOrigin::BottomLeft : RowOrigin::TopLeft;
  }

  const Target* FindTarget(const Texture& surface) const {
    if (!surface || surface.Info().format != image_.format || surface.Origin() != TargetOrigin()) return nullptr;
    const auto& backing = TextureAccess::Backing(surface);
    const auto* transfer = dynamic_cast<const TransferTextureStorage*>(backing.get());
    const auto& storage = transfer ? transfer->texture : backing;
    for (const auto& target : targets_) {
      if (target.size == surface.Info().size && target.storage == storage) return &target;
    }
    return nullptr;
  }

  bgfx::TextureHandle CreateReadback(PixelSize size) const {
    const ImageInfo image{size, image_.format};
    constexpr auto flags = BGFX_TEXTURE_BLIT_DST | BGFX_TEXTURE_READ_BACK;
    if (!bgfx::isTextureValid(0, false, 1, BgfxFormat(image.format), flags)) return BGFX_INVALID_HANDLE;
    return CreateTexture(image, flags);
  }

  static void ReadTexture(bgfx::TextureHandle source, bgfx::TextureHandle staging, PixelSize size,
                          void* pixels, bgfx::ViewId view) {
    bgfx::TextureRegion region, source_region;
    region.init(staging);
    source_region.init(source, 0, 0, static_cast<std::uint16_t>(size.width),
                       static_cast<std::uint16_t>(size.height));
    bgfx::blit(view, region, source_region);
    bgfx::frame(BGFX_FRAME_FLUSH);
    const auto ready = bgfx::read(region, pixels);
    while (static_cast<std::int32_t>(bgfx::frame(BGFX_FRAME_FLUSH) - ready) < 0) {}
  }

  bool ValidPlan(const PassRequest& request) const {
    if (!request.plan || request.plan->target.format != image_.format || !FitsDevice(request.plan->target.size)) return false;
    const auto& limits = bgfx::getCaps()->limits;
    const auto& plan = *request.plan;
    const auto passes = plan.offscreen_passes.size();
    const auto persistent = targets_.size() + std::max(offscreen_targets_.size(), passes);
    const auto needs_bridge = [&](const Texture& input) { return !FindTarget(input) && !FindUpload(input); };
    const auto native_inputs = std::ranges::count_if(request.image_inputs, needs_bridge) +
                               std::ranges::count_if(request.data_inputs, needs_bridge);
    const auto reserved_textures = persistent + uploads_.size() + (bridge_ ? 0 : 1);
    if (passes + (bridge_ ? 1 : 2) > limits.maxViews || persistent > limits.maxFrameBuffers ||
        reserved_textures > limits.maxTextures || std::size_t(native_inputs) > limits.maxTextures - reserved_textures)
      return false;

    auto remaining_draws = std::size_t(limits.maxDrawCalls);
    const auto is_data = [&](std::uint32_t slot, PixelFormat format) {
      return slot < request.data_inputs.size() && request.data_inputs[slot].Info().format == format;
    };
    const auto finite_rect = [](const Rect& rect) {
      return !rect.IsEmpty() && std::isfinite(rect.x) && std::isfinite(rect.y) &&
             std::isfinite(rect.width) && std::isfinite(rect.height);
    };
    const auto validate = [&](std::span<const Draw> draws, std::size_t prior_passes) {
      const auto count = std::max<std::size_t>(1, draws.size());
      if (count > remaining_draws) return false;
      remaining_draws -= count;
      const auto has_color = [&](PassImageSlot slot) {
        return slot.IsInput() ? slot.index < request.image_inputs.size() : slot.index < prior_passes;
      };
      return std::ranges::all_of(draws, [&](const Draw& draw) {
        const auto& matrix = draw.local_to_target;
        const auto determinant = double(matrix.m11) * matrix.m22 - double(matrix.m12) * matrix.m21;
        if (!has_color(draw.image_slot) || determinant == 0 || !(draw.opacity >= 0 && draw.opacity <= 1)) return false;
        const auto quad = Destination(draw);
        const auto finite = [](float value) { return std::isfinite(value); };
        if (!std::ranges::all_of(quad.destination, finite) || !std::ranges::all_of(quad.off_diagonal, finite)) return false;
        if (draw.effect) {
          const auto& effect = *draw.effect;
          return effect.inputs.size() <= effect_samplers_.size() && !effect.inputs.empty() &&
              effect.inputs.size() <= limits.maxTextureSamplers && finite(effect.progress) && finite(effect.linear_progress) &&
              std::ranges::all_of(effect.parameters, finite) &&
              std::ranges::all_of(effect.sides, [](const auto& side) {
                return avkit::detail::IsInvertible(side.transform) && side.opacity >= 0 && side.opacity <= 1;
              }) &&
              std::ranges::all_of(effect.inputs, [&](const auto& input) {
                return input.side >= -1 && input.side < 2 &&
                    (input.image ? has_color(*input.image) : is_data(input.data, PixelFormat::R8Unorm));
              }) && (!effect.shader || (custom_shaders_.contains(effect.shader.get()) &&
                   bgfx::isValid(custom_shaders_.at(effect.shader.get()).program)));
        }
        if (draw.source_sampling && (draw.masked_blend ||
            !avkit::detail::IsFinite(draw.source_sampling->draw_to_source_uv))) return false;
        if (draw.face_beauty) {
          const auto& beauty = *draw.face_beauty;
          const auto amount = [](float value) { return value >= 0 && value <= 1; };
          if (draw.masked_blend || !avkit::detail::IsInvertible(beauty.texture_to_face_uv) ||
              !amount(beauty.smoothing) || !amount(beauty.v_face) ||
              !std::ranges::all_of(beauty.detail_regions, finite_rect)) return false;
          const auto finite_point = [](Point point) { return std::isfinite(point.x) && std::isfinite(point.y); };
          const auto finite_probe = [&](const auto& probe) {
            return finite_point(probe.uv) && std::isfinite(probe.luma) && std::isfinite(probe.chroma);
          };
          if (beauty.source_reference && !std::ranges::all_of(*beauty.source_reference, finite_probe)) return false;
          for (const auto& eye : beauty.eyes) {
            if (!amount(eye.strength) || !finite_point(eye.center) || !finite_point(eye.radius) ||
                (eye.strength > 0 && !(eye.radius.x > 0 && eye.radius.y > 0)) ||
                (eye.reference && !std::ranges::all_of(*eye.reference, finite_probe))) return false;
          }
          if (const auto& skin = beauty.skin) {
            if (!amount(skin->strength) || !amount(skin->luma) || !(skin->chroma >= -1 && skin->chroma <= 1) ||
                !std::ranges::all_of(skin->outline, finite_point)) return false;
          }
          if (const auto& lips = beauty.lips) {
            const auto& color = lips->color;
            if (!amount(lips->strength) || !amount(color.red) || !amount(color.green) || !amount(color.blue) ||
                !finite_rect(lips->bounds) || !std::ranges::all_of(lips->outer, finite_point) ||
                !std::ranges::all_of(lips->inner, finite_point) ||
                !finite_point(lips->motion_hint) ||
                (lips->reference && !std::ranges::all_of(*lips->reference, finite_probe))) return false;
          }
        }
        if (draw.background) {
          const auto& background = *draw.background;
          const auto& color = background.color;
          if (draw.masked_blend || !is_data(background.mask_slot, PixelFormat::R8Unorm) ||
              !avkit::detail::IsFinite(background.draw_to_mask_uv) || !avkit::detail::IsUnitRect(background.valid_uv) ||
              !std::ranges::all_of(std::array{color.red, color.green, color.blue, color.alpha},
                                   [](float value) { return value >= 0 && value <= 1; })) return false;
        }
        if (draw.depth_occlusion) {
          const auto& depth = *draw.depth_occlusion;
          if (draw.masked_blend || draw.blend != Blend::PremultipliedOver ||
              !is_data(depth.depth_slot, PixelFormat::R32Float) || !avkit::detail::IsFinite(depth.target_to_depth_uv) ||
              !avkit::detail::IsUnitRect(depth.valid_uv) || !finite_rect(depth.target_region) ||
              !(depth.layer_depth_meters > 0 && std::isfinite(depth.layer_depth_meters))) return false;
        }
        if (!draw.masked_blend) return true;
        const auto& mask = *draw.masked_blend;
        if (!has_color(mask.incoming_image_slot)) return false;
        const auto& region = mask.mask_region;
        return is_data(mask.mask_slot, PixelFormat::R8Unorm) &&
               std::isfinite(mask.feather) && mask.feather >= 0 && mask.feather <= 1 && finite_rect(region);
      });
    };
    for (std::size_t index = 0; index < passes; ++index) {
      const auto& pass = plan.offscreen_passes[index];
      if (pass.pag || !validate(pass.draws, index)) return false;
    }
    return validate(plan.final_draws, passes);
  }

  bool FitsDevice(PixelSize size) const {
    const auto limit = bgfx::getCaps()->limits.maxTextureSize;
    return size.width != 0 && size.height != 0 && size.width <= limit && size.height <= limit &&
           size.width <= std::numeric_limits<std::uint16_t>::max() &&
           size.height <= std::numeric_limits<std::uint16_t>::max();
  }

  bool CanSample(const Texture& input) const override {
    if (!input || !FitsDevice(input.Info().size)) return false;
    if (input.Info().format == PixelFormat::R32Float && !SupportsDepthTexture()) return false;
    return FindTarget(input) || FindUpload(input) || (bridge_ && BridgeTexture(input) != 0);
  }

  bool SupportsDepthTexture() const {
    return bgfx::getCaps()->formats[BgfxFormat(PixelFormat::R32Float)] & BGFX_CAPS_FORMAT_TEXTURE_2D;
  }

  std::uint64_t BridgeTexture(const Texture& input) const {
    if (const auto* video = dynamic_cast<const TransferTextureStorage*>(TextureAccess::Backing(input).get())) {
      return bridge_->GetTexture(TextureAccess::Make(input.Info(), input.Origin(), video->texture, input.Alpha()));
    }
    return bridge_->GetTexture(input);
  }

  const UploadedTexture* FindUpload(const Texture& input) const {
    const auto* storage = dynamic_cast<const UploadedTexture*>(TextureAccess::Backing(input).get());
    if (!storage) return nullptr;
    const auto found = uploads_.find(storage->handle.idx);
    return found != uploads_.end() && found->second.lock().get() == storage ? storage : nullptr;
  }

  void RetireUploads() {
    for (auto it = uploads_.begin(); it != uploads_.end();) {
      if (!it->second.expired()) {
        ++it;
        continue;
      }
      Destroy(bgfx::TextureHandle{it->first});
      it = uploads_.erase(it);
    }
  }

  bool EnsureOffscreenTargets(std::size_t count) {
    offscreen_targets_.reserve(count);
    while (offscreen_targets_.size() < count) {
      Target target;
      target.texture = CreateTexture(image_, BGFX_TEXTURE_RT);
      if (!bgfx::isValid(target.texture)) return false;
      target.framebuffer = bgfx::createFrameBuffer(1, &target.texture, false);
      if (!bgfx::isValid(target.framebuffer)) {
        Destroy(target.texture);
        return false;
      }
      offscreen_targets_.push_back(std::move(target));
    }
    return true;
  }

  bool Encode(const Job& job) {
    const auto& plan = *job.request.plan;
    if (!EnsureOffscreenTargets(plan.offscreen_passes.size())) return false;
    std::vector<bgfx::TextureHandle> handles;
    handles.reserve(job.request.image_inputs.size() + job.request.data_inputs.size());
    std::vector<bgfx::TextureHandle> imported;
    imported.reserve(handles.capacity());
    const auto import = [&](const Texture& input) {
      if (const auto* target = FindTarget(input)) {
        handles.push_back(target->texture);
        return true;
      }
      if (const auto* uploaded = FindUpload(input)) {
        handles.push_back(uploaded->handle);
        return true;
      }
      const auto handle = CreateTexture(input.Info(), BGFX_TEXTURE_NONE, nullptr, BridgeTexture(input));
      if (!bgfx::isValid(handle)) {
        for (auto texture : imported) Destroy(texture);
        return false;
      }
      handles.push_back(handle);
      imported.push_back(handle);
      return true;
    };
    for (const auto& input : job.request.image_inputs) if (!import(input)) return false;
    for (const auto& input : job.request.data_inputs) if (!import(input)) return false;

    bgfx::ViewId view = 0;
    for (const auto& pass : plan.offscreen_passes) {
      EncodePass(view, offscreen_targets_[view].framebuffer, pass.draws, job.request, handles, image_.size);
      ++view;
    }
    EncodePass(view, job.target->framebuffer, plan.final_draws, job.request, handles, plan.target.size);
    for (auto handle : imported) Destroy(handle);
    return true;
  }

  void EncodePass(bgfx::ViewId view, bgfx::FrameBufferHandle target, std::span<const Draw> draws,
                  const PassRequest& request, std::span<const bgfx::TextureHandle> handles, PixelSize size) {
    const auto image_input_count = request.image_inputs.size();
    const auto color = [&](PassImageSlot slot) {
      return slot.IsInput() ? handles[slot.index] : offscreen_targets_[slot.index].texture;
    };
    const auto origin = [&](PassImageSlot slot) {
      return slot.IsInput() ? request.image_inputs[slot.index].Origin() : TargetOrigin();
    };
    const auto alpha = [&](PassImageSlot slot) {
      const auto mode = slot.IsInput() ? *request.image_inputs[slot.index].Alpha() : AlphaMode::Premultiplied;
      if (mode == AlphaMode::Opaque) return 1.0F;
      return mode == AlphaMode::Straight ? 2.0F : 0.0F;
    };
    const auto transfer = [&](PassImageSlot slot) {
      if (!slot.IsInput()) return float(Transfer::Identity);
      const auto* storage =
          dynamic_cast<const TransferTextureStorage*>(TextureAccess::Backing(request.image_inputs[slot.index]).get());
      return float(storage ? storage->transfer : Transfer::Identity);
    };
    bgfx::setViewFrameBuffer(view, target);
    bgfx::setViewRect(view, 0, 0, static_cast<std::uint16_t>(size.width), static_cast<std::uint16_t>(size.height));
    bgfx::setViewClear(view, BGFX_CLEAR_COLOR, 0x00000000);
    bgfx::setViewMode(view, bgfx::ViewMode::Sequential);
    if (draws.empty()) bgfx::touch(view);
    for (const auto& draw : draws) {
      const auto quad = Destination(draw);
      bgfx::setUniform(destination_, quad.destination.data());
      bgfx::setUniform(off_diagonal_, quad.off_diagonal.data());
      if (draw.effect) {
        const auto& effect = *draw.effect;
        const auto flip = [](RowOrigin origin) { return origin == RowOrigin::BottomLeft ? 1.F : 0.F; };
        std::array<std::array<float, 4>, 4> color_modes{};
        std::array<std::array<float, 4>, 8> transforms{};
        for (std::size_t index = 0; index < effect_samplers_.size(); ++index) {
          auto texture = color(draw.image_slot);
          Affine2D inverse;
          float opacity = 1;
          if (index < effect.inputs.size()) {
            const auto& input = effect.inputs[index];
            if (input.image) {
              texture = color(*input.image);
              color_modes[index] = {flip(origin(*input.image)), alpha(*input.image), transfer(*input.image), 0};
            } else {
              texture = handles[image_input_count + input.data];
              color_modes[index][0] = flip(request.data_inputs[input.data].Origin());
            }
            if (input.side >= 0) {
              const auto& side = effect.sides[static_cast<std::size_t>(input.side)];
              inverse = avkit::detail::InverseAffine(side.transform);
              opacity = side.opacity;
            }
          }
          transforms[index * 2] = {inverse.m11, inverse.m21, inverse.translate_x, opacity};
          transforms[index * 2 + 1] = {inverse.m12, inverse.m22, inverse.translate_y, 0};
          if (index < bgfx::getCaps()->limits.maxTextureSamplers)
            bgfx::setTexture(static_cast<std::uint8_t>(index), effect_samplers_[index], texture, kCoverageSamplerFlags);
        }
        const std::array frame{effect.progress, effect.linear_progress, static_cast<float>(effect.builtin), draw.opacity};
        const std::array extent{1.F / size.width, 1.F / size.height, float(size.width), float(size.height)};
        bgfx::setUniform(effect_frame_, frame.data());
        bgfx::setUniform(effect_size_, extent.data());
        bgfx::setUniform(effect_params_, effect.parameters.data(), 4);
        bgfx::setUniform(effect_color_, color_modes.data(), 4);
        bgfx::setUniform(effect_uv_, transforms.data(), 8);
        bgfx::setVertexBuffer(0, top_left_);
        bgfx::setState(BGFX_STATE_WRITE_RGB | BGFX_STATE_WRITE_A | BGFX_STATE_PT_TRISTRIP);
        bgfx::submit(view, effect.shader ? custom_shaders_.at(effect.shader.get()).program : builtin_effect_);
        continue;
      }
      bgfx::setTexture(0, sampler_, color(draw.image_slot));
      if (draw.face_beauty) bgfx::setTexture(4, face_sampler_, color(draw.image_slot), kCoverageSamplerFlags);
      const std::array modes{alpha(draw.image_slot), draw.masked_blend ? alpha(draw.masked_blend->incoming_image_slot) : 0.0F,
                             transfer(draw.image_slot), draw.masked_blend ? transfer(draw.masked_blend->incoming_image_slot) : 0.0F};
      bgfx::setUniform(input_color_, modes.data());
      auto program = program_;
      const auto flip = [](RowOrigin value) { return value == RowOrigin::BottomLeft ? 1.0F : 0.0F; };
      std::array<std::array<float, 4>, 13> reference{};
      std::array<std::array<float, 4>, 11> eye_reference{};
      std::array<std::array<float, 4>, 12> lip_tracking{};
      const bool flip_rows = origin(draw.image_slot) == RowOrigin::BottomLeft;
      const auto pack_probe = [&](const FaceBeautySample::SourceProbe& probe) {
        return std::array{probe.uv.x, flip_rows ? 1 - probe.uv.y : probe.uv.y, probe.luma, probe.chroma};
      };
      reference[0] = {0.0F, 0.0F, modes[0], modes[2]};
      if (draw.face_beauty && draw.face_beauty->source_reference) {
        reference[0] = {detail::kFaceReferenceChromaWeight, detail::kFaceReferenceCutThreshold, modes[0], modes[2]};
        const auto& probes = *draw.face_beauty->source_reference;
        for (std::size_t i = 0; i != probes.size(); ++i) reference[i + 1] = pack_probe(probes[i]);
      }
      if (const auto& face = draw.face_beauty) {
        for (std::size_t i = 0; i != face->eyes.size(); ++i) {
          const auto& eye = face->eyes[i];
          if (eye.strength <= 0 || !eye.reference) continue;
          const auto& probes = *eye.reference;
          eye_reference[0][i] = 1.0F;
          for (std::size_t j = 0; j != probes.size(); ++j) eye_reference[1 + i * probes.size() + j] = pack_probe(probes[j]);
        }
      }
      if (draw.face_beauty && draw.face_beauty->lips && draw.face_beauty->lips->reference) {
        const auto& face_space = draw.face_beauty->texture_to_face_uv;
        const auto inverse = avkit::detail::InverseAffine(face_space);
        const auto& lips = *draw.face_beauty->lips;
        const auto sign = flip_rows ? -1.0F : 1.0F;
        const auto center = inverse.Apply({lips.bounds.x + lips.bounds.width / 2, lips.bounds.y + lips.bounds.height / 2});
        lip_tracking[0] = {1.0F, lips.after_miss ? 1.0F : 0.0F, center.x, flip_rows ? 1 - center.y : center.y};
        lip_tracking[1] = {inverse.m11, sign * inverse.m12, face_space.m11, sign * face_space.m21};
        lip_tracking[2] = {inverse.m21, sign * inverse.m22, lips.motion_hint.x, lips.motion_hint.y};
        const auto& probes = *lips.reference;
        for (std::size_t i = 0; i != probes.size(); ++i) lip_tracking[i + 3] = pack_probe(probes[i]);
      }
      bgfx::setUniform(face_reference_, reference.data(), reference.size());
      bgfx::setUniform(eye_reference_, eye_reference.data(), eye_reference.size());
      bgfx::setUniform(lip_tracking_, lip_tracking.data(), lip_tracking.size());
      if (draw.masked_blend) {
        const auto& blend = *draw.masked_blend;
        const std::array flips{flip(origin(draw.image_slot)), flip(origin(blend.incoming_image_slot)),
                               flip(request.data_inputs[blend.mask_slot].Origin()), draw.opacity};
        const std::array parameters{blend.feather, blend.inverted ? 1.0F : 0.0F, 0.0F, 0.0F};
        const auto& rect = blend.mask_region;
        const std::array region{rect.x, rect.y, rect.width, rect.height};
        bgfx::setUniform(input_flips_, flips.data());
        bgfx::setUniform(mask_parameters_, parameters.data());
        bgfx::setUniform(mask_region_, region.data());
        bgfx::setTexture(1, incoming_sampler_, color(blend.incoming_image_slot));
        bgfx::setTexture(2, mask_sampler_, handles[image_input_count + blend.mask_slot]);
        program = masked_program_;
      } else {
        const auto sampling = draw.source_sampling.value_or(SourceSampling{});
        std::array<std::array<float, 4>, 6> uniforms{};
        const auto put = [&](std::size_t index, const Affine2D& uv) {
          uniforms[index] = {uv.m11, uv.m21, uv.translate_x, 0};
          uniforms[index + 1] = {uv.m12, uv.m22, uv.translate_y, 0};
        };
        put(0, sampling.draw_to_source_uv);
        std::array flips{flip(origin(draw.image_slot)), 0.0F, 0.0F, draw.opacity};
        auto coverage = color(draw.image_slot);
        if (draw.background) {
          const auto& background = *draw.background;
          uniforms[0][3] = 1;
          uniforms[1][3] = background.inverted ? 1.0F : 0.0F;
          put(2, background.draw_to_mask_uv);
          const auto& mask = request.data_inputs[background.mask_slot];
          uniforms[2][3] = 0.5F / mask.Info().size.width;
          uniforms[3][3] = 0.5F / mask.Info().size.height;
          const auto& valid = background.valid_uv;
          uniforms[4] = {valid.x, valid.y, valid.width, valid.height};
          const auto& bg = background.color;
          uniforms[5] = {bg.red * bg.alpha, bg.green * bg.alpha, bg.blue * bg.alpha, bg.alpha};
          flips[2] = flip(mask.Origin());
          coverage = handles[image_input_count + background.mask_slot];
        }
        bgfx::setUniform(input_flips_, flips.data());
        bgfx::setUniform(sampling_, uniforms.data(), uniforms.size());
        bgfx::setTexture(2, mask_sampler_, coverage, draw.background ? kCoverageSamplerFlags : UINT32_MAX);
        std::array<std::array<float, 4>, 5> depth_uniforms{};
        auto depth_texture = color(draw.image_slot);
        if (draw.depth_occlusion) {
          const auto& depth = *draw.depth_occlusion;
          const auto& uv = depth.target_to_depth_uv;
          const auto& input = request.data_inputs[depth.depth_slot];
          depth_uniforms[0] = {uv.m11, uv.m21, uv.translate_x, 1.0F / input.Info().size.width};
          depth_uniforms[1] = {uv.m12, uv.m22, uv.translate_y, 1.0F / input.Info().size.height};
          const auto& valid = depth.valid_uv;
          const auto& target_region = depth.target_region;
          depth_uniforms[2] = {valid.x, valid.y, valid.width, valid.height};
          depth_uniforms[3] = {target_region.x, target_region.y, target_region.width, target_region.height};
          depth_uniforms[4] = {depth.layer_depth_meters, flip(input.Origin()), 0, 0};
          depth_texture = handles[image_input_count + depth.depth_slot];
        }
        bgfx::setUniform(occlusion_, depth_uniforms.data(), depth_uniforms.size());
        bgfx::setTexture(3, depth_sampler_, depth_texture, kSamplerFlags);
        std::array<std::array<float, 4>, 8> beauty_uniforms{};
        std::array<std::array<float, 4>, 3> eye_uniforms{};
        if (const auto& face = draw.face_beauty) {
          const auto& uv = face->texture_to_face_uv;
          const auto inverse = avkit::detail::InverseAffine(uv);
          beauty_uniforms[0] = {uv.m11, uv.m21, uv.translate_x, face->smoothing};
          beauty_uniforms[1] = {uv.m12, uv.m22, uv.translate_y, face->v_face};
          beauty_uniforms[2] = {inverse.m11, inverse.m21, inverse.translate_x, 0};
          beauty_uniforms[3] = {inverse.m12, inverse.m22, inverse.translate_y, 0};
          for (std::size_t i = 0; i != face->detail_regions.size(); ++i) {
            const auto& region = face->detail_regions[i];
            beauty_uniforms[i + 4] = {region.x, region.y, region.width, region.height};
          }
          beauty_uniforms[7] = {std::hypot(inverse.m11, inverse.m21) * .018F,
                                std::hypot(inverse.m12, inverse.m22) * .018F, 0, 0};
          for (std::size_t i = 0; i != face->eyes.size(); ++i) {
            const auto& eye = face->eyes[i];
            if (eye.strength <= 0) continue;
            eye_uniforms[i] = {eye.center.x, eye.center.y, 1 / eye.radius.x, 1 / eye.radius.y};
            eye_uniforms[2][i] = eye.strength;
          }
        }
        bgfx::setUniform(beauty_, beauty_uniforms.data(), beauty_uniforms.size());
        bgfx::setUniform(eye_warp_, eye_uniforms.data(), eye_uniforms.size());
        std::array<std::array<float, 4>, 13> skin_uniforms{};
        if (const auto& face = draw.face_beauty; face && face->skin && face->skin->strength > 0) {
          const auto& skin = *face->skin;
          const auto& outline = skin.outline;
          float area = 0;
          for (std::size_t i = 0; i != outline.size(); ++i) {
            const auto& a = outline[i];
            const auto& b = outline[(i + 1) % outline.size()];
            area += a.x * b.y - a.y * b.x;
          }
          if (std::abs(area) > .001F) {
            skin_uniforms[0] = {skin.strength, skin.luma, skin.chroma, 0};
            const auto winding = area > 0 ? 1.0F : -1.0F;
            // Inward edge planes give a conservative inset even on a foreshortened profile.
            for (std::size_t i = 0; i != outline.size(); ++i) {
              const auto& a = outline[i];
              const auto edge = outline[(i + 1) % outline.size()] - a;
              const auto length = std::hypot(edge.x, edge.y);
              if (length <= .001F) {
                skin_uniforms[i + 1][2] = 1.0F;
                continue;
              }
              const Point normal{-edge.y * winding / length, edge.x * winding / length};
              skin_uniforms[i + 1] = {normal.x, normal.y, -(normal.x * a.x + normal.y * a.y), 0};
            }
          }
        }
        bgfx::setUniform(skin_brightening_, skin_uniforms.data(), skin_uniforms.size());
        std::array<std::array<float, 4>, 22> lipstick{};
        if (const auto& face = draw.face_beauty; face && face->lips) {
          const auto& lips = *face->lips;
          lipstick[0] = {lips.color.red, lips.color.green, lips.color.blue, lips.strength};
          lipstick[1] = {lips.bounds.x, lips.bounds.y, lips.bounds.width, lips.bounds.height};
          const auto pack = [&](const auto& points, std::size_t first) {
            for (std::size_t i = 0; i != points.size(); i += 2)
              lipstick[first + i / 2] = {points[i].x, points[i].y, points[i + 1].x, points[i + 1].y};
          };
          pack(lips.outer, 2);
          pack(lips.inner, 12);
        }
        bgfx::setUniform(lipstick_, lipstick.data(), lipstick.size());
      }
      bgfx::setVertexBuffer(0, top_left_);
      std::uint64_t state = BGFX_STATE_WRITE_RGB | BGFX_STATE_WRITE_A | BGFX_STATE_PT_TRISTRIP;
      if (draw.blend == Blend::PremultipliedOver) {
        state |= BGFX_STATE_BLEND_FUNC(BGFX_STATE_BLEND_ONE, BGFX_STATE_BLEND_INV_SRC_ALPHA);
      }
      bgfx::setState(state);
      bgfx::submit(view, program);
    }
  }

  // Release the reservation after the context and its retained resources have been destroyed.
  detail::BgfxRenderLease lease_;
  ImageInfo image_;
  std::unique_ptr<detail::BgfxTextureBridge> bridge_;
  bgfx::TextureHandle completion_ = BGFX_INVALID_HANDLE;
  PixelSize analysis_size_{};
  Target analysis_target_;
  bgfx::TextureHandle analysis_readback_ = BGFX_INVALID_HANDLE;
  Target async_analysis_target_;
  PixelSize async_analysis_size_{};
  std::shared_ptr<Bytes> analysis_bytes_;
  std::unique_ptr<detail::BgfxAnalysisReadback> analysis_transfer_;
  std::optional<AnalysisJob> async_analysis_;
  bool analysis_transfer_unavailable_{};
  std::deque<Target> targets_;
  std::vector<Target> offscreen_targets_;
  std::map<std::uint16_t, std::weak_ptr<const UploadedTexture>> uploads_;
  std::optional<Job> job_;
  std::shared_ptr<const RenderPasses> encoder_transfer_;
  std::uint64_t next_ticket_{1};
  bgfx::ProgramHandle program_ = BGFX_INVALID_HANDLE;
  bgfx::ProgramHandle masked_program_ = BGFX_INVALID_HANDLE;
  bgfx::ShaderHandle effect_vertex_ = BGFX_INVALID_HANDLE;
  bgfx::ProgramHandle builtin_effect_ = BGFX_INVALID_HANDLE;
  struct CustomShader { std::weak_ptr<const ShaderData> source; bgfx::ProgramHandle program; };
  std::map<const ShaderData*, CustomShader> custom_shaders_;
  std::array<bgfx::UniformHandle, 4> effect_samplers_{{BGFX_INVALID_HANDLE, BGFX_INVALID_HANDLE,
                                                       BGFX_INVALID_HANDLE, BGFX_INVALID_HANDLE}};
  bgfx::UniformHandle effect_frame_ = BGFX_INVALID_HANDLE, effect_size_ = BGFX_INVALID_HANDLE;
  bgfx::UniformHandle effect_params_ = BGFX_INVALID_HANDLE, effect_color_ = BGFX_INVALID_HANDLE, effect_uv_ = BGFX_INVALID_HANDLE;
  bgfx::UniformHandle sampler_ = BGFX_INVALID_HANDLE;
  bgfx::UniformHandle incoming_sampler_ = BGFX_INVALID_HANDLE;
  bgfx::UniformHandle mask_sampler_ = BGFX_INVALID_HANDLE;
  bgfx::UniformHandle depth_sampler_ = BGFX_INVALID_HANDLE;
  bgfx::UniformHandle face_sampler_ = BGFX_INVALID_HANDLE;
  bgfx::UniformHandle input_flips_ = BGFX_INVALID_HANDLE;
  bgfx::UniformHandle input_color_ = BGFX_INVALID_HANDLE;
  bgfx::UniformHandle mask_parameters_ = BGFX_INVALID_HANDLE;
  bgfx::UniformHandle mask_region_ = BGFX_INVALID_HANDLE;
  bgfx::UniformHandle sampling_ = BGFX_INVALID_HANDLE;
  bgfx::UniformHandle occlusion_ = BGFX_INVALID_HANDLE;
  bgfx::UniformHandle beauty_ = BGFX_INVALID_HANDLE;
  bgfx::UniformHandle eye_warp_ = BGFX_INVALID_HANDLE;
  bgfx::UniformHandle eye_reference_ = BGFX_INVALID_HANDLE;
  bgfx::UniformHandle skin_brightening_ = BGFX_INVALID_HANDLE;
  bgfx::UniformHandle face_reference_ = BGFX_INVALID_HANDLE;
  bgfx::UniformHandle lipstick_ = BGFX_INVALID_HANDLE;
  bgfx::UniformHandle lip_tracking_ = BGFX_INVALID_HANDLE;
  bgfx::UniformHandle destination_ = BGFX_INVALID_HANDLE;
  bgfx::UniformHandle off_diagonal_ = BGFX_INVALID_HANDLE;
  bgfx::VertexBufferHandle top_left_ = BGFX_INVALID_HANDLE;
  // Shutdown drains bgfx before the leases retaining its external textures are destroyed.
  BgfxContext context_;
};

} // namespace

SubmitResult detail::SubmitBgfxPasses(RenderBackend& backend, const PassRequest& request) {
  return dynamic_cast<BgfxBackend&>(backend).SubmitPasses(request);
}

bool detail::PrepareBgfxEffectShader(RenderBackend& backend, const std::shared_ptr<const ShaderData>& shader) {
  return dynamic_cast<BgfxBackend&>(backend).PrepareEffectShader(shader);
}

std::shared_ptr<detail::PendingAnalysisImage> detail::QueueBgfxAnalysis(RenderBackend& backend, const Texture& texture,
                                                                        SourceSampling sampling, PixelSize size) {
  if (auto* bgfx = dynamic_cast<BgfxBackend*>(&backend)) return bgfx->QueueAnalysis(texture, sampling, size);
  return {};
}

void detail::PollBgfxAnalysis(RenderBackend& backend) {
  if (auto* bgfx = dynamic_cast<BgfxBackend*>(&backend)) bgfx->PollAnalysis();
}

std::optional<ImagePixels> detail::ReadBgfxAnalysis(RenderBackend& backend, const Texture& texture,
                                                   SourceSampling sampling, PixelSize size) {
  if (auto* bgfx = dynamic_cast<BgfxBackend*>(&backend)) return bgfx->ReadAnalysis(texture, sampling, size);
  return std::nullopt;
}

std::unique_ptr<RenderBackend> detail::CreateBgfxBackend(ImageInfo target, const bgfx::Init& init,
                                                        std::stop_token stop, std::unique_ptr<BgfxTextureBridge> bridge,
                                                        const CompositeShaders* shaders, std::size_t output_slots) {
  if (!IsColorImageFormat(target.format)) throw std::invalid_argument("The composite target must be RGBA8 or BGRA8");
  if (output_slots == 0) throw std::invalid_argument("The compositor needs at least one output slot");
  BgfxRenderLease lease(stop);
  if (stop.stop_requested()) return {};
  if (!lease) throw std::logic_error("An AVKit bgfx backend is already active");
  auto backend = std::make_unique<BgfxBackend>(target, init, std::move(lease), std::move(bridge), output_slots);
  backend->Initialize(shaders ? *shaders : kCompositeShaders);
  if (stop.stop_requested()) return {};
  return backend;
}

std::unique_ptr<RenderBackend> detail::OpenBgfxBackend(ImageInfo target, RenderPlatformHandles handles,
                                                      std::stop_token stop) {
  if (stop.stop_requested()) return {};
  bgfx::Init init;
  init.fallback = false;
  init.swapChain.nwh = handles.window;
  init.swapChain.ndt = handles.display;
  init.swapChain.width = handles.window ? target.size.width : 0;
  init.swapChain.height = handles.window ? target.size.height : 0;
  init.swapChain.maxFrameLatency = 1;
  return CreatePlatformBgfxBackend(target, init, stop);
}

void detail::ReserveBgfxOutputSlots(RenderBackend& backend, PixelSize size, std::size_t count) {
  auto* bgfx = dynamic_cast<BgfxBackend*>(&backend);
  if (!bgfx) throw std::invalid_argument("Expected a bgfx backend");
  bgfx->ReserveOutputSlots(size, count);
}

Result<BufferReference, RenderError> ReadBgfxPixels(RenderBackend& backend, const Texture& surface) {
  if (auto* bgfx = dynamic_cast<BgfxBackend*>(&backend)) return bgfx->ReadPixels(surface);
  return Result<BufferReference, RenderError>::Failure({RenderErrorCode::Unsupported, "Expected a bgfx backend"});
}

Result<std::unique_ptr<PreviewTexture>, RenderError> OpenPreviewTexture(PixelSize size) {
  using R = Result<std::unique_ptr<PreviewTexture>, RenderError>;
  if (!size.width || !size.height) return R::Failure({RenderErrorCode::InvalidFrame, "Invalid preview texture size"});
  try {
    if (auto preview = detail::OpenPlatformBgfxPreviewTexture(size)) return R::Success(std::move(preview));
    return R::Failure({RenderErrorCode::Unsupported, "The platform cannot open a reusable bgfx preview texture"});
  } catch (const std::exception& error) {
    return R::Failure({RenderErrorCode::Unsupported, error.what()});
  }
}

namespace {

std::optional<RenderError> ValidatePreviewOutput(RenderBackend& backend, const Texture& surface, Size size) {
  const auto* bgfx = dynamic_cast<const BgfxBackend*>(&backend);
  if (!bgfx || !bgfx->HasCompletedOutput(surface)) {
    return RenderError{RenderErrorCode::InvalidFrame, "Expected a completed bgfx output lease"};
  }
  const auto output = surface.Info().size;
  if (size != Size{float(output.width), float(output.height)}) {
    return RenderError{RenderErrorCode::InvalidFrame, "The composite does not match the preview texture size"};
  }
  return std::nullopt;
}

} // namespace

Result<PreviewFrameCommit, RenderError> PreviewTexture::Prepare(RenderBackend& backend, const render::Texture& surface) {
  using R = Result<PreviewFrameCommit, RenderError>;
  if (auto error = ValidatePreviewOutput(backend, surface, Texture()->IntrinsicSize())) return R::Failure(std::move(*error));
  try {
    return R::Success(PrepareFrame(surface));
  } catch (const std::exception& error) {
    return R::Failure({RenderErrorCode::Unsupported, error.what()});
  }
}

Result<void, RenderError> PreviewTexture::Publish(RenderBackend& backend, const render::Texture& surface) {
  using R = Result<void, RenderError>;
  if (auto error = ValidatePreviewOutput(backend, surface, Texture()->IntrinsicSize())) return R::Failure(std::move(*error));
  try {
    PublishFrame(surface);
    return R::Success();
  } catch (const std::exception& error) {
    return R::Failure({RenderErrorCode::Unsupported, error.what()});
  }
}

Texture detail::CreateBgfxInteropTexture(RenderBackend& backend, ImageInfo image) {
  if (auto* bgfx = dynamic_cast<BgfxBackend*>(&backend)) return bgfx->CreateInteropTexture(image);
  throw std::runtime_error("Expected a bgfx backend");
}

std::uint64_t detail::GetBgfxInteropTexture(RenderBackend& backend, const Texture& image) {
  if (auto* bgfx = dynamic_cast<BgfxBackend*>(&backend)) return bgfx->InteropTexture(image);
  return 0;
}

detail::EncoderPicture detail::EncodeBgfxTexture(RenderBackend& backend, const Texture& surface,
                                                 const media::VideoEncoderConfig& config, media::MediaTimestamp pts,
                                                 std::optional<media::MediaTimestamp> duration) {
  if (auto* bgfx = dynamic_cast<BgfxBackend*>(&backend)) return bgfx->Encode(surface, config, pts, duration);
  return EncoderPicture::Failure({RenderErrorCode::Unsupported, "Expected a bgfx backend"});
}

} // namespace huxerui::avkit::render
