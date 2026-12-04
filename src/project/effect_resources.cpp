#include "project/effect_resources.h"

#include "project/resource_internal.h"

#include <algorithm>
#include <cmath>
#include <map>
#include <set>
#include <stdexcept>

#include <nlohmann/json.hpp>

namespace huxerui::avkit {
namespace {

using nlohmann::json;
using detail::BuiltinEffectShader;
using detail::EffectShaderInterface;
using Program = EffectProgramData;

// Built-in operations used by EffectProgramData::Pass::shader. The slot and scalar lists
// follow the sampler and uniform order in avkit_fs_effect.sc. Pass mappings supply the
// scalar values, with zero for unmapped uniforms. AVKit supplies transition progress separately.
const std::map<std::string_view, EffectShaderInterface> kShaders{
    // Mixes the outgoing from picture into the incoming to picture using transition progress.
    {"builtin/shader/crossfade", {BuiltinEffectShader::Crossfade, {"from", "to"}, {}}},

    // Reveals to over from along a moving edge. angleDegrees is clockwise from the positive
    // horizontal axis, so zero moves left to right. softness is the half-width of the edge
    // in normalized sweep coordinates. Use zero for a hard edge.
    {"builtin/shader/wipe", {BuiltinEffectShader::Wipe, {"from", "to"}, {"angleDegrees", "softness"}}},

    // Adjusts source with exposure in stops and a saturation multiplier. Exposure zero keeps the
    // input level. Saturation zero gives grayscale, one keeps the input saturation, and values above one boost it.
    {"builtin/shader/color", {BuiltinEffectShader::Color, {"source"}, {"exposure", "saturation"}}},

    // Draws source as the outgoing page, with transparency in the revealed area. curl is the
    // turn amount in [0, 1]. A negative curl follows the current visual transition progress.
    {"builtin/shader/page", {BuiltinEffectShader::Page, {"source"}, {"curl"}}},

    // Darkens background using the alpha of caster, typically the output of page. shadow
    // is the strength in [0, 1]. curl follows the same convention as page to time the shadow.
    {"builtin/shader/shadow", {BuiltinEffectShader::Shadow, {"background", "caster"}, {"shadow", "curl"}}},

    // Composites premultiplied foreground over background using the foreground alpha.
    {"builtin/shader/over", {BuiltinEffectShader::Over, {"background", "foreground"}, {}}},

    // Applies a weighted nine-tap blur to source. radius is the nonnegative offset on each
    // axis in normalized texture coordinates. Zero samples the original picture.
    {"builtin/shader/blur", {BuiltinEffectShader::Blur, {"source"}, {"radius"}}},

    // Grades source using an opaque lut image of size N squared by N pixels. size is the
    // integer cube edge N, at least two. Blue slices run horizontally, with red along X and
    // green along Y within each slice. strength mixes the grade from zero to full in [0, 1].
    {"builtin/shader/lut", {BuiltinEffectShader::Lut, {"source", "lut"}, {"strength", "size"}}},

    // Uses the red channel of mask to mix from and to at a coverage threshold of 0.5.
    // feather is the full width of the soft threshold in coverage units. Use invert zero
    // for normal coverage or one to reverse it. Mask sequences advance with visual transition progress.
    {"builtin/shader/mask", {BuiltinEffectShader::Mask, {"from", "to", "mask"}, {"feather", "invert"}}},

    // Passes through the sampled source picture without scalar controls.
    {"builtin/shader/copy", {BuiltinEffectShader::Copy, {"source"}, {}}},

    // Moves from and to together across a horizontal seam. Positive direction moves right,
    // negative direction moves left. blur is the peak shutter radius as a fraction of the canvas width.
    {"builtin/shader/whip-pan", {BuiltinEffectShader::WhipPan, {"from", "to"}, {"direction", "blur"}}},
};

bool ValidName(std::string_view name) {
  return !name.empty() && name.size() <= 80 && name.find('\0') == name.npos;
}

std::set<std::string_view> Names(const std::vector<std::string>& names, std::size_t max) {
  std::set<std::string_view> result;
  if (names.size() > max) throw std::invalid_argument("Too many effect bindings");
  for (const auto& name : names)
    if (!ValidName(name) || !result.insert(name).second) throw std::invalid_argument("Invalid or duplicate effect binding");
  return result;
}

void Validate(const Program& program) {
  auto sources = Names(program.inputs, 2);
  if (sources.empty() || program.passes.empty() || program.passes.size() > 8 || program.parameters.size() > 32)
    throw std::invalid_argument("Invalid effect program size");
  std::set<std::string_view> parameters;
  for (const auto& parameter : program.parameters)
    if (!ValidName(parameter.name) || !std::isfinite(parameter.default_value) || !parameters.insert(parameter.name).second)
      throw std::invalid_argument("Invalid effect parameter");
  for (const auto& [name, resource] : program.resources)
    if (!ValidName(name) || resource.key.empty() || !sources.insert(name).second)
      throw std::invalid_argument("Invalid effect resource");
  for (const auto& pass : program.passes) {
    if (!ValidName(pass.name) || sources.contains(pass.name) || pass.shader.key.empty() ||
        pass.inputs.empty() || pass.inputs.size() > 4 || pass.uniforms.size() > 16)
      throw std::invalid_argument("Invalid effect pass");
    const auto bindings = [](const auto& list, const auto& available) {
      std::set<std::string_view> slots;
      for (const auto& b : list)
        if (!ValidName(b.slot) || !slots.insert(b.slot).second || !available.contains(b.source))
          throw std::invalid_argument("RenderEffect bindings must refer to a declared input, parameter, or preceding pass");
    };
    bindings(pass.inputs, sources);
    bindings(pass.uniforms, parameters);
    sources.insert(pass.name);
  }
  if (std::ranges::find(program.passes, program.output, &Program::Pass::name) == program.passes.end())
    throw std::invalid_argument("The effect output must be a pass");
}

void Validate(const ShaderData& shader) {
  if (Names(shader.inputs, 4).empty() || shader.binaries.empty() || shader.binaries.size() > 7)
    throw std::invalid_argument("A shader needs texture inputs and compiled binaries");
  (void)Names(shader.parameters, 16);
  std::set<ShaderTarget> profiles;
  const auto stage = [](const Bytes& data, char kind) {
    return data.size() > 12 && data.size() <= 1024 * 1024 && data[0] == std::byte(kind) &&
           data[1] == std::byte('S') && data[2] == std::byte('H');
  };
  for (const auto& binary : shader.binaries)
    if (binary.profile < ShaderTarget::MetalMacOS || binary.profile > ShaderTarget::OpenGL ||
        !profiles.insert(binary.profile).second || !stage(binary.fragment, 'F') ||
        (!binary.vertex.empty() && !stage(binary.vertex, 'V')))
      throw std::invalid_argument("Invalid or duplicate bgfx shader stage");
}

const std::map<std::string_view, ShaderTarget> kProfiles{
    {"metal-macos", ShaderTarget::MetalMacOS}, {"metal-ios", ShaderTarget::MetalIOS},
    {"gles-android", ShaderTarget::GLESAndroid}, {"webgl", ShaderTarget::WebGL},
    {"d3d11", ShaderTarget::D3D11}, {"vulkan", ShaderTarget::Vulkan}, {"opengl", ShaderTarget::OpenGL},
};

std::string ReadText(const File& file) {
  auto text = file.ReadString();
  if (!text.Succeeded()) throw std::runtime_error(text.Error().message);
  return std::move(text).Value();
}

template<class F>
auto Parse(std::string_view text, F read) {
  try {
    if (text.size() > 32 * 1024 * 1024) throw std::invalid_argument("RenderEffect resource exceeds the size limit");
    return read(json::parse(text, [](int depth, json::parse_event_t, json&) {
      if (depth > 24) throw std::invalid_argument("RenderEffect resource nesting exceeds the limit");
      return true;
    }));
  } catch (const json::exception& error) { throw std::invalid_argument(error.what()); }
}

template<class F>
ShaderData ReadShader(std::string_view text, const F& bytes) {
  return Parse(text, [&](const json& value) {
    if (value.at("abi") != 1) throw std::invalid_argument("Unsupported shader ABI");
    ShaderData result;
    result.inputs = value.at("inputs").get<std::vector<std::string>>();
    result.parameters = value.value("parameters", std::vector<std::string>{});
    for (const auto& entry : value.at("binaries")) {
      const auto profile = kProfiles.find(entry.at("profile").get<std::string>());
      if (profile == kProfiles.end()) throw std::invalid_argument("Unknown shader profile");
      result.binaries.push_back({profile->second, entry.contains("vertex") ? bytes(entry.at("vertex")) : Bytes{},
                                bytes(entry.at("fragment"))});
    }
    Validate(result);
    return result;
  });
}

Program Single(std::string key, std::vector<std::string> inputs, std::vector<Program::Parameter> params = {}) {
  Program result;
  result.inputs = std::move(inputs);
  result.parameters = std::move(params);
  result.output = "result";
  auto& pass = result.passes.emplace_back(Program::Pass{"result", {std::move(key)}});
  for (const auto& name : result.inputs) pass.inputs.push_back({name, name});
  for (const auto& param : result.parameters) pass.uniforms.push_back({param.name, param.name});
  return result;
}

// Ready-to-use program keys for RenderEffect::program. Each entry supplies the complete
// graph and its instance defaults. Individual operation keys and parameter units are in kShaders.
const std::map<std::string_view, Program> kPrograms = [] {
  std::map<std::string_view, Program> result;

  // Standard blend for from and to. Also supplies the default program for a JS-only transition.
  result.emplace("builtin/crossfade", Single("builtin/shader/crossfade", {"from", "to"}));

  // Directional transition for from and to. The defaults give a hard left-to-right wipe.
  result.emplace("builtin/wipe", Single("builtin/shader/wipe", {"from", "to"}, {{"angleDegrees", 0}, {"softness", 0}}));

  result.emplace("builtin/whip-pan", Single("builtin/shader/whip-pan", {"from", "to"}, {{"direction", 1}, {"blur", 0.12F}}));

  // Single-picture grade with neutral exposure and saturation until overridden.
  result.emplace("builtin/color", Single("builtin/shader/color", {"source"}, {{"exposure", 0}, {"saturation", 1}}));

  // Single-picture blur. The default samples one percent of the picture extent away on each axis.
  result.emplace("builtin/blur", Single("builtin/shader/blur", {"source"}, {{"radius", 0.01F}}));

  // Curl from, shade to using the page's alpha, then composite the page over the shaded picture.
  // Both operations read the same curl control, which follows progress by default.
  Program page;
  page.inputs = {"from", "to"};
  page.parameters = {{"curl", -1}, {"shadow", .35F}};
  page.passes = {
      {"page", {"builtin/shader/page"}, {{"source", "from"}}, {{"curl", "curl"}}},
      {"base", {"builtin/shader/shadow"}, {{"background", "to"}, {"caster", "page"}}, {{"shadow", "shadow"}, {"curl", "curl"}}},
      {"result", {"builtin/shader/over"}, {{"background", "base"}, {"foreground", "page"}}, {}},
  };
  page.output = "result";
  result.emplace("builtin/page-turn", std::move(page));
  return result;
}();

} // namespace

ShaderData ShaderData::Load(const File& manifest) {
  const auto root = manifest.Parent();
  if (!root) throw std::invalid_argument("A shader manifest must have a directory");
  const auto text = ReadText(manifest);
  if (Parse(text, [](const json& value) { return value.value("encoding", "") == "hex"; }))
    return detail::DecodeShader(text);
  return ReadShader(text, [&](const json& path) {
    auto data = detail::ResolvePackFile(*root, path.get<std::string>()).ReadBytes();
    if (!data.Succeeded()) throw std::runtime_error(data.Error().message);
    return std::move(data).Value();
  });
}

std::vector<ResourceRef> EffectProgramData::BuiltinKeys() {
  std::vector<ResourceRef> keys;
  keys.reserve(kPrograms.size());
  for (const auto& [key, program] : kPrograms) keys.push_back({std::string(key)});
  return keys;
}

const EffectProgramData* EffectProgramData::FindBuiltin(const ResourceRef& key) {
  const auto found = kPrograms.find(key.key);
  return found == kPrograms.end() ? nullptr : &found->second;
}

EffectProgramData EffectProgramData::Load(const File& manifest) { return FromJson(ReadText(manifest)); }

EffectProgramData EffectProgramData::FromJson(std::string_view text) {
  return Parse(text, [](const json& value) {
    Program result;
    result.inputs = value.at("inputs").get<std::vector<std::string>>();
    const auto parameters = value.value("parameters", json::object());
    for (const auto& [name, param] : parameters.items())
      result.parameters.push_back({name, param.get<float>()});
    const auto resources = value.value("resources", json::object());
    for (const auto& [name, resource] : resources.items())
      result.resources.emplace_back(name, ResourceRef{resource.get<std::string>()});
    for (const auto& item : value.at("passes")) {
      auto& pass = result.passes.emplace_back(Program::Pass{item.at("id").get<std::string>(),
                                                            {item.at("shader").get<std::string>()}});
      for (const auto& [name, source] : item.at("inputs").items())
        pass.inputs.push_back({name, source.get<std::string>()});
      const auto bindings = item.value("parameters", json::object());
      for (const auto& [name, source] : bindings.items())
        pass.uniforms.push_back({name, source.get<std::string>()});
    }
    result.output = value.at("output").get<std::string>();
    Validate(result);
    return result;
  });
}

std::string EffectProgramData::ToJson() const {
  Validate(*this);
  json graph{{"inputs", inputs}, {"output", output}, {"passes", json::array()}};
  for (const auto& parameter : parameters) graph["parameters"][parameter.name] = parameter.default_value;
  for (const auto& [name, ref] : resources) graph["resources"][name] = ref.key;
  for (const auto& pass : passes) {
    json entry{{"id", pass.name}, {"shader", pass.shader.key}};
    for (const auto& item : pass.inputs) entry["inputs"][item.slot] = item.source;
    for (const auto& item : pass.uniforms) entry["parameters"][item.slot] = item.source;
    graph["passes"].push_back(std::move(entry));
  }
  return graph.dump();
}

void detail::ResourceCatalog::Register(ResourceRef key, ShaderData shader) {
  Validate(shader);
  if (kShaders.contains(key.key)) throw std::invalid_argument("Cannot replace a built-in shader");
  Insert(std::move(key), std::make_shared<ShaderData>(std::move(shader)));
}

void detail::ResourceCatalog::Register(ResourceRef key, EffectProgramData program) {
  Validate(program);
  if (kPrograms.contains(key.key)) throw std::invalid_argument("Cannot replace a built-in effect program");
  Insert(std::move(key), std::make_shared<EffectProgramData>(std::move(program)));
}

const EffectProgramData* detail::FindEffectProgram(const ResourceCatalog* catalog, const ResourceRef& key) {
  if (const auto* builtin = EffectProgramData::FindBuiltin(key)) return builtin;
  return catalog ? catalog->Find<EffectProgramData>(key) : nullptr;
}

const EffectShaderInterface* detail::FindBuiltinEffectShader(const ResourceRef& key) {
  const auto found = kShaders.find(key.key);
  return found == kShaders.end() ? nullptr : &found->second;
}

std::string detail::EncodeShader(const ShaderData& value) {
  Validate(value);
  const auto encode = [](const Bytes& data) {
    constexpr std::string_view digits = "0123456789abcdef";
    std::string out;
    out.reserve(data.size() * 2);
    for (auto byte : data) {
      const auto n = std::to_integer<unsigned>(byte);
      out.push_back(digits[n >> 4]);
      out.push_back(digits[n & 15]);
    }
    return out;
  };
  json root{{"abi", 1}, {"inputs", value.inputs}, {"parameters", value.parameters}, {"binaries", json::array()}};
  for (const auto& binary : value.binaries) {
    const auto profile = std::ranges::find_if(kProfiles, [&](const auto& entry) { return entry.second == binary.profile; });
    json item{{"profile", profile->first}, {"fragment", encode(binary.fragment)}};
    if (!binary.vertex.empty()) item["vertex"] = encode(binary.vertex);
    root["binaries"].push_back(std::move(item));
  }
  return root.dump();
}

ShaderData detail::DecodeShader(std::string_view text) {
  return ReadShader(text, [](const json& value) {
    const auto& encoded = value.get_ref<const std::string&>();
    constexpr std::string_view digits = "0123456789abcdef";
    if (encoded.size() % 2 || encoded.size() > 2 * 1024 * 1024)
      throw std::invalid_argument("Invalid shader payload length");
    Bytes result;
    result.reserve(encoded.size() / 2);
    for (std::size_t i = 0; i < encoded.size(); i += 2) {
      const auto hi = digits.find(encoded[i]), lo = digits.find(encoded[i + 1]);
      if (hi == digits.npos || lo == digits.npos) throw std::invalid_argument("Invalid shader payload");
      result.push_back(std::byte((hi << 4) | lo));
    }
    return result;
  });
}

} // namespace huxerui::avkit
