#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "bytecode/bytecode.h"
#include "runtime/gc.h"
#include "runtime/value.h"
#include "vm/module.h"
#include "vm/native.h"

namespace bmts {

class Vm;
class GcClosure;
class GcArray;
class GcRecord;

// 指令钩子：每条指令执行前调用，返回 true 表示在 pc 执行前暂停。
// 不挂调试器时 hook 为 nullptr，执行路径只多一次空指针判断。
class DebugHook {
 public:
  virtual ~DebugHook() = default;
  virtual bool onInstruction(const Vm& vm, std::uint32_t pc) = 0;
  // 执行 THROW 之前调用；返回 true 时在异常展开前暂停（恢复后重新执行该指令）。
  virtual bool onThrow(const Vm& vm) {
    (void)vm;
    return false;
  }
  // 执行 `debugger;` 之后调用（语句本身已经执行完）。
  virtual bool onDebugBreak(const Vm& vm) {
    (void)vm;
    return false;
  }
};

struct Frame {
  const BytecodeModule* module = nullptr;  // 本帧指令所在的模块
  const FunctionProto* function = nullptr;
  std::uint32_t pc = 0;        // 下一条待执行指令
  std::size_t stackBase = 0;   // 该帧的槽位区起点
  GcClosure* closure = nullptr;  // 正在执行的闭包；main 为空
  bool isConstruct = false;      // new 调用的构造帧
  Value constructThis = Value::undefined();  // 构造函数返回原始值时使用的对象
};

enum class RunStatus : std::uint8_t { Completed, Paused, Failed };

struct RunResult {
  RunStatus status = RunStatus::Completed;
  Value value = Value::undefined();
  std::string error;  // status == Failed 时非空
};

// 栈式 VM。M5 起支持多帧函数调用；M7 加入异常展开、全局对象与内置库。
// 全局对象与内置原型由 VM 持有，并通过 trace 参与 GC 标记。
class Vm final : public GcRoot {
 public:
  friend class Debugger;
  friend class DebugEval;
  explicit Vm(GcHeap& heap);
  ~Vm() override;

  Vm(const Vm&) = delete;
  Vm& operator=(const Vm&) = delete;

  void setDebugHook(DebugHook* hook) { hook_ = hook; }

  // 从模块的 main 函数开始执行；会清空上一轮状态（全局对象保留）。
  RunResult run(const BytecodeModule& module);

  // 从暂停点继续；未暂停时直接返回上一次结果。
  RunResult resume();

  [[nodiscard]] bool isPaused() const { return paused_; }
  [[nodiscard]] std::size_t frameCount() const { return frames_.size(); }
  [[nodiscard]] const Frame& frameAt(std::size_t index) const;
  // 当前执行位置所属模块的源文件名；原生 require 用它解析相对路径。
  // 不在任何模块中（例如宿主直接调用）时回退到最近一次 run 的模块。
  [[nodiscard]] std::string_view currentModuleReferrer() const;
  [[nodiscard]] const std::vector<Value>& stack() const { return stack_; }
  [[nodiscard]] GcHeap& heap() { return heap_; }
  [[nodiscard]] const std::string& error() const { return error_; }
  [[nodiscard]] const BytecodeModule* module() const { return module_; }
  [[nodiscard]] GcRecord* arrayPrototype() const { return arrayPrototype_; }

  // 原生函数与回调期间暂停自动回收：此时 C++ 栈上的临时 Value 不在根集里，
  // 只有 VM 的栈、帧、全局与常量会被扫描。安全点回收由 runLoop 在指令边界触发。
  class GcShelter {
   public:
    explicit GcShelter(Vm& vm) : vm_(vm) { ++vm_.gcShelterDepth_; }
    ~GcShelter() { --vm_.gcShelterDepth_; }

    GcShelter(const GcShelter&) = delete;
    GcShelter& operator=(const GcShelter&) = delete;

   private:
    Vm& vm_;
  };

  // ---------------------------------------------------------- 内置库服务
  // 这些方法构成「原生函数 ABI」：builtins.cpp 与将来的扩展模块都依赖它。
  [[nodiscard]] GcRecord* globalObject() const { return global_; }
  [[nodiscard]] GcRecord* objectPrototype() const { return objectPrototype_; }
  // 值的内置原型：对象取原型链下一跳，原始值取对应包装原型，其余为 null。
  [[nodiscard]] GcRecord* prototypeFor(const Value& value) const;

  [[nodiscard]] Value makeString(std::u16string_view text);
  [[nodiscard]] Value makeArray();
  // 普通对象；prototype 为 null 时使用 Object.prototype。
  [[nodiscard]] GcRecord* makeObject(GcRecord* prototype = nullptr);
  [[nodiscard]] Value makeNative(std::u16string_view name, NativeFn function,
                                 GcRecord* prototype = nullptr);
  [[nodiscard]] Value makeError(std::u16string_view name, std::u16string_view message);

  // 插件安装辅助：定义属性与全局。默认不可枚举、可写、可配置，与内置
  // 全局保持一致；返回 false 表示目标为空。
  bool defineProperty(GcRecord* target, std::u16string_view key, const Value& value,
                      bool enumerable = false, bool writable = true,
                      bool configurable = true);
  bool defineGlobal(std::u16string_view key, const Value& value,
                    bool enumerable = false, bool writable = true,
                    bool configurable = true);
  [[nodiscard]] const Value& iteratorSymbol() const { return iteratorSymbol_; }

  // 失败（缺省值时返回 undefined）时返回 false 表示已抛出异常。
  bool getProperty(const Value& object, std::u16string_view key, Value& out);
  bool setProperty(const Value& object, std::u16string_view key, const Value& value);
  bool callValue(const Value& callee, const Value& receiver, std::vector<Value> args,
                 Value& result);
  // 按迭代协议把可迭代对象物化成值列表；失败返回 false。
  bool iterateToArray(const Value& source, std::vector<Value>& out);

  bool throwError(std::u16string_view name, std::u16string_view message);
  bool throwTypeError(std::u16string_view message) {
    return throwError(u"TypeError", message);
  }
  bool throwRangeError(std::u16string_view message) {
    return throwError(u"RangeError", message);
  }
  bool throwReferenceError(std::u16string_view message) {
    return throwError(u"ReferenceError", message);
  }

  // ---------------------------------------------------------- 原生模块
  // 注册描述符并立即执行 install（若存在）。同名重复注册会重置 require
  // 缓存；install 只执行一次，且不允许同名模块替换为另一个 install。
  // 失败时返回 false，并把原因写入 error（若提供）；install 期间抛出的
  // 异常已经记录在 VM 的错误状态中，不会留给脚本捕获。
  bool registerModule(const NativeModuleDescriptor& descriptor,
                      std::string* error = nullptr);
  // require 语义：首次访问创建 exports、调用 init 并缓存；之后直接返回缓存。
  // 找不到模块、init 失败都会抛出异常并返回 false。
  bool requireModule(std::u16string_view name, Value& result);

  // 统一的模块请求入口：先查原生模块，再交给宿主加载器。找不到时抛出
  // ReferenceError。ImportModule 指令与全局 require 都走这里。
  bool importModule(std::u16string_view specifier, ModuleLoadMode mode,
                    std::string_view referrer, Value& result);
  void setModuleHost(ModuleHost* host) { moduleHost_ = host; }
  // 加载器在编译完成后登记模块：常量表里的字符串是 GC 对象，必须由 VM
  // 作为根持有；模块自身的生命周期由加载器缓存负责。
  void addModuleRoot(const BytecodeModule& module);
  // 加载器缓存的命名空间/模块对象同样要参与 GC 标记。
  void addValueRoot(const Value& value);
  // CJS/原生导出 → import 命名空间（default 加命名导出），供宿主加载器复用。
  bool makeModuleNamespace(const Value& exports, Value& result);

  // 加载器执行模块 main：写入隐藏槽位（exports/module/__filename/__dirname、
  // CommonJS 的 this），运行到 RETURN 后取回返回值。导入的模块执行期间
  // 关闭调试钩子（当前调试器只认识主模块）。
  bool executeModuleMain(const BytecodeModule& module, const Value& exports,
                         const Value& moduleObject, const Value& filename,
                         const Value& dirname, Value& result);

  // console 输出：默认写 stdout；测试可以替换为捕获器。
  void setOutput(std::function<void(std::string_view)> sink) {
    output_ = std::move(sink);
  }
  void writeOutput(std::string_view text);

  // GC 根：栈槽、调用帧、全局对象、内置原型、常量与最近一次返回值。
  void trace(GcVisitor& visitor) const override;

 private:
  struct HandlerEntry {
    std::size_t frameIndex = 0;
    std::size_t stackDepth = 0;
    std::uint32_t handlerIndex = 0;
  };

  // 模块表项。exports 在 init 执行前就写入这里，因此 init 期间即使发生
  // 自动回收，命名空间对象也在根集里（trace 会访问每一项的 exports）。
  struct ModuleEntry {
    std::string name;
    NativeModuleInit init = nullptr;
    NativeModuleInstall install = nullptr;
    Value exports = Value::undefined();
    bool installed = false;
    bool loaded = false;
  };

  static constexpr std::size_t kMaxCallFrames = 10000;

  void installBuiltins();

  RunResult execute();
  // 执行到帧数回到 baseDepth（供原生函数回调 JS 闭包使用）。
  RunResult runLoop(std::size_t baseDepth);
  RunResult failure();
  RunResult fail(std::string message);
  void push(Value value);
  Value pop();
  [[nodiscard]] const Value& peek() const;

  void initializeSlots(const FunctionProto& function, std::size_t stackBase);
  void enterFrame(GcClosure& closure, const std::vector<Value>& args,
                  const Value& receiver);
  [[nodiscard]] bool invoke(GcClosure& closure, const Value& receiver,
                            std::vector<Value> args, bool construct,
                            Value constructThis, std::string& error);
  [[nodiscard]] bool invokeNative(GcNativeFunction& native, const Value& receiver,
                                  std::vector<Value> args, Value& result);
  // CALL_ARGS / SUPER_CALL 共用的调用入口：与 CALL_METHOD 相同，但可选地允许
  // 直接调用类构造器（super(...)）。异常展开时返回 false。
  [[nodiscard]] bool invokeCallableValue(const Value& callee, const Value& receiver,
                                         std::vector<Value> args,
                                         bool allowClassConstructor, Value& result);
  // NEW / NEW_ARGS 共用：分配实例并调用构造器，成功时把结果压栈。
  [[nodiscard]] bool constructCallable(const Value& callee, std::vector<Value> args);
  [[nodiscard]] std::vector<Value> popArguments(std::size_t count);
  [[nodiscard]] bool readSlot(const Frame& frame, std::uint32_t slot, Value& out) const;
  [[nodiscard]] bool writeSlot(const Frame& frame, std::uint32_t slot, const Value& value);

  // 异常展开：返回 true 表示已被某个处理器接住。
  [[nodiscard]] bool throwValue(const Value& exception);
  [[nodiscard]] std::u16string describeException(const Value& exception) const;
  [[nodiscard]] bool isCallableValue(const Value& value) const;
  bool wrapModuleNamespace(const Value& exports, Value& result);

  GcHeap& heap_;
  std::vector<Value> stack_;
  std::vector<Frame> frames_;
  std::vector<HandlerEntry> handlers_;
  const BytecodeModule* module_ = nullptr;
  ModuleHost* moduleHost_ = nullptr;
  std::vector<const BytecodeModule*> moduleRoots_;
  std::vector<Value> valueRoots_;
  DebugHook* hook_ = nullptr;
  bool paused_ = false;
  std::size_t gcShelterDepth_ = 0;  // >0 时安全点不回收
  std::size_t throwSerial_ = 0;     // 每次 throwValue 自增，用于判断 init 是否已抛异常
  Value lastResult_ = Value::undefined();
  std::string error_;
  std::vector<ModuleEntry> modules_;

  // 全局对象与内置原型。
  GcRecord* global_ = nullptr;
  GcRecord* objectPrototype_ = nullptr;
  GcRecord* arrayPrototype_ = nullptr;
  GcRecord* stringPrototype_ = nullptr;
  GcRecord* numberPrototype_ = nullptr;
  GcRecord* booleanPrototype_ = nullptr;
  GcRecord* functionPrototype_ = nullptr;
  GcRecord* errorPrototype_ = nullptr;
  GcRecord* typeErrorPrototype_ = nullptr;
  GcRecord* rangeErrorPrototype_ = nullptr;
  GcRecord* referenceErrorPrototype_ = nullptr;
  GcRecord* syntaxErrorPrototype_ = nullptr;
  Value iteratorSymbol_ = Value::undefined();

  std::function<void(std::string_view)> output_;
};

}  // namespace bmts
