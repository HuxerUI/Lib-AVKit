#pragma once

#include <algorithm>
#include <filesystem>
#include <list>
#include <optional>
#include <stdexcept>
#include <utility>

#include "project/project_internal.h"
#include "support/cancellation.h"

namespace huxerui::avkit::detail {

struct AssetFileStamp {
  std::uint64_t size;
  std::optional<std::filesystem::file_time_type> modified;

  bool operator==(const AssetFileStamp&) const = default;
};

inline AssetFileStamp InspectFile(const File& file) {
  const auto info = file.Stat();
  if (!info.Succeeded() || info.Value().type != FileType::File)
    throw std::runtime_error("Cannot sample unavailable timeline asset: " + file.Path());
  const auto path = file.Path();
  std::error_code error;
  // Compare file-clock timestamps without repeatedly converting them to the system clock.
  const auto modified = std::filesystem::last_write_time(
      std::filesystem::path(std::u8string_view(reinterpret_cast<const char8_t*>(path.data()), path.size())), error);
  return {info.Value().size, error ? std::nullopt : std::optional{modified}};
}

struct AssetVersion {
  std::shared_ptr<const AssetSource> media;
  AssetFileStamp stamp;

  bool operator==(const AssetVersion&) const = default;
};

inline AssetVersion ResolveAssetVersion(const ProjectSnapshot& project, const ResourceRef& resource, std::uint32_t track, media::TrackKind kind) {
  const auto media = project.FindAsset(resource);
  if (!media) throw std::invalid_argument("Unknown media resource: " + resource.key);
  if (FindSourceTrack(*media, track).kind != kind) throw std::invalid_argument("Incorrect sampling track kind");
  return {media, InspectFile(media->file)};
}

inline void CheckVersion(const AssetVersion& version, std::stop_token stop) {
  CheckCancelled(stop);
  if (InspectFile(version.media->file) != version.stamp) throw std::runtime_error("Asset changed while reading media");
}

template<class Key, class Value, std::size_t Limit>
class Cache {
public:
  std::optional<Value> Find(const Key& key) {
    const auto entry = std::ranges::find_if(entries_, [&](const auto& item) { return item.first == key; });
    if (entry == entries_.end()) return std::nullopt;
    entries_.splice(entries_.begin(), entries_, entry);
    return entries_.front().second;
  }

  void Put(Key key, Value value) {
    entries_.emplace_front(std::move(key), std::move(value));
    if (entries_.size() > Limit) entries_.pop_back();
  }

private:
  std::list<std::pair<Key, Value>> entries_;
};

} // namespace huxerui::avkit::detail
