#include "script/js_binding.h"

#include <algorithm>
#include <cmath>
#include <optional>

#include "ecs/scene_events.h"
#include <huxerui/avkit/scene.h>

namespace huxerui::avkit::detail {

using media::MediaTimestamp;

void Require(bool condition, const char* message) {
  if (!condition) throw std::invalid_argument(message);
}

void Put(JSContext* context, JSValue object, const char* key, JSValue item) {
  Value value(context, item);
  if (JS_DefinePropertyValueStr(context, object, key, value.Take(), JS_PROP_C_W_E) < 0)
    throw std::runtime_error("Cannot define a JavaScript value");
}

Value Get(JSContext* context, JSValue object, const char* key) {
  return {context, JS_GetPropertyStr(context, object, key)};
}

std::string Text(JSContext* context, JSValue value) {
  Require(JS_IsString(value), "Expected a string");
  std::size_t size = 0;
  const char* text = JS_ToCStringLen(context, &size, value);
  if (!text) throw std::runtime_error("Cannot read a JavaScript string");
  const std::unique_ptr<const char, std::function<void(const char*)>> free(text, [context](const char* p) {
    JS_FreeCString(context, p);
  });
  Require(size <= 256, "Script strings must be at most 256 bytes");
  return {text, size};
}

float Number(JSContext* context, JSValue value) {
  double number{};
  Require(JS_IsNumber(value) && JS_ToFloat64(context, &number, value) == 0 &&
          std::isfinite(number) && std::abs(number) <= 1.0e6, "Expected a finite number within the script range");
  return static_cast<float>(number);
}

float ReadNumber(JSContext* context, JSValue object, const char* key, float initial) {
  auto value = Get(context, object, key);
  return JS_IsUndefined(value) ? initial : Number(context, value);
}

std::uint32_t ArraySize(JSContext* context, JSValue array, std::uint32_t limit) {
  Require(JS_IsArray(array), "Expected an array");
  auto length = Get(context, array, "length");
  std::uint32_t size{};
  Require(JS_ToUint32(context, &size, length) == 0 && size <= limit, "JavaScript array exceeds the limit");
  return size;
}

namespace {

template<class Visit>
void ForEachProperty(const JsReader& input, std::size_t limit, Visit&& visit) {
  auto* context = input.context;
  Require(JS_IsObject(input.value) && !JS_IsArray(input.value), "Expected an object");
  JSPropertyEnum* keys = nullptr;
  std::uint32_t count{};
  if (JS_GetOwnPropertyNames(context, &keys, &count, input.value, JS_GPN_STRING_MASK | JS_GPN_SYMBOL_MASK) < 0)
    throw std::runtime_error("Cannot read JavaScript object fields");
  struct FreeKeys {
    JSContext* context;
    JSPropertyEnum* keys;
    std::uint32_t count;
    ~FreeKeys() { JS_FreePropertyEnum(context, keys, count); }
  } free{context, keys, count};
  Require(count <= limit, "Too many JavaScript fields");
  for (std::uint32_t i = 0; i != count; ++i) {
    const auto atom = keys[i].atom;
    Value key(context, JS_AtomToValue(context, atom));
    visit(Text(context, key), atom);
  }
}

} // namespace

void ValidateFields(JSContext* context, JSValue object, std::initializer_list<std::string_view> fields) {
  ForEachProperty({context, object}, fields.size(), [&](std::string_view name, JSAtom) {
    Require(std::ranges::find(fields, name) != fields.end(), "Unexpected script field");
  });
}

JSValue Timestamp(JSContext* context, MediaTimestamp at) {
  Value value(context, JS_NewObject(context));
  Put(context, value, "ticks", JS_NewString(context, std::to_string(at.ticks).c_str()));
  Put(context, value, "timescale", JS_NewUint32(context, at.timescale));
  return value.Take();
}

void ReadJsFields(const JsReader& input, const ReadField& read) {
  ForEachProperty(input, kMaxCommands, [&](std::string_view name, JSAtom key) {
    Value value(input.context, JS_GetProperty(input.context, input.value, key));
    read(name, {input.context, value});
  });
}

bool ReadJsBool(const JsReader& input) {
  Require(JS_IsBool(input.value), "Expected a boolean");
  return JS_ToBool(input.context, input.value) != 0;
}

double ReadJsNumber(const JsReader& input) {
  double value{};
  Require(JS_IsNumber(input.value) && JS_ToFloat64(input.context, &value, input.value) == 0 &&
          std::isfinite(value), "Expected a finite number");
  return value;
}

std::string ReadJsText(const JsReader& input) { return Text(input.context, input.value); }

const JsReader& JsArgument(std::span<const JsReader> arguments, std::size_t index) {
  return arguments[index];
}

namespace {

template<class T>
std::function<void(T&)> ReadPair(const JsReader& input, std::string_view first_name, float T::*first_member,
                                 std::string_view second_name, float T::*second_member) {
  std::optional<float> first, second;
  ReadJsFields(input, [&](std::string_view name, const JsReader& item) {
    float value{};
    ReadJsValue(item, value);
    if (name == first_name) first = value;
    else if (name == second_name) second = value;
    else throw std::invalid_argument("Unexpected geometry field");
  });
  return [=](T& value) {
    if (first) value.*first_member = *first;
    if (second) value.*second_member = *second;
  };
}

void WritePair(JsWriter& output, const char* first_name, float first, const char* second_name, float second) {
  WriteJsObject(output);
  Put(output.context, output.value, first_name, JS_NewFloat64(output.context, first));
  Put(output.context, output.value, second_name, JS_NewFloat64(output.context, second));
}

} // namespace

std::function<void(Point&)> ReadJsPointPatch(const JsReader& input) {
  return ReadPair(input, "x", &Point::x, "y", &Point::y);
}

std::function<void(Size&)> ReadJsSizePatch(const JsReader& input) {
  return ReadPair(input, "width", &Size::width, "height", &Size::height);
}

void WriteJsObject(JsWriter& output) { output.value.Reset(JS_NewObject(output.context)); }

void WriteJsField(JsWriter& output, std::string_view name, const WriteField& write) {
  Value field(output.context, JS_UNDEFINED);
  JsWriter writer{output.context, field};
  write(writer);
  const std::string key(name);
  Put(output.context, output.value, key.c_str(), field.Take());
}

void WriteJsValue(JsWriter& output, bool value) { output.value.Reset(JS_NewBool(output.context, value)); }

void WriteJsValue(JsWriter& output, double value) { output.value.Reset(JS_NewFloat64(output.context, value)); }

void WriteJsValue(JsWriter& output, std::string_view value) {
  output.value.Reset(JS_NewStringLen(output.context, value.data(), value.size()));
}

void WriteJsValue(JsWriter& output, Point value) {
  WritePair(output, "x", value.x, "y", value.y);
}

void WriteJsValue(JsWriter& output, Size value) {
  WritePair(output, "width", value.width, "height", value.height);
}

void WriteJsValue(JsWriter& output, entityx::Entity value) {
  auto& binding = *static_cast<JsBindingContext*>(JS_GetContextOpaque(output.context));
  output.value.Reset(binding.Handle(value));
}

void WriteJsValue(JsWriter& output, const MediaTimestamp& value) {
  output.value.Reset(Timestamp(output.context, value));
}

const JsComponentBinding& JsBindingContext::Component(JSValue name) const {
  const auto* binding = JsBindingAccess::FindComponent(registry_, Text(context_, name));
  Require(binding != nullptr, "Component is unavailable to scripts");
  return *binding;
}

JSValue JsBindingContext::CallUtility(JSContext* context, JSValueConst, int argc, JSValueConst* args, int, JSValue* data) {
  auto& binding = *static_cast<JsBindingContext*>(JS_GetContextOpaque(context));
  try {
    std::uint32_t index{};
    Require(JS_ToUint32(context, &index, data[0]) == 0, "Invalid utility binding");
    const auto& utility = JsBindingAccess::Function(binding.registry_, index);
    Require(std::size_t(argc) == utility.arity, "Invalid utility arguments");
    Require(++binding.commands_ <= kMaxCommands, "Too many JavaScript binding commands");
    std::vector<JsReader> arguments;
    arguments.reserve(utility.arity);
    for (int i = 0; i != argc; ++i) arguments.push_back({context, args[i]});
    Value result(context, JS_UNDEFINED);
    JsWriter output{context, result};
    utility.call(arguments, output);
    return result.Take();
  } catch (const std::exception& error) {
    binding.failed_ = true;
    JS_FreeValue(context, JS_GetException(context));
    return JS_ThrowTypeError(context, "%s", error.what());
  } catch (...) {
    binding.failed_ = true;
    return JS_ThrowInternalError(context, "JavaScript utility failed");
  }
}

} // namespace huxerui::avkit::detail

namespace huxerui::avkit {

struct JsBindingRegistry::Impl {
  struct Namespace {
    std::string name;
    JSValue (*bind)(detail::JsBindingContext&);
  };

  std::vector<detail::JsComponentBinding> components;
  std::vector<detail::JsFunctionBinding> functions;
  std::vector<detail::JsEventBinding> events;
  std::vector<Namespace> namespaces;
  std::vector<std::unique_ptr<entityx::BaseReceiver>> receivers;
  std::vector<detail::JsEventSample> samples;
  std::optional<SceneSystemPhase> capture_phase;
  bool sealed{};
};

JsBindingRegistry::JsBindingRegistry() : impl_(std::make_unique<Impl>()) {}
JsBindingRegistry::~JsBindingRegistry() = default;

void JsBindingRegistry::ValidateNames(std::span<const std::string_view> names) {
  for (std::size_t i = 0; i != names.size(); ++i) {
    const auto name = names[i];
    if (name.empty() || name.size() > 80 || name.find('\0') != std::string_view::npos ||
        std::ranges::find(names.first(i), name) != names.first(i).end())
      throw std::invalid_argument("Invalid or duplicate JavaScript binding name");
  }
}

void JsBindingRegistry::AddComponent(detail::JsComponentBinding binding) {
  if (impl_->sealed) throw std::logic_error("Cannot register JS bindings after scene evaluation starts");
  ValidateNames(std::array<std::string_view, 1>{binding.name});
  if (std::ranges::any_of(impl_->components, [&](const auto& entry) {
        return entry.name == binding.name || *entry.type == *binding.type;
      }))
    throw std::invalid_argument("Duplicate JavaScript component binding");
  impl_->components.push_back(std::move(binding));
}

void JsBindingRegistry::AddFunction(detail::JsFunctionBinding binding) {
  if (impl_->sealed) throw std::logic_error("Cannot register JS bindings after scene evaluation starts");
  ValidateNames(std::array<std::string_view, 1>{binding.group});
  ValidateNames(std::array<std::string_view, 1>{binding.name});
  constexpr std::array<std::string_view, 5> reserved{"params", "scriptEntity", "sceneTime", "localSeconds", "transition"};
  if (std::ranges::find(reserved, binding.group) != reserved.end() ||
      std::ranges::find(impl_->namespaces, binding.group, &Impl::Namespace::name) != impl_->namespaces.end())
    throw std::invalid_argument("Utility namespace is reserved by AVKit");
  if (binding.arity > detail::kMaxCommands || std::ranges::any_of(impl_->functions, [&](const auto& entry) {
        return entry.group == binding.group && entry.name == binding.name;
      }))
    throw std::invalid_argument("Invalid or duplicate JavaScript utility binding");
  impl_->functions.push_back(std::move(binding));
}

void JsBindingRegistry::AddEvent(detail::JsEventBinding binding) {
  if (impl_->sealed) throw std::logic_error("Cannot register JS bindings after scene evaluation starts");
  ValidateNames(std::array<std::string_view, 1>{binding.name});
  if (std::ranges::any_of(impl_->events, [&](const auto& entry) {
        return entry.name == binding.name || *entry.type == *binding.type;
      }))
    throw std::invalid_argument("Duplicate JavaScript event binding");
  impl_->events.push_back(std::move(binding));
}

void JsBindingRegistry::Seal(entityx::EventManager& events) {
  if (impl_->sealed) return;
  std::vector<std::unique_ptr<entityx::BaseReceiver>> receivers;
  receivers.reserve(impl_->events.size());
  for (const auto& binding : impl_->events) {
    receivers.push_back(binding.subscribe(events, [state = impl_.get(), registration = &binding](const void* value) {
      if (state->capture_phase)
        state->samples.push_back({*state->capture_phase, registration, registration->copy(value)});
    }));
  }
  impl_->receivers = std::move(receivers);
  impl_->sealed = true;
}

} // namespace huxerui::avkit

namespace huxerui::avkit::detail {
namespace {

double SmoothStep(float minimum, float maximum, float value) {
  Require(minimum < maximum, "smoothstep expects increasing bounds");
  const auto t = std::clamp((double(value) - minimum) / (double(maximum) - minimum), 0.0, 1.0);
  return t * t * (3.0 - 2.0 * t);
}

} // namespace

void JsBindingAccess::RegisterBuiltins(JsBindingRegistry& registry) {
  registry.impl_->namespaces.push_back({"ecs", [](JsBindingContext& context) { return context.Object(); }});
  registry.RegisterComponentImpl<Transform2D>("Transform2D", {.allow_assign = true},
      [](ScriptRollback& restore, entityx::Entity entity, const auto& patch) {
        Require(!entity.has_component<Affine2D>(), "Expected a compatible Transform2D");
        if (const auto fitted = entity.component<const FittedTransform2D>()) {
          auto effective = fitted->value;
          patch(effective);
          WriteScriptComponent(restore, entity, FittedTransform2D{effective});
        }
      },
      ScriptField("translation", &Transform2D::translation),
      ScriptField("scale", &Transform2D::scale),
      ScriptField("rotationDegrees", &Transform2D::rotation_degrees),
      ScriptField("pivot", &Transform2D::pivot));
  registry.RegisterComponent<LayerCompositing>("LayerCompositing", {},
      ScriptField("opacity", &LayerCompositing::opacity));
  registry.RegisterComponent<EntityProperties>("EntityProperties", {},
      ScriptField("name", &EntityProperties::name, ScriptAccess::ReadOnly),
      ScriptField("enabled", &EntityProperties::enabled));

  registry.RegisterEvent<TransitionSampleEvent>("TransitionSampleEvent",
      {.subjects = {&TransitionSampleEvent::from, &TransitionSampleEvent::to}},
      ScriptField("transitionEntity", &TransitionSampleEvent::transition),
      ScriptField("from", &TransitionSampleEvent::from),
      ScriptField("to", &TransitionSampleEvent::to),
      ScriptField("sceneTime", &TransitionSampleEvent::at),
      ScriptField("progress", &TransitionSampleEvent::progress));
  registry.RegisterFunction("math", "smoothstep", &SmoothStep);
}

void JsBindingAccess::Install(const JsBindingRegistry& registry, JsBindingContext& binding, JSValue input) {
  auto* context = binding.Context();
  for (const auto& entry : registry.impl_->namespaces)
    Put(context, input, entry.name.c_str(), entry.bind(binding));
  for (std::uint32_t i = 0; i != registry.impl_->functions.size(); ++i) {
    const auto& function = registry.impl_->functions[i];
    auto group = Get(context, input, function.group.c_str());
    if (JS_IsUndefined(group)) {
      group.Reset(JS_NewObjectProto(context, JS_NULL));
      Put(context, input, function.group.c_str(), JS_DupValue(context, group));
    }
    Value index(context, JS_NewUint32(context, i));
    JSValue data[] = {index};
    Put(context, group, function.name.c_str(),
        JS_NewCFunctionData(context, JsBindingContext::CallUtility, static_cast<int>(function.arity), 0, 1, data));
  }
}

const JsComponentBinding* JsBindingAccess::FindComponent(const JsBindingRegistry& registry, std::string_view name) {
  const auto& components = registry.impl_->components;
  const auto found = std::ranges::find(components, name, &JsComponentBinding::name);
  return found == components.end() ? nullptr : &*found;
}

const JsEventBinding* JsBindingAccess::FindEvent(const JsBindingRegistry& registry, std::string_view name) {
  const auto& events = registry.impl_->events;
  const auto found = std::ranges::find(events, name, &JsEventBinding::name);
  return found == events.end() ? nullptr : &*found;
}

void JsBindingAccess::ClearEvents(JsBindingRegistry& registry, SceneSystemPhase first, SceneSystemPhase last) {
  if (first > SceneSystemPhase::ResolveVisuals) return;
  std::erase_if(registry.impl_->samples, [first, last](const auto& sample) {
    return sample.phase >= first && sample.phase <= last;
  });
}

void JsBindingAccess::CaptureEvents(JsBindingRegistry& registry, std::optional<SceneSystemPhase> phase) {
  registry.impl_->capture_phase = phase && *phase <= SceneSystemPhase::ResolveVisuals ? phase : std::nullopt;
}

std::span<const JsEventSample> JsBindingAccess::Events(const JsBindingRegistry& registry) {
  return registry.impl_->samples;
}

JSValue JsBindingAccess::WriteEvent(JSContext* context, const JsEventSample& event) {
  Value result(context, JS_UNDEFINED);
  JsWriter output{context, result};
  event.binding->write(event.value.get(), output);
  Put(context, result, "kind", JS_NewString(context, event.binding->name.c_str()));
  return result.Take();
}

const JsFunctionBinding& JsBindingAccess::Function(const JsBindingRegistry& registry, std::size_t index) {
  return registry.impl_->functions.at(index);
}

} // namespace huxerui::avkit::detail
