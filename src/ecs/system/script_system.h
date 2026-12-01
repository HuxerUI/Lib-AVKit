#pragma once

#include <functional>
#include <stop_token>
#include <vector>

#include <entityx/System.h>

namespace huxerui::avkit { class JsBindingRegistry; }

namespace huxerui::avkit::detail {

/// Records changes to real components so a repeated evaluation starts from authored values.
struct ScriptEvaluation {
  std::stop_token stop;
  std::vector<std::function<void()>> restore;

  void Restore(std::size_t first) {
    while (restore.size() > first) {
      restore.back()();
      restore.pop_back();
    }
  }
};

/// Evaluates scene and transition modules with the current media clock.
class ScriptSystem final : public entityx::System<ScriptSystem> {
public:
  explicit ScriptSystem(const JsBindingRegistry& bindings);

  void update(entityx::EntityManager& entities, entityx::EventManager& events, entityx::TimeDelta) override;

private:
  const JsBindingRegistry& bindings_;
};

} // namespace huxerui::avkit::detail
