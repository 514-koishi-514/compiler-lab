#include "PassManager.h"
#include "ConstFoldPass.h"
#include "DeadCodeElimPass.h"
#include "Mem2RegPass.h"

namespace sysy::opt {
namespace {
class SimplifyPass final : public Pass {
public:
  std::string getName() const override { return "Simplify"; }
  bool run(ir::Module &module) override {
    for (int round = 0; round < 8; ++round) {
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
  return pipeline;
}
} // namespace sysy::opt
