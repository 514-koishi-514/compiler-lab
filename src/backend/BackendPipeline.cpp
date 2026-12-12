#include "BackendPipeline.h"
#include "CodeGen.h"
#include "MasmEmitter.h"
#include "Peephole.h"
#include "RegAlloc.h"

namespace sysy::backend {

void emitMasm(const ir::Module &module, std::ostream &out) {
  emitMasm(module, [&]() -> std::ostream & { return out; });
}

void emitMasm(const ir::Module &module,
              const std::function<std::ostream &()> &openOutput) {
  auto machine = CodeGen::lower(module);
  RegAlloc::run(machine);
  Peephole::run(machine);
  MasmEmitter::emit(machine, openOutput());
}

} // namespace sysy::backend
