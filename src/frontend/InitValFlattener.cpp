#include "InitValFlattener.h"
#include <algorithm>
#include <limits>
#include <stdexcept>

namespace sysy::frontend {
namespace {
template <class Result, class Init, class Scalar, class Children, class Convert>
std::vector<Result> flattenList(Init *root, const std::vector<size_t> &dims,
                                Scalar scalar, Children children,
                                Convert convert) {
  std::vector<size_t> sizes(dims.size() + 1, 1);
  for (size_t i = dims.size(); i > 0; --i) {
    if (!dims[i - 1] ||
        dims[i - 1] > std::numeric_limits<size_t>::max() / sizes[i])
      throw std::invalid_argument("invalid array extent");
    sizes[i - 1] = dims[i - 1] * sizes[i];
  }
  std::vector<Result> result(sizes.front());
  auto fill = [&](auto &self, Init *node, size_t level, size_t base) -> void {
    if (auto *expr = scalar(node)) {
      result[base] = convert(expr);
      return;
    }
    size_t rel = 0;
    for (auto *item : children(node)) {
      if (rel == sizes[level])
        throw std::invalid_argument("too many initializer elements");
      if (auto *expr = scalar(item)) {
        result[base + rel++] = convert(expr);
        continue;
      }
      // Select the largest aligned proper subobject, down to a scalar.
      size_t sub = std::min(level + 1, dims.size());
      while (rel % sizes[sub])
        ++sub;
      self(self, item, sub, base + rel);
      rel += sizes[sub];
    }
  };
  fill(fill, root, 0, 0);
  return result;
}

ir::Constant *build(ir::Module &module, ir::Type *type,
                    std::vector<int32_t>::const_iterator begin) {
  if (type->isInt32())
    return module.getContext().getInt32(*begin);
  auto *array = static_cast<ir::ArrayType *>(type);
  size_t stride = array->getElementType()->sizeInBytes() / sizeof(int32_t);
  auto end = begin + stride * array->getNumElements();
  if (std::all_of(begin, end, [](int32_t value) { return value == 0; }))
    return module.getZero(type);
  std::vector<ir::Constant *> elements;
  for (auto it = begin; it != end; it += stride)
    elements.push_back(build(module, array->getElementType(), it));
  return module.createConstantArray(array, elements);
}
} // namespace
std::vector<int32_t>
InitValFlattener::flatten(SysYParser::ConstInitValContext *init,
                          const std::vector<size_t> &dims,
                          const ConstEvaluator &evaluator) {
  return flattenList<int32_t>(
      init, dims, [](auto *n) { return n->constExp(); },
      [](auto *n) { return n->constInitVal(); },
      [&](auto *e) { return evaluator.evaluate(e); });
}
std::vector<SysYParser::ExpContext *>
InitValFlattener::flatten(SysYParser::InitValContext *init,
                          const std::vector<size_t> &dims) {
  return flattenList<SysYParser::ExpContext *>(
      init, dims, [](auto *n) { return n->exp(); },
      [](auto *n) { return n->initVal(); }, [](auto *e) { return e; });
}
ir::Constant *
InitValFlattener::buildConstant(ir::Module &module, ir::Type *type,
                                const std::vector<int32_t> &values) {
  if (values.size() != type->sizeInBytes() / sizeof(int32_t))
    throw std::invalid_argument("initializer size mismatch");
  return build(module, type, values.begin());
}
} // namespace sysy::frontend
