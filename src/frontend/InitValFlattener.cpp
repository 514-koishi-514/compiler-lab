#include "InitValFlattener.h"
#include "ConstEvaluator.h"
#include "ir/Module.h"

#include <algorithm>
#include <limits>
#include <stdexcept>

namespace sysy::frontend {
namespace {

// Count scalar slots at each nesting level, ending with a single int.
std::vector<size_t> subobjectSizes(const std::vector<size_t> &dims) {
  std::vector<size_t> sizes(dims.size() + 1, 1);
  for (size_t i = dims.size(); i > 0; --i) {
    if (!dims[i - 1] ||
        dims[i - 1] > std::numeric_limits<size_t>::max() / sizes[i])
      throw std::invalid_argument("invalid array extent");
    sizes[i - 1] = dims[i - 1] * sizes[i];
  }
  return sizes;
}

template <class Result, class Init, class Scalar, class Children, class Convert>
std::vector<Result> flattenList(Init *root, const std::vector<size_t> &dims,
                                Scalar scalar, Children children,
                                Convert convert) {
  const auto sizes = subobjectSizes(dims);
  std::vector<Result> result(sizes.front());
  auto fill = [&](auto &self, Init *node, size_t level, size_t base) -> void {
    if (auto *expr = scalar(node)) {
      result[base] = convert(expr);
      return;
    }
    size_t offset = 0;
    for (auto *item : children(node)) {
      if (offset == sizes[level])
        throw std::invalid_argument("too many initializer elements");
      if (auto *expr = scalar(item)) {
        result[base + offset++] = convert(expr);
        continue;
      }
      // Select the largest aligned proper subobject, down to a scalar.
      size_t childLevel = std::min(level + 1, dims.size());
      while (offset % sizes[childLevel] != 0)
        ++childLevel;
      self(self, item, childLevel, base + offset);
      offset += sizes[childLevel];
    }
  };
  fill(fill, root, 0, 0);
  return result;
}

ir::Constant *buildSubobject(ir::Module &module, ir::Type *type,
                             std::vector<int32_t>::const_iterator begin) {
  if (type->isInt32())
    return module.getContext().getInt32(*begin);
  auto *array = static_cast<ir::ArrayType *>(type);
  auto *elementType = array->getElementType();
  const size_t stride = elementType->sizeInBytes() / sizeof(int32_t);
  auto end = begin + stride * array->getNumElements();
  if (std::all_of(begin, end, [](int32_t value) { return value == 0; }))
    return module.getZero(type);
  std::vector<ir::Constant *> elements;
  for (auto it = begin; it != end; it += stride)
    elements.push_back(buildSubobject(module, elementType, it));
  return module.createConstantArray(array, elements);
}

} // namespace

std::vector<int32_t>
InitValFlattener::flatten(SysYParser::ConstInitValContext *init,
                          const std::vector<size_t> &dims,
                          const ConstEvaluator &evaluator) {
  return flattenList<int32_t>(
      init, dims, [](auto *node) { return node->constExp(); },
      [](auto *node) { return node->constInitVal(); },
      [&](auto *expr) { return evaluator.evaluate(expr); });
}

std::vector<SysYParser::ExpContext *>
InitValFlattener::flatten(SysYParser::InitValContext *init,
                          const std::vector<size_t> &dims) {
  return flattenList<SysYParser::ExpContext *>(
      init, dims, [](auto *node) { return node->exp(); },
      [](auto *node) { return node->initVal(); },
      [](auto *expr) { return expr; });
}

ir::Constant *
InitValFlattener::buildConstant(ir::Module &module, ir::Type *type,
                                const std::vector<int32_t> &values) {
  if (values.size() != type->sizeInBytes() / sizeof(int32_t))
    throw std::invalid_argument("initializer size mismatch");
  return buildSubobject(module, type, values.begin());
}

} // namespace sysy::frontend
