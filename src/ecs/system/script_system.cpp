#include "script_system.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <numbers>
#include <stdexcept>
#include <utility>

#include "ecs/scene_evaluation.h"
#include "script/js_binding.h"
#include "support/cancellation.h"
#include "support/media_time.h"

namespace huxerui::avkit::detail {
namespace {

using namespace std::chrono_literals;
using media::MediaTimestamp;
using render::ScriptTransitionSample;

double Seconds(MediaTimestamp time) { return static_cast<double>(time.ticks) / time.timescale; }

float Sample(const ScriptParameter& parameter, MediaTimestamp at) {
  if (parameter.keys.empty()) return parameter.value;
  const auto upper = std::ranges::upper_bound(parameter.keys, at, Before, &Keyframe<float>::time);
  if (upper == parameter.keys.begin()) return upper->value;
  const auto& lower = *(upper - 1);
  if (upper == parameter.keys.end() || lower.interpolation == Interpolation::Hold) return lower.value;
  return std::lerp(lower.value, upper->value,
      static_cast<float>(Seconds(Difference(at, lower.time)) / Seconds(Difference(upper->time, lower.time))));
}

Rect ReadSide(JSContext* context, JSValue result, const char* name) {
  const auto side = Get(context, result, name);
  if (JS_IsUndefined(side)) return {0, 0, 1, 1};
  ValidateFields(context, side, {"x", "y", "width", "height"});
  const Rect rect{ReadNumber(context, side, "x", 0), ReadNumber(context, side, "y", 0),
                  ReadNumber(context, side, "width", 1), ReadNumber(context, side, "height", 1)};
  Require(rect.width > 0 && rect.height > 0, "Transition side dimensions must be positive");
  return rect;
}

ScriptTransitionSample ReadTransition(JSContext* context, JSValue result, float progress) {
  const ScriptTransitionSample fallback{progress};
  if (JS_IsUndefined(result) || progress == 0 || progress == 1) return fallback;
  ValidateFields(context, result, {"mode", "progress", "angleDegrees", "softness", "from", "to"});
  const auto mode = Get(context, result, "mode");
  const auto kind = JS_IsUndefined(mode) ? "crossfade" : Text(context, mode);
  Require(kind == "crossfade" || kind == "wipe", "Unknown transition mode");
  ScriptTransitionSample sample{ReadNumber(context, result, "progress", progress)};
  Require(sample.progress >= 0 && sample.progress <= 1, "Transition progress must be in [0, 1]");
  if (kind == "wipe") {
    const auto angle = ReadNumber(context, result, "angleDegrees", 0) * std::numbers::pi_v<float> / 180;
    sample.direction = {std::cos(angle), std::sin(angle)};
    sample.softness = ReadNumber(context, result, "softness", 0);
    Require(sample.softness >= 0 && sample.softness <= 1, "Transition softness must be in [0, 1]");
  }
  sample.sides = {ReadSide(context, result, "from"), ReadSide(context, result, "to")};
  return sample;
}

struct ScriptBudget {
  std::stop_token stop;
  std::chrono::steady_clock::time_point deadline{std::chrono::steady_clock::now() + 12ms};

  static int Interrupt(JSRuntime*, void* data) {
    const auto& budget = *static_cast<const ScriptBudget*>(data);
    return budget.stop.stop_requested() || std::chrono::steady_clock::now() >= budget.deadline;
  }
};

void RunScript(const ScriptData& data, const Script& script, ScriptEvaluation& evaluation,
               const JsBindingRegistry& bindings, entityx::EntityManager& entities, entityx::Entity self,
               const TransitionLink* link,
               MediaTimestamp at, MediaTimestamp local, std::span<const JsEventSample> events,
               ScriptTransitionSample* transition) {
  ScriptBudget budget{evaluation.stop};
  const std::unique_ptr<JSRuntime, decltype(&JS_FreeRuntime)> runtime(JS_NewRuntime(), JS_FreeRuntime);
  if (!runtime) throw std::bad_alloc();
  JS_SetMemoryLimit(runtime.get(), 8 * 1024 * 1024);
  JS_SetMaxStackSize(runtime.get(), 256 * 1024);
  JS_SetInterruptHandler(runtime.get(), ScriptBudget::Interrupt, &budget);
  const std::unique_ptr<JSContext, decltype(&JS_FreeContext)> owned(JS_NewContext(runtime.get()), JS_FreeContext);
  auto* context = owned.get();
  if (!context) throw std::bad_alloc();
  Value global(context, JS_GetGlobalObject(context));
  auto math = Get(context, global, "Math");
  Put(context, global, "Date", JS_UNDEFINED);
  Put(context, math, "random", JS_UNDEFINED);
  Put(context, global, "eval", JS_UNDEFINED);
  Put(context, global, "WeakRef", JS_UNDEFINED);
  Put(context, global, "FinalizationRegistry", JS_UNDEFINED);

  Value compiled(context, JS_Eval(context, data.source.data(), data.source.size(), "avkit-script.js",
                                  JS_EVAL_TYPE_MODULE | JS_EVAL_FLAG_COMPILE_ONLY));
  auto* module = static_cast<JSModuleDef*>(JS_VALUE_GET_PTR(JSValue(compiled)));
  Value initialized(context, JS_EvalFunction(context, JS_DupValue(context, compiled)));
  Require(!JS_IsPromise(initialized) || JS_PromiseState(context, initialized) == JS_PROMISE_FULFILLED,
          "Script module initialization must finish synchronously");
  Value exports(context, JS_GetModuleNamespace(context, module));

  JsBindingContext binding(context, entities, evaluation.restore, bindings, self,
                           link ? link->from : entityx::Entity{}, link ? link->to : entityx::Entity{});
  Value input(context, JS_NewObjectProto(context, JS_NULL));
  Value parameters(context, JS_NewObjectProto(context, JS_NULL));
  for (const auto& parameter : script.parameters)
    Put(context, parameters, parameter.name.c_str(), JS_NewFloat64(context, Sample(parameter, local)));
  Put(context, input, "params", parameters.Take());
  JsBindingAccess::Install(bindings, binding, input);
  Put(context, input, "scriptEntity", binding.Handle(self));
  Put(context, input, "sceneTime", Timestamp(context, at));
  Put(context, input, "localSeconds", JS_NewFloat64(context, Seconds(local)));

  const auto invoke = [&](JSValue callback, std::span<JSValue> args) -> Value {
    Require(JS_IsFunction(context, callback), "Expected an exported script function");
    Value value(context, JS_Call(context, callback, JS_UNDEFINED, static_cast<int>(args.size()), args.data()));
    Require(!JS_IsPromise(value) && !binding.Failed() && !ScriptBudget::Interrupt(runtime.get(), &budget),
            "Script must complete synchronously within its evaluation budget");
    return value;
  };

  if (transition) {
    Value transition_input(context, JS_NewObjectProto(context, JS_NULL));
    Put(context, transition_input, "from", binding.Handle(link->from));
    Put(context, transition_input, "to", binding.Handle(link->to));
    Put(context, transition_input, "progress", JS_NewFloat64(context, transition->progress));
    Put(context, input, "transition", transition_input.Take());
    auto function = Get(context, exports, "onTransition");
    std::array<JSValue, 1> args{input};
    auto result = invoke(function, args);
    const auto next = ReadTransition(context, result, transition->progress);
    Require(!binding.Failed() && !ScriptBudget::Interrupt(runtime.get(), &budget), "Transition result exceeds its budget");
    *transition = next;
  } else {
    auto init = Get(context, exports, "onInit");
    if (!JS_IsUndefined(init)) {
      binding.AllowSubscriptions(true);
      std::array<JSValue, 1> args{input};
      invoke(init, args);
      binding.AllowSubscriptions(false);
    }
    const auto subscriptions = binding.Subscriptions();
    if (!subscriptions.empty()) {
      const std::function<bool(entityx::Entity)> visible = [&](entityx::Entity entity) {
        return binding.Visible(entity) && IsLayerEnabled(entity);
      };
      for (const auto& event : events) {
        const auto first = std::ranges::find(subscriptions, event.binding, &JsEventSubscription::binding);
        if (first == subscriptions.end() || !event.binding->visible(event.value.get(), visible)) continue;
        for (auto subscription = first; subscription != subscriptions.end(); ++subscription) {
          if (subscription->binding != event.binding) continue;
          Value payload(context, JsBindingAccess::WriteEvent(context, event));
          std::array<JSValue, 2> args{input, payload};
          invoke(subscription->callback, args);
        }
      }
    }
    const auto callback = Get(context, exports, "onUpdate");
    if (!JS_IsUndefined(callback)) {
      std::array<JSValue, 1> args{input};
      invoke(callback, args);
    }
  }
}

} // namespace

ScriptSystem::ScriptSystem(const JsBindingRegistry& bindings) : bindings_(bindings) {}

void ScriptSystem::update(entityx::EntityManager& entities, entityx::EventManager&, entityx::TimeDelta) {
  ClearComponents<ScriptTransitionSample>(entities);
  const auto scripts = entities.entities_with_components<Script>();
  if (scripts.begin() == scripts.end()) return;
  auto root = SceneRoot(entities);
  const auto request = root.component<ScriptEvaluation>();
  if (!request) return;
  const auto at = root.component<const SceneFrameContext>()->time;
  auto& evaluation = *root.component<ScriptEvaluation>();
  const auto& catalog = SceneCatalog(root);
  const auto events = JsBindingAccess::Events(bindings_);
  const auto run = [&](entityx::Entity entity, const Script& script, const TransitionLink* link,
                        MediaTimestamp local, ScriptTransitionSample* transition) {
    CheckCancelled(evaluation.stop);
    const auto* data = catalog.Find<ScriptData>(script.resource);
    if (!data) return;
    const auto begin = evaluation.restore.size();
    try {
      RunScript(*data, script, evaluation, bindings_, entities, entity, link, at, local, events, transition);
    } catch (const std::exception&) {
      evaluation.Restore(begin);
      CheckCancelled(evaluation.stop);
    }
  };

  for (auto entity : scripts) {
    const auto& script = *entity.component<const Script>();
    if (script.kind != ScriptKind::Frame || !IsLayerEnabled(entity)) continue;
    auto local = at;
    if (const auto clip = entity.component<const ClipLocalTime>()) local = clip->elapsed;
    else if (const auto layer = entity.component<const LayerLocalTime>()) local = layer->elapsed;
    else if (const auto interval = entity.component<const TimeRange>()) {
      if (Before(at, interval->start) || !Before(at, interval->end)) continue;
      local = Difference(at, interval->start);
    }
    run(entity, script, nullptr, local, nullptr);
  }
  for (auto entity : entities.entities_with_components<Script, TransitionLink, TransitionLocalTime>()) {
    const auto& script = *entity.component<const Script>();
    const auto& link = *entity.component<const TransitionLink>();
    if (script.kind != ScriptKind::Transition || !IsTransitionEnabled(entity, link)) continue;
    const auto& time = *entity.component<const TransitionLocalTime>();
    ScriptTransitionSample sample{static_cast<float>(NormalizedProgress(time.elapsed, time.duration))};
    run(entity, script, &link, time.elapsed, &sample);
    entity.assign<ScriptTransitionSample>(sample);
  }
}

} // namespace huxerui::avkit::detail
