#pragma once

#include "project/resource_catalog.h"

#include <span>
#include <string_view>

namespace huxerui::avkit::detail {

/// @brief Validates a relative path as used by a resource pack manifest.
/// @param path Forward-slash path with each segment inside the pack.
void ValidatePackPath(std::string_view path);

/// @brief Resolves a regular file while keeping its canonical path inside the pack.
/// @param root Directory containing the pack.
/// @param path Relative path of the resource.
File ResolvePackFile(const File& root, std::string_view path);

/// @brief Reads the full payload for a decoder that requires contiguous encoded bytes.
/// @param catalog Catalog supplying the readable resource.
/// @param reference Exact resource identity.
/// @return Owned bytes read to EOF. An I/O failure discards partial data.
Bytes ReadResourceBytes(const ResourceCatalog& catalog, const ResourceRef& reference);

int PagEditableIndex(std::span<const PagEditableSlot> slots, std::string_view name);

PagEditableIndices ResolvePagIndices(const PagMetadata& metadata, const PagReplacements& replacements);

} // namespace huxerui::avkit::detail
