#pragma once

/// @file
/// @brief Typed registration of AVKit JavaScript components, events, and functions.
///
/// Register bindings through RenderScene::JsBindings before evaluation starts. The script runtime
/// owns the JavaScript values and passes ordinary C++ values to registered functions.

#include <algorithm>
#include <array>
#include <cmath>
#include <concepts>
#include <functional>
#include <initializer_list>
#include <limits>
#include <memory>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <tuple>
#include <type_traits>
#include <typeinfo>
#include <utility>
#include <vector>

#include <entityx/Entity.h>
#include <entityx/Event.h>
#include <huxerui/geometry.h>

namespace huxerui::media { struct MediaTimestamp; }

namespace huxerui::avkit {

class RenderScene;

/// @brief Access granted to a registered component field. All registered fields are readable.
enum class ScriptAccess { ReadOnly, ReadWrite };

/// @brief A JavaScript property bound to one typed C++ member.
template<class T, class Member>
struct ScriptField {
  std::string name; ///< Property name in JavaScript.
  Member T::*member; ///< Field on the native component or payload.
  /// Access to a component field. Event registrations always expose payload snapshots.
  ScriptAccess access{ScriptAccess::ReadWrite};
};

/// @brief Permissions shared by a component's script bindings.
struct ScriptComponentOptions {
  bool allow_assign{}; ///< Whether a script can attach a default-constructed component.
};

/// @brief Selects which script scopes can receive a native ECS event.
template<class Event>
struct ScriptEventOptions {
  /// An event is visible to a script if any listed entity is in scope. An empty list broadcasts within the scene.
  /// Registration copies the member pointers.
  std::initializer_list<entityx::Entity Event::*> subjects{};
};

namespace detail {

struct JsReader;
struct JsWriter;
struct JsBindingAccess;

using ReadField = std::function<void(std::string_view, const JsReader&)>;
using WriteField = std::function<void(JsWriter&)>;
using ScriptRollback = std::vector<std::function<void()>>;

void ReadJsFields(const JsReader& input, const ReadField& read);
bool ReadJsBool(const JsReader& input);
double ReadJsNumber(const JsReader& input);
std::string ReadJsText(const JsReader& input);
const JsReader& JsArgument(std::span<const JsReader> arguments, std::size_t index);
std::function<void(Point&)> ReadJsPointPatch(const JsReader& input);
std::function<void(Size&)> ReadJsSizePatch(const JsReader& input);

void WriteJsObject(JsWriter& output);
void WriteJsField(JsWriter& output, std::string_view name, const WriteField& write);
void WriteJsValue(JsWriter& output, bool value);
void WriteJsValue(JsWriter& output, double value);
void WriteJsValue(JsWriter& output, std::string_view value);
void WriteJsValue(JsWriter& output, Point value);
void WriteJsValue(JsWriter& output, Size value);
void WriteJsValue(JsWriter& output, entityx::Entity value);
void WriteJsValue(JsWriter& output, const media::MediaTimestamp& value);

template<class T>
concept ScriptNumber = (std::integral<T> && !std::same_as<T, bool>) || std::same_as<T, float> || std::same_as<T, double>;

template<ScriptNumber T>
void WriteJsValue(JsWriter& output, T value) {
  WriteJsValue(output, static_cast<double>(value));
}

template<class T>
concept ScriptInput = ScriptNumber<T> || std::same_as<T, bool> || std::same_as<T, std::string> ||
                      std::same_as<T, Point> || std::same_as<T, Size>;

template<class T>
concept ScriptOutput = ScriptInput<T> || std::same_as<T, std::string_view> ||
                       std::same_as<T, entityx::Entity> || std::same_as<T, media::MediaTimestamp>;

template<class T> requires (ScriptNumber<T> || std::same_as<T, bool> || std::same_as<T, std::string>)
void ReadJsValue(const JsReader& input, T& value) {
  if constexpr (std::same_as<T, bool>) value = ReadJsBool(input);
  else if constexpr (std::same_as<T, std::string>) value = ReadJsText(input);
  else {
    const auto number = ReadJsNumber(input);
    if constexpr (std::integral<T>) {
      constexpr auto max_safe_integer = 9007199254740991.0;
      if (std::trunc(number) != number || std::abs(number) > max_safe_integer ||
          number < static_cast<double>(std::numeric_limits<T>::lowest()) ||
          number > static_cast<double>(std::numeric_limits<T>::max()))
        throw std::invalid_argument("JavaScript integer is out of range");
    } else if (std::abs(number) > std::numeric_limits<T>::max()) {
      throw std::invalid_argument("JavaScript number is out of range");
    }
    value = static_cast<T>(number);
  }
}

inline void ReadJsValue(const JsReader& input, Point& value) { ReadJsPointPatch(input)(value); }
inline void ReadJsValue(const JsReader& input, Size& value) { ReadJsSizePatch(input)(value); }

template<class T, class... Fields>
void WriteJsFields(JsWriter& output, const T& value, const std::tuple<Fields...>& fields) {
  static_assert((ScriptOutput<std::remove_cvref_t<decltype(value.*std::declval<Fields>().member)>> && ...),
                "JavaScript fields must use supported value types");
  WriteJsObject(output);
  std::apply([&](const auto&... field) {
    (WriteJsField(output, field.name, [&](JsWriter& item) { WriteJsValue(item, value.*field.member); }), ...);
  }, fields);
}

template<class T>
void WriteScriptComponent(ScriptRollback& restore, entityx::Entity entity, T next) {
  if (auto current = entity.component<T>()) {
    restore.push_back([entity, previous = *current]() mutable {
      if (entity) {
        if (auto value = entity.component<T>()) *value = std::move(previous);
      }
    });
    *current = std::move(next);
  } else {
    restore.push_back([entity]() mutable {
      if (entity && entity.has_component<T>()) entity.remove<T>();
    });
    entity.assign<T>(std::move(next));
  }
}

struct JsComponentBinding {
  std::string name;
  const std::type_info* type;
  bool (*has)(entityx::Entity);
  void (*query)(entityx::EntityManager&, const std::function<void(entityx::Entity)>&);
  std::function<void(entityx::Entity, JsWriter&)> read;
  std::function<void(ScriptRollback&, entityx::Entity, const JsReader&, bool)> modify;
};

struct JsFunctionBinding {
  std::string group, name;
  std::size_t arity;
  std::function<void(std::span<const JsReader>, JsWriter&)> call;
};

struct JsEventBinding {
  std::string name;
  const std::type_info* type;
  std::unique_ptr<entityx::BaseReceiver> (*subscribe)(entityx::EventManager&, std::function<void(const void*)>);
  std::shared_ptr<const void> (*copy)(const void*);
  std::function<bool(const void*, const std::function<bool(entityx::Entity)>&)> visible;
  std::function<void(const void*, JsWriter&)> write;
};

template<class Event>
class ScriptEventReceiver final : public entityx::Receiver<ScriptEventReceiver<Event>> {
public:
  explicit ScriptEventReceiver(std::function<void(const void*)> receive) : deliver_(std::move(receive)) {}

  void receive(const Event& event) { deliver_(&event); }

private:
  std::function<void(const void*)> deliver_;
};

} // namespace detail

/// @brief AVKit's component, event, and utility surface for JavaScript in one RenderScene.
class JsBindingRegistry {
public:
  ~JsBindingRegistry();

  /// @brief Exposes the selected fields of a native EntityX component.
  /// @tparam T Native component type.
  /// @param name Unique component name used by query, get, patch, and assign.
  /// @param options Whether a script can assign this component to an entity that lacks it.
  /// @param fields C++ members and their JavaScript property names. Fields are read-write by default.
  /// If T exposes bool Validate() const, writes check the complete value before it reaches the entity.
  /// @throws std::invalid_argument For duplicate names, types, or fields, or unsupported field access.
  /// @throws std::logic_error If evaluation already started.
  template<class T, class... Fields> requires (sizeof...(Fields) > 0)
  void RegisterComponent(std::string_view name, ScriptComponentOptions options, Fields... fields) {
    RegisterComponentImpl<T>(name, options, [](auto&&...) {}, std::move(fields)...);
  }

  /// @brief Exposes a native EntityX event for subscriptions in JavaScript frame modules.
  /// @tparam Event Copyable native event type emitted through the scene's EventManager.
  /// @param name Unique event name passed to ctx.ecs.subscribe in onInit and reported in event.kind.
  /// @param options Entity members used to filter delivery by script scope.
  /// @param fields Members copied into the event payload. The name "kind" is reserved for the event name.
  /// Emit during video systems through ResolveVisuals to deliver in the current frame before onUpdate.
  /// @throws std::invalid_argument For duplicate names or types, invalid field names, or a null subject member.
  /// @throws std::logic_error If evaluation already started.
  template<class Event, class... Fields> requires std::copy_constructible<Event>
  void RegisterEvent(std::string_view name, ScriptEventOptions<Event> options, Fields... fields) {
    if (((fields.name == "kind") || ...))
      throw std::invalid_argument("The JavaScript event field kind is reserved");
    ValidateNames(std::array<std::string_view, sizeof...(Fields)>{fields.name...});
    if (std::find(options.subjects.begin(), options.subjects.end(), nullptr) != options.subjects.end())
      throw std::invalid_argument("Invalid JavaScript event subject");
    using Subject = entityx::Entity Event::*;
    AddEvent({
      std::string(name), &typeid(Event),
      [](entityx::EventManager& events, std::function<void(const void*)> receive) -> std::unique_ptr<entityx::BaseReceiver> {
        auto listener = std::make_unique<detail::ScriptEventReceiver<Event>>(std::move(receive));
        events.subscribe<Event>(*listener);
        return listener;
      },
      [](const void* value) -> std::shared_ptr<const void> {
        return std::make_shared<const Event>(*static_cast<const Event*>(value));
      },
      [subjects = std::vector<Subject>(options.subjects)](const void* value, const auto& visible) {
        const auto& event = *static_cast<const Event*>(value);
        return subjects.empty() || std::any_of(subjects.begin(), subjects.end(), [&](Subject member) {
          return visible(event.*member);
        });
      },
      [fields = std::make_tuple(std::move(fields)...)](const void* value, detail::JsWriter& output) {
        detail::WriteJsFields(output, *static_cast<const Event*>(value), fields);
      },
    });
  }

  /// @brief Exposes a synchronous utility as ctx[group][name](...args).
  /// @param group Utility namespace in the script context, such as math.
  /// @param name Property name, unique within its group.
  /// @param function Native function that consumes and returns supported C++ values.
  /// Its result should depend on its arguments so playback, seek, and export agree.
  /// @throws std::invalid_argument For invalid or duplicate names or an empty function.
  /// @throws std::logic_error If evaluation already started.
  template<class Result, class... Args>
  void RegisterFunction(std::string_view group, std::string_view name, Result (*function)(Args...)) {
    static_assert((detail::ScriptInput<std::remove_cvref_t<Args>> && ...),
                  "JavaScript function arguments must use supported value types");
    static_assert(std::is_void_v<Result> || detail::ScriptOutput<std::remove_cvref_t<Result>>,
                  "JavaScript function results must use supported value types");
    if (!function) throw std::invalid_argument("A JavaScript function needs a native implementation");
    AddFunction({std::string(group), std::string(name), sizeof...(Args),
        [function](std::span<const detail::JsReader> readers, detail::JsWriter& output) {
          CallFunction(function, readers, output, std::index_sequence_for<Args...>{});
        }});
  }

private:
  friend class RenderScene;
  friend struct detail::JsBindingAccess;

  JsBindingRegistry();

  template<class T, class Hook, class... Fields>
  void RegisterComponentImpl(std::string_view name, ScriptComponentOptions options, Hook hook, Fields... fields) {
    static_assert((std::is_member_object_pointer_v<decltype(fields.member)> && ...));
    const auto can_write = ((fields.access == ScriptAccess::ReadWrite) || ...);
    if (options.allow_assign && !can_write)
      throw std::invalid_argument("A script may only assign a writable component");
    const auto compatible = [](const auto& field) {
      using FieldType = std::remove_reference_t<decltype(std::declval<T&>().*field.member)>;
      return field.access == ScriptAccess::ReadOnly || (!std::is_const_v<FieldType> && detail::ScriptInput<FieldType>);
    };
    if (!(compatible(fields) && ...)) throw std::invalid_argument("A component field has an unsupported writable type");
    ValidateNames(std::array<std::string_view, sizeof...(Fields)>{fields.name...});
    auto members = std::make_tuple(std::move(fields)...);
    detail::JsComponentBinding binding{
      std::string(name), &typeid(T),
      [](entityx::Entity entity) { return entity.has_component<T>(); },
      [](entityx::EntityManager& entities, const std::function<void(entityx::Entity)>& visit) {
        for (auto entity : entities.entities_with_components<T>()) visit(entity);
      },
      [members](entityx::Entity entity, detail::JsWriter& output) {
        if (const auto value = entity.component<const T>()) detail::WriteJsFields(output, *value, members);
      },
    };
    if constexpr (std::is_copy_constructible_v<T> && std::is_move_assignable_v<T>) {
      if (can_write) {
        binding.modify = [members, options, hook](detail::ScriptRollback& restore, entityx::Entity entity,
                                                  const detail::JsReader& input, bool assign) {
          if (assign && !options.allow_assign) throw std::invalid_argument("Script assignment is disabled");
          std::vector<std::function<void(T&)>> writes;
          detail::ReadJsFields(input, [&](std::string_view name, const detail::JsReader& item) {
            const auto read = [&](const auto& field) {
              if (field.name != name) return false;
              using FieldType = std::remove_reference_t<decltype(std::declval<T&>().*field.member)>;
              if constexpr (!std::is_const_v<FieldType> && detail::ScriptInput<FieldType>) {
                if (field.access == ScriptAccess::ReadWrite) {
                  if constexpr (std::same_as<FieldType, Point>) {
                    writes.emplace_back([member = field.member, patch = detail::ReadJsPointPatch(item)](T& value) {
                      patch(value.*member);
                    });
                  } else if constexpr (std::same_as<FieldType, Size>) {
                    writes.emplace_back([member = field.member, patch = detail::ReadJsSizePatch(item)](T& value) {
                      patch(value.*member);
                    });
                  } else {
                    FieldType decoded{};
                    detail::ReadJsValue(item, decoded);
                    writes.emplace_back([member = field.member, decoded = std::move(decoded)](T& value) {
                      value.*member = decoded;
                    });
                  }
                  return true;
                }
              }
              throw std::invalid_argument("Component field is read-only");
            };
            if (!std::apply([&](const auto&... field) { return (read(field) || ...); }, members))
              throw std::invalid_argument("Component field is unavailable to scripts");
          });
          const auto patch = [&](T& value) {
            for (const auto& write : writes) write(value);
            if constexpr (requires(const T& candidate) { { candidate.Validate() } -> std::same_as<bool>; }) {
              if (!std::as_const(value).Validate())
                throw std::invalid_argument("Component value failed validation");
            }
          };
          if (!entity) throw std::invalid_argument("Script entity is no longer live");
          const auto current = entity.component<const T>();
          if (bool(current) == assign)
            throw std::invalid_argument(assign ? "Component already exists" : "Component is missing");
          auto next = current ? *current : DefaultComponent<T>();
          patch(next);
          hook(restore, entity, patch);
          detail::WriteScriptComponent(restore, entity, std::move(next));
        };
      }
    }
    if (can_write && !binding.modify) throw std::invalid_argument("A writable component needs copyable frame state");
    if (options.allow_assign && !std::default_initializable<T>)
      throw std::invalid_argument("A script-assignable component needs a default value");
    AddComponent(std::move(binding));
  }

  template<class T>
  static T DefaultComponent() {
    if constexpr (std::default_initializable<T>) return T{};
    else throw std::invalid_argument("Component has no default value");
  }

  template<class Result, class... Args, std::size_t... I>
  static void CallFunction(Result (*function)(Args...), std::span<const detail::JsReader> input,
                           detail::JsWriter& output, std::index_sequence<I...>) {
    std::tuple<std::remove_cvref_t<Args>...> args;
    (detail::ReadJsValue(detail::JsArgument(input, I), std::get<I>(args)), ...);
    if constexpr (std::is_void_v<Result>) std::apply(function, std::move(args));
    else detail::WriteJsValue(output, std::apply(function, std::move(args)));
  }

  void AddComponent(detail::JsComponentBinding binding);
  void AddFunction(detail::JsFunctionBinding binding);
  void AddEvent(detail::JsEventBinding binding);
  void Seal(entityx::EventManager& events);
  static void ValidateNames(std::span<const std::string_view> names);

  struct Impl;
  std::unique_ptr<Impl> impl_;
};

} // namespace huxerui::avkit
