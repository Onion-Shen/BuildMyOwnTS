#include "bytecode/closure.h"

#include <utility>

namespace bmts {
namespace {

void visitValue(const Value& value, GcVisitor& visitor) {
  if (value.isString()) {
    visitor.visit(value.asString());
  } else if (value.isObject()) {
    visitor.visit(value.asObject());
  }
}

}  // namespace

void GcCell::trace(GcVisitor& visitor) const { visitValue(value, visitor); }

void GcClosure::trace(GcVisitor& visitor) const {
  GcRecord::trace(visitor);
  for (GcCell* cell : upvalues) {
    visitor.visit(cell);
  }
  if (homeObject != nullptr) {
    visitor.visit(homeObject);
  }
}

}  // namespace bmts
