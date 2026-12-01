#pragma once

#include <algorithm>
#include <charconv>
#include <initializer_list>
#include <optional>

#include <quickjs.h>
#include <huxerui/avkit/component.h>
#include <huxerui/avkit/js_binding.h>

namespace huxerui::avkit { enum class SceneSystemPhase; }

namespace huxerui::avkit::detail {

constexpr std::uint32_t kMaxCommands = 256;

void Require(bool condition, const char* message);
/// Retains a QuickJS value only within the lifetime of its context.
class Value {
public:
  Value(JSContext* context, JSValue value) : context_(context), value_(value) {
    if (JS_IsException(value)) throw std::runtime_error("JavaScript evaluation failed");
  }

  Value(const Value&) = delete;
  Value& operator=(const Value&) = delete;
  Value(Value&& other) noexcept : context_(other.context_), value_(other.Take()) {}
  ~Value() { JS_FreeValue(context_, value_); }

  void Reset(JSValue value) {
    if (JS_IsException(value)) throw std::runtime_error("JavaScript evaluation failed");
    JS_FreeValue(context_, std::exchange(value_, value));
  }

  operator JSValue() const { return value_; }
  JSValue Take() { return std::exchange(value_, JS_UNDEFINED); }

private:
  JSContext* context_;
  JSValue value_;
};


void Put(JSContext* context, JSValue object, const char* key, JSValue item);
Value Get(JSContext* context, JSValue object, const char* key);
std::string Text(JSContext* context, JSValue value);
float Number(JSContext* context, JSValue value);
float ReadNumber(JSContext* context, JSValue object, const char* key, float initial);
std::uint32_t ArraySize(JSContext* context, JSValue array, std::uint32_t limit);
void ValidateFields(JSContext* context, JSValue object, std::initializer_list<std::string_view> fields);
JSValue Timestamp(JSContext* context, media::MediaTimestamp at);

struct JsReader {
  JSContext* context;
  JSValue value;
};

struct JsWriter {
  JSContext* context;
  Value& value;
};

struct JsEventSample {
  SceneSystemPhase phase;
  const JsEventBinding* binding;
  std::shared_ptr<const void> value;
};

/// A callback retained only for the current script evaluation.
struct JsEventSubscription {
  const JsEventBinding* binding;
  Value callback;
};

class JsBindingContext;

struct JsBindingAccess {
  static void RegisterBuiltins(JsBindingRegistry& registry);
  static void Install(const JsBindingRegistry& registry, JsBindingContext& context, JSValue input);
  static const JsComponentBinding* FindComponent(const JsBindingRegistry& registry, std::string_view name);
  static const JsEventBinding* FindEvent(const JsBindingRegistry& registry, std::string_view name);
  static void ClearEvents(JsBindingRegistry& registry, SceneSystemPhase first, SceneSystemPhase last);
  static void CaptureEvents(JsBindingRegistry& registry, std::optional<SceneSystemPhase> phase);
  static std::span<const JsEventSample> Events(const JsBindingRegistry& registry);
  static JSValue WriteEvent(JSContext* context, const JsEventSample& event);
  static const JsFunctionBinding& Function(const JsBindingRegistry& registry, std::size_t index);
};

class JsBindingContext {
public:
  JsBindingContext(JSContext* context, entityx::EntityManager& entities, ScriptRollback& restore,
                   const JsBindingRegistry& registry, entityx::Entity self, entityx::Entity from, entityx::Entity to)
      : context_(context), entities_(entities), restore_(restore), registry_(registry), self_(self), from_(from), to_(to) {
    JS_SetContextOpaque(context_, this);
    const JSClassDef entity_class{"Entity"};
    auto* runtime = JS_GetRuntime(context_);
    JS_NewClassID(runtime, &entity_class_);
    if (JS_NewClass(runtime, entity_class_, &entity_class) < 0)
      throw std::runtime_error("Cannot register JavaScript entity handles");
  }

  bool Visible(entityx::Entity entity) const {
    if (!entity || !entities_.valid(entity.id()) || entities_.get(entity.id()) != entity) return false;
    if (entity == self_ || entity == from_ || entity == to_) return true;
    if (from_) return false;
    const auto scope = entity.component<const ScriptScope>();
    const auto owner = self_.component<const ScriptScope>();
    return owner ? scope && scope->owner == owner->owner : !scope;
  }

  JSValue Handle(entityx::Entity entity) {
    if (!Visible(entity)) return JS_UNDEFINED;
    auto existing = std::ranges::find(handles_, entity);
    const auto index = static_cast<std::size_t>(std::distance(handles_.begin(), existing));
    if (existing == handles_.end()) {
      Require(handles_.size() < kMaxCommands, "Too many script entity handles");
      handles_.push_back(entity);
    }
    Value object(context_, JS_NewObjectClass(context_, static_cast<int>(entity_class_)));
    JS_SetOpaque(object, reinterpret_cast<void*>(index + 1));
    return object.Take();
  }

  JSValue Object() {
    Value object(context_, JS_NewObject(context_));
    Put(context_, object, "find", JS_NewCFunction(context_, Call<1, &JsBindingContext::Find>, "find", 1));
    Put(context_, object, "findById", JS_NewCFunction(context_, Call<1, &JsBindingContext::FindById>, "findById", 1));
    Put(context_, object, "query", JS_NewCFunction(context_, Call<1, &JsBindingContext::Query>, "query", 1));
    Put(context_, object, "get", JS_NewCFunction(context_, Call<2, &JsBindingContext::Read>, "get", 2));
    Put(context_, object, "patch", JS_NewCFunction(context_, Call<3, &JsBindingContext::Modify<false>>, "patch", 3));
    Put(context_, object, "assign", JS_NewCFunction(context_, Call<3, &JsBindingContext::Modify<true>>, "assign", 3));
    Put(context_, object, "subscribe", JS_NewCFunction(context_, Call<2, &JsBindingContext::Subscribe>, "subscribe", 2));
    return object.Take();
  }

  void AllowSubscriptions(bool enabled) noexcept { subscribing_ = enabled; }

  std::span<const JsEventSubscription> Subscriptions() const noexcept { return subscriptions_; }

  bool Failed() const { return failed_; }

  JSContext* Context() const { return context_; }

  static JSValue CallUtility(JSContext*, JSValueConst, int argc, JSValueConst* args, int, JSValue* data);

private:
  const JsComponentBinding& Component(JSValue name) const;

  template<int Count, auto Method>
  static JSValue Call(JSContext* context, JSValueConst, int argc, JSValueConst* args) {
    auto& binding = *static_cast<JsBindingContext*>(JS_GetContextOpaque(context));
    try {
      Require(argc == Count, "Invalid ECS binding arguments");
      Require(++binding.commands_ <= kMaxCommands, "Too many ECS binding commands");
      return (binding.*Method)(args);
    } catch (const std::exception& e) {
      binding.failed_ = true;
      JS_FreeValue(context, JS_GetException(context));
      return JS_ThrowTypeError(context, "%s", e.what());
    } catch (...) {
      binding.failed_ = true;
      return JS_ThrowInternalError(context, "ECS binding failed");
    }
  }

  entityx::Entity ReadHandle(JSValue handle) const {
    const auto value = reinterpret_cast<std::uintptr_t>(JS_GetOpaque(handle, entity_class_));
    Require(value && value <= handles_.size() && Visible(handles_[value - 1]), "Invalid entity handle");
    return handles_[value - 1];
  }

  JSValue Find(JSValueConst* args) {
    const auto name = Text(context_, args[0]);
    if (name.empty()) return JS_UNDEFINED;
    entityx::Entity found;
    for (auto entity : entities_.entities_with_components<EntityProperties>()) {
      if (!Visible(entity) || entity.component<const EntityProperties>()->name != name) continue;
      Require(!found, "Entity name is ambiguous");
      found = entity;
    }
    return Handle(found);
  }

  template<class T>
  JSValue FindId(std::uint64_t id) {
    for (entityx::Entity entity : entities_.entities_with_components<T>()) {
      if (Visible(entity) && entity.component<const T>()->value == id) return Handle(entity);
    }
    return JS_UNDEFINED;
  }

  JSValue FindById(JSValueConst* args) {
    ValidateFields(context_, args[0], {"clipId", "instanceId"});
    const auto clip = Get(context_, args[0], "clipId");
    const auto instance = Get(context_, args[0], "instanceId");
    const auto is_clip = !JS_IsUndefined(clip);
    Require(is_clip == JS_IsUndefined(instance), "Expected one stable entity ID");
    const auto text = Text(context_, is_clip ? JSValue(clip) : JSValue(instance));
    std::uint64_t id{};
    const auto end = text.data() + text.size();
    const auto parsed = std::from_chars(text.data(), end, id);
    Require(parsed.ec == std::errc{} && parsed.ptr == end && id, "Invalid stable entity ID");
    return is_clip ? FindId<ClipId>(id) : FindId<InstanceId>(id);
  }

  JSValue Query(JSValueConst* args) {
    ValidateFields(context_, args[0], {"all"});
    const auto all = Get(context_, args[0], "all");
    const auto count = ArraySize(context_, all, kMaxCommands);
    Require(count != 0, "Entity queries need at least one component");
    std::vector<const JsComponentBinding*> components;
    for (std::uint32_t i = 0; i != count; ++i) {
      Value item(context_, JS_GetPropertyUint32(context_, all, i));
      components.push_back(&Component(item));
    }
    Value result(context_, JS_NewArray(context_));
    std::uint32_t size = 0;
    components.front()->query(entities_, [&](entityx::Entity entity) {
      if (!Visible(entity) ||
          !std::ranges::all_of(components, [entity](const auto* type) { return type->has(entity); })) return;
      Require(size < kMaxCommands, "Too many script query results");
      if (JS_SetPropertyUint32(context_, result, size++, Handle(entity)) < 0)
        throw std::runtime_error("Cannot return entity query results");
    });
    return result.Take();
  }

  JSValue Read(JSValueConst* args) {
    const auto entity = ReadHandle(args[0]);
    Value result(context_, JS_UNDEFINED);
    JsWriter output{context_, result};
    Component(args[1]).read(entity, output);
    return result.Take();
  }

  JSValue Subscribe(JSValueConst* args) {
    Require(subscribing_, "Event subscriptions must be registered in onInit");
    const auto* event = JsBindingAccess::FindEvent(registry_, Text(context_, args[0]));
    Require(event != nullptr, "Unsupported ECS event subscription");
    Require(JS_IsFunction(context_, args[1]), "An event subscription needs a callback");
    subscriptions_.push_back({event, Value(context_, JS_DupValue(context_, args[1]))});
    return JS_UNDEFINED;
  }

  template<bool Assign>
  JSValue Modify(JSValueConst* args) {
    const auto entity = ReadHandle(args[0]);
    Require(!from_ || entity == self_, "Transition inputs are read-only");
    const auto& type = Component(args[1]);
    Require(bool(type.modify), "Component is read-only");
    type.modify(restore_, entity, JsReader{context_, args[2]}, Assign);
    return JS_UNDEFINED;
  }

  JSContext* context_;
  entityx::EntityManager& entities_;
  ScriptRollback& restore_;
  const JsBindingRegistry& registry_;
  entityx::Entity self_, from_, to_;
  JSClassID entity_class_{};
  std::vector<entityx::Entity> handles_;
  std::vector<JsEventSubscription> subscriptions_;
  std::size_t commands_{};
  bool subscribing_{};
  bool failed_{};
};

} // namespace huxerui::avkit::detail
