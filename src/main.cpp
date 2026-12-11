#include "SysYLexer.h"
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <string>
#include "backend/CodeGen.h"
#include "backend/MasmEmitter.h"
#include "backend/Peephole.h"
#include "backend/RegAlloc.h"
#include "frontend/IRGenVisitor.h"
#include "opt/PassManager.h"

int main(int argc, char *argv[]) {
  if (argc < 2 || argv[1][0] == '-') {
    std::cerr << "Usage: compiler <input.sy> [-emit-llvm <output.ll>] "
                 "[-S <output.asm>]\n";
    return 1;
  }

  const std::string inputPath = argv[1];
  std::string llvmPath;
  std::string asmPath;
  for (int i = 2; i < argc; ++i) {
    const std::string option = argv[i];
    if (option != "-emit-llvm" && option != "-S") {
      std::cerr << "Unknown option: " << option << '\n';
      return 1;
    }
    if (i + 1 == argc || argv[i + 1][0] == '\0' || argv[i + 1][0] == '-') {
      std::cerr << "Missing output path for " << option << '\n';
      return 1;
    }
    if (option == "-emit-llvm") {
      llvmPath = argv[++i];
    } else {
      asmPath = argv[++i];
    }
  }

  if (llvmPath.empty() && asmPath.empty()) {
    std::cerr << "Specify an output with -emit-llvm or -S.\n";
    return 1;
  }

  try {
    std::ifstream source(inputPath);
    if (!source)
      throw std::runtime_error("cannot open input: " + inputPath);
    antlr4::ANTLRInputStream input(source);
    SysYLexer lexer(&input);
    antlr4::CommonTokenStream tokens(&lexer);
    SysYParser parser(&tokens);
    auto *program = parser.compUnit();
    if (lexer.getNumberOfSyntaxErrors() || parser.getNumberOfSyntaxErrors())
      return 1;
    sysy::ir::Module module;
    sysy::frontend::IRGenVisitor visitor(module);
    visitor.visitCompUnit(program);
    sysy::opt::PassManager::createDefaultPipeline().run(module);

    if (!llvmPath.empty()) {
      std::ofstream output(llvmPath);
      module.print(output);
      output.close();
      if (!output)
        throw std::runtime_error("cannot write output: " + llvmPath);
    }
    if (!asmPath.empty()) {
      auto machine = sysy::backend::CodeGen::lower(module);
      sysy::backend::RegAlloc::run(machine);
      sysy::backend::Peephole::run(machine);
      std::ofstream output(asmPath);
      sysy::backend::MasmEmitter::emit(machine, output);
      output.close();
      if (!output)
        throw std::runtime_error("cannot write output: " + asmPath);
    }
    return 0;
  } catch (const std::exception &error) {
    std::cerr << "compiler: " << error.what() << '\n';
    return 1;
  }
}
