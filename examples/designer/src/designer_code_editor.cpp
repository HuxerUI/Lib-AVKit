#include "designer_ui.h"

#include "code_editor_resources.h"
#include "designer_package.h"

#include <huxerui/codeeditor.h>
#include <sweetline/highlight.h>

#include <algorithm>
#include <stdexcept>

namespace designer {
namespace {

using namespace huxerui;
using namespace huxerui::avkit;
namespace ce = huxerui::codeeditor;
namespace sl = sweetline;

constexpr auto kInitialScript = "export function onTransition(ctx) {\n"
                                "  const { progress } = ctx.transition\n"
                                "  return { mode: \"crossfade\", progress }\n"
                                "}\n";

class SweetLineHighlightProvider final : public ce::DecorationProvider {
public:
  SweetLineHighlightProvider(RawAsset syntax, std::string filename)
      : analysis_(std::make_shared<Analysis>(std::move(syntax), std::move(filename))) {}

  std::set<ce::DecorationType> GetCapabilities() const override {
    return {ce::DecorationType::SyntaxHighlight};
  }

  Task<void> ProvideDecorations(ce::DecorationContext context, ce::DecorationReceiver receiver) override {
#if defined(__EMSCRIPTEN__) && !defined(__EMSCRIPTEN_PTHREADS__)
    auto result = analysis_->Analyze(context, {});
#else
    auto result = co_await worker_.Run([](std::stop_token stop, const std::shared_ptr<Analysis>& analysis,
                                          const ce::DecorationContext& request) {
      return analysis->Analyze(request, stop);
    }, analysis_, std::move(context));
#endif
    if (!receiver.IsCancelled()) receiver.Accept(std::move(result));
  }

private:
  struct Analysis {
    RawAsset syntax;
    std::string filename;
    std::unique_ptr<sl::HighlightEngine> engine;
    std::shared_ptr<sl::Document> document;
    std::shared_ptr<sl::DocumentAnalyzer> analyzer;
    std::uint64_t generation{}, revision{};

    ce::DecorationResult Analyze(const ce::DecorationContext& request, std::stop_token stop) {
      ce::DecorationResult result;
      const auto range = request.requested_line_range;
      if (stop.stop_requested() || !request.document_text || range.isEmpty()) return result;

      if (!engine) {
        auto highlighter = std::make_unique<sl::HighlightEngine>();
        using Style = ce::EditorStyle;
        constexpr std::pair<const char*, Style> styles[] = {
            {"annotation", Style::Annotation}, {"builtin", Style::Builtin}, {"class", Style::Class},
            {"comment", Style::Comment}, {"keyword", Style::Keyword}, {"method", Style::Function},
            {"number", Style::Number}, {"punctuation", Style::Punctuation}, {"string", Style::String},
            {"url", Style::Url}, {"variable", Style::Variable},
        };
        for (const auto& [name, style] : styles) highlighter->registerStyleName(name, static_cast<std::int32_t>(style));
        highlighter->compileSyntaxFromJson(syntax.ReadString(true));
        engine = std::move(highlighter);
      }
      if (!document || generation != request.document_generation || revision != request.text_revision) {
        engine->removeDocument(filename);
        auto source = std::make_shared<sl::Document>(filename, *request.document_text);
        analyzer = engine->loadDocument(source);
        document = std::move(source);
        generation = request.document_generation;
        revision = request.text_revision;
      }
      if (!analyzer || stop.stop_requested()) return result;
      const auto slice = analyzer->analyzeLineRange({std::size_t(range.start), std::size_t(range.length())});
      if (!slice) return result;
      result.syntax_spans.mode = ce::ApplyMode::ReplaceRange;
      auto line = slice->start_line;
      for (const auto& tokens : slice->lines) {
        if (stop.stop_requested()) return {};
        if (!tokens.spans.empty()) {
          // SweetLine's columns count code points. CodeEditor spans use UTF-16 code units.
          const auto& text = document->getLine(line).text;
          std::vector<std::uint32_t> columns{0};
          columns.reserve(text.size() + 1);
          for (unsigned char byte : text) {
            if ((byte & 0xC0) != 0x80) columns.push_back(columns.back() + (byte >= 0xF0 ? 2 : 1));
          }
          std::vector<ce::StyleSpan> spans;
          for (const auto& token : tokens.spans) {
            const auto& [start, end] = token.range;
            if (token.style_id <= 0 || start.line != end.line || start.column >= end.column || end.column >= columns.size())
              continue;
            spans.push_back({columns[start.column], columns[end.column] - columns[start.column],
                             static_cast<std::uint32_t>(token.style_id)});
          }
          if (!spans.empty()) result.syntax_spans.values.emplace(line, std::move(spans));
        }
        ++line;
      }
      return result;
    }
  };

  std::shared_ptr<Analysis> analysis_;
#if !defined(__EMSCRIPTEN__) || defined(__EMSCRIPTEN_PTHREADS__)
  WorkerSequence worker_;
#endif
};

enum class CodeLanguage { JavaScript, Json };

[[huxerui::composable]]
View SourceEditor(const Context& context, ce::EditorController editor, std::string text, CodeLanguage language) {
  const bool json = language == CodeLanguage::Json;
  const auto configuration = UseState(std::make_shared<const ce::LanguageConfiguration>(ce::LanguageConfiguration{
      .language_id = json ? "json" : "javascript", .tab_size = 2U, .insert_spaces = true}));
  using Providers = std::vector<std::shared_ptr<ce::DecorationProvider>>;
  const auto providers = UseState(Providers{});
  Lifecycle([resources = context.resources, providers, json] {
    const auto grammar = json ? code_editor::raw::json_json : code_editor::raw::javascript_json;
    providers = Providers{std::make_shared<SweetLineHighlightProvider>(resources->GetRawResource(grammar),
                                                                       json ? "designer.json" : "designer.js")};
  });
  const auto theme = context.theme.brightness == ThemeBrightness::Dark ? ce::EditorTheme::Dark() : ce::EditorTheme::Light();
  return ce::CodeEditor(editor, {.document = std::move(text), .theme = theme,
                                .language_configuration = configuration.Get(), .decoration_providers = providers.Get()})
      .With(Frame{.height = context.compact ? 240.0F : 360.0F});
}

View EditorDialogFrame(const Context& context, std::string title, View editor, std::string error, View back, View confirm) {
  return Column {
    Label(std::move(title), context, 16.0F, false, true),
    Divider(),
    editor,
    error.empty() ? View{} : Text(std::move(error)).Style({.font = Font::System(12.0F),
        .foreground = context.theme.colors.error}),
    Row { Spacer(), back, confirm }.With(Spacing(7.0F), CrossAlign(CrossAxisAlignment::Center)),
  }.With(Frame{.width = context.compact ? 292.0F : 600.0F}, Padding(14.0F), Spacing(10.0F),
      Background(context.theme.colors.surface_container), CornerRadius(10.0F),
      CrossAlign(CrossAxisAlignment::Stretch), AvoidKeyboard{});
}

void PublishScriptFile(const Context& context, const ResourceRef& document_key, const File& file, std::string key,
                       bool select_for_transition = false) {
  context.studio.Update([&](auto& studio) {
    const auto& document = studio.Current();
    if (document.Template().reference != document_key) return;
    auto authored = document.Template();
    if (key.empty()) {
      for (std::size_t index = 1;; ++index) {
        key = "script-" + std::to_string(index);
        const auto path = key + ".js";
        if (authored.reference.key == key || std::ranges::any_of(authored.models, [&](const auto& model) {
              return model.reference.key == key;
            }) || std::ranges::any_of(authored.resources, [&](const auto& entry) {
              return entry.reference.key == key;
            }) || !IsPackagePathAvailable(document, path)) continue;
        authored.resources.push_back({{key}, SceneTemplate::Resource::Kind::Script, path});
        break;
      }
    } else if (std::ranges::none_of(authored.resources, [&](const auto& entry) {
                 return entry.reference.key == key && entry.kind == SceneTemplate::Resource::Kind::Script;
               })) return;

    studio.CommitEdit(std::move(authored));
    auto& files = studio.Current().resource_files;
    auto entry = std::ranges::find(files, key, &decltype(Document::resource_files)::value_type::first);
    if (entry == files.end()) files.emplace_back(key, file.Path());
    else entry->second = file.Path();
    if (select_for_transition) {
      studio.transition_script = key;
      return;
    }
    if (!studio.resources) studio.selected_entity = studio.selected;
    studio.resources = true;
    studio.selected = "resource:" + key;
    if (context.compact) studio.panel = Panel::Inspector;
  });
}

} // namespace

void PickScriptFile(const Context& context) {
  const auto studio = context.studio.Get();
  const auto document = studio.Current().Template().reference;
  const auto page = context.dialog.Get();
  const auto transition = page == DialogPage::AddTransition || page == DialogPage::EditTransition;
  context.tasks.Launch([context, document, page, transition, cut = studio.transition_cut, selected = studio.selected]() -> Task<void> {
    try {
      auto source = co_await context.picker->OpenFileAsync({"JavaScript", {"js", "mjs"}});
      if (!source) co_return;
      const auto file = co_await ImportMediaFile(*source, context.directories.data_directory);
      ResourceInputs{}.RegisterScript({"script"}, file);
      const auto current = context.studio.Get();
      const auto resume = transition && context.dialog.Get() == page && current.transition_cut == cut &&
                          current.selected == selected;
      PublishScriptFile(context, document, file, {}, resume);
    } catch (const std::exception& error) {
      context.studio.Update([&](auto& studio) { studio.notice = error.what(); });
    }
  });
}

void OpenScriptEditor(const Context& context, std::string key) {
  const auto page = context.dialog.Get();
  context.studio.Update([&](auto& studio) {
    if (page == DialogPage::EditTransition) studio.script_transition = studio.selected;
    else if (page == DialogPage::AddTransition) studio.script_transition = std::string{};
    else studio.script_transition.reset();
    studio.script_resource = std::move(key);
  });
  context.dialog = DialogPage::EditScript;
}

void ReturnFromScriptEditor(const Context& context) {
  const auto transition = context.studio.Get().script_transition;
  context.studio.Update([](auto& studio) { studio.script_transition.reset(); });
  context.dialog = !transition ? DialogPage::None :
      transition->empty() ? DialogPage::AddTransition : DialogPage::EditTransition;
}

[[huxerui::composable]]
View ComponentEditorDialog(Context context, const Studio& studio) {
  const auto editor = ce::UseCodeEditor();
  const auto error = UseState(std::string{});
  const auto& authored = studio.Current().Template();
  const auto key = studio.selected;
  const auto component = studio.component;
  const auto types = authored.scene.ComponentTypes(key);
  const bool assigned = std::ranges::find(types, component) != types.end();
  const auto close = [context] { context.dialog = DialogPage::None; };
  const auto apply = [context, editor, error, close, key, component] {
    const auto draft = editor.GetDocument();
    if (!draft) return;
    try {
      auto candidate = context.studio.Get().Current().Template();
      const auto previous = candidate.scene.ComponentJson(key, component);
      candidate.scene.AssignComponentJson(key, component, draft->GetText());
      if (candidate.scene.ComponentJson(key, component) != previous)
        context.studio.Update([&](auto& state) { state.CommitEdit(std::move(candidate)); });
      close();
    } catch (const std::invalid_argument& failure) { error = failure.what(); }
  };
  View body;
  if (assigned) {
    body = SourceEditor(context, editor, authored.scene.ComponentJson(key, component), CodeLanguage::Json)
        .On<ce::EditorEvents::TextChanged>([error](const ce::TextChangedEvent&) {
          if (!error.Get().empty()) error = std::string{};
        }).Key("designer-component-editor");
  }
  return EditorDialogFrame(context, component + " · JSON", body, error.Get(),
      Action(context, "返回", close, Tone::Surface), Action(context, "应用", apply, Tone::Primary, assigned));
}

[[huxerui::composable]]
View ScriptEditorDialog(Context context, const Studio& studio) {
  const auto editor = ce::UseCodeEditor();
  const auto initial = UseState(std::optional<std::string>{});
  const auto error = UseState(std::string{});
  const auto saving = UseState(false);
  const auto key = studio.script_resource;
  const auto transition = studio.script_transition;
  const auto document = studio.Current().Template().reference;
  const auto source = std::ranges::find(studio.Current().resource_files, key, &decltype(Document::resource_files)::value_type::first);
  const auto path = source == studio.Current().resource_files.end() ? std::string{} : source->second;
  Lifecycle([context, initial, error, key, path] {
    TaskHandle load;
    initial = std::optional<std::string>{};
    error = std::string{};
    if (key.empty()) initial = std::optional<std::string>{kInitialScript};
    else if (path.empty()) error = "找不到脚本文件";
    else load = context.tasks.Launch([initial, error, path]() -> Task<void> {
      auto result = co_await File(path).ReadStringAsync();
      if (result.Succeeded()) initial = std::optional{std::move(result).Value()};
      else error = result.Error().message;
    });
    return [load] { load.Cancel(); };
  }, document.key, key, path);
  const auto text = initial.Get();
  const auto save = [context, editor, document, key, transition, saving, error] {
    const auto current = editor.GetDocument();
    if (!current || saving.Get()) return;
    auto text = current->GetText();
    try {
      ResourceInputs{}.RegisterResource({"script"}, ScriptData(text));
    } catch (const std::exception& failure) {
      error = failure.what();
      return;
    }
    saving = true;
    error = std::string{};
    context.tasks.Launch([context, document, key, transition, text = std::move(text), saving, error]() mutable -> Task<void> {
      try {
        const auto directory = co_await MakeOutputDirectory(context.directories.data_directory, "designer-script");
        const File file(directory, "script.js");
        if (!co_await file.WriteStringAsync(std::move(text))) throw std::runtime_error("无法保存脚本文件");
        const auto active_editor = context.dialog.Get() == DialogPage::EditScript;
        const auto resume = active_editor && transition && context.studio.Get().script_transition == transition;
        PublishScriptFile(context, document, file, key, resume);
        if (active_editor) ReturnFromScriptEditor(context);
      } catch (const std::exception& failure) { error = failure.what(); }
      saving = false;
    });
  };
  View body;
  if (text) body = SourceEditor(context, editor, *text, CodeLanguage::JavaScript).Key("designer-js-editor");
  return EditorDialogFrame(context, key.empty() ? "新建 JS 脚本" : "编辑 JS 脚本", body, error.Get(),
      Action(context, "返回", [context] { ReturnFromScriptEditor(context); }, Tone::Surface, !saving.Get()),
      Action(context, saving.Get() ? "保存中" : "保存脚本", save, Tone::Primary, text.has_value() && !saving.Get()));
}

} // namespace designer
