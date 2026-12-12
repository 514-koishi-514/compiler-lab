#include "PassManager.h"
#include "ConstFoldPass.h"
#include "DeadCodeElimPass.h"
#include "Mem2RegPass.h"
#include "PureExprPass.h"

#include <utility>

namespace sysy::opt {
namespace {

// Pruning a folded branch can expose another constant through a phi.
class SimplifyPass final : public Pass {
public:
  std::string getName() const override { return "Simplify"; }

  bool run(ir::Module &module) override {
    constexpr int maxRounds = 8;
    for (int round = 0; round < maxRounds; ++round) {
      bool changed = ConstFoldPass().run(module);
      changed |= DeadCodeElimPass().run(module);
      if (!changed)
        return round != 0;
    }
    return true;
  }
};

} // namespace

void PassManager::addPass(std::unique_ptr<Pass> pass) {
  passes_.push_back(std::move(pass));
}

bool PassManager::run(ir::Module &module) {
  bool changed = false;
  for (auto &pass : passes_)
    changed |= pass->run(module);
  return changed;
}

PassManager PassManager::createDefaultPipeline() {
  PassManager pipeline;
  pipeline.addPass(std::make_unique<DeadCodeElimPass>());
  pipeline.addPass(std::make_unique<Mem2RegPass>());
  pipeline.addPass(std::make_unique<SimplifyPass>());
  pipeline.addPass(std::make_unique<PureExprPass>());
  pipeline.addPass(std::make_unique<SimplifyPass>());
  return pipeline;
}

} // namespace sysy::opt
