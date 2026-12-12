#include "backend/BackendPipeline.h"
#include "frontend/IRGenVisitor.h"
#include "ir/Module.h"
#include "opt/PassManager.h"

#include "SysYLexer.h"
#include "SysYParser.h"
#include "antlr4-runtime.h"

#include <fstream>
#include <iostream>
#include <optional>
#include <stdexcept>
#include <string>

namespace {

struct Options {
  std::string inputPath;
  std::string llvmPath;
  std::string asmPath;
};

std::optional<Options> parseOptions(int argc, char *argv[]) {
  if (argc < 2 || argv[1][0] == '-') {
    std::cerr << "Usage: compiler <input.sy> [-emit-llvm <output.ll>] "
                 "[-S <output.asm>]\n";
    return std::nullopt;
  }

  Options options;
  options.inputPath = argv[1];
  for (int i = 2; i < argc; ++i) {
    const std::string option = argv[i];
    if (option != "-emit-llvm" && option != "-S") {
      std::cerr << "Unknown option: " << option << '\n';
      return std::nullopt;
    }
    if (i + 1 == argc || argv[i + 1][0] == '\0' || argv[i + 1][0] == '-') {
      std::cerr << "Missing output path for " << option << '\n';
      return std::nullopt;
    }
    auto &path = option == "-emit-llvm" ? options.llvmPath : options.asmPath;
    path = argv[++i];
  }

  if (options.llvmPath.empty() && options.asmPath.empty()) {
    std::cerr << "Specify an output with -emit-llvm or -S.\n";
    return std::nullopt;
  }
  return options;
}

template <class Emit>
void writeOutput(const std::string &path, Emit emit) {
  if (path.empty())
    return;
  std::ofstream output;
  auto openOutput = [&]() -> std::ostream & {
    output.open(path);
    return output;
  };
  emit(openOutput);
  output.close();
  if (!output)
    throw std::runtime_error("cannot write output: " + path);
}

} // namespace

int main(int argc, char *argv[]) {
  const auto options = parseOptions(argc, argv);
  if (!options)
    return 1;

  try {
    std::ifstream source(options->inputPath);
    if (!source)
      throw std::runtime_error("cannot open input: " + options->inputPath);
    antlr4::ANTLRInputStream input(source);
    SysYLexer lexer(&input);
    antlr4::CommonTokenStream tokens(&lexer);
    SysYParser parser(&tokens);
    // SLL binds 'else' to the nearest 'if' without recursively rebuilding
    // the enclosing prediction context at every link in an else-if chain.
    parser.getInterpreter<antlr4::atn::ParserATNSimulator>()->setPredictionMode(
        antlr4::atn::PredictionMode::SLL);
    auto *program = parser.compUnit();
    if (lexer.getNumberOfSyntaxErrors() || parser.getNumberOfSyntaxErrors())
      return 1;

    sysy::ir::Module module;
    sysy::frontend::IRGenVisitor visitor(module);
    visitor.visitCompUnit(program);
    sysy::opt::PassManager::createDefaultPipeline().run(module);

    writeOutput(options->llvmPath, [&](auto open) { module.print(open()); });
    writeOutput(options->asmPath,
                [&](auto open) { sysy::backend::emitMasm(module, open); });
    return 0;
  } catch (const std::exception &error) {
    std::cerr << "compiler: " << error.what() << '\n';
    return 1;
  }
}
