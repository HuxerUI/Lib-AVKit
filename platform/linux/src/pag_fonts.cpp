#include <fontconfig/fontconfig.h>
#include <pag/pag.h>

#include <memory>
#include <string>
#include <vector>

namespace huxerui::avkit::detail {
namespace {

void ConfigureFonts() {
  const std::unique_ptr<FcPattern, decltype(&FcPatternDestroy)> query(
      FcNameParse(reinterpret_cast<const FcChar8*>("sans-serif")), &FcPatternDestroy);
  if (!query || !FcConfigSubstitute(nullptr, query.get(), FcMatchPattern)) return;
  FcDefaultSubstitute(query.get());

  FcResult result;
  const std::unique_ptr<FcFontSet, decltype(&FcFontSetDestroy)> fonts(
      FcFontSort(nullptr, query.get(), FcTrue, nullptr, &result), &FcFontSetDestroy);
  if (!fonts) return;
  std::vector<std::string> paths;
  std::vector<int> indices;
  for (int index = 0; index < fonts->nfont; ++index) {
    FcChar8* path = nullptr;
    if (FcPatternGetString(fonts->fonts[index], FC_FILE, 0, &path) != FcResultMatch) continue;
    int face = 0;
    FcPatternGetInteger(fonts->fonts[index], FC_INDEX, 0, &face);
    paths.emplace_back(reinterpret_cast<const char*>(path));
    indices.push_back(face);
  }
  if (!paths.empty()) pag::PAGFont::SetFallbackFontPaths(paths, indices);
}

} // namespace

void InitializePagRuntime() {
  static const bool initialized = (ConfigureFonts(), true);
  (void)initialized;
}

} // namespace huxerui::avkit::detail
