#include "vm/vm.h"

#include <algorithm>
#include <cassert>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "bytecode/closure.h"
#include "runtime/conversions.h"
#include "runtime/object.h"
#include "runtime/string.h"
#include "runtime/utf16.h"

namespace bmts {
namespace {

constexpr std::u16string_view kIteratorKey = u"@@iterator";

// ToInt32 / ToUint32（ECMAScript 7.1.6/7.1.7）。位运算先经过这两步，
// 因此 -1 >>> 0 得到 4294967295 而不是 -1。
std::int32_t toInt32(double value) {
  if (!std::isfinite(value) || value == 0.0) {
    return 0;
  }
  double wrapped = std::fmod(std::trunc(value), 4294967296.0);
  if (wrapped < 0.0) {
    wrapped += 4294967296.0;
  }
  if (wrapped >= 2147483648.0) {
    wrapped -= 4294967296.0;
  }
  return static_cast<std::int32_t>(wrapped);
}

std::uint32_t toUint32(double value) {
  if (!std::isfinite(value) || value == 0.0) {
    return 0;
  }
  double wrapped = std::fmod(std::trunc(value), 4294967296.0);
  if (wrapped < 0.0) {
    wrapped += 4294967296.0;
  }
  return static_cast<std::uint32_t>(wrapped);
}

std::u16string asciiToUtf16(const std::string& text) {
  return std::u16string(text.begin(), text.end());
}

std::u16string withValue(std::u16string_view prefix, std::u16string_view key,
                         std::u16string_view suffix) {
  std::u16string text(prefix);
  text += key;
  text += suffix;
  return text;
}

template <typename Visit>
void visitModuleConstants(const BytecodeModule& module, Visit&& visit) {
  for (const FunctionProto& function : module.functions) {
    for (const Value& constant : function.constants) {
      visit(constant);
    }
  }
}

// ToPropertyKey 的 M7 子集：对象键统一变成 "[object Object]"。
// 完整的 ToPrimitive（valueOf/toString 调用）等内置方法齐备后再补。
std::u16string propertyKey(const Value& key) {
  switch (key.type()) {
    case ValueType::Undefined:
    case ValueType::Uninitialized:
      return u"undefined";
    case ValueType::Null:
      return u"null";
    case ValueType::Boolean:
      return key.asBoolean() ? u"true" : u"false";
    case ValueType::Number:
      return asciiToUtf16(numberToString(key.asNumber()));
    case ValueType::String:
      return std::u16string(key.asString()->view());
    case ValueType::Object:
      return u"[object Object]";
  }
  return u"undefined";
}

Value prototypeProperty(GcRecord* prototype, const std::u16string& key) {
  if (prototype == nullptr) {
    return Value::undefined();
  }
  const std::optional<GcRecord::Lookup> found = prototype->lookupProperty(key);
  return found.has_value() ? found->property.value : Value::undefined();
}

}  // namespace

Vm::Vm(GcHeap& heap) : heap_(heap) {
  heap_.addRoot(this);
  output_ = [](std::string_view text) { std::cout << text; };
  installBuiltins();
}

Vm::~Vm() { heap_.removeRoot(this); }

void Vm::push(Value value) { stack_.push_back(value); }

Value Vm::pop() {
  assert(!stack_.empty() && "value stack underflow");
  Value value = stack_.back();
  stack_.pop_back();
  return value;
}

const Value& Vm::peek() const {
  assert(!stack_.empty() && "value stack underflow");
  return stack_.back();
}

const Frame& Vm::frameAt(std::size_t index) const {
  assert(index < frames_.size() && "frame index out of range");
  return frames_[index];
}

std::string_view Vm::currentModuleReferrer() const {
  const BytecodeModule* owner = module_;
  if (!frames_.empty() && frames_.back().module != nullptr) {
    owner = frames_.back().module;
  }
  return owner != nullptr ? std::string_view(owner->sourceName)
                          : std::string_view();
}

Value Vm::makeString(std::u16string_view text) {
  return Value::string(heap_.make<GcString>(text));
}

Value Vm::makeArray() { return Value::object(heap_.make<GcArray>(arrayPrototype_)); }

GcRecord* Vm::makeObject(GcRecord* prototype) {
  return heap_.make<GcRecord>(prototype != nullptr ? prototype : objectPrototype_);
}

bool Vm::defineProperty(GcRecord* target, std::u16string_view key, const Value& value,
                        bool enumerable, bool writable, bool configurable) {
  if (target == nullptr) {
    return false;
  }
  Property property;
  property.value = value;
  property.enumerable = enumerable;
  property.writable = writable;
  property.configurable = configurable;
  target->defineOwnProperty(std::u16string(key), std::move(property));
  return true;
}

bool Vm::defineGlobal(std::u16string_view key, const Value& value, bool enumerable,
                      bool writable, bool configurable) {
  return defineProperty(global_, key, value, enumerable, writable, configurable);
}

Value Vm::makeNative(std::u16string_view name, NativeFn function, GcRecord* prototype) {
  return Value::object(heap_.make<GcNativeFunction>(
      std::u16string(name), function, prototype != nullptr ? prototype : functionPrototype_));
}

Value Vm::makeError(std::u16string_view name, std::u16string_view message) {
  GcRecord* prototype = errorPrototype_;
  if (name == u"TypeError") {
    prototype = typeErrorPrototype_;
  } else if (name == u"RangeError") {
    prototype = rangeErrorPrototype_;
  } else if (name == u"ReferenceError") {
    prototype = referenceErrorPrototype_;
  } else if (name == u"SyntaxError") {
    prototype = syntaxErrorPrototype_;
  }
  auto* error = heap_.make<GcRecord>(prototype);
  Property text;
  text.value = makeString(message);
  text.enumerable = false;
  error->defineOwnProperty(u"message", std::move(text));
  return Value::object(error);
}

void Vm::writeOutput(std::string_view text) {
  if (output_) {
    output_(text);
  }
}

bool Vm::registerModule(const NativeModuleDescriptor& descriptor, std::string* error) {
  const auto fail = [error](std::string message) {
    if (error != nullptr) {
      *error = std::move(message);
    }
    return false;
  };
  if (descriptor.name == nullptr) {
    return fail("module descriptor has no name");
  }
  const std::string name(descriptor.name);
  if (descriptor.init == nullptr && descriptor.install == nullptr) {
    return fail("module '" + name + "' has neither install nor init");
  }

  std::size_t index = modules_.size();
  for (std::size_t i = 0; i < modules_.size(); ++i) {
    if (modules_[i].name == name) {
      index = i;
      break;
    }
  }
  if (index == modules_.size()) {
    ModuleEntry created;
    created.name = name;
    modules_.push_back(std::move(created));
    index = modules_.size() - 1;
  }
  ModuleEntry& entry = modules_[index];
  if (entry.installed && descriptor.install != nullptr &&
      entry.install != descriptor.install) {
    return fail("module '" + name + "' is already installed with a different hook");
  }
  if (entry.install == nullptr) {
    entry.install = descriptor.install;
  }
  // 同名重新注册只重置按需导出的缓存；install 已经产生的全局不会回滚。
  entry.init = descriptor.init;
  entry.exports = Value::undefined();
  entry.loaded = false;

  if (!entry.installed && entry.install != nullptr) {
    const NativeModuleInstall install = entry.install;
    // 先标记再调用：install 可以注册其它插件（可能让 modules_ 重新分配），
    // 因此之后只能通过下标重新取条目，不能继续使用引用；同时标记也阻止
    // 同名模块在递归安装中再次执行 install。
    entry.installed = true;
    GcShelter shelter(*this);
    const std::size_t thrownBefore = throwSerial_;
    const bool installed = install(*this);
    if (!installed || throwSerial_ != thrownBefore) {
      std::string message;
      if (throwSerial_ != thrownBefore && !error_.empty()) {
        message = error_;
      } else {
        message = "module '" + name + "' failed to install";
      }
      // 失败的条目不再对 require 可见，避免脚本看到半安装状态。
      if (index < modules_.size()) {
        modules_.erase(modules_.begin() + static_cast<std::ptrdiff_t>(index));
      }
      return fail(std::move(message));
    }
  }
  return true;
}

bool Vm::requireModule(std::u16string_view nameView, Value& result) {
  const std::string name = encodeUtf8(nameView);
  for (ModuleEntry& entry : modules_) {
    if (entry.name != name) {
      continue;
    }
    if (entry.loaded) {
      result = entry.exports;
      return true;
    }
    auto* exports = heap_.make<GcRecord>(objectPrototype_);
    // 先登记 exports 再执行 init：init 可能分配对象甚至回调 JS，触发
    // 自动回收时命名空间对象必须已经在根集里。
    entry.exports = Value::object(exports);
    if (entry.init == nullptr) {
      // 纯 install 插件没有按需导出；require 仍然给出一个稳定的空命名空间。
      entry.loaded = true;
      result = entry.exports;
      return true;
    }
    const std::size_t thrownBefore = throwSerial_;
    const bool initialized = entry.init(*this, exports);
    // 与 invokeNative 同理：init 返回 true 但期间发生过 throw，仍视为失败
    // （异常已经跳转到调用方的处理器，不能在原地继续）。
    if (!initialized || throwSerial_ != thrownBefore) {
      entry.exports = Value::undefined();
      if (throwSerial_ == thrownBefore) {
        // 模块没有说明失败原因，补一个通用错误，避免 require 静默返回 undefined。
        std::u16string message = u"module '";
        message += nameView;
        message += u"' failed to initialize";
        return throwError(u"Error", message);
      }
      return false;
    }
    entry.loaded = true;
    result = entry.exports;
    return true;
  }
  std::u16string message = u"cannot find module '";
  message += nameView;
  message += u"'";
  return throwReferenceError(message);
}

bool Vm::importModule(std::u16string_view specifier, ModuleLoadMode mode,
                      std::string_view referrer, Value& result) {
  const std::string name = encodeUtf8(specifier);
  const bool native = std::any_of(
      modules_.begin(), modules_.end(),
      [&name](const ModuleEntry& entry) { return entry.name == name; });
  if (native) {
    Value exports;
    if (!requireModule(specifier, exports)) {
      return false;
    }
    if (mode == ModuleLoadMode::Require) {
      result = exports;
      return true;
    }
    return wrapModuleNamespace(exports, result);
  }
  if (moduleHost_ != nullptr) {
    return moduleHost_->loadModule(*this, specifier, referrer, mode, result);
  }
  std::u16string message = u"cannot find module '";
  message += specifier;
  message += u"'";
  return throwReferenceError(message);
}

// CJS/原生模块被 import 时按 Node 的互操作规则包装：default 是整个导出
// 对象，其余自有可枚举属性作为命名导出；命名空间属性只读。
bool Vm::makeModuleNamespace(const Value& exports, Value& result) {
  return wrapModuleNamespace(exports, result);
}

bool Vm::wrapModuleNamespace(const Value& exports, Value& result) {
  auto* namespaceObject = heap_.make<GcRecord>(nullptr);
  Property defaultProperty;
  defaultProperty.value = exports;
  defaultProperty.enumerable = true;
  defaultProperty.writable = false;
  defaultProperty.configurable = false;
  namespaceObject->defineOwnProperty(u"default", std::move(defaultProperty));
  auto* record =
      exports.isObject() ? dynamic_cast<GcRecord*>(exports.asObject()) : nullptr;
  if (record != nullptr) {
    for (const std::u16string& key : record->ownEnumerableKeys()) {
      if (key == u"default") {
        continue;
      }
      const std::optional<Property> property = record->getOwnProperty(key);
      if (!property.has_value()) {
        continue;
      }
      Property copy;
      copy.value = property->value;
      copy.enumerable = true;
      copy.writable = false;
      copy.configurable = false;
      namespaceObject->defineOwnProperty(key, std::move(copy));
    }
  }
  result = Value::object(namespaceObject);
  return true;
}

bool Vm::executeModuleMain(const BytecodeModule& module, const Value& exports,
                           const Value& moduleObject, const Value& filename,
                           const Value& dirname, Value& result) {
  if (module.functions.empty() ||
      module.mainFunction >= module.functions.size()) {
    error_ = "internal error: module has no main function";
    return false;
  }
  const FunctionProto& main = module.functions[module.mainFunction];
  const std::size_t stackBefore = stack_.size();
  Frame frame;
  frame.module = &module;
  frame.function = &main;
  frame.pc = 0;
  frame.stackBase = stackBefore;
  initializeSlots(main, frame.stackBase);
  frames_.push_back(frame);
  const std::size_t baseDepth = frames_.size() - 1;
  Frame& created = frames_.back();
  if (main.exportsSlot.has_value()) {
    (void)writeSlot(created, *main.exportsSlot, exports);
  }
  if (main.moduleSlot.has_value()) {
    (void)writeSlot(created, *main.moduleSlot, moduleObject);
  }
  if (main.filenameSlot.has_value()) {
    (void)writeSlot(created, *main.filenameSlot, filename);
  }
  if (main.dirnameSlot.has_value()) {
    (void)writeSlot(created, *main.dirnameSlot, dirname);
  }
  if (main.thisSlot.has_value()) {
    // CommonJS 顶层 this 指向 module.exports；ESM main 不使用 this 槽位。
    (void)writeSlot(created, *main.thisSlot, exports);
  }

  DebugHook* savedHook = hook_;
  hook_ = nullptr;
  const RunResult outcome = runLoop(baseDepth);
  hook_ = savedHook;
  if (outcome.status != RunStatus::Completed) {
    return false;
  }
  // 正常结束时 RETURN 已弹掉本帧并压入返回值；异常被外层处理器接住时
  // 栈已被展开，两者靠栈深度区分。
  if (frames_.size() != baseDepth || stack_.size() != stackBefore + 1) {
    return false;
  }
  result = pop();
  return true;
}

bool Vm::isCallableValue(const Value& value) const {
  if (!value.isObject()) {
    return false;
  }
  return dynamic_cast<const GcClosure*>(value.asObject()) != nullptr ||
         dynamic_cast<const GcNativeFunction*>(value.asObject()) != nullptr;
}

std::u16string Vm::describeException(const Value& exception) const {
  if (exception.isObject()) {
    auto* record = dynamic_cast<GcRecord*>(exception.asObject());
    if (record != nullptr) {
      const std::optional<GcRecord::Lookup> name = record->lookupProperty(u"name");
      if (name.has_value() && name->property.value.isString()) {
        std::u16string text(name->property.value.asString()->view());
        const std::optional<GcRecord::Lookup> message =
            record->lookupProperty(u"message");
        if (message.has_value() && message->property.value.isString() &&
            !message->property.value.asString()->view().empty()) {
          text += u": ";
          text += message->property.value.asString()->view();
        }
        return text;
      }
    }
  }
  return toString(exception);
}

bool Vm::throwValue(const Value& exception) {
  ++throwSerial_;
  // 处理器按「进入顺序」入栈；最近的 try 在最上面。
  while (!handlers_.empty()) {
    const HandlerEntry entry = handlers_.back();
    handlers_.pop_back();
    if (entry.frameIndex >= frames_.size()) {
      continue;  // 帧已经返回，处理器随帧失效
    }
    // 跳到 entry 所在帧，丢弃其上所有调用帧。
    while (frames_.size() > entry.frameIndex + 1) {
      frames_.pop_back();
    }
    if (entry.stackDepth <= stack_.size()) {
      stack_.resize(entry.stackDepth);
    }
    Frame& frame = frames_[entry.frameIndex];
    if (frame.function == nullptr ||
        entry.handlerIndex >= frame.function->handlers.size()) {
      continue;
    }
    const HandlerInfo& info = frame.function->handlers[entry.handlerIndex];
    if (info.catchTarget != kNoHandlerTarget) {
      push(exception);
      frame.pc = info.catchTarget;
      return true;
    }
    if (info.finallyTarget != kNoHandlerTarget) {
      // finally 是内联展开的：把异常交给「finally + 重新抛出」块。
      push(exception);
      frame.pc = info.finallyTarget;
      return true;
    }
  }
  error_ = "Uncaught " + encodeUtf8(describeException(exception));
  frames_.clear();
  stack_.clear();
  handlers_.clear();
  paused_ = false;
  lastResult_ = Value::undefined();
  return false;
}

bool Vm::throwError(std::u16string_view name, std::u16string_view message) {
  return throwValue(makeError(name, message));
}

bool Vm::getProperty(const Value& object, std::u16string_view keyView, Value& out) {
  const std::u16string key(keyView);
  if (object.isObject()) {
    auto* record = dynamic_cast<GcRecord*>(object.asObject());
    if (record == nullptr) {
      out = Value::undefined();
      return true;
    }
    const std::optional<GcRecord::Lookup> found = record->lookupProperty(key);
    out = found.has_value() ? found->property.value : Value::undefined();
    return true;
  }
  if (object.isString()) {
    const GcString* text = object.asString();
    if (key == u"length") {
      out = Value::number(static_cast<double>(text->length()));
      return true;
    }
    std::uint32_t index = 0;
    if (parseArrayIndex(key, index) && index < text->length()) {
      out = makeString(std::u16string(1, text->codeUnitAt(index)));
      return true;
    }
    out = prototypeProperty(stringPrototype_, key);
    return true;
  }
  if (object.isNumber()) {
    out = prototypeProperty(numberPrototype_, key);
    return true;
  }
  if (object.isBoolean()) {
    out = prototypeProperty(booleanPrototype_, key);
    return true;
  }
  if (object.isUndefined() || object.isNull()) {
    return throwTypeError(withValue(
        u"cannot read properties of ",
        object.isUndefined() ? u"undefined" : u"null", u" (reading '" + key + u"')"));
  }
  out = Value::undefined();
  return true;
}

bool Vm::setProperty(const Value& object, std::u16string_view keyView,
                     const Value& value) {
  const std::u16string key(keyView);
  if (object.isObject()) {
    auto* record = dynamic_cast<GcRecord*>(object.asObject());
    if (record == nullptr) {
      return true;
    }
    const std::optional<Property> own = record->getOwnProperty(key);
    if (own.has_value()) {
      if (!own->writable) {
        return true;
      }
      Property updated = *own;
      updated.value = value;
      if (!record->defineOwnProperty(key, std::move(updated))) {
        return throwRangeError(u"invalid array length");
      }
      return true;
    }
    const std::optional<GcRecord::Lookup> inherited = record->lookupProperty(key);
    if (inherited.has_value() && !inherited->property.writable) {
      return true;
    }
    Property created;
    created.value = value;
    if (!record->defineOwnProperty(key, std::move(created))) {
      return throwRangeError(u"invalid array length");
    }
    return true;
  }
  if (object.isUndefined() || object.isNull()) {
    return throwTypeError(withValue(
        u"cannot set properties of ", object.isUndefined() ? u"undefined" : u"null",
        u" (setting '" + key + u"')"));
  }
  return true;  // 原始值的属性写入在非严格模式下静默忽略
}

bool Vm::callValue(const Value& callee, const Value& receiver,
                   std::vector<Value> args, Value& result) {
  // 原生函数可能持有未入根集的 C++ 局部 Value（收集结果、迭代器缓存等），
  // 它们跨越回调执行；整段调用期间禁止安全点回收。
  const GcShelter shelter(*this);
  if (!callee.isObject()) {
    return throwTypeError(u"value is not a function");
  }
  if (auto* native = dynamic_cast<GcNativeFunction*>(callee.asObject())) {
    return invokeNative(*native, receiver, std::move(args), result);
  }
  auto* closure = dynamic_cast<GcClosure*>(callee.asObject());
  if (closure == nullptr) {
    return throwTypeError(u"value is not a function");
  }
  if (closure->function->isClassConstructor) {
    return throwTypeError(u"class constructor cannot be invoked without 'new'");
  }
  if (frames_.size() >= kMaxCallFrames) {
    return throwRangeError(u"maximum call stack size exceeded");
  }
  const std::uint32_t callerPc = frames_.back().pc;
  enterFrame(*closure, args, receiver);
  const std::size_t baseDepth = frames_.size() - 1;
  const RunResult outcome = runLoop(baseDepth);
  if (outcome.status != RunStatus::Completed) {
    return false;
  }
  // 正常返回时被调用帧已弹出，帧栈深度正好回到 baseDepth；异常展开则会
  // 继续弹掉调用方帧或改写调用方 pc（跳到 catch/finally）。两者靠 pc 区分。
  if (frames_.size() < baseDepth) {
    return false;
  }
  if (frames_.back().pc != callerPc) {
    return false;
  }
  result = pop();
  return true;
}

bool Vm::iterateToArray(const Value& source, std::vector<Value>& out) {
  Value factory;
  if (!getProperty(source, kIteratorKey, factory)) {
    return false;
  }
  if (!isCallableValue(factory)) {
    return throwTypeError(u"value is not iterable");
  }
  Value iterator;
  if (!callValue(factory, source, {}, iterator)) {
    return false;
  }
  if (!iterator.isObject()) {
    return throwTypeError(u"iterator is not an object");
  }
  for (;;) {
    Value next;
    if (!getProperty(iterator, u"next", next)) {
      return false;
    }
    if (!isCallableValue(next)) {
      return throwTypeError(u"iterator next is not a function");
    }
    Value step;
    if (!callValue(next, iterator, {}, step)) {
      return false;
    }
    if (!step.isObject()) {
      return throwTypeError(u"iterator result is not an object");
    }
    Value done;
    if (!getProperty(step, u"done", done)) {
      return false;
    }
    if (toBoolean(done)) {
      return true;
    }
    Value value;
    if (!getProperty(step, u"value", value)) {
      return false;
    }
    if (out.size() >= kMaxArrayLength) {
      return throwRangeError(u"array length exceeds limit");
    }
    out.push_back(value);
  }
}

RunResult Vm::failure() {
  frames_.clear();
  stack_.clear();
  handlers_.clear();
  paused_ = false;
  lastResult_ = Value::undefined();
  return RunResult{RunStatus::Failed, Value::undefined(), error_};
}

RunResult Vm::fail(std::string message) {
  error_ = std::move(message);
  return failure();
}

void Vm::initializeSlots(const FunctionProto& function, std::size_t stackBase) {
  stack_.resize(stackBase + function.slotNames.size(), Value::undefined());
  // 被闭包捕获的槽位必须独立于栈帧存活：槽位本身改存一个堆 cell。
  for (std::size_t slot = 0; slot < function.slotNames.size(); ++slot) {
    const bool lexical = slot < function.slotKinds.size() &&
                         function.slotKinds[slot] == SlotKind::Lexical;
    const Value initial = lexical ? Value::uninitialized() : Value::undefined();
    if (slot < function.capturedSlots.size() && function.capturedSlots[slot]) {
      stack_[stackBase + slot] = Value::object(heap_.make<GcCell>(initial));
    } else {
      stack_[stackBase + slot] = initial;
    }
  }
}

bool Vm::readSlot(const Frame& frame, std::uint32_t slot, Value& out) const {
  if (frame.function == nullptr || slot >= frame.function->slotNames.size()) {
    return false;
  }
  const std::size_t index = frame.stackBase + slot;
  if (index >= stack_.size()) {
    return false;
  }
  const Value& raw = stack_[index];
  if (slot >= frame.function->capturedSlots.size() ||
      !frame.function->capturedSlots[slot]) {
    out = raw;
    return true;
  }
  if (!raw.isObject()) {
    return false;
  }
  const auto* cell = dynamic_cast<const GcCell*>(raw.asObject());
  if (cell == nullptr) {
    return false;
  }
  out = cell->value;
  return true;
}

bool Vm::writeSlot(const Frame& frame, std::uint32_t slot, const Value& value) {
  if (frame.function == nullptr || slot >= frame.function->slotNames.size()) {
    return false;
  }
  const std::size_t index = frame.stackBase + slot;
  if (index >= stack_.size()) {
    return false;
  }
  if (slot >= frame.function->capturedSlots.size() ||
      !frame.function->capturedSlots[slot]) {
    stack_[index] = value;
    return true;
  }
  Value& raw = stack_[index];
  if (!raw.isObject()) {
    return false;
  }
  auto* cell = dynamic_cast<GcCell*>(raw.asObject());
  if (cell == nullptr) {
    return false;
  }
  cell->value = value;
  return true;
}

void Vm::enterFrame(GcClosure& closure, const std::vector<Value>& args,
                    const Value& receiver) {
  const FunctionProto& function = *closure.function;
  Frame frame;
  frame.module = closure.module != nullptr ? closure.module : module_;
  frame.function = &function;
  frame.pc = 0;
  frame.stackBase = stack_.size();
  frame.closure = &closure;
  initializeSlots(function, frame.stackBase);
  // 隐式槽位与参数都通过 writeSlot 写入：若它们被内层闭包捕获，值会落到 cell。
  if (function.thisSlot.has_value()) {
    (void)writeSlot(frame, *function.thisSlot, receiver);
  }
  if (function.selfSlot.has_value()) {
    (void)writeSlot(frame, *function.selfSlot, Value::object(&closure));
  }
  // 位置参数槽与 arity 不同：默认值之后的参数仍要接收实参，只是不计入 .length。
  const std::size_t positional = function.parameterSlots.size();
  const std::size_t bound = std::min<std::size_t>(args.size(), positional);
  for (std::size_t index = 0; index < bound; ++index) {
    (void)writeSlot(frame, function.parameterSlots[index], args[index]);
  }
  if (function.restSlot.has_value()) {
    auto* rest = heap_.make<GcArray>(arrayPrototype_);
    for (std::size_t index = positional; index < args.size(); ++index) {
      if (!rest->append(args[index])) {
        // 参数个数不可能超过数组上限；保守处理为不可恢复错误。
        break;
      }
    }
    (void)writeSlot(frame, *function.restSlot, Value::object(rest));
  }
  frames_.push_back(frame);
}

bool Vm::invoke(GcClosure& closure, const Value& receiver, std::vector<Value> args,
                bool construct, Value constructThis, std::string& error) {
  if (frames_.size() >= kMaxCallFrames) {
    error = "maximum call stack size exceeded";
    return false;
  }
  enterFrame(closure, args, receiver);
  if (construct) {
    Frame& created = frames_.back();
    created.isConstruct = true;
    created.constructThis = constructThis;
  }
  return true;
}

bool Vm::invokeNative(GcNativeFunction& native, const Value& receiver,
                      std::vector<Value> args, Value& result) {
  if (native.function == nullptr) {
    throwTypeError(u"native function is not callable");
    return false;
  }
  // 原生函数可能把 throwError 的返回值（“是否被处理器接住”）误当成成功标志，
  // 所以不能只信返回的 bool：只要调用期间发生了异常展开，当前的调用栈或 pc
  // 就已经被改写，本次调用必须按失败上报。回调内部被 catch 掉、正常返回的
  // 场景不会改动本帧的 pc，也不会改变帧深度，因此不受影响。
  const std::size_t frameDepth = frames_.size();
  const std::uint32_t expectedPc = frames_.back().pc;
  const bool ok = native.function(*this, receiver, args, result);
  if (frames_.size() != frameDepth) {
    return false;
  }
  if (frames_.back().pc != expectedPc) {
    return false;
  }
  return ok;
}

bool Vm::invokeCallableValue(const Value& callee, const Value& receiver,
                             std::vector<Value> args, bool allowClassConstructor,
                             Value& result) {
  if (!callee.isObject()) {
    return throwTypeError(u"value is not a function");
  }
  if (auto* native = dynamic_cast<GcNativeFunction*>(callee.asObject())) {
    return invokeNative(*native, receiver, std::move(args), result);
  }
  auto* closure = dynamic_cast<GcClosure*>(callee.asObject());
  if (closure == nullptr) {
    return throwTypeError(u"value is not a function");
  }
  if (closure->function->isClassConstructor && !allowClassConstructor) {
    return throwTypeError(u"class constructor cannot be invoked without 'new'");
  }
  if (frames_.size() >= kMaxCallFrames) {
    return throwRangeError(u"maximum call stack size exceeded");
  }
  const std::uint32_t callerPc = frames_.back().pc;
  enterFrame(*closure, args, receiver);
  const std::size_t baseDepth = frames_.size() - 1;
  const RunResult outcome = runLoop(baseDepth);
  if (outcome.status != RunStatus::Completed) {
    return false;
  }
  if (frames_.size() < baseDepth) {
    return false;
  }
  if (frames_.back().pc != callerPc) {
    return false;
  }
  result = pop();
  return true;
}

bool Vm::constructCallable(const Value& callee, std::vector<Value> args) {
  GcNativeFunction* native = nullptr;
  GcClosure* closure = nullptr;
  if (callee.isObject()) {
    native = dynamic_cast<GcNativeFunction*>(callee.asObject());
    closure = dynamic_cast<GcClosure*>(callee.asObject());
  }
  if (closure != nullptr && closure->function->isArrow) {
    return throwTypeError(u"value is not a constructor");
  }
  if (native == nullptr && closure == nullptr) {
    return throwTypeError(u"value is not a constructor");
  }
  Value prototypeValue;
  if (!getProperty(callee, u"prototype", prototypeValue)) {
    return false;
  }
  GcRecord* prototypeObject = prototypeValue.isObject()
                                  ? dynamic_cast<GcRecord*>(prototypeValue.asObject())
                                  : nullptr;
  auto* instance = heap_.make<GcRecord>(prototypeObject);
  const Value receiver = Value::object(instance);
  if (native != nullptr) {
    Value result;
    if (!invokeNative(*native, receiver, std::move(args), result)) {
      return false;
    }
    push(result.isObject() ? result : receiver);
    return true;
  }
  std::string error;
  if (!invoke(*closure, receiver, std::move(args), true, receiver, error)) {
    return throwRangeError(asciiToUtf16(error));
  }
  // 构造器的 RETURN 已经把结果（或 constructThis）压到调用者栈上。
  return true;
}

std::vector<Value> Vm::popArguments(std::size_t count) {
  std::vector<Value> args(count);
  for (std::size_t index = count; index > 0; --index) {
    args[index - 1] = pop();
  }
  return args;
}

void Vm::trace(GcVisitor& visitor) const {
  const auto visitValue = [&visitor](const Value& value) {
    if (value.isString()) {
      visitor.visit(value.asString());
    } else if (value.isObject()) {
      visitor.visit(value.asObject());
    }
  };
  for (const Value& value : stack_) {
    visitValue(value);
  }
  for (const Frame& frame : frames_) {
    if (frame.closure != nullptr) {
      visitor.visit(frame.closure);
    }
    visitValue(frame.constructThis);
  }
  visitValue(lastResult_);
  visitValue(iteratorSymbol_);
  for (const Value& value : valueRoots_) {
    visitValue(value);
  }
  for (const ModuleEntry& entry : modules_) {
    visitValue(entry.exports);
  }
  const auto visitRecord = [&visitor](GcRecord* record) {
    if (record != nullptr) {
      visitor.visit(record);
    }
  };
  visitRecord(global_);
  visitRecord(objectPrototype_);
  visitRecord(arrayPrototype_);
  visitRecord(stringPrototype_);
  visitRecord(numberPrototype_);
  visitRecord(booleanPrototype_);
  visitRecord(functionPrototype_);
  visitRecord(errorPrototype_);
  visitRecord(typeErrorPrototype_);
  visitRecord(rangeErrorPrototype_);
  visitRecord(referenceErrorPrototype_);
  visitRecord(syntaxErrorPrototype_);
  if (module_ != nullptr) {
    visitModuleConstants(*module_, visitValue);
  }
  for (const BytecodeModule* root : moduleRoots_) {
    if (root != nullptr) {
      visitModuleConstants(*root, visitValue);
    }
  }
}

void Vm::addModuleRoot(const BytecodeModule& module) {
  for (const BytecodeModule* existing : moduleRoots_) {
    if (existing == &module) {
      return;
    }
  }
  moduleRoots_.push_back(&module);
}

void Vm::addValueRoot(const Value& value) {
  valueRoots_.push_back(value);
}

RunResult Vm::run(const BytecodeModule& module) {
  stack_.clear();
  frames_.clear();
  handlers_.clear();
  module_ = &module;
  paused_ = false;
  lastResult_ = Value::undefined();
  error_.clear();
  if (module.functions.empty()) {
    return RunResult{};
  }
  assert(module.mainFunction < module.functions.size() && "main function index out of range");
  const FunctionProto& main = module.functions[module.mainFunction];
  Frame frame;
  frame.module = &module;
  frame.function = &main;
  frame.pc = 0;
  frame.stackBase = 0;
  initializeSlots(main, 0);
  frames_.push_back(frame);
  return execute();
}

RunResult Vm::resume() {
  if (frames_.empty()) {
    return RunResult{RunStatus::Completed, lastResult_, {}};
  }
  return execute();
}

RunResult Vm::execute() { return runLoop(0); }

RunResult Vm::runLoop(std::size_t baseDepth) {
  paused_ = false;
  while (frames_.size() > baseDepth) {
    // 安全点：指令边界上只有根集里的状态是活的（上一指令的 C++ 局部已销毁）。
    // 原生函数回调 JS 时 shelter 深度 > 0，嵌套 runLoop 不会在这里回收。
    if (gcShelterDepth_ == 0 && heap_.shouldCollect()) {
      heap_.collect();
    }
    Frame& frame = frames_.back();
    const FunctionProto& function = *frame.function;
    if (frame.pc >= function.code.size()) {
      return fail("internal error: program counter out of range");
    }
    if (hook_ != nullptr && hook_->onInstruction(*this, frame.pc)) {
      paused_ = true;
      return RunResult{RunStatus::Paused, Value::undefined(), {}};
    }

    const Instruction instruction = function.code[frame.pc];
    ++frame.pc;

    // 指令内抛错后调用：未捕获返回终止结果，已捕获返回空让循环继续。
    const auto stopAfterThrow = [this]() -> std::optional<RunResult> {
      if (paused_) {
        return RunResult{RunStatus::Paused, Value::undefined(), {}};
      }
      if (frames_.empty()) {
        return failure();
      }
      return std::nullopt;
    };

    switch (instruction.op) {
      case OpCode::PushUndefined:
        push(Value::undefined());
        break;
      case OpCode::PushNull:
        push(Value::null());
        break;
      case OpCode::PushTrue:
        push(Value::boolean(true));
        break;
      case OpCode::PushFalse:
        push(Value::boolean(false));
        break;
      case OpCode::PushConstant:
        assert(instruction.operand < function.constants.size() && "constant index out of range");
        push(function.constants[instruction.operand]);
        break;
      case OpCode::Pop:
        pop();
        break;
      case OpCode::Dup:
        push(peek());
        break;
      case OpCode::LoadLocal: {
        Value value;
        if (!readSlot(frames_.back(), instruction.operand, value)) {
          return fail("internal error: invalid local slot");
        }
        if (value.isUninitialized()) {
          const std::u16string& name =
              frames_.back().function->slotNames[instruction.operand];
          if (!throwReferenceError(withValue(
                  u"cannot access '",
                  name.empty() ? std::u16string_view(u"(temporary)") : name,
                  u"' before initialization"))) {
            if (const auto stop = stopAfterThrow(); stop.has_value()) {
              return *stop;
            }
          }
          break;
        }
        push(value);
        break;
      }
      case OpCode::StoreLocal: {
        const Value value = pop();
        if (!writeSlot(frames_.back(), instruction.operand, value)) {
          return fail("internal error: invalid local slot");
        }
        break;
      }
      case OpCode::LoadUpvalue: {
        const Frame& current = frames_.back();
        if (current.closure == nullptr ||
            instruction.operand >= current.closure->upvalues.size()) {
          return fail("internal error: invalid upvalue index");
        }
        const Value& value = current.closure->upvalues[instruction.operand]->value;
        if (value.isUninitialized()) {
          const std::u16string& name =
              current.function->upvalues[instruction.operand].name;
          if (!throwReferenceError(withValue(u"cannot access '", name,
                                             u"' before initialization"))) {
            if (const auto stop = stopAfterThrow(); stop.has_value()) {
              return *stop;
            }
          }
          break;
        }
        push(value);
        break;
      }
      case OpCode::StoreUpvalue: {
        const Frame& current = frames_.back();
        if (current.closure == nullptr ||
            instruction.operand >= current.closure->upvalues.size()) {
          return fail("internal error: invalid upvalue index");
        }
        current.closure->upvalues[instruction.operand]->value = pop();
        break;
      }
      case OpCode::LoadGlobal: {
        const bool soft = (instruction.operand & kGlobalSoftFlag) != 0;
        const std::uint32_t index = instruction.operand & kOperandMask;
        const Value nameValue = function.constants[index];
        const std::u16string key(nameValue.asString()->view());
        const std::optional<GcRecord::Lookup> found = global_->lookupProperty(key);
        if (!found.has_value()) {
          if (soft) {
            push(Value::undefined());
            break;
          }
          if (!throwReferenceError(key + u" is not defined")) {
            if (const auto stop = stopAfterThrow(); stop.has_value()) {
              return *stop;
            }
          }
          break;
        }
        push(found->property.value);
        break;
      }
      case OpCode::StoreGlobal: {
        const Value nameValue = function.constants[instruction.operand];
        const std::u16string key(nameValue.asString()->view());
        const Value value = pop();
        // 非严格模式：给未声明的名字赋值会创建可枚举的全局属性。
        if (!setProperty(Value::object(global_), key, value)) {
          if (const auto stop = stopAfterThrow(); stop.has_value()) {
            return *stop;
          }
        }
        break;
      }
      case OpCode::MakeClosure: {
        const Frame& current = frames_.back();
        const BytecodeModule* owner =
            current.module != nullptr ? current.module : module_;
        if (owner == nullptr || instruction.operand >= owner->functions.size()) {
          return fail("internal error: invalid function index");
        }
        const FunctionProto& proto = owner->functions[instruction.operand];
        std::vector<GcCell*> cells;
        cells.reserve(proto.upvalues.size());
        for (const UpvalueDescriptor& descriptor : proto.upvalues) {
          GcCell* cell = nullptr;
          if (descriptor.fromParentLocal) {
            if (descriptor.index >= current.function->slotNames.size()) {
              return fail("internal error: invalid captured slot");
            }
            const Value& raw = stack_[current.stackBase + descriptor.index];
            if (!raw.isObject()) {
              return fail("internal error: captured slot is not a cell");
            }
            cell = dynamic_cast<GcCell*>(raw.asObject());
          } else {
            if (current.closure == nullptr ||
                descriptor.index >= current.closure->upvalues.size()) {
              return fail("internal error: invalid parent upvalue");
            }
            cell = current.closure->upvalues[descriptor.index];
          }
          if (cell == nullptr) {
            return fail("internal error: invalid closure cell");
          }
          cells.push_back(cell);
        }
        auto* closure = heap_.make<GcClosure>(owner, &proto, std::move(cells),
                                              functionPrototype_);
        if (!proto.isArrow) {
          // 普通函数（含类构造器）有一个可被 new 使用的 prototype 对象；
          // 箭头函数没有，因此 new (() => {}) 会在 NEW 处报错。
          auto* prototype = heap_.make<GcRecord>(objectPrototype_);
          Property constructorProperty;
          constructorProperty.value = Value::object(closure);
          constructorProperty.enumerable = false;
          constructorProperty.writable = true;
          constructorProperty.configurable = true;
          prototype->defineOwnProperty(u"constructor",
                                       std::move(constructorProperty));
          Property prototypeProperty;
          prototypeProperty.value = Value::object(prototype);
          prototypeProperty.enumerable = false;
          prototypeProperty.writable = true;
          prototypeProperty.configurable = false;
          closure->defineOwnProperty(u"prototype", std::move(prototypeProperty));
        }
        Property lengthProperty;
        lengthProperty.value = Value::number(static_cast<double>(proto.arity));
        lengthProperty.enumerable = false;
        lengthProperty.writable = false;
        lengthProperty.configurable = true;
        closure->defineOwnProperty(u"length", std::move(lengthProperty));
        push(Value::object(closure));
        break;
      }
      case OpCode::ImportModule: {
        if (instruction.operand >= function.constants.size()) {
          return fail("internal error: invalid module specifier constant");
        }
        const Value specifierValue = function.constants[instruction.operand];
        if (!specifierValue.isString()) {
          return fail("internal error: module specifier is not a string");
        }
        const std::u16string specifier(specifierValue.asString()->view());
        const BytecodeModule* owner =
            frame.module != nullptr ? frame.module : module_;
        const std::string_view referrer =
            owner != nullptr ? std::string_view(owner->sourceName)
                             : std::string_view();
        Value namespaceValue;
        if (!importModule(specifier, ModuleLoadMode::Import, referrer,
                          namespaceValue)) {
          if (const auto stop = stopAfterThrow(); stop.has_value()) {
            return *stop;
          }
          break;
        }
        // 导入执行可能让 frames_ 重新分配，frame 引用此后不可再用。
        push(namespaceValue);
        break;
      }
      case OpCode::CopyExports: {
        const Value source = pop();
        const Value target = pop();
        auto* targetRecord =
            target.isObject() ? dynamic_cast<GcRecord*>(target.asObject()) : nullptr;
        auto* sourceRecord =
            source.isObject() ? dynamic_cast<GcRecord*>(source.asObject()) : nullptr;
        if (targetRecord == nullptr || sourceRecord == nullptr) {
          if (!throwTypeError(u"cannot copy module exports")) {
            if (const auto stop = stopAfterThrow(); stop.has_value()) {
              return *stop;
            }
          }
          break;
        }
        for (const std::u16string& key : sourceRecord->ownEnumerableKeys()) {
          // export * 不重新导出 default。
          if (key == u"default") {
            continue;
          }
          const std::optional<Property> property = sourceRecord->getOwnProperty(key);
          if (!property.has_value()) {
            continue;
          }
          Property copy;
          copy.value = property->value;
          copy.enumerable = true;
          copy.writable = true;
          copy.configurable = true;
          targetRecord->defineOwnProperty(key, std::move(copy));
        }
        push(target);
        break;
      }
      case OpCode::Call: {
        const std::size_t argc = instruction.operand;
        if (stack_.size() < argc + 1) {
          return fail("internal error: call stack underflow");
        }
        std::vector<Value> args = popArguments(argc);
        const Value callee = pop();
        if (!callee.isObject()) {
          if (!throwTypeError(u"value is not a function")) {
            if (const auto stop = stopAfterThrow(); stop.has_value()) {
              return *stop;
            }
          }
          break;
        }
        if (auto* native = dynamic_cast<GcNativeFunction*>(callee.asObject())) {
          Value result;
          if (!invokeNative(*native, Value::undefined(), std::move(args), result)) {
            if (const auto stop = stopAfterThrow(); stop.has_value()) {
              return *stop;
            }
            break;
          }
          push(result);
          break;
        }
        auto* closure = dynamic_cast<GcClosure*>(callee.asObject());
        if (closure == nullptr) {
          if (!throwTypeError(u"value is not a function")) {
            if (const auto stop = stopAfterThrow(); stop.has_value()) {
              return *stop;
            }
          }
          break;
        }
        if (closure->function->isClassConstructor) {
          if (!throwTypeError(u"class constructor cannot be invoked without 'new'")) {
            if (const auto stop = stopAfterThrow(); stop.has_value()) {
              return *stop;
            }
          }
          break;
        }
        std::string error;
        if (!invoke(*closure, Value::undefined(), std::move(args), false,
                    Value::undefined(), error)) {
          if (!throwRangeError(asciiToUtf16(error))) {
            if (const auto stop = stopAfterThrow(); stop.has_value()) {
              return *stop;
            }
          }
        }
        break;
      }
      case OpCode::CallMethod: {
        const std::size_t argc = instruction.operand;
        if (stack_.size() < argc + 2) {
          return fail("internal error: call stack underflow");
        }
        std::vector<Value> args = popArguments(argc);
        const Value callee = pop();
        const Value receiver = pop();
        if (!callee.isObject()) {
          if (!throwTypeError(u"value is not a function")) {
            if (const auto stop = stopAfterThrow(); stop.has_value()) {
              return *stop;
            }
          }
          break;
        }
        if (auto* native = dynamic_cast<GcNativeFunction*>(callee.asObject())) {
          Value result;
          if (!invokeNative(*native, receiver, std::move(args), result)) {
            if (const auto stop = stopAfterThrow(); stop.has_value()) {
              return *stop;
            }
            break;
          }
          push(result);
          break;
        }
        auto* closure = dynamic_cast<GcClosure*>(callee.asObject());
        if (closure == nullptr) {
          if (!throwTypeError(u"value is not a function")) {
            if (const auto stop = stopAfterThrow(); stop.has_value()) {
              return *stop;
            }
          }
          break;
        }
        if (closure->function->isClassConstructor) {
          if (!throwTypeError(u"class constructor cannot be invoked without 'new'")) {
            if (const auto stop = stopAfterThrow(); stop.has_value()) {
              return *stop;
            }
          }
          break;
        }
        std::string error;
        if (!invoke(*closure, receiver, std::move(args), false, Value::undefined(),
                    error)) {
          if (!throwRangeError(asciiToUtf16(error))) {
            if (const auto stop = stopAfterThrow(); stop.has_value()) {
              return *stop;
            }
          }
        }
        break;
      }
      case OpCode::CallArgs:
      case OpCode::CallMethodArgs:
      case OpCode::SuperCallArgs: {
        const bool methodCall = instruction.op != OpCode::CallArgs;
        const bool allowClassConstructor = instruction.op == OpCode::SuperCallArgs;
        if (stack_.size() < (methodCall ? 3u : 2u)) {
          return fail("internal error: call stack underflow");
        }
        const Value arguments = pop();
        const Value callee = pop();
        const Value receiver = methodCall ? pop() : Value::undefined();
        if (!arguments.isObject()) {
          return fail("internal error: spread call expects an array of arguments");
        }
        auto* array = dynamic_cast<GcArray*>(arguments.asObject());
        if (array == nullptr) {
          return fail("internal error: spread call expects an array of arguments");
        }
        std::vector<Value> args;
        args.reserve(array->length());
        for (std::size_t index = 0; index < array->length(); ++index) {
          args.push_back(array->at(index));
        }
        Value result;
        if (!invokeCallableValue(callee, receiver, std::move(args),
                                 allowClassConstructor, result)) {
          if (const auto stop = stopAfterThrow(); stop.has_value()) {
            return *stop;
          }
          break;
        }
        push(result);
        break;
      }
      case OpCode::SuperCall: {
        const std::size_t argc = instruction.operand;
        if (stack_.size() < argc + 2) {
          return fail("internal error: call stack underflow");
        }
        std::vector<Value> args = popArguments(argc);
        const Value callee = pop();
        const Value receiver = pop();
        Value result;
        // super(...) 是唯一允许把类构造器当普通函数调用的位置。
        if (!invokeCallableValue(callee, receiver, std::move(args), true, result)) {
          if (const auto stop = stopAfterThrow(); stop.has_value()) {
            return *stop;
          }
          break;
        }
        push(result);
        break;
      }
      case OpCode::New:
      case OpCode::NewArgs: {
        std::vector<Value> args;
        if (instruction.op == OpCode::NewArgs) {
          if (stack_.size() < 2) {
            return fail("internal error: call stack underflow");
          }
          const Value arguments = pop();
          auto* array = arguments.isObject() ? dynamic_cast<GcArray*>(arguments.asObject())
                                             : nullptr;
          if (array == nullptr) {
            return fail("internal error: spread constructor expects an array of arguments");
          }
          args.reserve(array->length());
          for (std::size_t index = 0; index < array->length(); ++index) {
            args.push_back(array->at(index));
          }
        } else {
          const std::size_t argc = instruction.operand;
          if (stack_.size() < argc + 1) {
            return fail("internal error: call stack underflow");
          }
          args = popArguments(argc);
        }
        if (stack_.empty()) {
          return fail("internal error: call stack underflow");
        }
        const Value callee = pop();
        if (!constructCallable(callee, std::move(args))) {
          if (const auto stop = stopAfterThrow(); stop.has_value()) {
            return *stop;
          }
        }
        break;
      }
      case OpCode::NewArray:
        push(makeArray());
        break;
      case OpCode::ArrayAppend: {
        const Value value = pop();
        const Value array = pop();
        auto* target = array.isObject() ? dynamic_cast<GcArray*>(array.asObject())
                                        : nullptr;
        if (target == nullptr) {
          return fail("internal error: ARRAY_APPEND on a non-array");
        }
        if (!target->append(value)) {
          if (!throwRangeError(u"array length exceeds limit")) {
            if (const auto stop = stopAfterThrow(); stop.has_value()) {
              return *stop;
            }
          }
          break;
        }
        push(array);
        break;
      }
      case OpCode::ArrayElide: {
        if (stack_.empty()) {
          return fail("internal error: value stack underflow");
        }
        auto* target = peek().isObject() ? dynamic_cast<GcArray*>(peek().asObject())
                                         : nullptr;
        if (target == nullptr) {
          return fail("internal error: ARRAY_ELIDE on a non-array");
        }
        if (!target->elide()) {
          if (!throwRangeError(u"array length exceeds limit")) {
            if (const auto stop = stopAfterThrow(); stop.has_value()) {
              return *stop;
            }
          }
        }
        break;
      }
      case OpCode::ArrayAppendAll: {
        const Value source = pop();
        const Value array = pop();
        auto* target = array.isObject() ? dynamic_cast<GcArray*>(array.asObject())
                                        : nullptr;
        if (target == nullptr) {
          return fail("internal error: ARRAY_APPEND_ALL on a non-array");
        }
        std::vector<Value> values;
        if (!iterateToArray(source, values)) {
          if (const auto stop = stopAfterThrow(); stop.has_value()) {
            return *stop;
          }
          break;
        }
        bool overflow = false;
        for (const Value& value : values) {
          if (!target->append(value)) {
            overflow = true;
            break;
          }
        }
        if (overflow) {
          if (!throwRangeError(u"array length exceeds limit")) {
            if (const auto stop = stopAfterThrow(); stop.has_value()) {
              return *stop;
            }
          }
          break;
        }
        push(array);
        break;
      }
      case OpCode::NewObject:
        push(Value::object(heap_.make<GcRecord>(objectPrototype_)));
        break;
      case OpCode::ObjectAssign: {
        const Value source = pop();
        const Value target = pop();
        auto* targetRecord =
            target.isObject() ? dynamic_cast<GcRecord*>(target.asObject()) : nullptr;
        if (targetRecord == nullptr) {
          return fail("internal error: OBJECT_ASSIGN target is not an object");
        }
        auto* sourceRecord =
            source.isObject() ? dynamic_cast<GcRecord*>(source.asObject()) : nullptr;
        if (sourceRecord != nullptr) {
          for (const std::u16string& key : sourceRecord->ownEnumerableKeys()) {
            Value value;
            if (!getProperty(source, key, value)) {
              if (const auto stop = stopAfterThrow(); stop.has_value()) {
                return *stop;
              }
              break;
            }
            if (!setProperty(target, key, value)) {
              if (const auto stop = stopAfterThrow(); stop.has_value()) {
                return *stop;
              }
              break;
            }
          }
        }
        push(target);
        break;
      }
      case OpCode::GetProperty: {
        const Value key = pop();
        const Value object = pop();
        Value value;
        if (!getProperty(object, propertyKey(key), value)) {
          if (const auto stop = stopAfterThrow(); stop.has_value()) {
            return *stop;
          }
          break;
        }
        push(value);
        break;
      }
      case OpCode::SetProperty: {
        const Value value = pop();
        const Value key = pop();
        const Value object = pop();
        if (!setProperty(object, propertyKey(key), value)) {
          if (const auto stop = stopAfterThrow(); stop.has_value()) {
            return *stop;
          }
          break;
        }
        push(value);
        break;
      }
      case OpCode::DeleteProperty: {
        const Value key = pop();
        const Value object = pop();
        bool removed = true;
        if (object.isObject()) {
          auto* record = dynamic_cast<GcRecord*>(object.asObject());
          if (record != nullptr) {
            removed = record->deleteOwnProperty(propertyKey(key));
          }
        }
        push(Value::boolean(removed));
        break;
      }
      case OpCode::In: {
        const Value object = pop();
        const Value key = pop();
        const std::u16string name = propertyKey(key);
        if (object.isObject()) {
          auto* record = dynamic_cast<GcRecord*>(object.asObject());
          if (record != nullptr) {
            push(Value::boolean(record->hasProperty(name)));
            break;
          }
        }
        if (object.isString()) {
          const GcString* text = object.asString();
          std::uint32_t index = 0;
          push(Value::boolean(name == u"length" ||
                              (parseArrayIndex(name, index) && index < text->length())));
          break;
        }
        if (!throwTypeError(u"right-hand side of 'in' is not an object")) {
          if (const auto stop = stopAfterThrow(); stop.has_value()) {
            return *stop;
          }
        }
        break;
      }
      case OpCode::InstanceOf: {
        const Value constructor = pop();
        const Value object = pop();
        if (!isCallableValue(constructor)) {
          if (!throwTypeError(u"right-hand side of 'instanceof' is not callable")) {
            if (const auto stop = stopAfterThrow(); stop.has_value()) {
              return *stop;
            }
          }
          break;
        }
        Value prototypeValue;
        if (!getProperty(constructor, u"prototype", prototypeValue)) {
          if (const auto stop = stopAfterThrow(); stop.has_value()) {
            return *stop;
          }
          break;
        }
        GcRecord* prototypeObject = prototypeValue.isObject()
                                        ? dynamic_cast<GcRecord*>(prototypeValue.asObject())
                                        : nullptr;
        if (prototypeObject == nullptr) {
          if (!throwTypeError(u"prototype is not an object")) {
            if (const auto stop = stopAfterThrow(); stop.has_value()) {
              return *stop;
            }
          }
          break;
        }
        auto* record = object.isObject() ? dynamic_cast<GcRecord*>(object.asObject())
                                         : nullptr;
        bool found = false;
        for (GcRecord* current = record != nullptr ? record->prototype() : nullptr;
             current != nullptr; current = current->prototype()) {
          if (current == prototypeObject) {
            found = true;
            break;
          }
        }
        push(Value::boolean(found));
        break;
      }
      case OpCode::OwnKeys: {
        const Value object = pop();
        auto* keys = heap_.make<GcArray>(arrayPrototype_);
        if (object.isObject()) {
          auto* record = dynamic_cast<GcRecord*>(object.asObject());
          if (record != nullptr) {
            for (const std::u16string& key : record->ownEnumerableKeys()) {
              keys->append(makeString(key));
            }
          }
        } else if (object.isString()) {
          const GcString* text = object.asString();
          for (std::size_t index = 0; index < text->length(); ++index) {
            keys->append(makeString(arrayIndexKey(index)));
          }
        }
        push(Value::object(keys));
        break;
      }
      case OpCode::Iterate: {
        const Value source = pop();
        std::vector<Value> values;
        if (!iterateToArray(source, values)) {
          if (const auto stop = stopAfterThrow(); stop.has_value()) {
            return *stop;
          }
          break;
        }
        auto* array = heap_.make<GcArray>(arrayPrototype_);
        bool overflow = false;
        for (const Value& value : values) {
          if (!array->append(value)) {
            overflow = true;
            break;
          }
        }
        if (overflow) {
          if (!throwRangeError(u"array length exceeds limit")) {
            if (const auto stop = stopAfterThrow(); stop.has_value()) {
              return *stop;
            }
          }
          break;
        }
        push(Value::object(array));
        break;
      }
      case OpCode::Dup2: {
        if (stack_.size() < 2) {
          return fail("internal error: value stack underflow");
        }
        const Value first = stack_[stack_.size() - 2];
        const Value second = stack_[stack_.size() - 1];
        push(first);
        push(second);
        break;
      }
      case OpCode::EnterTry:
        handlers_.push_back(HandlerEntry{frames_.size() - 1, stack_.size(),
                                         instruction.operand});
        break;
      case OpCode::LeaveTry: {
        if (handlers_.empty()) {
          return fail("internal error: handler stack underflow");
        }
        const HandlerEntry entry = handlers_.back();
        handlers_.pop_back();
        if (entry.frameIndex != frames_.size() - 1 ||
            entry.handlerIndex != instruction.operand) {
          return fail("internal error: mismatched LEAVE_TRY");
        }
        break;
      }
      case OpCode::PopHandlers: {
        std::size_t remaining = instruction.operand;
        const std::size_t currentIndex = frames_.size() - 1;
        while (remaining > 0 && !handlers_.empty() &&
               handlers_.back().frameIndex == currentIndex) {
          handlers_.pop_back();
          --remaining;
        }
        if (remaining > 0) {
          return fail("internal error: handler stack underflow");
        }
        break;
      }
      case OpCode::Throw: {
        // 异常断点：在展开之前暂停，回退 pc 让恢复后重新执行这条 THROW。
        if (hook_ != nullptr && hook_->onThrow(*this)) {
          --frame.pc;
          paused_ = true;
          return RunResult{RunStatus::Paused, Value::undefined(), {}};
        }
        const Value exception = pop();
        if (!throwValue(exception)) {
          return failure();
        }
        break;
      }
      case OpCode::DebugBreak: {
        if (hook_ != nullptr && hook_->onDebugBreak(*this)) {
          paused_ = true;
          return RunResult{RunStatus::Paused, Value::undefined(), {}};
        }
        break;
      }
      case OpCode::Add: {
        const Value right = pop();
        const Value left = pop();
        if (left.isString() || right.isString()) {
          std::u16string text = toString(left);
          text += toString(right);
          push(makeString(text));
        } else {
          push(Value::number(toNumber(left) + toNumber(right)));
        }
        break;
      }
      case OpCode::Subtract: {
        const Value right = pop();
        const Value left = pop();
        push(Value::number(toNumber(left) - toNumber(right)));
        break;
      }
      case OpCode::Multiply: {
        const Value right = pop();
        const Value left = pop();
        push(Value::number(toNumber(left) * toNumber(right)));
        break;
      }
      case OpCode::Divide: {
        const Value right = pop();
        const Value left = pop();
        push(Value::number(toNumber(left) / toNumber(right)));
        break;
      }
      case OpCode::Remainder: {
        const Value right = pop();
        const Value left = pop();
        push(Value::number(std::fmod(toNumber(left), toNumber(right))));
        break;
      }
      case OpCode::Power: {
        const Value right = pop();
        const Value left = pop();
        push(Value::number(std::pow(toNumber(left), toNumber(right))));
        break;
      }
      case OpCode::BitAnd: {
        const Value right = pop();
        const Value left = pop();
        push(Value::number(static_cast<double>(toInt32(toNumber(left)) &
                                               toInt32(toNumber(right)))));
        break;
      }
      case OpCode::BitOr: {
        const Value right = pop();
        const Value left = pop();
        push(Value::number(static_cast<double>(toInt32(toNumber(left)) |
                                               toInt32(toNumber(right)))));
        break;
      }
      case OpCode::BitXor: {
        const Value right = pop();
        const Value left = pop();
        push(Value::number(static_cast<double>(toInt32(toNumber(left)) ^
                                               toInt32(toNumber(right)))));
        break;
      }
      case OpCode::ShiftLeft: {
        const Value right = pop();
        const Value left = pop();
        const std::uint32_t count = toUint32(toNumber(right)) & 31u;
        const std::uint32_t result = toUint32(toNumber(left)) << count;
        push(Value::number(static_cast<double>(static_cast<std::int32_t>(result))));
        break;
      }
      case OpCode::ShiftRight: {
        const Value right = pop();
        const Value left = pop();
        const int count = static_cast<int>(toUint32(toNumber(right)) & 31u);
        push(Value::number(static_cast<double>(toInt32(toNumber(left)) >> count)));
        break;
      }
      case OpCode::ShiftRightUnsigned: {
        const Value right = pop();
        const Value left = pop();
        const std::uint32_t count = toUint32(toNumber(right)) & 31u;
        push(Value::number(static_cast<double>(toUint32(toNumber(left)) >> count)));
        break;
      }
      case OpCode::Negate:
        push(Value::number(-toNumber(pop())));
        break;
      case OpCode::UnaryPlus:
        push(Value::number(toNumber(pop())));
        break;
      case OpCode::LogicalNot:
        push(Value::boolean(!toBoolean(pop())));
        break;
      case OpCode::BitNot:
        push(Value::number(static_cast<double>(~toInt32(toNumber(pop())))));
        break;
      case OpCode::TypeOf: {
        const Value value = pop();
        push(makeString(isCallableValue(value) ? u"function"
                                               : typeOf(value)));
        break;
      }
      case OpCode::Less: {
        const Value right = pop();
        const Value left = pop();
        push(Value::boolean(lessThan(left, right)));
        break;
      }
      case OpCode::Greater: {
        const Value right = pop();
        const Value left = pop();
        push(Value::boolean(lessThan(right, left)));
        break;
      }
      case OpCode::LessEqual: {
        const Value right = pop();
        const Value left = pop();
        push(Value::boolean(lessEqual(left, right)));
        break;
      }
      case OpCode::GreaterEqual: {
        const Value right = pop();
        const Value left = pop();
        push(Value::boolean(lessEqual(right, left)));
        break;
      }
      case OpCode::Equal: {
        const Value right = pop();
        const Value left = pop();
        push(Value::boolean(looseEquals(left, right)));
        break;
      }
      case OpCode::NotEqual: {
        const Value right = pop();
        const Value left = pop();
        push(Value::boolean(!looseEquals(left, right)));
        break;
      }
      case OpCode::StrictEqual: {
        const Value right = pop();
        const Value left = pop();
        push(Value::boolean(left.strictEquals(right)));
        break;
      }
      case OpCode::StrictNotEqual: {
        const Value right = pop();
        const Value left = pop();
        push(Value::boolean(!left.strictEquals(right)));
        break;
      }
      case OpCode::Jump:
        assert(instruction.operand < function.code.size() && "jump target out of range");
        frame.pc = instruction.operand;
        break;
      case OpCode::JumpIfFalse: {
        const Value condition = pop();
        if (!toBoolean(condition)) {
          assert(instruction.operand < function.code.size() && "jump target out of range");
          frame.pc = instruction.operand;
        }
        break;
      }
      case OpCode::JumpIfTrue: {
        const Value condition = pop();
        if (toBoolean(condition)) {
          assert(instruction.operand < function.code.size() && "jump target out of range");
          frame.pc = instruction.operand;
        }
        break;
      }
      case OpCode::LoadSuper: {
        GcRecord* home = frames_.back().closure != nullptr
                             ? frames_.back().closure->homeObject
                             : nullptr;
        GcRecord* prototype = home != nullptr ? home->prototype() : nullptr;
        push(prototype != nullptr ? Value::object(prototype) : Value::null());
        break;
      }
      case OpCode::SetHome: {
        const Value home = pop();
        const Value closureValue = pop();
        auto* closure = closureValue.isObject()
                            ? dynamic_cast<GcClosure*>(closureValue.asObject())
                            : nullptr;
        if (closure == nullptr) {
          return fail("internal error: SET_HOME expects a closure");
        }
        closure->homeObject =
            home.isObject() ? dynamic_cast<GcRecord*>(home.asObject()) : nullptr;
        push(closureValue);
        break;
      }
      case OpCode::InheritHome: {
        const Value closureValue = pop();
        auto* closure = closureValue.isObject()
                            ? dynamic_cast<GcClosure*>(closureValue.asObject())
                            : nullptr;
        if (closure == nullptr) {
          return fail("internal error: INHERIT_HOME expects a closure");
        }
        const Frame& caller = frames_.back();
        closure->homeObject =
            caller.closure != nullptr ? caller.closure->homeObject : nullptr;
        push(closureValue);
        break;
      }
      case OpCode::SetPrototype: {
        const Value prototypeValue = pop();
        const Value objectValue = pop();
        auto* object = objectValue.isObject()
                           ? dynamic_cast<GcRecord*>(objectValue.asObject())
                           : nullptr;
        if (object == nullptr) {
          if (!throwTypeError(u"cannot set the prototype of a non-object")) {
            if (const auto stop = stopAfterThrow(); stop.has_value()) {
              return *stop;
            }
          }
          break;
        }
        GcRecord* prototype = nullptr;
        if (prototypeValue.isObject()) {
          prototype = dynamic_cast<GcRecord*>(prototypeValue.asObject());
          if (prototype == nullptr) {
            return fail("internal error: invalid prototype object");
          }
        } else if (!prototypeValue.isNull() && !prototypeValue.isUndefined()) {
          if (!throwTypeError(u"class prototype must be an object or null")) {
            if (const auto stop = stopAfterThrow(); stop.has_value()) {
              return *stop;
            }
          }
          break;
        }
        object->setPrototype(prototype);
        push(objectValue);
        break;
      }
      case OpCode::Return: {
        Value value = pop();
        const Frame finished = frames_.back();
        const std::size_t frameIndex = frames_.size() - 1;
        // 返回会放弃本帧所有仍未离开的 try 处理器。
        while (!handlers_.empty() && handlers_.back().frameIndex >= frameIndex) {
          handlers_.pop_back();
        }
        frames_.pop_back();
        // 构造函数返回原始值时，new 表达式的结果是创建出来的实例。
        if (finished.isConstruct && !value.isObject()) {
          value = finished.constructThis;
        }
        // 调用约定的栈布局：返回时丢弃本帧的槽位区与操作数，只把结果交回。
        stack_.resize(finished.stackBase);
        if (frames_.empty()) {
          stack_.clear();
          lastResult_ = value;
          paused_ = false;
          return RunResult{RunStatus::Completed, value, {}};
        }
        push(value);
        break;
      }
    }
  }
  return RunResult{RunStatus::Completed, lastResult_, {}};
}

}  // namespace bmts
