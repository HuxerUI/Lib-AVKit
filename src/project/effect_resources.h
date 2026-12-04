#pragma once

#include "project/resource_catalog.h"

namespace huxerui::avkit::detail {

/// @brief Operation selector passed to avkit_fs_effect.sc. Keep its order in sync with the shader.
enum class BuiltinEffectShader { Crossfade, Wipe, Color, Page, Shadow, Over, Blur, Lut, Mask, Copy, WhipPan };

/// @brief Named slots for a built-in operation. See kShaders for the individual contracts.
struct EffectShaderInterface {
  /// Selects the operation in the shared fragment shader.
  BuiltinEffectShader builtin;
  /// Texture slots in sampler order and scalar parameters in packed uniform order, respectively.
  std::vector<std::string_view> inputs, parameters;
};

/// @brief Looks up a built-in or catalog-backed effect program.
/// @param catalog Catalog for custom keys. A null catalog allows built-in resolution only.
/// @param key Program key as used by RenderEffect::program.
/// @return Program owned by the built-in registry or the catalog, or null for an unknown key.
const EffectProgramData* FindEffectProgram(const ResourceCatalog* catalog, const ResourceRef& key);

/// @brief Looks up the slot contract for an AVKit-supplied operation.
/// @param key Operation key as used by EffectProgramData::Pass::shader.
/// @return Built-in slot contract, or null if the caller should look up a custom shader.
const EffectShaderInterface* FindBuiltinEffectShader(const ResourceRef& key);

std::string EncodeShader(const ShaderData& value);

ShaderData DecodeShader(std::string_view text);

} // namespace huxerui::avkit::detail
