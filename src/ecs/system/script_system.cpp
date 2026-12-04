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
#include "project/effect_resources.h"
#include "support/animation.h"
#include "support/geometry.h"
#include "support/cancellation.h"
#include "support/media_time.h"

namespace huxerui::avkit::detail {
namespace {

using namespace std::chrono_literals;
using media::MediaTimestamp;
using render::EffectSample;

double Seconds(MediaTimestamp time) { return static_cast<double>(time.ticks) / time.timescale; }

float Sample(const ScalarParameter& parameter, MediaTimestamp at) {
  if (parameter.keys.empty()) return parameter.value;
  const auto upper = std::ranges::upper_bound(parameter.keys, at, Before, &Keyframe<float>::time);
  if (upper == parameter.keys.begin()) return upper->value;
  const auto& lower = *(upper - 1);
  if (upper == parameter.keys.end() || lower.interpolation == Interpolation::Hold) return lower.value;
  return std::lerp(lower.value, upper->value,
      InterpolateProgress(lower.interpolation,
          static_cast<float>(Seconds(Difference(at, lower.time)) / Seconds(Difference(upper->time, lower.time)))));
}

void SetParameter(EffectSample& sample, std::string_view name, float value) {
  const auto found = std::ranges::find(sample.params, name, &std::pair<std::string, float>::first);
  if (found != sample.params.end()) found->second = value;
  else sample.params.emplace_back(name, value);
}

EffectSample SampleEffect(const ResourceCatalog& catalog, const RenderEffect* effect, MediaTimestamp local, float progress = 0) {
  EffectSample sample{effect ? effect->program : ResourceRef{"builtin/crossfade"}, progress, progress};
  if (const auto* program = FindEffectProgram(&catalog, sample.program))
    for (const auto& param : program->parameters) sample.params.emplace_back(param.name, param.default_value);
  if (effect)
    for (const auto& param : effect->parameters) SetParameter(sample, param.name, Sample(param, local));
  return sample;
}

render::EffectInputPlacement ReadSide(JSContext* context, JSValue result, const char* name, PixelSize canvas) {
  const auto side = Get(context, result, name);
  if (JS_IsUndefined(side)) return {};
  ValidateFields(context, side, {"transform", "opacity"});
  const auto transform = Get(context, side, "transform");
  Transform2D placement;
  if (!JS_IsUndefined(transform)) {
    ValidateFields(context, transform, {"translation", "scale", "rotationDegrees", "pivot"});
    const auto translation = Get(context, transform, "translation");
    if (!JS_IsUndefined(translation)) {
      ValidateFields(context, translation, {"x", "y"});
      placement.translation = {ReadNumber(context, translation, "x", 0), ReadNumber(context, translation, "y", 0)};
    }
    const auto scale = Get(context, transform, "scale");
    if (!JS_IsUndefined(scale)) {
      ValidateFields(context, scale, {"width", "height"});
      placement.scale = {ReadNumber(context, scale, "width", 1), ReadNumber(context, scale, "height", 1)};
    }
    const auto pivot = Get(context, transform, "pivot");
    if (!JS_IsUndefined(pivot)) {
      ValidateFields(context, pivot, {"x", "y"});
      placement.pivot = {ReadNumber(context, pivot, "x", .5F), ReadNumber(context, pivot, "y", .5F)};
    }
    placement.rotation_degrees = ReadNumber(context, transform, "rotationDegrees", 0);
  }
  const auto opacity = ReadNumber(context, side, "opacity", 1);
  Require(placement.Validate() && opacity >= 0 && opacity <= 1, "Invalid transition side placement");
  return {LocalMatrix(placement, canvas), opacity};
}

EffectSample ReadTransition(JSContext* context, JSValue result, EffectSample sample, PixelSize canvas) {
  if (JS_IsUndefined(result) || sample.linear_progress == 0) return sample;
  ValidateFields(context, result, {"progress", "from", "to", "params"});
  sample.progress = ReadNumber(context, result, "progress", sample.progress);
  Require(sample.progress >= 0 && sample.progress <= 1, "Transition progress must be in [0, 1]");
  sample.sides = {ReadSide(context, result, "from", canvas), ReadSide(context, result, "to", canvas)};
  const auto params = Get(context, result, "params");
  if (!JS_IsUndefined(params)) {
    Require(JS_IsObject(params) && !JS_IsArray(params), "Transition params must be an object");
    JSPropertyEnum* properties{};
    std::uint32_t count{};
    Require(JS_GetOwnPropertyNames(context, &properties, &count, params, JS_GPN_STRING_MASK | JS_GPN_ENUM_ONLY) == 0,
            "Cannot read transition parameters");
    struct PropertyList {
      JSContext* context;
      JSPropertyEnum* values;
      std::uint32_t count;
      ~PropertyList() { JS_FreePropertyEnum(context, values, count); }
    } list{context, properties, count};
    for (std::uint32_t i = 0; i < count; ++i) {
      Value name(context, JS_AtomToString(context, properties[i].atom));
      const auto key = Text(context, name);
      const auto found = std::ranges::find(sample.params, key, &std::pair<std::string, float>::first);
      Require(found != sample.params.end(), "Unknown transition program parameter");
      const auto value = Get(context, params, key.c_str());
      found->second = Number(context, value);
    }
  }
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
               EffectSample* transition, PixelSize canvas) {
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
  if (transition)
    for (const auto& [name, value] : transition->params)
      Put(context, parameters, name.c_str(), JS_NewFloat64(context, value));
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
    auto next = ReadTransition(context, result, *transition, canvas);
    Require(!binding.Failed() && !ScriptBudget::Interrupt(runtime.get(), &budget), "Transition result exceeds its budget");
    *transition = std::move(next);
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
  ClearComponents<EffectSample, SampledEffectStack>(entities);
  const auto scripts = entities.entities_with_components<Script>();
  auto root = SceneRoot(entities);
  const auto request = root.component<ScriptEvaluation>();
  if (!request) return;
  const auto& frame = *root.component<const SceneFrameContext>();
  const auto at = frame.time;
  auto& evaluation = *root.component<ScriptEvaluation>();
  const auto& catalog = SceneCatalog(root);
  const auto events = JsBindingAccess::Events(bindings_);
  const auto run = [&](entityx::Entity entity, const Script& script, const TransitionLink* link,
                        MediaTimestamp local, EffectSample* transition) {
    CheckCancelled(evaluation.stop);
    const auto* data = catalog.Find<ScriptData>(script.resource);
    if (!data) {
      if (transition) *transition = {{"builtin/crossfade"}, transition->linear_progress, transition->linear_progress};
      return;
    }
    const auto begin = evaluation.restore.size();
    try {
      RunScript(*data, script, evaluation, bindings_, entities, entity, link, at, local, events, transition, frame.target.size);
    } catch (const std::exception&) {
      evaluation.Restore(begin);
      if (transition) *transition = {{"builtin/crossfade"}, transition->linear_progress, transition->linear_progress};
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
  for (auto entity : entities.entities_with_components<EffectStack>()) {
    if (!IsLayerEnabled(entity)) continue;
    auto local = at;
    bool inside_owner_range = true;
    if (const auto layer = entity.component<const LayerLocalTime>()) {
      local = layer->elapsed;
    } else if (entity.has_component<ClipAttachment>()) {
      continue;
    } else if (const auto interval = entity.component<const TimeRange>()) {
      inside_owner_range = !Before(at, interval->start) && Before(at, interval->end);
      if (!inside_owner_range && !entity.has_component<ClipId>()) continue;
      local = Difference(at, interval->start);
    }
    SampledEffectStack sampled;
    for (const auto& entry : entity.component<const EffectStack>()->entries) {
      const bool whole = entry.range == TimeRange{};
      if (whole ? !inside_owner_range : (Before(local, entry.range.start) || !Before(local, entry.range.end))) continue;
      const auto elapsed = whole ? local : Difference(local, entry.range.start);
      sampled.entries.push_back(SampleEffect(catalog, &entry.effect, Add(elapsed, entry.offset)));
    }
    if (!sampled.entries.empty()) entity.assign<SampledEffectStack>(std::move(sampled));
  }
  for (auto entity : entities.entities_with_components<TransitionLink, TransitionLocalTime>()) {
    const auto script = entity.component<const Script>();
    const auto effect = entity.component<const RenderEffect>();
    if (!effect && (!script || script->kind != ScriptKind::Transition)) continue;
    const auto& link = *entity.component<const TransitionLink>();
    if (!IsTransitionEnabled(entity, link)) continue;
    const auto& time = *entity.component<const TransitionLocalTime>();
    auto sample = SampleEffect(catalog, effect ? &*effect : nullptr, time.elapsed,
                               static_cast<float>(NormalizedProgress(time.elapsed, time.duration)));
    if (script && script->kind == ScriptKind::Transition) run(entity, *script, &link, time.elapsed, &sample);
    entity.assign<EffectSample>(std::move(sample));
  }
}

} // namespace huxerui::avkit::detail
