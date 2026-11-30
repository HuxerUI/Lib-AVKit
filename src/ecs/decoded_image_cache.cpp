#include "decoded_image_cache.h"

#include <algorithm>
#include <stdexcept>

#include "media/image_asset.h"

namespace huxerui::avkit::detail {
namespace {

constexpr std::size_t kImageCacheCapacity = 32;

template<class Key, class Load>
render::ImagePixels Resolve(std::list<std::pair<Key, render::ImagePixels>>& cache,
    const Key& key, std::size_t capacity, const Load& load) {
  const auto found = std::ranges::find(cache, key, &std::pair<Key, render::ImagePixels>::first);
  if (found != cache.end()) {
    cache.splice(cache.begin(), cache, found);
    return cache.front().second;
  }
  auto pixels = load();
  if (capacity && cache.size() >= capacity) cache.pop_back();
  return cache.emplace_front(key, std::move(pixels)).second;
}

} // namespace

void DecodedImageCache::BeginFrame() {
  if (images_.size() > kImageCacheCapacity) images_.resize(kImageCacheCapacity);
}

render::ImagePixels DecodedImageCache::LoadImage(const ResourceCatalog& catalog, const ResourceRef& resource) {
  return Resolve(images_, resource, 0, [&] { return render::detail::DecodeResourceImage(catalog, resource); });
}

render::ImagePixels DecodedImageCache::LoadMask(const ResourceCatalog& catalog, const MaskImage& mask) {
  return Resolve(masks_, std::pair{mask.resource, mask.channel}, 32, [&] {
    return render::detail::DecodeMaskImage(catalog, mask);
  });
}

render::ImagePixels DecodedImageCache::LoadMaskFrame(const ResourceCatalog& catalog, const ResourceRef& resource,
    std::uint32_t index) {
  const auto& sequence = catalog.Get<MaskSequenceData>(resource);
  auto image = LoadMask(catalog, sequence.frames.at(index));
  const auto [format, inserted] = sequences_.try_emplace(resource, image.info);
  if (!inserted && format->second != image.info) throw std::invalid_argument("Mask sequence frame dimensions differ");
  return image;
}

} // namespace huxerui::avkit::detail
