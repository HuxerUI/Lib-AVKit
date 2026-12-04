#pragma once

#include <concepts>
#include <map>
#include <memory>
#include <stdexcept>
#include <utility>

#include <huxerui/avkit/template.h>
#include <huxerui/avkit/resources.h>
#include <huxerui/stream.h>

namespace huxerui::avkit::detail {

struct NcnnModelResource final : ResourceData {
  NcnnModelKind kind;
  ResourceRef parameters, weights;

  NcnnModelResource(NcnnModelKind model_kind, ResourceRef graph, ResourceRef data)
      : kind(model_kind), parameters(std::move(graph)), weights(std::move(data)) {}
};

/// @brief Registers immutable resource records before publication.
/// Share a const catalog while sessions or render workers use it. Publish a new catalog when assets change.
class ResourceCatalog {
public:
  /// @brief Registers a local file without opening it.
  /// @param reference Key unique across all resource types.
  /// @param file Local file. Keep its contents stable while a catalog snapshot uses it.
  void Register(ResourceRef reference, File file);

  /// @brief Registers inspected media for use on one or more timeline tracks.
  /// @param reference Key unique across all resource types.
  /// @param source Local file and source track metadata.
  void Register(ResourceRef reference, AssetSource source);

  /// @brief Updates the file location of existing media in this catalog.
  /// @param reference Key of registered media.
  /// @param file New location of the original media.
  void Relink(const ResourceRef& reference, File file);

  /// @brief Returns the immutable record retained by readers or caches.
  /// @param reference Key of registered media.
  /// @return Empty for an unknown key or a resource of a different type.
  std::shared_ptr<const AssetSource> FindMedia(const ResourceRef& reference) const;

  /// @brief Returns all media records in registration order.
  std::vector<std::pair<ResourceRef, std::shared_ptr<const AssetSource>>> Media() const;

  /// @brief Adds distinct entries from a resource input set or shares existing records.
  void Add(const ResourceCatalog& inputs);

  /// @brief Restores document-owned definitions over a compatible input set.
  void Restore(const ResourceCatalog& document);

  bool Contains(const ResourceRef& reference) const { return Lookup(reference) != nullptr; }

  std::shared_ptr<const ResourceData> FindRecord(const ResourceRef& reference) const;

  void Register(ResourceRef reference, NcnnModelResource model);

  const NcnnModelResource* FindModel(NcnnModelKind kind) const;

  const auto& Entries() const noexcept { return entries_; }

  /// @brief Registers packaged or memory-backed content without reading it.
  /// @param reference Key unique in the catalog.
  /// @param asset Retained resource. Keep the SDK resource source alive for lazy reads.
  void Register(ResourceRef reference, RawAsset asset);

  void Register(ResourceRef reference, ScriptData script);
  void Register(ResourceRef reference, ShaderData shader);
  void Register(ResourceRef reference, EffectProgramData program);

  /// @brief Registers a local PAG file and its metadata under one key.
  /// @param reference Key unique in the catalog.
  /// @param file Local PAG file.
  /// @param metadata Editable slots and font references for this revision.
  void Register(ResourceRef reference, File file, PagMetadata metadata);

  /// @brief Registers a packaged PAG file and its metadata under one key.
  /// @param reference Key unique in the catalog.
  /// @param asset Retained PAG bytes or an SDK raw resource.
  /// @param metadata Editable slots and font references for this revision.
  void Register(ResourceRef reference, RawAsset asset, PagMetadata metadata);

  /// @brief Registers an ordered set of separately readable mask images.
  /// @param reference Catalog key of the sequence.
  /// @param sequence Frame references, channels, and timing.
  void Register(ResourceRef reference, MaskSequenceData sequence);

  void Register(ResourceRef reference, SceneTemplate source);

  void Register(ResourceRef reference, CompositionData source);

  void RemoveComposition(const ResourceRef& reference);

  /// @brief Opens an independent input stream for a readable resource.
  /// @param reference Exact identity of a plain or PAG file.
  /// @return A stream positioned at byte zero.
  /// @throws std::invalid_argument If the reference does not name readable content.
  /// @throws std::runtime_error On a file open failure.
  InputStream OpenRead(const ResourceRef& reference) const;

  /// @brief Looks up the local path stored with a readable resource without opening it.
  /// @param reference Exact resource identity.
  /// @return The path when available. Empty for bundled, structured, or missing resources.
  std::optional<File> FindLocalFile(const ResourceRef& reference) const;

  /// @brief Looks up typed metadata without opening the resource payload.
  /// @tparam T Metadata type registered for the resource.
  /// @param reference Exact resource identity.
  /// @return Metadata borrowed from the catalog, or null when missing or of another type.
  template<class T>
    requires (std::same_as<T, PagMetadata> || std::same_as<T, MaskSequenceData> ||
              std::same_as<T, NcnnModelResource> || std::same_as<T, ScriptData> || std::same_as<T, SceneTemplate> ||
              std::same_as<T, CompositionData> || std::same_as<T, EffectProgramData> || std::same_as<T, ShaderData>)
  const T* Find(const ResourceRef& reference) const {
    const auto* data = Lookup(reference);
    if constexpr (std::same_as<T, PagMetadata>) {
      const auto* entry = dynamic_cast<const PagData*>(data);
      return entry ? &entry->metadata : nullptr;
    } else if constexpr (std::same_as<T, MaskSequenceData> || std::same_as<T, NcnnModelResource> ||
                         std::same_as<T, ScriptData> || std::same_as<T, CompositionData> ||
                         std::same_as<T, EffectProgramData> || std::same_as<T, ShaderData>) {
      return dynamic_cast<const T*>(data);
    } else {
      const auto* entry = dynamic_cast<const SceneTemplateData*>(data);
      return entry ? &entry->source : nullptr;
    }
  }

  /// @brief Returns the requested metadata.
  /// @tparam T Metadata type registered for the resource.
  /// @param reference Exact resource identity.
  /// @return Metadata borrowed from the catalog.
  /// @throws std::invalid_argument If the resource is missing or has a different metadata type.
  template<class T> const T& Get(const ResourceRef& reference) const {
    if (const auto* metadata = Find<T>(reference)) return *metadata;
    throw std::invalid_argument("Missing or incompatible resource: " + reference.key);
  }

private:
  /// @brief Readable content supplied by a local file or a retained raw asset.
  struct FileData final : ResourceData {
    explicit FileData(File source);
    explicit FileData(RawAsset source);

    std::optional<File> file;
    RawAsset asset;
  };

  /// @brief Local media and track metadata retained as one immutable catalog record.
  struct MediaData final : ResourceData {
    explicit MediaData(AssetSource value);

    AssetSource source;
  };

  /// @brief Readable PAG content and the editable metadata of the same revision.
  struct PagData final : ResourceData {
    PagData(File source, PagMetadata value);
    PagData(RawAsset source, PagMetadata value);

    FileData content;
    PagMetadata metadata;
  };

  struct SceneTemplateData final : ResourceData {
    explicit SceneTemplateData(SceneTemplate value) : source(std::move(value)) {}

    SceneTemplate source;
  };

  void Insert(ResourceRef reference, std::shared_ptr<const ResourceData> data);
  const ResourceData* Lookup(const ResourceRef& reference) const;
  const FileData* FindFileData(const ResourceRef& reference) const;

  std::map<ResourceRef, std::shared_ptr<const ResourceData>> entries_;
  std::vector<ResourceRef> media_;
};

struct ResourceAccess {
  static std::shared_ptr<const ResourceCatalog> Catalog(const ResourceInputs& inputs) { return inputs.resources_; }
  static const std::shared_ptr<const ResourceCatalog>& Catalog(const ProjectSnapshot& snapshot) { return snapshot.resources_; }

  static void SetCatalog(ProjectSnapshot& snapshot, std::shared_ptr<const ResourceCatalog> resources) {
    snapshot.resources_ = std::move(resources);
  }
};

} // namespace huxerui::avkit::detail

namespace huxerui::avkit {
using detail::ResourceCatalog;
}
