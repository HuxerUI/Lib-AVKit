#include "project/resource_catalog.h"

#include "project/resource_internal.h"

#include <algorithm>
#include <array>
#include <filesystem>
#include <limits>
#include <stdexcept>
#include <utility>

namespace huxerui::avkit {
namespace {

namespace fs = std::filesystem;

fs::path Utf8Path(std::string_view path) {
  return fs::path(std::u8string(path.begin(), path.end()));
}

void ValidatePagMetadata(const PagMetadata& metadata) {
  if (metadata.font && metadata.font->key.empty()) throw std::invalid_argument("A PAG font needs a resource key");
  if (metadata.fit_text_to_canvas && metadata.text_slots.size() != 1)
    throw std::invalid_argument("Canvas-fitted PAG text needs one editable text slot");
}

} // namespace

void detail::ValidatePackPath(std::string_view path) {
  if (path.empty() || path.find_first_of("\\:") != path.npos || path.find('\0') != path.npos)
    throw std::invalid_argument("Invalid pack resource path");
  for (;;) {
    const auto slash = path.find('/');
    const auto name = path.substr(0, slash);
    if (name.empty() || name == "." || name == "..")
      throw std::invalid_argument("Invalid pack resource path");
    if (slash == path.npos) break;
    path.remove_prefix(slash + 1);
  }
}

File detail::ResolvePackFile(const File& root, std::string_view path) {
  ValidatePackPath(path);
  std::error_code error;
  const auto directory = fs::canonical(Utf8Path(root.Path()), error);
  if (error || !fs::is_directory(directory, error))
    throw std::invalid_argument("Invalid resource pack directory");
  const auto resolved = fs::canonical(directory / Utf8Path(path), error);
  if (error || !fs::is_regular_file(resolved, error) ||
      std::ranges::mismatch(directory, resolved).in1 != directory.end())
    throw std::invalid_argument("Resource is not a file inside the pack: " + std::string(path));
  return File(resolved.generic_u8string());
}

int detail::PagEditableIndex(std::span<const PagEditableSlot> slots, std::string_view name) {
  const auto slot = std::ranges::find(slots, name, &PagEditableSlot::name);
  if (slot == slots.end()) throw std::invalid_argument("Unknown PAG editable slot: " + std::string(name));
  return slot->editable_index;
}

PagEditableIndices detail::ResolvePagIndices(const PagMetadata& metadata, const PagReplacements& replacements) {
  PagEditableIndices result;
  result.text.reserve(replacements.texts.size());
  result.image.reserve(replacements.images.size());
  for (const auto& text : replacements.texts) result.text.push_back(PagEditableIndex(metadata.text_slots, text.slot));
  for (const auto& image : replacements.images) result.image.push_back(PagEditableIndex(metadata.image_slots, image.slot));
  return result;
}

Bytes detail::ReadResourceBytes(const ResourceCatalog& catalog, const ResourceRef& reference) {
  auto stream = catalog.OpenRead(reference);
  std::array<std::byte, 64 * 1024> buffer;
  Bytes bytes;
  for (;;) {
    const auto read = stream.Read(buffer);
    if (!read.Succeeded()) throw std::runtime_error(read.Error().message);
    const auto count = read.Value();
    if (!count) return bytes;
    bytes.insert(bytes.end(), buffer.data(), buffer.data() + count);
  }
}

ResourceCatalog::FileData::FileData(File source) : file(std::move(source)) {
  if (file->Path().empty()) throw std::invalid_argument("A resource needs a local file");
}

ResourceCatalog::FileData::FileData(RawAsset source) : asset(std::move(source)) {
  if (!asset.HasValue()) throw std::invalid_argument("A resource needs a raw asset");
}

ResourceCatalog::MediaData::MediaData(AssetSource value) : source(std::move(value)) {
  if (source.file.Path().empty()) throw std::invalid_argument("Media needs a local file");
}

ResourceCatalog::PagData::PagData(File source, PagMetadata value)
    : content(std::move(source)), metadata(std::move(value)) {}

ResourceCatalog::PagData::PagData(RawAsset source, PagMetadata value)
    : content(std::move(source)), metadata(std::move(value)) {}

MaskSequenceData::MaskSequenceData(std::vector<MaskImage> images, media::MediaTimestamp interval)
    : frames(std::move(images)), frame_interval(interval) {}

void ResourceCatalog::Register(ResourceRef reference, File file) {
  Insert(std::move(reference), std::make_shared<FileData>(std::move(file)));
}

void ResourceCatalog::Register(ResourceRef reference, AssetSource source) {
  const auto entry = entries_.find(reference);
  if (entry != entries_.end()) {
    const auto* file = dynamic_cast<const FileData*>(entry->second.get());
    if (!file || !file->file || *file->file != source.file)
      throw std::invalid_argument("Media key conflicts with a registered resource: " + reference.key);
    auto record = std::make_shared<MediaData>(std::move(source));
    media_.push_back(reference);
    entry->second = std::move(record);
    return;
  }
  media_.push_back(reference);
  try {
    Insert(std::move(reference), std::make_shared<MediaData>(std::move(source)));
  } catch (...) {
    media_.pop_back();
    throw;
  }
}

void ResourceCatalog::Relink(const ResourceRef& reference, File file) {
  const auto source = FindMedia(reference);
  if (!source || !file.IsFile()) throw std::invalid_argument("Relinking needs registered media and an available file");
  auto record = *source;
  record.file = std::move(file);
  entries_.at(reference) = std::make_shared<MediaData>(std::move(record));
}

std::shared_ptr<const AssetSource> ResourceCatalog::FindMedia(const ResourceRef& reference) const {
  const auto entry = entries_.find(reference);
  if (entry == entries_.end()) return {};
  const auto* media = dynamic_cast<const MediaData*>(entry->second.get());
  if (!media) return {};
  return {entry->second, &media->source};
}

std::vector<std::pair<ResourceRef, std::shared_ptr<const AssetSource>>> ResourceCatalog::Media() const {
  std::vector<std::pair<ResourceRef, std::shared_ptr<const AssetSource>>> result;
  result.reserve(media_.size());
  for (const auto& reference : media_) result.emplace_back(reference, FindMedia(reference));
  return result;
}

void ResourceCatalog::Add(const ResourceCatalog& inputs) {
  for (const auto& [key, data] : inputs.entries_) {
    const auto [entry, inserted] = entries_.try_emplace(key, data);
    if (!inserted && entry->second != data)
      throw std::invalid_argument("Resource is already registered: " + key.key);
  }
}

void ResourceCatalog::Restore(const ResourceCatalog& document) {
  for (const auto& [key, data] : document.entries_) {
    const auto* existing = Lookup(key);
    const auto* restored = data.get();
    if (existing && typeid(*existing) != typeid(*restored) &&
        !(dynamic_cast<const FileData*>(existing) && dynamic_cast<const MediaData*>(restored)))
      throw std::invalid_argument("Project resource conflicts with the supplied resource: " + key.key);
    entries_.insert_or_assign(key, data);
  }
  media_ = document.media_;
}

void ResourceCatalog::Register(ResourceRef reference, NcnnModelResource model) {
  if (model.kind < NcnnModelKind::YuNetFace || model.kind > NcnnModelKind::MediaPipeFaceMesh ||
      model.parameters.key.empty() || model.weights.key.empty() || model.parameters == model.weights ||
      model.parameters == reference || model.weights == reference)
    throw std::invalid_argument("An ncnn model needs a supported graph contract and two distinct file keys");
  Insert(std::move(reference), std::make_shared<NcnnModelResource>(std::move(model)));
}

const detail::NcnnModelResource* ResourceCatalog::FindModel(NcnnModelKind kind) const {
  for (const auto& [key, data] : entries_) {
    const auto* model = dynamic_cast<const NcnnModelResource*>(data.get());
    if (model && model->kind == kind) return model;
  }
  return nullptr;
}

void ResourceCatalog::Register(ResourceRef reference, RawAsset asset) {
  Insert(std::move(reference), std::make_shared<FileData>(std::move(asset)));
}

namespace {

constexpr std::size_t kMaxScriptBytes = 128 * 1024;

ScriptData ReadScriptSource(InputStream stream) {
  std::array<std::byte, 4096> buffer;
  std::string source;
  for (;;) {
    const auto read = stream.Read(buffer);
    if (!read.Succeeded()) throw std::runtime_error(read.Error().message);
    const auto size = read.Value();
    if (!size) break;
    if (size > kMaxScriptBytes - source.size()) throw std::length_error("JavaScript source exceeds the resource limit");
    source.append(reinterpret_cast<const char*>(buffer.data()), size);
  }
  return ScriptData(std::move(source));
}

} // namespace

void ResourceCatalog::Register(ResourceRef reference, ScriptData script) {
  if (script.source.empty() || script.source.size() > kMaxScriptBytes || script.source.find('\0') != std::string::npos)
    throw std::invalid_argument("JavaScript requires nonempty source text within the resource limit");
  Insert(std::move(reference), std::make_shared<ScriptData>(std::move(script)));
}

void ResourceCatalog::Register(ResourceRef reference, File file, PagMetadata metadata) {
  ValidatePagMetadata(metadata);
  Insert(std::move(reference), std::make_shared<PagData>(std::move(file), std::move(metadata)));
}

void ResourceCatalog::Register(ResourceRef reference, RawAsset asset, PagMetadata metadata) {
  ValidatePagMetadata(metadata);
  Insert(std::move(reference), std::make_shared<PagData>(std::move(asset), std::move(metadata)));
}

void ResourceCatalog::Register(ResourceRef reference, MaskSequenceData sequence) {
  if (sequence.frames.empty() || sequence.frames.size() > std::numeric_limits<std::uint32_t>::max())
    throw std::invalid_argument("A mask sequence needs an addressable set of frames");
  if (sequence.frame_interval.ticks < 0 || (sequence.frame_interval.ticks && !sequence.frame_interval.timescale))
    throw std::invalid_argument("Invalid mask sequence frame interval");
  for (const auto& frame : sequence.frames) {
    if (frame.resource.key.empty()) throw std::invalid_argument("A mask frame needs a resource key");
    if (frame.channel != MaskChannel::Grayscale && frame.channel != MaskChannel::Alpha)
      throw std::invalid_argument("Invalid mask channel");
  }
  Insert(std::move(reference), std::make_shared<MaskSequenceData>(std::move(sequence)));
}

void ResourceCatalog::Register(ResourceRef reference, SceneTemplate source) {
  source.reference = reference;
  Insert(std::move(reference), std::make_shared<SceneTemplateData>(std::move(source)));
}

void ResourceCatalog::Register(ResourceRef reference, CompositionData source) {
  Insert(std::move(reference), std::make_shared<CompositionData>(std::move(source)));
}

void ResourceCatalog::RemoveComposition(const ResourceRef& reference) {
  if (Find<CompositionData>(reference)) entries_.erase(reference);
}

InputStream ResourceCatalog::OpenRead(const ResourceRef& reference) const {
  if (const auto file = FindLocalFile(reference)) {
    auto opened = file->OpenRead();
    if (!opened.Succeeded()) throw std::runtime_error(opened.Error().message);
    return std::move(opened).Value();
  }
  if (const auto* data = FindFileData(reference)) return data->asset.OpenRead();
  throw std::invalid_argument("Resource has no readable content: " + reference.key);
}

std::optional<File> ResourceCatalog::FindLocalFile(const ResourceRef& reference) const {
  if (const auto media = FindMedia(reference)) return media->file;
  const auto* data = FindFileData(reference);
  return data ? data->file : std::nullopt;
}

void ResourceCatalog::Insert(ResourceRef reference, std::shared_ptr<const ResourceData> data) {
  if (reference.key.empty()) throw std::invalid_argument("A registered resource needs a key");
  const auto [entry, inserted] = entries_.try_emplace(std::move(reference), std::move(data));
  if (!inserted) throw std::invalid_argument("Resource is already registered: " + entry->first.key);
}

const ResourceData* ResourceCatalog::Lookup(const ResourceRef& reference) const {
  const auto found = entries_.find(reference);
  return found == entries_.end() ? nullptr : found->second.get();
}

std::shared_ptr<const ResourceData> ResourceCatalog::FindRecord(const ResourceRef& reference) const {
  const auto found = entries_.find(reference);
  return found == entries_.end() ? nullptr : found->second;
}

const ResourceCatalog::FileData* ResourceCatalog::FindFileData(const ResourceRef& reference) const {
  const auto* data = Lookup(reference);
  if (const auto* file = dynamic_cast<const FileData*>(data)) return file;
  if (const auto* pag = dynamic_cast<const PagData*>(data)) return &pag->content;
  return nullptr;
}

template<class Update> void ResourceInputs::Add(const Update& update) {
  if (!resources_) resources_ = std::make_shared<ResourceCatalog>();
  else if (resources_.use_count() != 1) resources_ = std::make_shared<ResourceCatalog>(*resources_);
  update(*resources_);
}

void ResourceInputs::RegisterResource(ResourceRef reference, File file) {
  Add([&](ResourceCatalog& catalog) { catalog.Register(std::move(reference), std::move(file)); });
}

void ResourceInputs::RegisterResource(ResourceRef reference, RawAsset asset) {
  Add([&](ResourceCatalog& catalog) { catalog.Register(std::move(reference), std::move(asset)); });
}

void ResourceInputs::RegisterResource(ResourceRef reference, ScriptData script) {
  Add([&](ResourceCatalog& catalog) { catalog.Register(std::move(reference), std::move(script)); });
}

void ResourceInputs::RegisterScript(ResourceRef reference, File file) {
  auto stream = file.OpenRead();
  if (!stream.Succeeded()) throw std::runtime_error(stream.Error().message);
  RegisterResource(std::move(reference), ReadScriptSource(std::move(stream).Value()));
}

void ResourceInputs::RegisterResource(ResourceRef reference, ShaderData shader) {
  Add([&](ResourceCatalog& catalog) { catalog.Register(std::move(reference), std::move(shader)); });
}

void ResourceInputs::RegisterResource(ResourceRef reference, EffectProgramData program) {
  Add([&](ResourceCatalog& catalog) { catalog.Register(std::move(reference), std::move(program)); });
}

void ResourceInputs::RegisterScript(ResourceRef reference, RawAsset asset) {
  RegisterResource(std::move(reference), ReadScriptSource(asset.OpenRead()));
}

void ResourceInputs::RegisterResource(ResourceRef reference, File file, PagMetadata metadata) {
  Add([&](ResourceCatalog& catalog) { catalog.Register(std::move(reference), std::move(file), std::move(metadata)); });
}

void ResourceInputs::RegisterResource(ResourceRef reference, RawAsset asset, PagMetadata metadata) {
  Add([&](ResourceCatalog& catalog) { catalog.Register(std::move(reference), std::move(asset), std::move(metadata)); });
}

void ResourceInputs::RegisterResource(ResourceRef reference, const File& root, std::string_view relative_path) {
  RegisterResource(std::move(reference), detail::ResolvePackFile(root, relative_path));
}

void ResourceInputs::RegisterResource(ResourceRef reference, const File& root, std::string_view relative_path,
                                      PagMetadata metadata) {
  RegisterResource(std::move(reference), detail::ResolvePackFile(root, relative_path), std::move(metadata));
}

void ResourceInputs::RegisterResource(ResourceRef reference, MaskSequenceData sequence) {
  Add([&](ResourceCatalog& catalog) { catalog.Register(std::move(reference), std::move(sequence)); });
}

void ResourceInputs::RegisterResource(ResourceRef reference, SceneTemplate source) {
  Add([&](ResourceCatalog& catalog) { catalog.Register(std::move(reference), std::move(source)); });
}

void ResourceInputs::ConfigureModel(ResourceRef reference, NcnnModelKind kind, ResourceRef parameters, ResourceRef weights) {
  Add([&](ResourceCatalog& catalog) {
    catalog.Register(std::move(reference), detail::NcnnModelResource{kind, std::move(parameters), std::move(weights)});
  });
}

} // namespace huxerui::avkit
