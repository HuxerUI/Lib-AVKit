#include "render/render_passes.h"

#include <algorithm>
#include <cmath>
#include <iterator>
#include <limits>
#include <map>
#include <stdexcept>
#include <utility>

#include "render/texture_backing.h"

namespace huxerui::avkit::render::detail {
namespace {

std::uint32_t NextIndex(std::size_t size) {
  if (size >= std::numeric_limits<std::uint32_t>::max())
    throw std::invalid_argument("Too many render inputs or passes");
  return static_cast<std::uint32_t>(size);
}

bool SameTexture(const Texture& a, const Texture& b) {
  return avkit::detail::TextureAccess::Backing(a) == avkit::detail::TextureAccess::Backing(b) &&
         a.Info() == b.Info() && a.Origin() == b.Origin() && a.Alpha() == b.Alpha();
}

bool SameInput(const PixelInput& a, const PixelInput& b) {
  if (a.index() != b.index()) return false;
  if (const auto* pixels = std::get_if<ImagePixels>(&a)) return *pixels == std::get<ImagePixels>(b);
  return SameTexture(std::get<Texture>(a), std::get<Texture>(b));
}

bool Identity(const NodePlacement& placement) {
  return placement.local_to_target.IsIdentity() && placement.opacity == 1 &&
         placement.blend == Blend::PremultipliedOver;
}

struct PassCompiler {
  CompiledRenderPlan result;
  std::shared_ptr<const avkit::detail::ResourceCatalog> catalog;
  const EffectPixels& load_image;
  const EffectSupport& supported;

  PassImageSlot AddEffectPass(EffectDraw effect) {
    const auto first = std::ranges::find_if(effect.inputs, [](const auto& input) { return input.image.has_value(); });
    if (first == effect.inputs.end()) throw std::invalid_argument("An effect pass needs a picture input");
    Draw draw{*first->image, Blend::Replace};
    draw.effect = std::move(effect);
    return PassImageSlot::PassOutput(AddPass({std::move(draw)}));
  }

  void AppendEffect(std::vector<Draw>& draws, const EffectNode& node) {
    using Input = EffectDraw::Input;
    std::map<std::string_view, Input> inputs;
    for (const auto& input : node.inputs) {
      if (!input.picture || inputs.contains(input.name))
        throw std::invalid_argument("An effect needs distinct named pictures");
      std::vector<Draw> picture;
      Append(picture, *input.picture);
      inputs.emplace(input.name, Input{PassImageSlot::PassOutput(AddPass(std::move(picture))), 0,
                                      input.name == "from" ? 0 : input.name == "to" ? 1 : -1});
    }
    const auto* program = avkit::detail::FindEffectProgram(catalog.get(), node.sample.program);
    const auto from = inputs.find("from"), to = inputs.find("to");
    const bool transition = from != inputs.end() && to != inputs.end() && inputs.size() == 2;
    if (!transition && (inputs.size() != 1 || !inputs.contains("source")))
      throw std::invalid_argument("An effect needs source, or from and to pictures");
    const auto place = [&](PassImageSlot image) {
      const auto& layout = node.placement;
      draws.push_back({image, layout.blend, layout.local_to_target, {}, {}, {}, layout.opacity});
    };
    const auto begin = result.passes.offscreen_passes.size();
    const auto image_begin = result.images.size(), owned_begin = result.resource_images.size(), data_begin = result.data.size();
    try {
      if (!program || program->inputs.size() != inputs.size() ||
          !std::ranges::all_of(program->inputs, [&](const auto& name) { return inputs.contains(name); }))
        throw std::invalid_argument("RenderEffect program inputs do not match the scene");
      if (transition && node.sample.linear_progress <= 0) {
        place(*from->second.image);
        return;
      }
      auto values = program->parameters;
      for (const auto& [name, value] : node.sample.params) {
        const auto found = std::ranges::find(values, name, &EffectProgramData::Parameter::name);
        if (found == values.end() || !std::isfinite(value)) throw std::invalid_argument("Invalid effect parameter");
        found->default_value = value;
      }
      for (const auto& [name, resource] : program->resources) {
        if (!catalog || !load_image) throw std::invalid_argument("RenderEffect resource is unavailable");
        if (const auto* sequence = catalog->Find<MaskSequenceData>(resource)) {
          const auto count = static_cast<std::uint32_t>(sequence->frames.size());
          const auto index = std::min(static_cast<std::uint32_t>(std::clamp(node.sample.progress, 0.F, 1.F) * count),
                                      count - 1);
          inputs.emplace(name, Input{{}, AddData(load_image(resource, index))});
        } else {
          auto image = std::make_unique<ImageNode>(load_image(resource, {}));
          const auto slot = AddImage(*image);
          result.resource_images.push_back(std::move(image));
          inputs.emplace(name, Input{slot});
        }
      }
      for (const auto& pass : program->passes) {
        EffectDraw effect;
        effect.progress = node.sample.progress;
        effect.linear_progress = node.sample.linear_progress;
        effect.sides = node.sample.sides;
        const auto assign = [&](const auto& shader_inputs, const auto& params) {
          if (shader_inputs.size() != pass.inputs.size())
            throw std::invalid_argument("RenderEffect shader has incompatible input slots");
          for (const auto& name : shader_inputs) {
            const auto binding = std::ranges::find(pass.inputs, std::string_view(name),
                                                   &EffectProgramData::SlotMapping::slot);
            if (binding == pass.inputs.end()) throw std::invalid_argument("Missing effect shader input");
            effect.inputs.push_back(inputs.at(binding->source));
          }
          for (const auto& binding : pass.uniforms)
            if (std::ranges::find(params, std::string_view(binding.slot)) == params.end())
              throw std::invalid_argument("Unknown effect shader uniform");
          for (std::size_t index = 0; index < params.size(); ++index) {
            const auto binding = std::ranges::find(pass.uniforms, std::string_view(params[index]),
                                                   &EffectProgramData::SlotMapping::slot);
            if (binding != pass.uniforms.end())
              effect.parameters[index] =
                  std::ranges::find(values, binding->source, &EffectProgramData::Parameter::name)->default_value;
          }
        };
        if (const auto* builtin = avkit::detail::FindBuiltinEffectShader(pass.shader)) {
          effect.builtin = builtin->builtin;
          assign(builtin->inputs, builtin->parameters);
        } else {
          const auto* shader = catalog ? catalog->Find<ShaderData>(pass.shader) : nullptr;
          if (!shader) throw std::invalid_argument("Missing effect shader");
          effect.shader = std::shared_ptr<const ShaderData>(catalog, shader);
          if (!supported || !supported(effect.shader)) throw std::invalid_argument("RenderEffect shader is unavailable on this backend");
          assign(shader->inputs, shader->parameters);
        }
        inputs.emplace(pass.name, Input{AddEffectPass(std::move(effect))});
      }
      place(*inputs.at(program->output).image);
    } catch (const std::exception&) {
      result.passes.offscreen_passes.resize(begin);
      result.images.resize(image_begin);
      result.resource_images.resize(owned_begin);
      result.data.resize(data_begin);
      if (transition) {
        EffectDraw fallback;
        fallback.progress = node.sample.linear_progress;
        fallback.inputs = {from->second, to->second};
        place(AddEffectPass(std::move(fallback)));
      } else place(*inputs.at("source").image);
    }
  }

  std::uint32_t AddPass(std::vector<Draw> draws, std::optional<PixelSize> extent = {}) {
    auto& passes = result.passes.offscreen_passes;
    const auto index = NextIndex(passes.size());
    passes.push_back({std::move(draws), {}, extent});
    return index;
  }

  std::array<std::uint32_t, 2> AddSides(const std::array<CompositeNode, 2>& sides) {
    if (!Identity(sides[0].placement) || !Identity(sides[1].placement))
      throw std::invalid_argument("A transition side must use canvas coordinates");
    return {AddPass(Compile(sides[0])), AddPass(Compile(sides[1]))};
  }

  void AppendPag(std::vector<Draw>& draws, PagPass pass, NodePlacement layout,
                 std::optional<SourceSampling> sampling = {}) {
    auto& passes = result.passes.offscreen_passes;
    const auto index = NextIndex(passes.size());
    passes.push_back({{}, std::move(pass)});
    draws.push_back({PassImageSlot::PassOutput(index), layout.blend, layout.local_to_target,
                     {}, sampling, {}, layout.opacity});
  }

  std::uint32_t AddData(const PixelInput& source) {
    auto& data = result.data;
    const auto found = std::ranges::find_if(data, [&](const auto& input) { return SameInput(source, input); });
    if (found != data.end()) return static_cast<std::uint32_t>(found - data.begin());
    const auto index = NextIndex(data.size());
    data.push_back(source);
    return index;
  }

  template<class Node>
  PassImageSlot AddImage(const Node& node) {
    auto& images = result.images;
    const auto found = std::ranges::find_if(images, [&](const auto* input) {
      const auto* image = dynamic_cast<const Node*>(input);
      if (!image) return false;
      if constexpr (std::is_same_v<Node, ImageNode>) return node.pixels == image->pixels;
      else return SameTexture(node.texture, image->texture);
    });
    if (found != images.end()) return PassImageSlot::Input(static_cast<std::uint32_t>(found - images.begin()));
    const auto index = NextIndex(images.size());
    images.push_back(&node);
    return PassImageSlot::Input(index);
  }

  template<class Node>
  Draw ImageDraw(const Node& node) {
    const auto& layout = node.placement;
    return {AddImage(node), layout.blend, layout.local_to_target, {}, node.sampling, {}, layout.opacity};
  }

  void Append(std::vector<Draw>& draws, const RenderNode& node) {
    switch (node.Kind()) {
      case RenderNodeKind::Image:
        draws.push_back(ImageDraw(dynamic_cast<const ImageNode&>(node)));
        return;
      case RenderNodeKind::Texture:
        draws.push_back(ImageDraw(dynamic_cast<const TextureNode&>(node)));
        return;
      case RenderNodeKind::FaceBeauty: {
        const auto& beauty = dynamic_cast<const FaceBeautyNode&>(node);
        if (!beauty.source || (beauty.source->Kind() != RenderNodeKind::Image &&
                              beauty.source->Kind() != RenderNodeKind::Texture))
          throw std::invalid_argument("Face beauty needs an image or texture");
        Append(draws, *beauty.source);
        draws.back().face_beauty = beauty.sample;
        return;
      }
      case RenderNodeKind::Pag: {
        const auto& pag = dynamic_cast<const PagNode&>(node);
        if (!pag.sample) throw std::invalid_argument("A PAG node needs an evaluated sample");
        const auto slot = PassImageSlot::Input(NextIndex(result.images.size()));
        result.images.push_back(&pag);
        draws.push_back({slot, pag.placement.blend, pag.placement.local_to_target, {}, {}, {}, pag.placement.opacity});
        return;
      }
      case RenderNodeKind::Composite: {
        const auto& composite = dynamic_cast<const CompositeNode&>(node);
        auto children = Compile(composite);
        const auto& layout = composite.placement;
        if (Identity(layout) && std::ranges::all_of(children, [](const auto& child) {
              return child.blend == Blend::PremultipliedOver;
            })) {
          draws.insert(draws.end(), std::make_move_iterator(children.begin()), std::make_move_iterator(children.end()));
        } else {
          draws.push_back({PassImageSlot::PassOutput(AddPass(std::move(children))), layout.blend,
                           layout.local_to_target, {}, {}, {}, layout.opacity});
        }
        return;
      }
      case RenderNodeKind::BackgroundReplacement: {
        const auto& background = dynamic_cast<const BackgroundReplacementNode&>(node);
        const auto& coverage = background.coverage;
        if (!background.foreground || (background.foreground->Kind() != RenderNodeKind::Image &&
                                       background.foreground->Kind() != RenderNodeKind::Texture &&
                                       background.foreground->Kind() != RenderNodeKind::FaceBeauty))
          throw std::invalid_argument("Background replacement needs an image or texture");
        Append(draws, *background.foreground);
        auto& draw = draws.back();
        draw.blend = coverage.blend.value_or(draw.blend);
        draw.background = BackgroundDraw{AddData(coverage.mask), coverage.draw_to_mask_uv, coverage.valid_uv,
                                         coverage.color, coverage.inverted};
        return;
      }
      case RenderNodeKind::DepthOcclusion: {
        const auto& occlusion = dynamic_cast<const DepthOcclusionNode&>(node);
        if (!occlusion.child) throw std::invalid_argument("Depth occlusion needs a drawable child");
        const auto kind = occlusion.child->Kind();
        if (kind != RenderNodeKind::Image && kind != RenderNodeKind::Texture && kind != RenderNodeKind::Pag &&
            kind != RenderNodeKind::BackgroundReplacement && kind != RenderNodeKind::FaceBeauty)
          throw std::invalid_argument("Depth occlusion needs an image, PAG, or background replacement child");
        Append(draws, *occlusion.child);
        auto& draw = draws.back();
        draw.depth_occlusion = DepthDraw{AddData(occlusion.depth), occlusion.target_to_depth_uv,
                                         occlusion.valid_uv, occlusion.target_region, occlusion.layer_depth_meters};
        return;
      }
      case RenderNodeKind::MaskTransition: {
        const auto& transition = dynamic_cast<const MaskTransitionNode&>(node);
        const auto [outgoing, incoming] = AddSides(transition.sides);
        const auto& layout = transition.placement;
        const auto& sample = transition.sample;
        const MaskedDraw mask{AddData(sample.mask), sample.feather, sample.inverted, sample.mask_region,
                              PassImageSlot::PassOutput(incoming)};
        draws.push_back({PassImageSlot::PassOutput(outgoing), layout.blend, layout.local_to_target,
                         mask, {}, {}, layout.opacity});
        return;
      }
      case RenderNodeKind::PagTransition: {
        const auto& transition = dynamic_cast<const PagTransitionNode&>(node);
        const auto [outgoing, incoming] = AddSides(transition.sides);
        const auto& sample = transition.sample;
        AppendPag(draws, {sample.resource, sample.instance, sample.offset, sample.duration,
                         {{{}, PassImageSlot::PassOutput(outgoing)}, {{}, PassImageSlot::PassOutput(incoming)}}},
                  transition.placement);
        return;
      }
      case RenderNodeKind::PagComposition: {
        const auto& composition = dynamic_cast<const PagCompositionNode&>(node);
        PagPass pass{composition.resource, composition.instance, composition.local_time, {}, {}, composition.replacements};
        pass.inputs.reserve(composition.slots.size());
        for (const auto& slot : composition.slots) {
          if (slot.name.empty() || !Identity(slot.picture.placement))
            throw std::invalid_argument("A PAG input needs a name and slot coordinates");
          pass.inputs.push_back({slot.name, PassImageSlot::PassOutput(AddPass(Compile(slot.picture), slot.extent))});
        }
        AppendPag(draws, std::move(pass), composition.placement, composition.sampling);
        return;
      }
      case RenderNodeKind::Effect:
        AppendEffect(draws, dynamic_cast<const EffectNode&>(node));
        return;
    }
    throw std::invalid_argument("Unknown render node kind");
  }

  std::vector<Draw> Compile(const CompositeNode& composite) {
    std::vector<Draw> draws;
    draws.reserve(composite.children.size());
    for (const auto& child : composite.children) {
      if (!child) throw std::invalid_argument("A composition needs valid child nodes");
      Append(draws, *child);
    }
    return draws;
  }
};

} // namespace

CompiledRenderPlan CompileRenderPasses(const RenderPlan& plan,
                                       std::shared_ptr<const avkit::detail::ResourceCatalog> catalog,
                                       const EffectPixels& load_image, const EffectSupport& supported) {
  if (!Identity(plan.root.placement)) throw std::invalid_argument("The render root must use canvas coordinates");
  PassCompiler compiler{{}, std::move(catalog), load_image, supported};
  compiler.result.passes.target = plan.target;
  compiler.result.passes.final_draws = compiler.Compile(plan.root);
  return std::move(compiler.result);
}

} // namespace huxerui::avkit::render::detail
