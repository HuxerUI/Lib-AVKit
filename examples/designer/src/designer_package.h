#pragma once

#include <huxerui/avkit/template.h>

#include "designer_model.h"

namespace designer {

struct StagedPackage {
  huxerui::avkit::SceneTemplate scene_template;
  huxerui::File root;
  huxerui::avkit::ResourceInputs resources;
  std::vector<PackageEntry> package_entries;
};

struct MaskSequenceFrame {
  std::string name;
  /// Existing PNG resource and channel. New frames use the picker reference until registration.
  huxerui::avkit::MaskImage image;
  std::optional<huxerui::FileReference> source;
};

Document MakeExample(TemplateKind kind);
void AddPagEntity(huxerui::avkit::SceneTemplate& package, std::string key, bool sticker);
void AddFaceModels(huxerui::avkit::SceneTemplate& package);
std::vector<huxerui::avkit::SceneTemplate::Resource> BuiltinTransitionResources(TransitionKind kind);
huxerui::avkit::ResourceInputs OpenPackagePag(const Document& document, const huxerui::Resources& resources,
                                              const huxerui::avkit::SceneTemplate::Resource& declaration);
huxerui::Task<std::vector<huxerui::avkit::PagEditableSlot>> InspectPagSlots(huxerui::avkit::ResourceInputs inputs,
                                                                         huxerui::avkit::ResourceRef reference);
std::vector<MaskSequenceFrame> SortedMaskFrames(std::vector<huxerui::FileReference> sources);
huxerui::Task<Document> SaveMaskSequence(Document document, huxerui::avkit::ResourceRef sequence, bool editing,
                                         std::vector<MaskSequenceFrame> frames, huxerui::File data);
huxerui::Task<huxerui::File> MakeOutputDirectory(huxerui::File root, std::string prefix);
huxerui::Task<StagedPackage> StagePackage(Document document, const huxerui::Resources& resources, huxerui::File cache);
huxerui::Task<Document> ImportPackage(huxerui::FileReference source, huxerui::File data);
huxerui::Task<void> ExportPackage(StagedPackage package, huxerui::FileReference destination);
huxerui::Task<huxerui::File> ImportMediaFile(huxerui::FileReference source, huxerui::File root);

} // namespace designer
