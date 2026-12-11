#include "bytecode/compiler.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include "runtime/string.h"
#include "runtime/utf16.h"

namespace bmts {
namespace {

std::string quoteName(std::u16string_view name) {
  return "'" + encodeUtf8(name) + "'";
}

class Compiler {
 public:
  Compiler(const SourceFile& source, GcHeap& heap, std::vector<Diagnostic>& diagnostics,
           CompileOptions options)
      : source_(source), heap_(heap), diagnostics_(diagnostics),
        mode_(options.moduleMode) {}

  std::unique_ptr<BytecodeModule> compileProgram(const Program& program) {
    beginMain(program.span);
    installModuleSlots();
    // 函数作用域（var 与参数）在最外层；程序体再套一个块作用域承载顶层的
    // let/const 与函数声明。二者分开是为了让提升规则不同。
    pushScope(true);
    installCommonJsBindings();
    hoistVars(program.body);
    pushScope(false, true);
    predeclareImports(program.body);
    predeclareLexicals(program.body);
    predeclareHoistedFunctions(program.body);
    // 函数声明在求值前就已实例化；先导出它们，循环依赖中的另一侧才能
    // 在模块尚未执行完时拿到函数（与 ESM 的函数提升一致）。
    emitHoistedFunctions(program.body);
    emitExportedFunctionBindings(program.body);
    if (mode_ == ModuleMode::Esm) {
      emitModuleRequests(program.body);
    }
    for (const StmtPtr& stmt : program.body) {
      if (!stmt) {
        continue;
      }
      switch (stmt->kind) {
        case StmtKind::Function:
          continue;
        case StmtKind::Import:
        case StmtKind::ExportAll:
          // ESM 下由模块请求阶段处理；脚本模式留给 compileStmt 报错。
          if (mode_ == ModuleMode::Esm) {
            continue;
          }
          break;
        case StmtKind::ExportNamed: {
          const auto& exported = static_cast<const ExportNamedStmt&>(*stmt);
          if (mode_ == ModuleMode::Esm && exported.hasSource) {
            continue;
          }
          if (exported.declaration &&
              exported.declaration->kind == StmtKind::Function) {
            continue;
          }
          break;
        }
        case StmtKind::ExportDefault: {
          const auto& exported = static_cast<const ExportDefaultStmt&>(*stmt);
          if (exported.declaration && exported.declaration->kind == StmtKind::Function) {
            const auto& declaration =
                static_cast<const FunctionDeclStmt&>(*exported.declaration);
            // 具名默认导出已随函数提升一起创建并导出。
            if (declaration.function && !declaration.function->name.empty()) {
              continue;
            }
          }
          break;
        }
        default:
          break;
      }
      compileStmt(*stmt);
    }
    if (mode_ == ModuleMode::Esm) {
      emitLocalExportSpecifiers(program.body);
    }
    emit(OpCode::PushUndefined, 0, Span::at(program.span.end));
    emit(OpCode::Return, 0, Span::at(program.span.end));
    popScope();
    popScope();
    return finish();
  }

  std::unique_ptr<BytecodeModule> compileExpression(const Expr& expression) {
    beginMain(expression.span);
    pushScope(true);
    compileExpr(expression);
    emit(OpCode::Return, 0, expression.span);
    popScope();
    return finish();
  }

 private:
  struct Binding {
    std::uint32_t slot = 0;
    VarKind kind = VarKind::Var;
    bool initialized = true;
    bool captured = false;
    bool isFunction = false;
  };

  struct Scope {
    std::unordered_map<std::u16string, Binding> bindings;
    bool functionScope = false;
    // 函数体/程序体的顶层块：这里的 let/const 不能与参数或 var 重名。
    bool conflictsWithFunctionScope = false;
  };

  // 一层可跳出的语句上下文：循环可以 continue，switch 与带标签的普通语句
  // 只能 break。跳转指令先记录，编译结束时统一回填目标。
  struct ControlContext {
    std::vector<std::u16string> labels;
    bool isLoop = false;
    std::vector<std::size_t> breakJumps;
    std::vector<std::size_t> continueJumps;
  };

  // 活动中的 try。controlDepth 记录进入 try 时的控制上下文层数，用来判断
  // 某个 break/continue 是否会跳出这个 try；handlerDepth 记录进入前的
  // 处理器层数，跳出时要把运行时处理器弹回这一层，并在有 finally 时
  // 内联执行一份 finally 副本。
  struct TryContext {
    const BlockStmt* finalizer = nullptr;
    std::size_t controlDepth = 0;
    std::size_t handlerDepth = 0;
  };

  // 每个函数（含 main 与箭头函数）都有独立的槽位、作用域与控制流栈。
  // 内层函数通过 parentFunction 解析 free variable；不能用下标相邻关系，
  // 因为同级函数会依次占用后续函数表下标。
  struct FunctionState {
    std::uint32_t protoIndex = 0;
    std::size_t parentFunction = 0;
    bool isFunction = false;
    bool isArrow = false;
    std::vector<Scope> scopes;
    std::vector<ControlContext> controls;
    // 编译期镜像的运行时处理器层数，用于计算 break/continue/return 要弹出的数量。
    std::size_t handlerDepth = 0;
    std::vector<TryContext> tries;
    // 正在被内联编译的 finally 体：这些 finally 已经在执行，return 时不再重复。
    std::vector<const BlockStmt*> finalizerGuard;
    // super 的词法上下文：只有类方法（及其中的箭头函数）允许使用 super，
    // super() 只允许出现在派生类的构造器上下文里。
    bool inClassMethod = false;
    bool inDerivedConstructor = false;
  };

  // ---------------------------------------------------------------- 基础设施

  void beginMain(Span span) {
    module_ = BytecodeModule{};
    module_.sourceName = source_.name();
    module_.functions.emplace_back();
    FunctionProto& main = module_.functions.back();
    main.name = u"main";
    main.sourceSpan = span;
    functions_.clear();
    functions_.push_back(FunctionState{});
    functions_.back().protoIndex = 0;
    currentFunction_ = 0;
  }

  std::unique_ptr<BytecodeModule> finish() {
    module_.mainFunction = 0;
    functions_.clear();
    return std::make_unique<BytecodeModule>(std::move(module_));
  }

  FunctionState& state() { return functions_[currentFunction_]; }

  FunctionProto& proto() { return module_.functions[state().protoIndex]; }

  FunctionProto& protoAt(std::size_t functionIndex) {
    return module_.functions[functions_[functionIndex].protoIndex];
  }

  void fail(Span span, std::string message) {
    if (diagnostics_.size() >= 1000) {
      return;
    }
    // finally 体会在每条出口路径上内联多次，同一处错误只报告一次。
    for (const Diagnostic& existing : diagnostics_) {
      if (existing.span.begin == span.begin && existing.span.end == span.end &&
          existing.message == message) {
        return;
      }
    }
    diagnostics_.push_back(Diagnostic{Severity::Error, std::move(message), span});
  }

  void emit(OpCode op, std::uint32_t operand, Span span) {
    const SourceFile::LineColumn position = source_.lineColumnAt(span.begin);
    const std::uint32_t codeOffset = static_cast<std::uint32_t>(proto().code.size());
    proto().debug.record(codeOffset, position.line,
                         position.column > 0 ? position.column - 1 : 0);
    proto().code.push_back(Instruction{op, operand});
  }

  std::size_t codeSize() { return proto().code.size(); }

  std::size_t emitJump(OpCode op, Span span) {
    const std::size_t index = codeSize();
    emit(op, 0, span);
    return index;
  }

  void patchJump(std::size_t index, std::size_t target) {
    proto().code[index].operand = static_cast<std::uint32_t>(target);
  }

  void patchJumps(const std::vector<std::size_t>& jumps, std::size_t target) {
    for (const std::size_t index : jumps) {
      patchJump(index, target);
    }
  }

  std::uint32_t addConstant(Value value) {
    const std::uint32_t index = static_cast<std::uint32_t>(proto().constants.size());
    proto().constants.push_back(std::move(value));
    return index;
  }

  void pushConstant(Value value, Span span) {
    const std::uint32_t index = addConstant(std::move(value));
    emit(OpCode::PushConstant, index, span);
  }

  // 全局名字以常量形式内联在 LOAD_GLOBAL/STORE_GLOBAL 的操作数里。
  std::uint32_t nameConstantIndex(const std::u16string& name) {
    return addConstant(Value::string(heap_.make<GcString>(name)));
  }

  void pushString(std::u16string_view text, Span span) {
    pushConstant(Value::string(heap_.make<GcString>(text)), span);
  }

  void unsupported(const Expr& expr, std::string message) {
    fail(expr.span, std::move(message));
    // 继续编译后续节点，用 undefined 占位以保持栈平衡（仅在带错误运行时才有意义）。
    emit(OpCode::PushUndefined, 0, expr.span);
  }

  std::uint32_t allocateSlotIn(std::size_t functionIndex, std::u16string name,
                               SlotKind kind = SlotKind::Local) {
    FunctionProto& function = protoAt(functionIndex);
    const std::uint32_t slot = static_cast<std::uint32_t>(function.slotNames.size());
    function.slotNames.push_back(std::move(name));
    function.capturedSlots.push_back(false);
    function.slotKinds.push_back(kind);
    return slot;
  }

  std::uint32_t allocateSlot(std::u16string name,
                             SlotKind kind = SlotKind::Local) {
    return allocateSlotIn(currentFunction_, std::move(name), kind);
  }

  void markCapturedLocal(std::size_t functionIndex, std::uint32_t slot) {
    FunctionProto& function = protoAt(functionIndex);
    if (slot < function.capturedSlots.size()) {
      function.capturedSlots[slot] = true;
    }
  }

  // ------------------------------------------------------------------ 作用域

  void pushScope(bool functionScope, bool conflictsWithFunctionScope = false) {
    Scope scope;
    scope.functionScope = functionScope;
    scope.conflictsWithFunctionScope = conflictsWithFunctionScope;
    state().scopes.push_back(std::move(scope));
  }

  void popScope() { state().scopes.pop_back(); }

  Binding* findBindingInState(std::size_t functionIndex, std::u16string_view name) {
    const std::u16string key(name);
    std::vector<Scope>& scopes = functions_[functionIndex].scopes;
    for (auto scope = scopes.rbegin(); scope != scopes.rend(); ++scope) {
      const auto found = scope->bindings.find(key);
      if (found != scope->bindings.end()) {
        return &found->second;
      }
    }
    return nullptr;
  }

  Binding* findBinding(std::u16string_view name) {
    return findBindingInState(currentFunction_, name);
  }

  Binding* findInCurrentScope(const std::u16string& name) {
    auto& bindings = state().scopes.back().bindings;
    const auto found = bindings.find(name);
    return found == bindings.end() ? nullptr : &found->second;
  }

  // var 的提升目标是当前函数的函数作用域。
  Binding* varBinding(const std::u16string& name) {
    auto& bindings = state().scopes.front().bindings;
    const auto found = bindings.find(name);
    if (found != bindings.end() && found->second.kind == VarKind::Var) {
      return &found->second;
    }
    Binding binding;
    binding.slot = allocateSlot(name);
    binding.kind = VarKind::Var;
    binding.initialized = true;
    if (found != bindings.end()) {
      found->second = binding;
      return &found->second;
    }
    return &bindings.emplace(name, binding).first->second;
  }

  Binding* declareLexicalName(const std::u16string& name, VarKind kind, Span span) {
    Scope& scope = state().scopes.back();
    if (scope.conflictsWithFunctionScope && state().scopes.size() > 1) {
      const auto conflict = state().scopes.front().bindings.find(name);
      if (conflict != state().scopes.front().bindings.end()) {
        fail(span, "identifier " + quoteName(name) + " has already been declared");
      }
    }
    const auto found = scope.bindings.find(name);
    if (found != scope.bindings.end()) {
      fail(span, "identifier " + quoteName(name) + " has already been declared");
      return &found->second;
    }
    Binding binding;
    // let/const/class 槽位从「未初始化」开始，声明执行后才可读（运行时 TDZ）。
    binding.slot = allocateSlot(name, SlotKind::Lexical);
    binding.kind = kind;
    binding.initialized = false;
    return &scope.bindings.emplace(name, binding).first->second;
  }

  Binding* declareFunctionName(const std::u16string& name, Span span) {
    Scope& scope = state().scopes.back();
    const auto found = scope.bindings.find(name);
    if (found != scope.bindings.end()) {
      if (!found->second.isFunction) {
        fail(span, "identifier " + quoteName(name) + " has already been declared");
      }
      return &found->second;
    }
    Binding binding;
    binding.slot = allocateSlot(name);
    binding.kind = VarKind::Var;
    binding.initialized = true;
    binding.isFunction = true;
    return &scope.bindings.emplace(name, binding).first->second;
  }

  void declareLexicalStmt(const Stmt& stmt) {
    if (stmt.kind == StmtKind::Class) {
      const auto& declaration = static_cast<const ClassDeclStmt&>(stmt);
      if (declaration.classExpr && !declaration.classExpr->name.empty()) {
        declareLexicalName(declaration.classExpr->name, VarKind::Const, declaration.span);
      }
      return;
    }
    if (stmt.kind != StmtKind::Variable) {
      return;
    }
    const auto& variable = static_cast<const VariableStmt&>(stmt);
    if (variable.varKind == VarKind::Var) {
      return;
    }
    for (const Declarator& declarator : variable.declarations) {
      declareLexicalName(declarator.name, variable.varKind, declarator.span);
    }
  }

  void predeclareLexicals(const std::vector<StmtPtr>& body) {
    for (const StmtPtr& stmt : body) {
      if (!stmt) {
        continue;
      }
      const Stmt* declaration = exportedDeclaration(*stmt);
      if (declaration != nullptr) {
        // 默认导出函数不是词法声明，交给 predeclareHoistedFunctions。
        if (stmt->kind != StmtKind::ExportDefault ||
            declaration->kind != StmtKind::Function) {
          declareLexicalStmt(*declaration);
        }
        continue;
      }
      declareLexicalStmt(*stmt);
    }
  }

  void predeclareHoistedFunctions(const std::vector<StmtPtr>& body) {
    for (const StmtPtr& stmt : body) {
      const FunctionDeclStmt* declaration = hoistedFunction(*stmt);
      if (declaration == nullptr || !declaration->function) {
        continue;
      }
      if (declaration->function->name.empty()) {
        continue;
      }
      declareFunctionName(declaration->function->name, declaration->span);
    }
  }

  // 函数声明的闭包在块入口按源码顺序创建；名字已在前一遍全部声明，
  // 因此互递归可以解析到后面的函数。
  void emitHoistedFunctions(const std::vector<StmtPtr>& body) {
    for (const StmtPtr& stmt : body) {
      const FunctionDeclStmt* declaration = hoistedFunction(*stmt);
      // 匿名默认导出的函数没有声明名字，按语句位置编译。
      if (declaration != nullptr && declaration->function &&
          !declaration->function->name.empty()) {
        compileFunctionDeclaration(*declaration);
      }
    }
  }

  // export 包装的声明：export let/const/class/function 与
  // export default class/function。其余 export 语句没有内嵌声明。
  static const Stmt* exportedDeclaration(const Stmt& stmt) {
    if (stmt.kind == StmtKind::ExportNamed) {
      const auto& exported = static_cast<const ExportNamedStmt&>(stmt);
      return exported.declaration ? exported.declaration.get() : nullptr;
    }
    if (stmt.kind == StmtKind::ExportDefault) {
      const auto& exported = static_cast<const ExportDefaultStmt&>(stmt);
      return exported.declaration ? exported.declaration.get() : nullptr;
    }
    return nullptr;
  }

  static const FunctionDeclStmt* hoistedFunction(const Stmt& stmt) {
    if (stmt.kind == StmtKind::Function) {
      return static_cast<const FunctionDeclStmt*>(&stmt);
    }
    const Stmt* declaration = exportedDeclaration(stmt);
    if (declaration != nullptr && declaration->kind == StmtKind::Function) {
      return static_cast<const FunctionDeclStmt*>(declaration);
    }
    return nullptr;
  }

  // ------------------------------------------------------------ 模块与导出

  // 模块入口的隐藏槽位由加载器在调用 main 前写入；导出对象对 ESM 不可见，
  // 因此不建立词法绑定。
  void installModuleSlots() {
    if (mode_ == ModuleMode::Script) {
      return;
    }
    FunctionProto& main = proto();
    main.exportsSlot = allocateSlot(u"exports");
    exportsSlot_ = *main.exportsSlot;
    if (mode_ != ModuleMode::CommonJs) {
      return;
    }
    main.moduleSlot = allocateSlot(u"module");
    main.filenameSlot = allocateSlot(u"__filename");
    main.dirnameSlot = allocateSlot(u"__dirname");
  }

  // CommonJS 的包装器变量是普通局部绑定：可以赋值、也可以被内层函数捕获。
  void installCommonJsBindings() {
    if (mode_ != ModuleMode::CommonJs) {
      return;
    }
    const FunctionProto& main = proto();
    auto& bindings = state().scopes.front().bindings;
    const auto bind = [&bindings](const std::u16string& name, std::uint32_t slot) {
      bindings[name] = Binding{slot, VarKind::Const, true, false, false};
    };
    bind(u"exports", *main.exportsSlot);
    bind(u"module", *main.moduleSlot);
    bind(u"__filename", *main.filenameSlot);
    bind(u"__dirname", *main.dirnameSlot);
  }

  void predeclareImports(const std::vector<StmtPtr>& body) {
    for (const StmtPtr& stmt : body) {
      if (!stmt || stmt->kind != StmtKind::Import) {
        continue;
      }
      for (const ImportBinding& binding : static_cast<const ImportStmt&>(*stmt).bindings) {
        // 导入绑定不可重新赋值，用 const 词法绑定；实际值在模块请求阶段写入。
        declareLexicalName(binding.local, VarKind::Const, binding.span);
      }
    }
  }

  std::uint32_t importNamespace(const std::u16string& specifier, Span span) {
    const std::uint32_t constant =
        addConstant(Value::string(heap_.make<GcString>(specifier)));
    emit(OpCode::ImportModule, constant, span);
    return constant;
  }

  // 模块请求（import / export ... from）在函数实例化之后、模块体之前执行，
  // 与 ESM 的求值顺序一致。命名空间先存入临时槽位，多个绑定共享一次加载。
  void emitModuleRequests(const std::vector<StmtPtr>& body) {
    for (const StmtPtr& stmt : body) {
      if (!stmt) {
        continue;
      }
      switch (stmt->kind) {
        case StmtKind::Import:
          compileImport(static_cast<const ImportStmt&>(*stmt));
          break;
        case StmtKind::ExportAll:
          compileExportAll(static_cast<const ExportAllStmt&>(*stmt));
          break;
        case StmtKind::ExportNamed: {
          const auto& exported = static_cast<const ExportNamedStmt&>(*stmt);
          if (exported.hasSource) {
            compileExportFrom(exported);
          }
          break;
        }
        default:
          break;
      }
    }
  }

  void compileImport(const ImportStmt& stmt) {
    if (mode_ != ModuleMode::Esm) {
      fail(stmt.span, "'import' declarations are only allowed in ES modules");
      return;
    }
    importNamespace(stmt.source, stmt.span);
    if (stmt.bindings.empty()) {
      // 副作用导入：只需要加载并执行模块。
      emit(OpCode::Pop, 0, stmt.span);
      return;
    }
    const std::uint32_t temp = allocateSlot(u"");
    emit(OpCode::StoreLocal, temp, stmt.span);
    for (const ImportBinding& binding : stmt.bindings) {
      Binding* target = findInCurrentScope(binding.local);
      if (target == nullptr) {
        fail(binding.span, "internal error: import binding was not predeclared");
        continue;
      }
      emit(OpCode::LoadLocal, temp, binding.span);
      if (binding.kind != ImportBinding::Kind::Namespace) {
        pushString(binding.imported, binding.span);
        emit(OpCode::GetProperty, 0, binding.span);
      }
      emit(OpCode::StoreLocal, target->slot, binding.span);
    }
  }

  // [target, source] -> [target]；source 的自有可枚举属性除 default 外全部复制。
  void compileExportAll(const ExportAllStmt& stmt) {
    if (mode_ != ModuleMode::Esm) {
      fail(stmt.span, "'export' declarations are only allowed in ES modules");
      return;
    }
    if (stmt.hasNamespace) {
      const std::uint32_t temp = allocateSlot(u"");
      importNamespace(stmt.source, stmt.span);
      emit(OpCode::StoreLocal, temp, stmt.span);
      emitExportValueFromSlot(stmt.namespaceName, temp, stmt.span);
      return;
    }
    emit(OpCode::LoadLocal, *exportsSlot_, stmt.span);
    importNamespace(stmt.source, stmt.span);
    emit(OpCode::CopyExports, 0, stmt.span);
    emit(OpCode::Pop, 0, stmt.span);
  }

  void compileExportFrom(const ExportNamedStmt& stmt) {
    if (mode_ != ModuleMode::Esm) {
      fail(stmt.span, "'export' declarations are only allowed in ES modules");
      return;
    }
    const std::uint32_t temp = allocateSlot(u"");
    importNamespace(stmt.source, stmt.span);
    emit(OpCode::StoreLocal, temp, stmt.span);
    for (const ExportSpecifier& specifier : stmt.specifiers) {
      emit(OpCode::LoadLocal, temp, specifier.span);
      pushString(specifier.local, specifier.span);
      emit(OpCode::GetProperty, 0, specifier.span);
      const std::uint32_t value = allocateSlot(u"");
      emit(OpCode::StoreLocal, value, specifier.span);
      emitExportValueFromSlot(specifier.exported, value, specifier.span);
    }
  }

  // exports[name] = slot 中的值。栈序为 [object, key, value]。
  void emitExportValueFromSlot(std::u16string_view name, std::uint32_t slot, Span span) {
    emit(OpCode::LoadLocal, *exportsSlot_, span);
    pushString(name, span);
    emit(OpCode::LoadLocal, slot, span);
    emit(OpCode::SetProperty, 0, span);
    emit(OpCode::Pop, 0, span);
  }

  void emitExportValue(std::u16string_view name, const Expr& value, Span span) {
    emit(OpCode::LoadLocal, *exportsSlot_, span);
    pushString(name, span);
    compileExpr(value);
    emit(OpCode::SetProperty, 0, span);
    emit(OpCode::Pop, 0, span);
  }

  // 导出的函数声明在模块体执行前就挂到导出对象上，循环依赖的另一侧
  // 因此可以提前调用它们。
  void emitExportedFunctionBindings(const std::vector<StmtPtr>& body) {
    if (mode_ != ModuleMode::Esm) {
      return;
    }
    for (const StmtPtr& stmt : body) {
      if (!stmt) {
        continue;
      }
      if (stmt->kind == StmtKind::ExportNamed) {
        const auto& exported = static_cast<const ExportNamedStmt&>(*stmt);
        if (!exported.declaration || exported.declaration->kind != StmtKind::Function) {
          continue;
        }
        const auto& declaration =
            static_cast<const FunctionDeclStmt&>(*exported.declaration);
        if (!declaration.function || declaration.function->name.empty()) {
          continue;
        }
        const Binding* binding = findBinding(declaration.function->name);
        if (binding != nullptr) {
          emitExportValueFromSlot(declaration.function->name, binding->slot,
                                  declaration.span);
        }
        continue;
      }
      if (stmt->kind == StmtKind::ExportDefault) {
        const auto& exported = static_cast<const ExportDefaultStmt&>(*stmt);
        if (!exported.declaration || exported.declaration->kind != StmtKind::Function) {
          continue;
        }
        const auto& declaration =
            static_cast<const FunctionDeclStmt&>(*exported.declaration);
        if (!declaration.function || declaration.function->name.empty()) {
          continue;
        }
        const Binding* binding = findBinding(declaration.function->name);
        if (binding != nullptr) {
          emitExportValueFromSlot(u"default", binding->slot, declaration.span);
        }
      }
    }
  }

  // `export { a as b }` 引用模块内已有绑定；放到模块体末尾统一登记，
  // 这样函数去声明之前写的导出列表也能看到提升后的函数。
  void emitLocalExportSpecifiers(const std::vector<StmtPtr>& body) {
    if (mode_ != ModuleMode::Esm) {
      return;
    }
    for (const StmtPtr& stmt : body) {
      if (!stmt || stmt->kind != StmtKind::ExportNamed) {
        continue;
      }
      const auto& exported = static_cast<const ExportNamedStmt&>(*stmt);
      if (exported.declaration || exported.hasSource) {
        continue;
      }
      for (const ExportSpecifier& specifier : exported.specifiers) {
        const Binding* binding = findBinding(specifier.local);
        if (binding == nullptr) {
          fail(specifier.span,
               "export of undeclared name " + quoteName(specifier.local));
          continue;
        }
        emitExportValueFromSlot(specifier.exported, binding->slot, specifier.span);
      }
    }
  }

  void compileExportNamed(const ExportNamedStmt& stmt) {
    if (mode_ != ModuleMode::Esm) {
      fail(stmt.span, "'export' declarations are only allowed in ES modules");
      return;
    }
    if (!stmt.declaration) {
      // 有 source 的导出列表在模块请求阶段处理；本地列表在模块末尾处理。
      return;
    }
    if (stmt.declaration->kind == StmtKind::Function) {
      return;  // 已随函数提升创建并导出
    }
    compileStmt(*stmt.declaration);
    if (stmt.declaration->kind == StmtKind::Variable) {
      const auto& variable = static_cast<const VariableStmt&>(*stmt.declaration);
      for (const Declarator& declarator : variable.declarations) {
        const Binding* binding = findBinding(declarator.name);
        if (binding != nullptr) {
          emitExportValueFromSlot(declarator.name, binding->slot, declarator.span);
        }
      }
      return;
    }
    if (stmt.declaration->kind == StmtKind::Class) {
      const auto& declaration = static_cast<const ClassDeclStmt&>(*stmt.declaration);
      if (declaration.classExpr && !declaration.classExpr->name.empty()) {
        const Binding* binding = findBinding(declaration.classExpr->name);
        if (binding != nullptr) {
          emitExportValueFromSlot(declaration.classExpr->name, binding->slot,
                                  declaration.span);
        }
      }
    }
  }

  void compileExportDefault(const ExportDefaultStmt& stmt) {
    if (mode_ != ModuleMode::Esm) {
      fail(stmt.span, "'export' declarations are only allowed in ES modules");
      return;
    }
    if (stmt.declaration) {
      if (stmt.declaration->kind == StmtKind::Function) {
        const auto& declaration =
            static_cast<const FunctionDeclStmt&>(*stmt.declaration);
        if (!declaration.function) {
          return;
        }
        // 具名默认导出已随函数提升一起创建并导出。
        if (!declaration.function->name.empty()) {
          return;
        }
        const std::uint32_t temp = allocateSlot(u"");
        compileFunctionExpr(*declaration.function, false, false);
        emit(OpCode::StoreLocal, temp, stmt.span);
        emitExportValueFromSlot(u"default", temp, stmt.span);
        return;
      }
      if (stmt.declaration->kind == StmtKind::Class) {
        const auto& declaration = static_cast<const ClassDeclStmt&>(*stmt.declaration);
        if (!declaration.classExpr) {
          return;
        }
        if (!declaration.classExpr->name.empty()) {
          compileClassDeclaration(declaration);
          const Binding* binding = findBinding(declaration.classExpr->name);
          if (binding != nullptr) {
            emitExportValueFromSlot(u"default", binding->slot, declaration.span);
          }
          return;
        }
        const std::uint32_t temp = allocateSlot(u"");
        compileClassExpression(*declaration.classExpr);
        emit(OpCode::StoreLocal, temp, stmt.span);
        emitExportValueFromSlot(u"default", temp, stmt.span);
      }
      return;
    }
    if (stmt.expression) {
      emitExportValue(u"default", *stmt.expression, stmt.span);
    }
  }

  // var 在函数体内任意深度都提升，因此先递归收集，保证前向引用能解析到槽位。
  void hoistVars(const Stmt& stmt) {
    // export 包装的声明同样参与 var 提升（export var x = 1）。
    const Stmt* wrapped = exportedDeclaration(stmt);
    if (wrapped != nullptr) {
      hoistVars(*wrapped);
      return;
    }
    switch (stmt.kind) {
      case StmtKind::Variable: {
        const auto& variable = static_cast<const VariableStmt&>(stmt);
        if (variable.varKind == VarKind::Var) {
          for (const Declarator& declarator : variable.declarations) {
            (void)varBinding(declarator.name);
          }
        }
        return;
      }
      case StmtKind::Block:
        hoistVars(static_cast<const BlockStmt&>(stmt).body);
        return;
      case StmtKind::If: {
        const auto& branch = static_cast<const IfStmt&>(stmt);
        hoistVarsPtr(branch.consequent);
        hoistVarsPtr(branch.alternate);
        return;
      }
      case StmtKind::While:
        hoistVarsPtr(static_cast<const WhileStmt&>(stmt).body);
        return;
      case StmtKind::DoWhile:
        hoistVarsPtr(static_cast<const DoWhileStmt&>(stmt).body);
        return;
      case StmtKind::For: {
        const auto& loop = static_cast<const ForStmt&>(stmt);
        hoistVarsPtr(loop.init);
        hoistVarsPtr(loop.body);
        return;
      }
      case StmtKind::ForIn:
      case StmtKind::ForOf: {
        const auto& loop = static_cast<const ForInOfStmt&>(stmt);
        hoistVarsPtr(loop.left);
        hoistVarsPtr(loop.body);
        return;
      }
      case StmtKind::Labeled:
        hoistVarsPtr(static_cast<const LabeledStmt&>(stmt).body);
        return;
      case StmtKind::Switch: {
        const auto& switchStmt = static_cast<const SwitchStmt&>(stmt);
        for (const SwitchClause& clause : switchStmt.clauses) {
          hoistVars(clause.statements);
        }
        return;
      }
      case StmtKind::Try: {
        const auto& tryStmt = static_cast<const TryStmt&>(stmt);
        if (tryStmt.block) {
          hoistVars(tryStmt.block->body);
        }
        if (tryStmt.handler) {
          hoistVars(tryStmt.handler->body);
        }
        if (tryStmt.finalizer) {
          hoistVars(tryStmt.finalizer->body);
        }
        return;
      }
      default:
        return;
    }
  }

  void hoistVars(const std::vector<StmtPtr>& body) {
    for (const StmtPtr& stmt : body) {
      if (stmt) {
        hoistVars(*stmt);
      }
    }
  }

  void hoistVarsPtr(const StmtPtr& stmt) {
    if (stmt) {
      hoistVars(*stmt);
    }
  }

  void checkVarConflict(const std::u16string& name, Span span) {
    const std::u16string key(name);
    for (const Scope& scope : state().scopes) {
      const auto found = scope.bindings.find(key);
      if (found != scope.bindings.end() && found->second.kind != VarKind::Var) {
        fail(span, "identifier " + quoteName(name) + " has already been declared");
        return;
      }
    }
  }

  static const Expr* unwrapParen(const Expr* expr) {
    while (expr != nullptr && expr->kind == ExprKind::Paren) {
      expr = static_cast<const ParenExpr&>(*expr).expression.get();
    }
    return expr;
  }

  // ------------------------------------------------------------ 函数与闭包

  std::uint32_t addUpvalue(std::size_t functionIndex, const std::u16string& name,
                           bool fromParentLocal, std::uint32_t sourceIndex) {
    FunctionProto& function = protoAt(functionIndex);
    const std::uint32_t index = static_cast<std::uint32_t>(function.upvalues.size());
    function.upvalues.push_back(UpvalueDescriptor{name, fromParentLocal, sourceIndex});
    return index;
  }

  // 从 functionIndex 向外解析名字；必要时在沿途每个函数上建立 upvalue。
  std::optional<std::uint32_t> ensureUpvalue(std::size_t functionIndex,
                                             const std::u16string& name) {
    FunctionProto& function = protoAt(functionIndex);
    for (std::size_t index = 0; index < function.upvalues.size(); ++index) {
      if (function.upvalues[index].name == name) {
        return static_cast<std::uint32_t>(index);
      }
    }
    if (functionIndex == 0) {
      return std::nullopt;
    }
    const std::size_t parentIndex = functions_[functionIndex].parentFunction;
    Binding* local = findBindingInState(parentIndex, name);
    if (local != nullptr) {
      local->captured = true;
      markCapturedLocal(parentIndex, local->slot);
      return addUpvalue(functionIndex, name, true, local->slot);
    }
    const std::optional<std::uint32_t> outer = ensureUpvalue(parentIndex, name);
    if (outer.has_value()) {
      return addUpvalue(functionIndex, name, false, *outer);
    }
    return std::nullopt;
  }

  std::uint32_t ensureThisLocal(std::size_t functionIndex) {
    FunctionProto& function = protoAt(functionIndex);
    if (function.thisSlot.has_value()) {
      return *function.thisSlot;
    }
    const std::uint32_t slot = allocateSlotIn(functionIndex, u"this");
    functions_[functionIndex].scopes.front().bindings[u"this"] =
        Binding{slot, VarKind::Var, true, false, false};
    function.thisSlot = slot;
    return slot;
  }

  std::optional<std::uint32_t> ensureThisUpvalue(std::size_t functionIndex) {
    FunctionProto& function = protoAt(functionIndex);
    for (std::size_t index = 0; index < function.upvalues.size(); ++index) {
      if (function.upvalues[index].name == u"this") {
        return static_cast<std::uint32_t>(index);
      }
    }
    if (functionIndex == 0) {
      return std::nullopt;
    }
    const std::size_t parentIndex = functions_[functionIndex].parentFunction;
    if (!functions_[parentIndex].isArrow) {
      const std::uint32_t slot = ensureThisLocal(parentIndex);
      markCapturedLocal(parentIndex, slot);
      return addUpvalue(functionIndex, u"this", true, slot);
    }
    const std::optional<std::uint32_t> outer = ensureThisUpvalue(parentIndex);
    if (!outer.has_value()) {
      return std::nullopt;
    }
    return addUpvalue(functionIndex, u"this", false, *outer);
  }

  void emitThisValue(Span span) {
    if (!state().isArrow) {
      emit(OpCode::LoadLocal, ensureThisLocal(currentFunction_), span);
      return;
    }
    const std::optional<std::uint32_t> upvalue = ensureThisUpvalue(currentFunction_);
    if (!upvalue.has_value()) {
      fail(span, "'this' is not available here");
      emit(OpCode::PushUndefined, 0, span);
      return;
    }
    emit(OpCode::LoadUpvalue, *upvalue, span);
  }

  void compileThis(const ThisExpr& expr) { emitThisValue(expr.span); }

  // bindSelf 只给函数表达式使用：具名函数表达式在函数内部能引用自己的名字。
  // 函数声明由外层块绑定解析自身，避免与函数体顶层的 let 重名冲突。
  // nameOverride 用于给对象/类方法提供可读的反汇编名字。
  void compileFunctionExpr(const FunctionExpr& function, bool isArrow, bool bindSelf,
                           std::u16string_view nameOverride = {},
                           bool isClassConstructor = false, bool classMethod = false,
                           bool derivedConstructor = false) {
    module_.functions.emplace_back();
    const std::uint32_t protoIndex =
        static_cast<std::uint32_t>(module_.functions.size() - 1);
    {
      FunctionProto& created = module_.functions.back();
      created.isClassConstructor = isClassConstructor;
      if (!nameOverride.empty()) {
        created.name = std::u16string(nameOverride);
      } else if (isArrow) {
        created.name = u"<arrow>";
      } else {
        created.name = function.name.empty() ? u"<anonymous>" : function.name;
      }
      created.sourceSpan = function.span;
      created.isArrow = isArrow;
      created.arity = 0;
    }

    const std::size_t parentIndex = currentFunction_;
    const bool parentClassMethod = state().inClassMethod;
    const bool parentDerivedConstructor = state().inDerivedConstructor;
    functions_.push_back(FunctionState{});
    currentFunction_ = functions_.size() - 1;
    state().parentFunction = parentIndex;
    state().protoIndex = protoIndex;
    state().isFunction = true;
    state().isArrow = isArrow;
    // 箭头函数词法继承 super 上下文；普通函数只有类方法本身重置为给定值。
    state().inClassMethod = isArrow ? parentClassMethod : classMethod;
    state().inDerivedConstructor = isArrow ? parentDerivedConstructor : derivedConstructor;

    pushScope(true);
    if (bindSelf && !function.name.empty()) {
      const std::uint32_t slot = allocateSlot(function.name);
      state().scopes.front().bindings[function.name] =
          Binding{slot, VarKind::Var, true, false, false};
      proto().selfSlot = slot;
    }

    struct DefaultParameter {
      std::uint32_t slot = 0;
      const Expr* value = nullptr;
      Span span;
    };
    std::vector<DefaultParameter> defaultParameters;
    bool arityClosed = false;
    for (const Parameter& parameter : function.parameters) {
      if (parameter.rest) {
        const std::uint32_t slot = allocateSlot(parameter.name);
        proto().restSlot = slot;
        state().scopes.front().bindings[parameter.name] =
            Binding{slot, VarKind::Var, true, false, false};
        arityClosed = true;
        continue;
      }
      const std::uint32_t slot = allocateSlot(parameter.name);
      proto().parameterSlots.push_back(slot);
      // 函数 .length 只数第一个默认值/剩余参数之前的位置参数。
      if (parameter.defaultValue) {
        arityClosed = true;
      } else if (!arityClosed) {
        ++proto().arity;
      }
      if (parameter.defaultValue) {
        defaultParameters.push_back(
            DefaultParameter{slot, parameter.defaultValue.get(), parameter.span});
      }
      // 参数可以遮蔽具名函数表达式的自身名字；重复参数保持最后一个绑定。
      state().scopes.front().bindings[parameter.name] =
          Binding{slot, VarKind::Var, true, false, false};
    }

    // 默认值按声明顺序、只在该槽位仍为 undefined 时求值；可以引用前面的参数。
    for (const DefaultParameter& parameter : defaultParameters) {
      emit(OpCode::LoadLocal, parameter.slot, parameter.span);
      emit(OpCode::PushUndefined, 0, parameter.span);
      emit(OpCode::StrictEqual, 0, parameter.span);
      const std::size_t skip = emitJump(OpCode::JumpIfFalse, parameter.span);
      compileExpr(*parameter.value);
      emit(OpCode::StoreLocal, parameter.slot, parameter.span);
      patchJump(skip, codeSize());
    }

    if (function.body) {
      hoistVars(function.body->body);
      compileFunctionBody(*function.body);
    } else if (function.expressionBody) {
      compileExpr(*function.expressionBody);
      emit(OpCode::Return, 0, function.expressionBody->span);
    } else {
      emit(OpCode::PushUndefined, 0, function.span);
      emit(OpCode::Return, 0, function.span);
    }

    popScope();
    currentFunction_ = parentIndex;
    functions_.pop_back();
    emit(OpCode::MakeClosure, protoIndex, function.span);
    if (isArrow) {
      // super 在箭头函数里是词法的：创建时复制外层闭包的 home object。
      emit(OpCode::InheritHome, 0, function.span);
    }
  }

  void compileFunctionBody(const BlockStmt& body) {
    pushScope(false, true);
    predeclareLexicals(body.body);
    predeclareHoistedFunctions(body.body);
    emitHoistedFunctions(body.body);
    for (const StmtPtr& stmt : body.body) {
      if (stmt && stmt->kind != StmtKind::Function) {
        compileStmt(*stmt);
      }
    }
    emit(OpCode::PushUndefined, 0, Span::at(body.span.end));
    emit(OpCode::Return, 0, Span::at(body.span.end));
    popScope();
  }

  void compileFunctionDeclaration(const FunctionDeclStmt& declaration) {
    if (!declaration.function) {
      return;
    }
    if (declaration.function->name.empty()) {
      fail(declaration.span, "function declaration requires a name");
      return;
    }
    Binding* binding =
        declareFunctionName(declaration.function->name, declaration.span);
    const std::uint32_t slot = binding->slot;
    compileFunctionExpr(*declaration.function, false, false);
    emit(OpCode::StoreLocal, slot, declaration.span);
  }

  void compileLoad(const std::u16string& name, Span span) {
    Binding* binding = findBinding(name);
    if (binding != nullptr) {
      // TDZ 在运行时检查：槽位里的「未初始化」哨兵会触发 ReferenceError。
      emit(OpCode::LoadLocal, binding->slot, span);
      return;
    }
    const std::optional<std::uint32_t> upvalue = ensureUpvalue(currentFunction_, name);
    if (upvalue.has_value()) {
      emit(OpCode::LoadUpvalue, *upvalue, span);
      return;
    }
    // 未解析到局部/上值的名字按全局变量处理，运行时查全局对象。
    emit(OpCode::LoadGlobal, nameConstantIndex(name), span);
  }

  // ------------------------------------------------------------ try / 异常

  bool isFinalizerGuarded(const BlockStmt* body) {
    return std::find(state().finalizerGuard.begin(), state().finalizerGuard.end(),
                     body) != state().finalizerGuard.end();
  }

  // finally 通过「在每条出口路径内联一份副本」实现：没有待完成记录，
  // 运行时只需要处理器栈与异常展开。副本编译时把它的 finally 标记为
  // 正在执行，避免 return 在其中递归地再次执行自己。
  void compileFinalizerCopy(const BlockStmt& body, std::size_t handlerDepth) {
    const std::size_t saved = state().handlerDepth;
    state().handlerDepth = handlerDepth;
    state().finalizerGuard.push_back(&body);
    compileBlock(body);
    state().finalizerGuard.pop_back();
    state().handlerDepth = saved;
  }

  // break/continue 跳出 targetControl 时：先弹掉被跳出的处理器，再按从内到外
  // 的顺序内联 finally 副本。target 在 try 内部时不跨出，自然什么都不做。
  void emitExitPreamble(std::size_t targetControl, Span span) {
    std::size_t depth = state().handlerDepth;
    for (std::size_t index = state().tries.size(); index > 0; --index) {
      const TryContext& context = state().tries[index - 1];
      if (targetControl >= context.controlDepth) {
        continue;
      }
      if (depth > context.handlerDepth) {
        emit(OpCode::PopHandlers,
             static_cast<std::uint32_t>(depth - context.handlerDepth), span);
        depth = context.handlerDepth;
      }
      if (context.finalizer != nullptr && !isFinalizerGuarded(context.finalizer)) {
        compileFinalizerCopy(*context.finalizer, context.handlerDepth);
      }
    }
  }

  // return 会离开本帧的全部 try：同样先弹处理器，再执行各层 finally 副本。
  // 帧本身的处理器由 RETURN 在运行时统一丢弃。
  void emitReturnPreamble(Span span) {
    std::size_t depth = state().handlerDepth;
    for (std::size_t index = state().tries.size(); index > 0; --index) {
      const TryContext& context = state().tries[index - 1];
      if (depth > context.handlerDepth) {
        emit(OpCode::PopHandlers,
             static_cast<std::uint32_t>(depth - context.handlerDepth), span);
        depth = context.handlerDepth;
      }
      if (context.finalizer != nullptr && !isFinalizerGuarded(context.finalizer)) {
        compileFinalizerCopy(*context.finalizer, context.handlerDepth);
      }
    }
  }

  void compileThrow(const ThrowStmt& stmt) {
    if (!stmt.argument) {
      fail(stmt.span, "'throw' requires an expression");
      return;
    }
    compileExpr(*stmt.argument);
    emit(OpCode::Throw, 0, stmt.span);
  }

  void compileTry(const TryStmt& stmt) {
    if (!stmt.block) {
      return;
    }
    const bool hasCatch = stmt.handler != nullptr;
    const bool hasFinally = stmt.finalizer != nullptr;
    if (!hasCatch && !hasFinally) {
      fail(stmt.span, "'try' requires 'catch' or 'finally'");
      return;
    }

    const std::size_t depthBefore = state().handlerDepth;
    const std::uint32_t tryHandler =
        static_cast<std::uint32_t>(proto().handlers.size());
    proto().handlers.push_back(HandlerInfo{});
    state().tries.push_back(
        TryContext{stmt.finalizer.get(), state().controls.size(), depthBefore});

    emit(OpCode::EnterTry, tryHandler, stmt.span);
    state().handlerDepth = depthBefore + 1;
    compileBlock(*stmt.block);
    state().handlerDepth = depthBefore;
    emit(OpCode::LeaveTry, tryHandler, stmt.span);

    std::vector<std::size_t> endJumps;
    if (hasFinally) {
      compileFinalizerCopy(*stmt.finalizer, depthBefore);
    }
    endJumps.push_back(emitJump(OpCode::Jump, stmt.span));

    std::optional<std::uint32_t> catchHandler;
    if (hasCatch) {
      proto().handlers[tryHandler].catchTarget =
          static_cast<std::uint32_t>(codeSize());
      // 异常由 throwValue 压到栈上，try 的处理器已被弹出。
      state().handlerDepth = depthBefore;
      pushScope(false);
      if (!stmt.catchParameter.empty()) {
        Binding* binding =
            declareLexicalName(stmt.catchParameter, VarKind::Let, stmt.span);
        emit(OpCode::StoreLocal, binding->slot, stmt.span);
        binding->initialized = true;
      } else {
        emit(OpCode::Pop, 0, stmt.span);
      }
      if (hasFinally) {
        // catch 体也受 finally 保护：catch 里抛出的异常要先进 finally。
        catchHandler = static_cast<std::uint32_t>(proto().handlers.size());
        proto().handlers.push_back(HandlerInfo{});
        emit(OpCode::EnterTry, *catchHandler, stmt.span);
        state().handlerDepth = depthBefore + 1;
      }
      compileBlock(*stmt.handler);
      if (hasFinally) {
        state().handlerDepth = depthBefore;
        emit(OpCode::LeaveTry, *catchHandler, stmt.span);
        compileFinalizerCopy(*stmt.finalizer, depthBefore);
      }
      popScope();
      endJumps.push_back(emitJump(OpCode::Jump, stmt.span));
    }

    if (hasFinally) {
      // 异常路径：处理器把异常压栈后跳到此处。取出异常 → 执行 finally → 重抛。
      const std::uint32_t rethrowTarget = static_cast<std::uint32_t>(codeSize());
      if (catchHandler.has_value()) {
        proto().handlers[*catchHandler].finallyTarget = rethrowTarget;
      } else {
        proto().handlers[tryHandler].finallyTarget = rethrowTarget;
      }
      state().handlerDepth = depthBefore;
      const std::uint32_t exceptionSlot = allocateSlot(u"");
      emit(OpCode::StoreLocal, exceptionSlot, stmt.span);
      compileFinalizerCopy(*stmt.finalizer, depthBefore);
      emit(OpCode::LoadLocal, exceptionSlot, stmt.span);
      emit(OpCode::Throw, 0, stmt.span);
    }

    const std::size_t end = codeSize();
    for (const std::size_t jump : endJumps) {
      patchJump(jump, end);
    }
    state().tries.pop_back();
    state().handlerDepth = depthBefore;
  }

  // --------------------------------------------------------- 控制流上下文

  std::size_t pushControl(const std::vector<std::u16string>& labels, bool isLoop,
                          Span span) {
    for (const std::u16string& name : labels) {
      bool duplicate = std::count(labels.begin(), labels.end(), name) > 1;
      for (const ControlContext& existing : state().controls) {
        if (std::find(existing.labels.begin(), existing.labels.end(), name) !=
            existing.labels.end()) {
          duplicate = true;
        }
      }
      if (duplicate) {
        fail(span, "label " + quoteName(name) + " has already been declared");
      }
    }
    state().controls.push_back(ControlContext{labels, isLoop, {}, {}});
    return state().controls.size() - 1;
  }

  std::optional<std::size_t> findBreakTarget(const std::u16string& label) {
    for (std::size_t index = state().controls.size(); index > 0; --index) {
      const ControlContext& context = state().controls[index - 1];
      if (label.empty() ||
          std::find(context.labels.begin(), context.labels.end(), label) !=
              context.labels.end()) {
        return index - 1;
      }
    }
    return std::nullopt;
  }

  // ---------------------------------------------------------------- 语句

  void compileStmt(const Stmt& stmt, const std::vector<std::u16string>* labels = nullptr) {
    const bool hasLabels = labels != nullptr && !labels->empty();
    const bool loopLike = stmt.kind == StmtKind::While || stmt.kind == StmtKind::DoWhile ||
                          stmt.kind == StmtKind::For || stmt.kind == StmtKind::ForIn ||
                          stmt.kind == StmtKind::ForOf;
    const bool switchLike = stmt.kind == StmtKind::Switch;
    if (hasLabels && !loopLike && !switchLike && stmt.kind != StmtKind::Labeled) {
      const std::size_t context = pushControl(*labels, false, stmt.span);
      compileSubstatement(stmt);
      patchJumps(state().controls[context].breakJumps, codeSize());
      state().controls.pop_back();
      return;
    }

    switch (stmt.kind) {
      case StmtKind::Empty:
        return;
      case StmtKind::Debugger:
        emit(OpCode::DebugBreak, 0, stmt.span);
        return;
      case StmtKind::Block:
        compileBlock(static_cast<const BlockStmt&>(stmt));
        return;
      case StmtKind::Expression: {
        const auto& expression = static_cast<const ExpressionStmt&>(stmt);
        if (expression.expression) {
          compileExpr(*expression.expression);
        } else {
          emit(OpCode::PushUndefined, 0, stmt.span);
        }
        emit(OpCode::Pop, 0, stmt.span);
        return;
      }
      case StmtKind::Variable:
        compileVariable(static_cast<const VariableStmt&>(stmt));
        return;
      case StmtKind::If:
        compileIf(static_cast<const IfStmt&>(stmt));
        return;
      case StmtKind::While:
        compileWhile(static_cast<const WhileStmt&>(stmt), labels);
        return;
      case StmtKind::DoWhile:
        compileDoWhile(static_cast<const DoWhileStmt&>(stmt), labels);
        return;
      case StmtKind::For:
        compileFor(static_cast<const ForStmt&>(stmt), labels);
        return;
      case StmtKind::Break:
        compileBreak(static_cast<const BreakStmt&>(stmt));
        return;
      case StmtKind::Continue:
        compileContinue(static_cast<const ContinueStmt&>(stmt));
        return;
      case StmtKind::Labeled:
        compileLabeled(static_cast<const LabeledStmt&>(stmt));
        return;
      case StmtKind::Switch:
        compileSwitch(static_cast<const SwitchStmt&>(stmt), labels);
        return;
      case StmtKind::Return: {
        if (!state().isFunction &&
            !(mode_ == ModuleMode::CommonJs && currentFunction_ == 0)) {
          fail(stmt.span, "'return' statements are only allowed inside functions");
          return;
        }
        const auto& returned = static_cast<const ReturnStmt&>(stmt);
        compileValueOrUndefined(returned.argument, stmt.span);
        emitReturnPreamble(stmt.span);
        emit(OpCode::Return, 0, stmt.span);
        return;
      }
      case StmtKind::ForIn:
      case StmtKind::ForOf:
        compileForInOf(static_cast<const ForInOfStmt&>(stmt), labels);
        return;
      case StmtKind::Throw:
        compileThrow(static_cast<const ThrowStmt&>(stmt));
        return;
      case StmtKind::Try:
        compileTry(static_cast<const TryStmt&>(stmt));
        return;
      case StmtKind::Function:
        compileFunctionDeclaration(static_cast<const FunctionDeclStmt&>(stmt));
        return;
      case StmtKind::Class:
        compileClassDeclaration(static_cast<const ClassDeclStmt&>(stmt));
        return;
      case StmtKind::Import:
        fail(stmt.span, "'import' declarations are only allowed in ES modules");
        return;
      case StmtKind::ExportNamed:
        compileExportNamed(static_cast<const ExportNamedStmt&>(stmt));
        return;
      case StmtKind::ExportDefault:
        compileExportDefault(static_cast<const ExportDefaultStmt&>(stmt));
        return;
      case StmtKind::ExportAll:
        fail(stmt.span, "'export' declarations are only allowed in ES modules");
        return;
    }
  }

  // if/循环的循环体不能直接是声明（与 JS 的早期错误一致）。
  void compileSubstatement(const Stmt& stmt) {
    if (stmt.kind == StmtKind::Import || stmt.kind == StmtKind::ExportNamed ||
        stmt.kind == StmtKind::ExportDefault || stmt.kind == StmtKind::ExportAll) {
      fail(stmt.span, "module declarations are only allowed at the top level");
      return;
    }
    if (stmt.kind == StmtKind::Function || stmt.kind == StmtKind::Class) {
      fail(stmt.span, "declarations are not allowed here; wrap them in a block");
      return;
    }
    if (stmt.kind == StmtKind::Variable) {
      const auto& variable = static_cast<const VariableStmt&>(stmt);
      if (variable.varKind != VarKind::Var) {
        fail(stmt.span, "lexical declaration is not allowed here; wrap it in a block");
      }
    }
    compileStmt(stmt);
  }

  void compileBlock(const BlockStmt& block) {
    pushScope(false);
    predeclareLexicals(block.body);
    predeclareHoistedFunctions(block.body);
    emitHoistedFunctions(block.body);
    for (const StmtPtr& stmt : block.body) {
      if (stmt && stmt->kind != StmtKind::Function) {
        compileStmt(*stmt);
      }
    }
    popScope();
  }

  void compileVariable(const VariableStmt& variable) {
    for (const Declarator& declarator : variable.declarations) {
      if (variable.varKind == VarKind::Var) {
        checkVarConflict(declarator.name, declarator.span);
        Binding* binding = varBinding(declarator.name);
        const std::uint32_t slot = binding->slot;
        if (declarator.init) {
          compileExpr(*declarator.init);
          emit(OpCode::StoreLocal, slot, declarator.span);
        }
        continue;
      }

      Binding* binding = findInCurrentScope(declarator.name);
      if (binding == nullptr) {
        binding = declareLexicalName(declarator.name, variable.varKind, declarator.span);
      }
      const std::uint32_t slot = binding->slot;
      if (declarator.init) {
        // `let x = x` 在运行时读到的仍是未初始化槽位，因此自然报 TDZ。
        compileExpr(*declarator.init);
        emit(OpCode::StoreLocal, slot, declarator.span);
      } else {
        // `let x;` 没有初始化式，但声明执行后槽位就变成 undefined。
        emit(OpCode::PushUndefined, 0, declarator.span);
        emit(OpCode::StoreLocal, slot, declarator.span);
      }
      // 编译初始化可能嵌套函数并移动 FunctionState，因此重新查找绑定。
      Binding* current = findInCurrentScope(declarator.name);
      if (current != nullptr) {
        current->initialized = true;
      }
    }
  }

  void compileIf(const IfStmt& branch) {
    if (!branch.test) {
      return;
    }
    compileExpr(*branch.test);
    const std::size_t elseJump = emitJump(OpCode::JumpIfFalse, branch.span);
    if (branch.consequent) {
      compileSubstatement(*branch.consequent);
    }
    if (branch.alternate) {
      const std::size_t endJump = emitJump(OpCode::Jump, branch.span);
      patchJump(elseJump, codeSize());
      compileSubstatement(*branch.alternate);
      patchJump(endJump, codeSize());
    } else {
      patchJump(elseJump, codeSize());
    }
  }

  void compileWhile(const WhileStmt& loop, const std::vector<std::u16string>* labels) {
    const std::vector<std::u16string> noLabels;
    const std::size_t context =
        pushControl(labels != nullptr ? *labels : noLabels, true, loop.span);
    const std::size_t start = codeSize();
    if (loop.test) {
      compileExpr(*loop.test);
    } else {
      emit(OpCode::PushTrue, 0, loop.span);
    }
    const std::size_t exitJump = emitJump(OpCode::JumpIfFalse, loop.span);
    if (loop.body) {
      compileSubstatement(*loop.body);
    }
    emit(OpCode::Jump, static_cast<std::uint32_t>(start), loop.span);
    const std::size_t end = codeSize();
    patchJump(exitJump, end);
    patchJumps(state().controls[context].continueJumps, start);
    patchJumps(state().controls[context].breakJumps, end);
    state().controls.pop_back();
  }

  void compileDoWhile(const DoWhileStmt& loop, const std::vector<std::u16string>* labels) {
    const std::vector<std::u16string> noLabels;
    const std::size_t context =
        pushControl(labels != nullptr ? *labels : noLabels, true, loop.span);
    const std::size_t bodyStart = codeSize();
    if (loop.body) {
      compileSubstatement(*loop.body);
    }
    const std::size_t continueTarget = codeSize();
    if (loop.test) {
      compileExpr(*loop.test);
      emit(OpCode::JumpIfTrue, static_cast<std::uint32_t>(bodyStart), loop.span);
    }
    const std::size_t end = codeSize();
    patchJumps(state().controls[context].continueJumps, continueTarget);
    patchJumps(state().controls[context].breakJumps, end);
    state().controls.pop_back();
  }

  void compileFor(const ForStmt& loop, const std::vector<std::u16string>* labels) {
    const VariableStmt* lexicalInit = nullptr;
    if (loop.init && loop.init->kind == StmtKind::Variable) {
      const auto& variable = static_cast<const VariableStmt&>(*loop.init);
      if (variable.varKind != VarKind::Var) {
        lexicalInit = &variable;
      }
    }
    if (lexicalInit != nullptr) {
      pushScope(false);
      declareLexicalStmt(*lexicalInit);
    }

    if (loop.init) {
      if (loop.init->kind == StmtKind::Variable) {
        compileVariable(static_cast<const VariableStmt&>(*loop.init));
      } else {
        const auto& expression = static_cast<const ExpressionStmt&>(*loop.init);
        if (expression.expression) {
          compileExpr(*expression.expression);
          emit(OpCode::Pop, 0, expression.span);
        }
      }
    }

    const std::vector<std::u16string> noLabels;
    const std::size_t context =
        pushControl(labels != nullptr ? *labels : noLabels, true, loop.span);
    const std::size_t start = codeSize();
    std::optional<std::size_t> exitJump;
    if (loop.test) {
      compileExpr(*loop.test);
      exitJump = emitJump(OpCode::JumpIfFalse, loop.span);
    }
    if (loop.body) {
      compileSubstatement(*loop.body);
    }
    const std::size_t continueTarget = codeSize();
    if (loop.update) {
      compileExpr(*loop.update);
      emit(OpCode::Pop, 0, loop.span);
    }
    emit(OpCode::Jump, static_cast<std::uint32_t>(start), loop.span);
    const std::size_t end = codeSize();
    if (exitJump.has_value()) {
      patchJump(*exitJump, end);
    }
    patchJumps(state().controls[context].continueJumps, continueTarget);
    patchJumps(state().controls[context].breakJumps, end);
    state().controls.pop_back();

    if (lexicalInit != nullptr) {
      popScope();
    }
  }

  void compileForInOf(const ForInOfStmt& loop,
                      const std::vector<std::u16string>* labels) {
    if (!loop.right || !loop.left) {
      return;
    }
    const VariableStmt* variableTarget = nullptr;
    const Expr* expressionTarget = nullptr;
    if (loop.left->kind == StmtKind::Variable) {
      variableTarget = static_cast<const VariableStmt*>(loop.left.get());
    } else if (loop.left->kind == StmtKind::Expression) {
      const auto& expression = static_cast<const ExpressionStmt&>(*loop.left);
      expressionTarget = unwrapParen(expression.expression.get());
    }
    if (variableTarget == nullptr && expressionTarget == nullptr) {
      fail(loop.span, "unsupported for-in/of loop target");
      return;
    }
    if (variableTarget != nullptr && variableTarget->declarations.size() != 1) {
      fail(loop.span, "for-in/of loop may declare only one variable");
      return;
    }
    if (expressionTarget != nullptr && expressionTarget->kind != ExprKind::Identifier &&
        expressionTarget->kind != ExprKind::Member) {
      fail(loop.span, "for-in/of loop target must be a variable or member");
      return;
    }

    // 右侧只求值一次；for-in 产生键数组，for-of 产生值数组。
    const std::uint32_t sequenceSlot = allocateSlot(u"");
    const std::uint32_t indexSlot = allocateSlot(u"");
    compileExpr(*loop.right);
    emit(loop.isOf ? OpCode::Iterate : OpCode::OwnKeys, 0, loop.right->span);
    emit(OpCode::StoreLocal, sequenceSlot, loop.right->span);
    pushConstant(Value::number(0.0), loop.span);
    emit(OpCode::StoreLocal, indexSlot, loop.span);

    const bool lexicalTarget =
        variableTarget != nullptr && variableTarget->varKind != VarKind::Var;
    if (lexicalTarget) {
      pushScope(false);
      declareLexicalStmt(*variableTarget);
    }

    const std::vector<std::u16string> noLabels;
    const std::size_t context =
        pushControl(labels != nullptr ? *labels : noLabels, true, loop.span);
    const std::size_t start = codeSize();

    emit(OpCode::LoadLocal, indexSlot, loop.span);
    emit(OpCode::LoadLocal, sequenceSlot, loop.span);
    pushString(u"length", loop.span);
    emit(OpCode::GetProperty, 0, loop.span);
    emit(OpCode::Less, 0, loop.span);
    const std::size_t exitJump = emitJump(OpCode::JumpIfFalse, loop.span);

    const auto emitElement = [this, sequenceSlot, indexSlot](Span span) {
      emit(OpCode::LoadLocal, sequenceSlot, span);
      emit(OpCode::LoadLocal, indexSlot, span);
      emit(OpCode::GetProperty, 0, span);
    };

    // 每轮先确定目标，再取值，最后写回。成员目标的对象/键每轮重新求值。
    if (expressionTarget != nullptr && expressionTarget->kind == ExprKind::Member) {
      const auto& member = static_cast<const MemberExpr&>(*expressionTarget);
      if (member.object) {
        compileExpr(*member.object);
      } else {
        emit(OpCode::PushUndefined, 0, member.span);
      }
      compileMemberKey(member);
      emitElement(member.span);
      emit(OpCode::SetProperty, 0, member.span);
      emit(OpCode::Pop, 0, member.span);
    } else {
      emitElement(loop.span);
      if (variableTarget != nullptr) {
        const auto& declaration = variableTarget->declarations.front();
        Binding* binding = variableTarget->varKind == VarKind::Var
                               ? varBinding(declaration.name)
                               : findInCurrentScope(declaration.name);
        if (binding == nullptr) {
          fail(loop.span, "internal error: loop variable was not declared");
          emit(OpCode::Pop, 0, loop.span);
        } else {
          binding->initialized = true;
          emit(OpCode::StoreLocal, binding->slot, declaration.span);
        }
      } else {
        const auto& identifier = static_cast<const IdentifierExpr&>(*expressionTarget);
        Binding* binding = findBinding(identifier.name);
        if (binding != nullptr) {
          if (binding->kind == VarKind::Const) {
            fail(loop.span, "cannot assign to " + quoteName(identifier.name) +
                                " because it is a constant");
          }
          emit(OpCode::StoreLocal, binding->slot, loop.span);
        } else {
          const std::optional<std::uint32_t> upvalue =
              ensureUpvalue(currentFunction_, identifier.name);
          if (!upvalue.has_value()) {
            emit(OpCode::StoreGlobal, nameConstantIndex(identifier.name), loop.span);
          } else {
            emit(OpCode::StoreUpvalue, *upvalue, loop.span);
          }
        }
      }
    }

    if (loop.body) {
      compileSubstatement(*loop.body);
    }
    const std::size_t continueTarget = codeSize();
    emit(OpCode::LoadLocal, indexSlot, loop.span);
    pushConstant(Value::number(1.0), loop.span);
    emit(OpCode::Add, 0, loop.span);
    emit(OpCode::StoreLocal, indexSlot, loop.span);
    emit(OpCode::Jump, static_cast<std::uint32_t>(start), loop.span);

    const std::size_t end = codeSize();
    patchJump(exitJump, end);
    patchJumps(state().controls[context].continueJumps, continueTarget);
    patchJumps(state().controls[context].breakJumps, end);
    state().controls.pop_back();

    if (lexicalTarget) {
      popScope();
    }
  }

  void compileBreak(const BreakStmt& stmt) {
    const std::optional<std::size_t> target = findBreakTarget(stmt.label);
    if (!target.has_value()) {
      if (stmt.label.empty()) {
        fail(stmt.span, "'break' is not allowed here");
      } else {
        fail(stmt.span, "undefined label " + quoteName(stmt.label));
      }
      return;
    }
    emitExitPreamble(*target, stmt.span);
    state().controls[*target].breakJumps.push_back(emitJump(OpCode::Jump, stmt.span));
  }

  void compileContinue(const ContinueStmt& stmt) {
    if (stmt.label.empty()) {
      for (std::size_t index = state().controls.size(); index > 0; --index) {
        if (state().controls[index - 1].isLoop) {
          emitExitPreamble(index - 1, stmt.span);
          state().controls[index - 1].continueJumps.push_back(
              emitJump(OpCode::Jump, stmt.span));
          return;
        }
      }
      fail(stmt.span, "'continue' is not allowed here");
      return;
    }

    for (std::size_t index = state().controls.size(); index > 0; --index) {
      ControlContext& context = state().controls[index - 1];
      if (std::find(context.labels.begin(), context.labels.end(), stmt.label) ==
          context.labels.end()) {
        continue;
      }
      if (!context.isLoop) {
        fail(stmt.span, "label " + quoteName(stmt.label) + " does not denote a loop");
        return;
      }
      emitExitPreamble(index - 1, stmt.span);
      context.continueJumps.push_back(emitJump(OpCode::Jump, stmt.span));
      return;
    }
    fail(stmt.span, "undefined label " + quoteName(stmt.label));
  }

  void compileLabeled(const LabeledStmt& labeled) {
    std::vector<std::u16string> labels;
    const Stmt* body = &labeled;
    while (body->kind == StmtKind::Labeled) {
      const auto& inner = static_cast<const LabeledStmt&>(*body);
      if (!inner.label.empty()) {
        labels.push_back(inner.label);
      }
      body = inner.body.get();
      if (body == nullptr) {
        fail(labeled.span, "label is not followed by a statement");
        return;
      }
    }
    compileStmt(*body, &labels);
  }

  void compileSwitch(const SwitchStmt& switchStmt,
                     const std::vector<std::u16string>* labels) {
    if (!switchStmt.discriminant) {
      return;
    }
    compileExpr(*switchStmt.discriminant);
    // switch 的判别式只求值一次，放进临时槽位后各 case 反复读取。
    const std::uint32_t tempSlot = allocateSlot(u"");
    emit(OpCode::StoreLocal, tempSlot, switchStmt.span);

    const std::vector<std::u16string> noLabels;
    const std::size_t context =
        pushControl(labels != nullptr ? *labels : noLabels, false, switchStmt.span);

    // 所有 case 子句共享一个块作用域（声明在子句里也彼此可见）。
    pushScope(false);
    for (const SwitchClause& clause : switchStmt.clauses) {
      for (const StmtPtr& stmt : clause.statements) {
        if (stmt) {
          declareLexicalStmt(*stmt);
        }
      }
    }

    std::optional<std::size_t> defaultClause;
    std::vector<std::optional<std::size_t>> matchJumps(switchStmt.clauses.size());
    for (std::size_t index = 0; index < switchStmt.clauses.size(); ++index) {
      const SwitchClause& clause = switchStmt.clauses[index];
      if (!clause.test) {
        defaultClause = index;
        continue;
      }
      emit(OpCode::LoadLocal, tempSlot, clause.test->span);
      compileExpr(*clause.test);
      emit(OpCode::StrictEqual, 0, clause.test->span);
      matchJumps[index] = emitJump(OpCode::JumpIfTrue, clause.test->span);
    }
    const std::size_t noMatchJump = emitJump(OpCode::Jump, switchStmt.span);

    std::vector<std::size_t> bodyStarts(switchStmt.clauses.size());
    for (std::size_t index = 0; index < switchStmt.clauses.size(); ++index) {
      bodyStarts[index] = codeSize();
      for (const StmtPtr& stmt : switchStmt.clauses[index].statements) {
        if (stmt) {
          compileStmt(*stmt);
        }
      }
    }
    const std::size_t end = codeSize();

    patchJump(noMatchJump, defaultClause.has_value() ? bodyStarts[*defaultClause] : end);
    for (std::size_t index = 0; index < matchJumps.size(); ++index) {
      if (matchJumps[index].has_value()) {
        patchJump(*matchJumps[index], bodyStarts[index]);
      }
    }
    patchJumps(state().controls[context].breakJumps, end);
    state().controls.pop_back();
    popScope();
  }

  // ---------------------------------------------------------------- 表达式

  void compileValueOrUndefined(const ExprPtr& value, Span span) {
    if (value) {
      compileExpr(*value);
    } else {
      emit(OpCode::PushUndefined, 0, span);
    }
  }

  void compilePropertyKey(const PropertyKey& key) {
    switch (key.kind) {
      case PropertyKey::Kind::Identifier:
      case PropertyKey::Kind::String:
        pushString(key.text, key.span);
        return;
      case PropertyKey::Kind::Number:
        pushConstant(Value::number(key.number), key.span);
        return;
      case PropertyKey::Kind::Computed:
        if (key.expression) {
          compileExpr(*key.expression);
        } else {
          emit(OpCode::PushUndefined, 0, key.span);
        }
        return;
    }
  }

  // 成员访问的键：obj.name 直接压字符串常量，obj[expr] 编译表达式。
  void compileMemberKey(const MemberExpr& member) {
    if (member.computed) {
      if (member.property) {
        compileExpr(*member.property);
      } else {
        emit(OpCode::PushUndefined, 0, member.span);
      }
      return;
    }
    if (member.property != nullptr && member.property->kind == ExprKind::Identifier) {
      pushString(static_cast<const IdentifierExpr&>(*member.property).name, member.span);
    } else {
      pushString(u"", member.span);
    }
  }

  void compileObjectLiteral(const ObjectLiteralExpr& literal) {
    emit(OpCode::NewObject, 0, literal.span);
    for (const ObjectProperty& property : literal.properties) {
      if (property.kind == ObjectProperty::Kind::Spread) {
        // {...source}：复制自有可枚举属性；null/undefined 源被忽略。
        emit(OpCode::Dup, 0, property.span);
        compileValueOrUndefined(property.value, property.span);
        emit(OpCode::ObjectAssign, 0, property.span);
        continue;
      }
      if (property.kind == ObjectProperty::Kind::Get ||
          property.kind == ObjectProperty::Kind::Set) {
        fail(property.span, "getters and setters are not supported yet");
        continue;
      }
      emit(OpCode::Dup, 0, property.span);
      compilePropertyKey(property.key);
      if (property.kind == ObjectProperty::Kind::Method) {
        if (property.function) {
          const bool namedKey =
              property.key.kind == PropertyKey::Kind::Identifier ||
              property.key.kind == PropertyKey::Kind::String;
          compileFunctionExpr(*property.function, false, false,
                              namedKey ? std::u16string_view(property.key.text)
                                       : std::u16string_view(u"<computed>"));
        } else {
          emit(OpCode::PushUndefined, 0, property.span);
        }
      } else {
        compileValueOrUndefined(property.value, property.span);
      }
      emit(OpCode::SetProperty, 0, property.span);
      emit(OpCode::Pop, 0, property.span);
    }
  }

  void emitDefaultConstructor(std::u16string_view name, Span span, bool derived) {
    module_.functions.emplace_back();
    const std::uint32_t protoIndex =
        static_cast<std::uint32_t>(module_.functions.size() - 1);
    FunctionProto& created = module_.functions.back();
    created.name = name.empty() ? u"<class>" : std::u16string(name);
    created.isClassConstructor = true;
    created.sourceSpan = span;
    if (derived) {
      // 默认派生构造器等价于 constructor(...args) { super(...args); }。
      const std::uint32_t thisSlot =
          static_cast<std::uint32_t>(created.slotNames.size());
      created.slotNames.push_back(u"this");
      created.capturedSlots.push_back(false);
      created.slotKinds.push_back(SlotKind::Local);
      created.thisSlot = thisSlot;
      const std::uint32_t restSlot =
          static_cast<std::uint32_t>(created.slotNames.size());
      created.slotNames.push_back(u"rest");
      created.capturedSlots.push_back(false);
      created.slotKinds.push_back(SlotKind::Local);
      created.restSlot = restSlot;
      const std::uint32_t keyIndex =
          static_cast<std::uint32_t>(created.constants.size());
      created.constants.push_back(Value::string(heap_.make<GcString>(u"constructor")));
      created.code.push_back(Instruction{OpCode::LoadLocal, thisSlot});
      created.code.push_back(Instruction{OpCode::LoadSuper, 0});
      created.code.push_back(Instruction{OpCode::PushConstant, keyIndex});
      created.code.push_back(Instruction{OpCode::GetProperty, 0});
      created.code.push_back(Instruction{OpCode::LoadLocal, restSlot});
      created.code.push_back(Instruction{OpCode::SuperCallArgs, 0});
      created.code.push_back(Instruction{OpCode::Pop, 0});
    }
    // 默认构造器只返回 undefined；NEW 在 RETURN 时把新建的接收者作为结果。
    created.code.push_back(Instruction{OpCode::PushUndefined, 0});
    created.code.push_back(Instruction{OpCode::Return, 0});
    const SourceFile::LineColumn position = source_.lineColumnAt(span.begin);
    created.debug.record(0, position.line,
                         position.column > 0 ? position.column - 1 : 0);
    emit(OpCode::MakeClosure, protoIndex, span);
  }

  std::u16string classMethodName(const ClassExpr& expr, const ClassMethod& method) {
    if (method.isConstructor) {
      return expr.name.empty() ? u"constructor" : expr.name;
    }
    if (method.key.kind == PropertyKey::Kind::Identifier ||
        method.key.kind == PropertyKey::Kind::String) {
      return method.key.text;
    }
    return u"<computed>";
  }

  // 类编译顺序：父类表达式 → 构造器闭包 → 类原型 → 原型链 → 双向链接 → 方法。
  // 类名在内部用一个临时槽位绑定，让构造器与方法都能自引用；
  // 类声明的外层绑定在编译完整个类后才初始化（TDZ）。
  void compileClassExpression(const ClassExpr& expr) {
    const bool derived = expr.superClass != nullptr;
    const std::uint32_t classSlot =
        allocateSlot(expr.name.empty() ? u"<class>" : expr.name);
    const std::uint32_t protoSlot = allocateSlot(u"");
    const std::uint32_t methodSlot = allocateSlot(u"");
    std::uint32_t superSlot = 0;
    if (derived) {
      superSlot = allocateSlot(u"<super>");
      // extends 表达式在类名绑定之外求值：类名在类体内才可见。
      compileExpr(*expr.superClass);
      emit(OpCode::StoreLocal, superSlot, expr.superClass->span);
    }

    pushScope(false);
    if (!expr.name.empty()) {
      state().scopes.back().bindings.emplace(
          expr.name, Binding{classSlot, VarKind::Const, true, false, false});
    }

    const ClassMethod* constructor = nullptr;
    std::size_t constructorCount = 0;
    for (const ClassMethod& method : expr.methods) {
      if (method.isStatic &&
          (method.key.kind == PropertyKey::Kind::Identifier ||
           method.key.kind == PropertyKey::Kind::String) &&
          method.key.text == u"prototype") {
        fail(method.span, "a class may not have a static property named 'prototype'");
      }
      if (method.isConstructor) {
        ++constructorCount;
        if (constructor == nullptr) {
          constructor = &method;
        }
      }
    }
    if (constructorCount > 1) {
      fail(expr.span, "a class may only have one constructor");
    }
    if (constructor != nullptr && constructor->function) {
      compileFunctionExpr(*constructor->function, false, false,
                          expr.name.empty() ? std::u16string_view(u"constructor")
                                            : std::u16string_view(expr.name),
                          true, true, derived);
    } else {
      emitDefaultConstructor(expr.name, expr.span, derived);
    }
    emit(OpCode::Dup, 0, expr.span);
    emit(OpCode::StoreLocal, classSlot, expr.span);  // 栈: [constructor]

    emit(OpCode::NewObject, 0, expr.span);  // 栈: [constructor, prototype]
    emit(OpCode::Dup, 0, expr.span);
    emit(OpCode::StoreLocal, protoSlot, expr.span);

    if (derived) {
      // prototype.__proto__ = super.prototype（必须是对象或 null）
      emit(OpCode::LoadLocal, protoSlot, expr.span);
      emit(OpCode::LoadLocal, superSlot, expr.span);
      pushString(u"prototype", expr.span);
      emit(OpCode::GetProperty, 0, expr.span);
      emit(OpCode::SetPrototype, 0, expr.span);
      emit(OpCode::Pop, 0, expr.span);

      // constructor.__proto__ = super，静态方法经它查找父类静态成员。
      emit(OpCode::LoadLocal, classSlot, expr.span);
      emit(OpCode::LoadLocal, superSlot, expr.span);
      emit(OpCode::SetPrototype, 0, expr.span);
      emit(OpCode::Pop, 0, expr.span);
    }

    // 构造器也是实例方法：home object 是类原型，供 super.method 使用。
    emit(OpCode::LoadLocal, classSlot, expr.span);
    emit(OpCode::LoadLocal, protoSlot, expr.span);
    emit(OpCode::SetHome, 0, expr.span);
    emit(OpCode::Pop, 0, expr.span);

    // constructor.prototype = prototype
    emit(OpCode::LoadLocal, classSlot, expr.span);
    pushString(u"prototype", expr.span);
    emit(OpCode::LoadLocal, protoSlot, expr.span);
    emit(OpCode::SetProperty, 0, expr.span);
    emit(OpCode::Pop, 0, expr.span);

    // prototype.constructor = constructor
    emit(OpCode::LoadLocal, protoSlot, expr.span);
    pushString(u"constructor", expr.span);
    emit(OpCode::LoadLocal, classSlot, expr.span);
    emit(OpCode::SetProperty, 0, expr.span);
    emit(OpCode::Pop, 0, expr.span);

    for (const ClassMethod& method : expr.methods) {
      if (method.isConstructor) {
        continue;
      }
      if (method.kind != ClassMethod::Kind::Method) {
        fail(method.span, "class getters and setters are not supported yet");
        continue;
      }
      if (!method.function) {
        continue;
      }
      const std::uint32_t homeSlot = method.isStatic ? classSlot : protoSlot;
      emit(OpCode::LoadLocal, homeSlot, method.span);
      compilePropertyKey(method.key);
      compileFunctionExpr(*method.function, false, false,
                          classMethodName(expr, method), false, true, false);
      // 方法闭包先落槽，再把 home object 绑到闭包上（避免重算计算属性名）。
      emit(OpCode::StoreLocal, methodSlot, method.span);
      emit(OpCode::LoadLocal, methodSlot, method.span);
      emit(OpCode::LoadLocal, homeSlot, method.span);
      emit(OpCode::SetHome, 0, method.span);
      emit(OpCode::Pop, 0, method.span);
      emit(OpCode::LoadLocal, methodSlot, method.span);
      emit(OpCode::SetProperty, 0, method.span);
      emit(OpCode::Pop, 0, method.span);
    }

    popScope();
    emit(OpCode::Pop, 0, expr.span);  // 栈: [constructor]
  }

  void compileClassDeclaration(const ClassDeclStmt& declaration) {
    if (!declaration.classExpr) {
      return;
    }
    const ClassExpr& expr = *declaration.classExpr;
    if (expr.name.empty()) {
      fail(declaration.span, "class declaration requires a name");
      return;
    }
    Binding* binding = findInCurrentScope(expr.name);
    if (binding == nullptr) {
      fail(declaration.span, "internal error: class binding was not predeclared");
      return;
    }
    const std::uint32_t slot = binding->slot;
    compileClassExpression(expr);
    emit(OpCode::StoreLocal, slot, declaration.span);
    binding->initialized = true;
  }

  void compileArrayLiteral(const ArrayLiteralExpr& literal) {
    emit(OpCode::NewArray, 0, literal.span);
    for (const ExprPtr& element : literal.elements) {
      if (!element) {
        emit(OpCode::ArrayElide, 0, literal.span);
        continue;
      }
      if (element->kind == ExprKind::Spread) {
        const auto& spread = static_cast<const SpreadExpr&>(*element);
        if (spread.argument) {
          compileExpr(*spread.argument);
        } else {
          emit(OpCode::PushUndefined, 0, spread.span);
        }
        emit(OpCode::ArrayAppendAll, 0, spread.span);
        continue;
      }
      compileExpr(*element);
      emit(OpCode::ArrayAppend, 0, element->span);
    }
  }

  void compileMemberLoad(const MemberExpr& member) {
    if (member.object) {
      if (member.object->kind == ExprKind::Super) {
        if (!state().inClassMethod) {
          fail(member.span, "'super' is only valid inside class methods");
        }
        emit(OpCode::LoadSuper, 0, member.span);
      } else {
        compileExpr(*member.object);
      }
    } else {
      emit(OpCode::PushUndefined, 0, member.span);
    }
    compileMemberKey(member);
    emit(OpCode::GetProperty, 0, member.span);
  }

  static bool hasSpreadArgument(const std::vector<ExprPtr>& arguments) {
    for (const ExprPtr& argument : arguments) {
      if (argument && argument->kind == ExprKind::Spread) {
        return true;
      }
    }
    return false;
  }

  bool compileArguments(const std::vector<ExprPtr>& arguments, Span span) {
    bool ok = true;
    for (const ExprPtr& argument : arguments) {
      if (argument && argument->kind == ExprKind::Spread) {
        fail(argument->span, "internal error: spread arguments need the array form");
        emit(OpCode::PushUndefined, 0, argument->span);
        ok = false;
        continue;
      }
      compileValueOrUndefined(argument, span);
    }
    return ok;
  }

  // 带展开的实参列表先物化成数组，再由 *_ARGS 指令展开；数组留在栈顶。
  void compileArgumentsArray(const std::vector<ExprPtr>& arguments, Span span) {
    emit(OpCode::NewArray, 0, span);
    for (const ExprPtr& argument : arguments) {
      if (argument && argument->kind == ExprKind::Spread) {
        const auto& spread = static_cast<const SpreadExpr&>(*argument);
        if (spread.argument) {
          compileExpr(*spread.argument);
        } else {
          emit(OpCode::PushUndefined, 0, spread.span);
        }
        emit(OpCode::ArrayAppendAll, 0, spread.span);
        continue;
      }
      compileValueOrUndefined(argument, span);
      emit(OpCode::ArrayAppend, 0, argument ? argument->span : span);
    }
  }

  void emitCallArguments(const std::vector<ExprPtr>& arguments, Span span,
                         OpCode plain, OpCode spread) {
    if (hasSpreadArgument(arguments)) {
      compileArgumentsArray(arguments, span);
      emit(spread, 0, span);
      return;
    }
    compileArguments(arguments, span);
    emit(plain, static_cast<std::uint32_t>(arguments.size()), span);
  }

  void compileNew(const NewExpr& expr) {
    if (expr.callee) {
      if (expr.callee->kind == ExprKind::Super) {
        fail(expr.callee->span, "'new super()' is not valid");
        emit(OpCode::PushUndefined, 0, expr.callee->span);
      } else {
        compileExpr(*expr.callee);
      }
    } else {
      emit(OpCode::PushUndefined, 0, expr.span);
    }
    emitCallArguments(expr.arguments, expr.span, OpCode::New, OpCode::NewArgs);
  }

  void compileMemberAssignment(const MemberExpr& member, const AssignmentExpr& assign) {
    if (member.object) {
      compileExpr(*member.object);
    } else {
      emit(OpCode::PushUndefined, 0, member.span);
    }
    compileMemberKey(member);
    if (assign.op == AssignOp::Assign) {
      compileValueOrUndefined(assign.value, assign.span);
      emit(OpCode::SetProperty, 0, assign.span);
      return;
    }
    emit(OpCode::Dup2, 0, assign.span);
    emit(OpCode::GetProperty, 0, assign.span);
    compileValueOrUndefined(assign.value, assign.span);
    emit(assignOpCode(assign.op), 0, assign.span);
    emit(OpCode::SetProperty, 0, assign.span);
  }

  void compileMemberUpdate(const MemberExpr& member, const UpdateExpr& update) {
    const OpCode arithmetic =
        update.op == UpdateOp::Increment ? OpCode::Add : OpCode::Subtract;
    if (member.object) {
      compileExpr(*member.object);
    } else {
      emit(OpCode::PushUndefined, 0, member.span);
    }
    compileMemberKey(member);
    emit(OpCode::Dup2, 0, update.span);
    emit(OpCode::GetProperty, 0, update.span);
    emit(OpCode::UnaryPlus, 0, update.span);
    if (update.prefix) {
      pushConstant(Value::number(1.0), update.span);
      emit(arithmetic, 0, update.span);
      emit(OpCode::SetProperty, 0, update.span);
      return;
    }
    // 后缀表达式要返回旧值，但 SET_PROPERTY 会消耗 obj/key；先把旧值放临时槽。
    const std::uint32_t tempSlot = allocateSlot(u"");
    emit(OpCode::StoreLocal, tempSlot, update.span);
    emit(OpCode::LoadLocal, tempSlot, update.span);
    pushConstant(Value::number(1.0), update.span);
    emit(arithmetic, 0, update.span);
    emit(OpCode::SetProperty, 0, update.span);
    emit(OpCode::Pop, 0, update.span);
    emit(OpCode::LoadLocal, tempSlot, update.span);
  }

  void compileAssignment(const AssignmentExpr& assign) {
    const Expr* target = unwrapParen(assign.target.get());
    if (target != nullptr && target->kind == ExprKind::Member &&
        static_cast<const MemberExpr&>(*target).object &&
        static_cast<const MemberExpr&>(*target).object->kind == ExprKind::Super) {
      fail(assign.span, "assigning to super properties is not supported yet");
      compileValueOrUndefined(assign.value, assign.span);
      return;
    }
    if (target != nullptr && target->kind == ExprKind::Member) {
      compileMemberAssignment(static_cast<const MemberExpr&>(*target), assign);
      return;
    }
    if (target == nullptr || target->kind != ExprKind::Identifier) {
      fail(assign.span,
           "only identifier and member assignment targets are supported yet");
      compileValueOrUndefined(assign.value, assign.span);
      return;
    }
    const auto& identifier = static_cast<const IdentifierExpr&>(*target);
    Binding* binding = findBinding(identifier.name);
    if (binding == nullptr) {
      const std::optional<std::uint32_t> upvalue =
          ensureUpvalue(currentFunction_, identifier.name);
      if (!upvalue.has_value()) {
        const std::uint32_t nameIndex = nameConstantIndex(identifier.name);
        if (assign.op == AssignOp::Assign) {
          compileValueOrUndefined(assign.value, assign.span);
          emit(OpCode::Dup, 0, assign.span);
          emit(OpCode::StoreGlobal, nameIndex, assign.span);
        } else {
          emit(OpCode::LoadGlobal, nameIndex, assign.span);
          compileValueOrUndefined(assign.value, assign.span);
          emit(assignOpCode(assign.op), 0, assign.span);
          emit(OpCode::Dup, 0, assign.span);
          emit(OpCode::StoreGlobal, nameIndex, assign.span);
        }
        return;
      }
      if (assign.op == AssignOp::Assign) {
        compileValueOrUndefined(assign.value, assign.span);
        emit(OpCode::Dup, 0, assign.span);
        emit(OpCode::StoreUpvalue, *upvalue, assign.span);
      } else {
        emit(OpCode::LoadUpvalue, *upvalue, assign.span);
        compileValueOrUndefined(assign.value, assign.span);
        emit(assignOpCode(assign.op), 0, assign.span);
        emit(OpCode::Dup, 0, assign.span);
        emit(OpCode::StoreUpvalue, *upvalue, assign.span);
      }
      return;
    }
    if (binding->kind == VarKind::Const) {
      fail(assign.span, "cannot assign to " + quoteName(identifier.name) +
                            " because it is a constant");
    }
    const std::uint32_t slot = binding->slot;
    if (assign.op == AssignOp::Assign) {
      compileValueOrUndefined(assign.value, assign.span);
      emit(OpCode::Dup, 0, assign.span);
      emit(OpCode::StoreLocal, slot, assign.span);
      return;
    }
    emit(OpCode::LoadLocal, slot, assign.span);
    compileValueOrUndefined(assign.value, assign.span);
    emit(assignOpCode(assign.op), 0, assign.span);
    emit(OpCode::Dup, 0, assign.span);
    emit(OpCode::StoreLocal, slot, assign.span);
  }

  void compileUpdate(const UpdateExpr& update) {
    const Expr* target = unwrapParen(update.operand.get());
    if (target != nullptr && target->kind == ExprKind::Member) {
      compileMemberUpdate(static_cast<const MemberExpr&>(*target), update);
      return;
    }
    if (target == nullptr || target->kind != ExprKind::Identifier) {
      fail(update.span,
           "only identifier and member update targets are supported yet");
      emit(OpCode::PushUndefined, 0, update.span);
      return;
    }
    const auto& identifier = static_cast<const IdentifierExpr&>(*target);
    Binding* binding = findBinding(identifier.name);
    const OpCode arithmetic =
        update.op == UpdateOp::Increment ? OpCode::Add : OpCode::Subtract;

    if (binding == nullptr) {
      const std::optional<std::uint32_t> upvalue =
          ensureUpvalue(currentFunction_, identifier.name);
      if (!upvalue.has_value()) {
        const std::uint32_t nameIndex = nameConstantIndex(identifier.name);
        emit(OpCode::LoadGlobal, nameIndex, update.span);
        emit(OpCode::UnaryPlus, 0, update.span);
        if (update.prefix) {
          pushConstant(Value::number(1.0), update.span);
          emit(arithmetic, 0, update.span);
          emit(OpCode::Dup, 0, update.span);
          emit(OpCode::StoreGlobal, nameIndex, update.span);
        } else {
          emit(OpCode::Dup, 0, update.span);
          pushConstant(Value::number(1.0), update.span);
          emit(arithmetic, 0, update.span);
          emit(OpCode::StoreGlobal, nameIndex, update.span);
        }
        return;
      }
      emit(OpCode::LoadUpvalue, *upvalue, update.span);
      emit(OpCode::UnaryPlus, 0, update.span);
      if (update.prefix) {
        pushConstant(Value::number(1.0), update.span);
        emit(arithmetic, 0, update.span);
        emit(OpCode::Dup, 0, update.span);
        emit(OpCode::StoreUpvalue, *upvalue, update.span);
      } else {
        emit(OpCode::Dup, 0, update.span);
        pushConstant(Value::number(1.0), update.span);
        emit(arithmetic, 0, update.span);
        emit(OpCode::StoreUpvalue, *upvalue, update.span);
      }
      return;
    }

    if (binding->kind == VarKind::Const) {
      fail(update.span, "cannot assign to " + quoteName(identifier.name) +
                            " because it is a constant");
    }
    const std::uint32_t slot = binding->slot;
    // ++/-- 先做 ToNumber（字符串 "1" 也要变成 2），因此显式发射 UNARY_PLUS。
    emit(OpCode::LoadLocal, slot, update.span);
    emit(OpCode::UnaryPlus, 0, update.span);
    if (update.prefix) {
      pushConstant(Value::number(1.0), update.span);
      emit(arithmetic, 0, update.span);
      emit(OpCode::Dup, 0, update.span);
      emit(OpCode::StoreLocal, slot, update.span);
    } else {
      emit(OpCode::Dup, 0, update.span);
      pushConstant(Value::number(1.0), update.span);
      emit(arithmetic, 0, update.span);
      emit(OpCode::StoreLocal, slot, update.span);
    }
  }

  void compileCall(const CallExpr& call) {
    if (!call.callee) {
      emit(OpCode::PushUndefined, 0, call.span);
      return;
    }
    if (call.callee->kind == ExprKind::Super) {
      // super(...)：receiver 是 this，callee 是父类构造器（父原型上的 constructor）。
      if (!state().inDerivedConstructor) {
        fail(call.span, "super() is only valid in a derived class constructor");
      }
      emitThisValue(call.span);
      emit(OpCode::LoadSuper, 0, call.span);
      pushString(u"constructor", call.span);
      emit(OpCode::GetProperty, 0, call.span);
      emitCallArguments(call.arguments, call.span, OpCode::SuperCall,
                        OpCode::SuperCallArgs);
      return;
    }
    const bool methodCall = call.callee->kind == ExprKind::Member;
    if (methodCall) {
      const auto& member = static_cast<const MemberExpr&>(*call.callee);
      const bool superMember =
          member.object && member.object->kind == ExprKind::Super;
      if (superMember) {
        // super.m(...)：receiver 是 this，callee 从父原型（或父构造器）查找。
        if (!state().inClassMethod) {
          fail(call.span, "'super' is only valid inside class methods");
        }
        emitThisValue(call.span);
        emit(OpCode::LoadSuper, 0, call.span);
      } else if (member.object) {
        compileExpr(*member.object);
        emit(OpCode::Dup, 0, member.span);
      } else {
        emit(OpCode::PushUndefined, 0, member.span);
        emit(OpCode::Dup, 0, member.span);
      }
      compileMemberKey(member);
      emit(OpCode::GetProperty, 0, member.span);
    } else {
      compileExpr(*call.callee);
    }
    emitCallArguments(call.arguments, call.span,
                      methodCall ? OpCode::CallMethod : OpCode::Call,
                      methodCall ? OpCode::CallMethodArgs : OpCode::CallArgs);
  }

  void compileExpr(const Expr& expr) {
    switch (expr.kind) {
      case ExprKind::NullLiteral:
        emit(OpCode::PushNull, 0, expr.span);
        return;
      case ExprKind::BooleanLiteral:
        emit(static_cast<const BooleanLiteralExpr&>(expr).value ? OpCode::PushTrue
                                                                : OpCode::PushFalse,
             0, expr.span);
        return;
      case ExprKind::NumberLiteral:
        pushConstant(Value::number(static_cast<const NumberLiteralExpr&>(expr).value), expr.span);
        return;
      case ExprKind::StringLiteral:
        pushString(static_cast<const StringLiteralExpr&>(expr).value, expr.span);
        return;
      case ExprKind::TemplateLiteral: {
        const auto& literal = static_cast<const TemplateLiteralExpr&>(expr);
        if (literal.quasis.empty()) {
          pushString(u"", expr.span);
          return;
        }
        pushString(literal.quasis[0].cooked, expr.span);
        for (std::size_t index = 0; index < literal.substitutions.size(); ++index) {
          if (!literal.substitutions[index]) {
            continue;
          }
          compileExpr(*literal.substitutions[index]);
          emit(OpCode::Add, 0, literal.substitutions[index]->span);
          if (index + 1 < literal.quasis.size()) {
            pushString(literal.quasis[index + 1].cooked, expr.span);
            emit(OpCode::Add, 0, expr.span);
          }
        }
        return;
      }
      case ExprKind::Identifier:
        compileLoad(static_cast<const IdentifierExpr&>(expr).name, expr.span);
        return;
      case ExprKind::This:
        compileThis(static_cast<const ThisExpr&>(expr));
        return;
      case ExprKind::Super:
        unsupported(expr, "'super' must be followed by a property access or call");
        return;
      case ExprKind::Function:
        compileFunctionExpr(static_cast<const FunctionExpr&>(expr), false, true);
        return;
      case ExprKind::Arrow:
        compileFunctionExpr(static_cast<const FunctionExpr&>(expr), true, false);
        return;
      case ExprKind::Call:
        compileCall(static_cast<const CallExpr&>(expr));
        return;
      case ExprKind::Unary: {
        const auto& unary = static_cast<const UnaryExpr&>(expr);
        if (unary.op == UnaryOp::Delete) {
          const Expr* target = unwrapParen(unary.operand.get());
          if (target != nullptr && target->kind == ExprKind::Member) {
            const auto& member = static_cast<const MemberExpr&>(*target);
            if (member.object) {
              compileExpr(*member.object);
            } else {
              emit(OpCode::PushUndefined, 0, member.span);
            }
            compileMemberKey(member);
            emit(OpCode::DeleteProperty, 0, expr.span);
            return;
          }
          fail(expr.span, "'delete' only supports member expressions yet");
          emit(OpCode::PushFalse, 0, expr.span);
          return;
        }
        if (!unary.operand) {
          emit(OpCode::PushUndefined, 0, expr.span);
          return;
        }
        if (unary.op == UnaryOp::Typeof) {
          // typeof 未声明的名字不报错，直接得到 "undefined"（但 TDZ 仍会报错）。
          const Expr* operand = unwrapParen(unary.operand.get());
          if (operand != nullptr && operand->kind == ExprKind::Identifier) {
            const auto& identifier = static_cast<const IdentifierExpr&>(*operand);
            if (findBinding(identifier.name) == nullptr &&
                !ensureUpvalue(currentFunction_, identifier.name).has_value()) {
              // 未声明的名字：软读取全局，缺失时得到 undefined。
              emit(OpCode::LoadGlobal,
                   nameConstantIndex(identifier.name) | kGlobalSoftFlag, expr.span);
              emit(OpCode::TypeOf, 0, expr.span);
              return;
            }
          }
        }
        compileExpr(*unary.operand);
        switch (unary.op) {
          case UnaryOp::Void:
            emit(OpCode::Pop, 0, expr.span);
            emit(OpCode::PushUndefined, 0, expr.span);
            break;
          case UnaryOp::Typeof:
            emit(OpCode::TypeOf, 0, expr.span);
            break;
          case UnaryOp::Plus:
            emit(OpCode::UnaryPlus, 0, expr.span);
            break;
          case UnaryOp::Minus:
            emit(OpCode::Negate, 0, expr.span);
            break;
          case UnaryOp::BitNot:
            emit(OpCode::BitNot, 0, expr.span);
            break;
          case UnaryOp::Not:
            emit(OpCode::LogicalNot, 0, expr.span);
            break;
          case UnaryOp::Delete:
            break;  // 上面已拒绝
        }
        return;
      }
      case ExprKind::Binary: {
        const auto& binary = static_cast<const BinaryExpr&>(expr);
        if (!binary.left || !binary.right) {
          emit(OpCode::PushUndefined, 0, expr.span);
          return;
        }
        compileExpr(*binary.left);
        compileExpr(*binary.right);
        if (binary.op == BinaryOp::In) {
          emit(OpCode::In, 0, expr.span);
        } else if (binary.op == BinaryOp::InstanceOf) {
          emit(OpCode::InstanceOf, 0, expr.span);
        } else {
          emit(binaryOpCode(binary.op), 0, expr.span);
        }
        return;
      }
      case ExprKind::Logical: {
        const auto& logical = static_cast<const LogicalExpr&>(expr);
        if (!logical.left || !logical.right) {
          emit(OpCode::PushUndefined, 0, expr.span);
          return;
        }
        compileExpr(*logical.left);
        emit(OpCode::Dup, 0, expr.span);
        // 短路：保留左值或丢弃左值后取右值，两者最终都只在栈上留一个值。
        const std::size_t jump =
            emitJump(logical.isAnd ? OpCode::JumpIfFalse : OpCode::JumpIfTrue, expr.span);
        emit(OpCode::Pop, 0, expr.span);
        compileExpr(*logical.right);
        patchJump(jump, codeSize());
        return;
      }
      case ExprKind::Conditional: {
        const auto& conditional = static_cast<const ConditionalExpr&>(expr);
        if (!conditional.test || !conditional.consequent || !conditional.alternate) {
          emit(OpCode::PushUndefined, 0, expr.span);
          return;
        }
        compileExpr(*conditional.test);
        const std::size_t elseJump = emitJump(OpCode::JumpIfFalse, expr.span);
        compileExpr(*conditional.consequent);
        const std::size_t endJump = emitJump(OpCode::Jump, expr.span);
        patchJump(elseJump, codeSize());
        compileExpr(*conditional.alternate);
        patchJump(endJump, codeSize());
        return;
      }
      case ExprKind::Assignment:
        compileAssignment(static_cast<const AssignmentExpr&>(expr));
        return;
      case ExprKind::Update:
        compileUpdate(static_cast<const UpdateExpr&>(expr));
        return;
      case ExprKind::Sequence: {
        const auto& sequence = static_cast<const SequenceExpr&>(expr);
        if (sequence.expressions.empty()) {
          emit(OpCode::PushUndefined, 0, expr.span);
          return;
        }
        for (std::size_t index = 0; index < sequence.expressions.size(); ++index) {
          const ExprPtr& element = sequence.expressions[index];
          if (!element) {
            emit(OpCode::PushUndefined, 0, expr.span);
          } else {
            compileExpr(*element);
          }
          if (index + 1 < sequence.expressions.size()) {
            emit(OpCode::Pop, 0, expr.span);
          }
        }
        return;
      }
      case ExprKind::Paren: {
        const auto& paren = static_cast<const ParenExpr&>(expr);
        if (paren.expression) {
          compileExpr(*paren.expression);
        } else {
          emit(OpCode::PushUndefined, 0, expr.span);
        }
        return;
      }
      case ExprKind::ArrayLiteral:
        compileArrayLiteral(static_cast<const ArrayLiteralExpr&>(expr));
        return;
      case ExprKind::ObjectLiteral:
        compileObjectLiteral(static_cast<const ObjectLiteralExpr&>(expr));
        return;
      case ExprKind::Member:
        compileMemberLoad(static_cast<const MemberExpr&>(expr));
        return;
      case ExprKind::New:
        compileNew(static_cast<const NewExpr&>(expr));
        return;
      case ExprKind::Class:
        compileClassExpression(static_cast<const ClassExpr&>(expr));
        return;
      case ExprKind::Spread:
        unsupported(expr, "spread expressions are only supported in array literals");
        return;
    }
  }

  static OpCode assignOpCode(AssignOp op) {
    switch (op) {
      case AssignOp::Assign:
        return OpCode::Pop;  // 调用方已单列处理
      case AssignOp::Add:
        return OpCode::Add;
      case AssignOp::Subtract:
        return OpCode::Subtract;
      case AssignOp::Multiply:
        return OpCode::Multiply;
      case AssignOp::Divide:
        return OpCode::Divide;
      case AssignOp::Remainder:
        return OpCode::Remainder;
      case AssignOp::Power:
        return OpCode::Power;
      case AssignOp::ShiftLeft:
        return OpCode::ShiftLeft;
      case AssignOp::ShiftRight:
        return OpCode::ShiftRight;
      case AssignOp::ShiftRightUnsigned:
        return OpCode::ShiftRightUnsigned;
      case AssignOp::BitAnd:
        return OpCode::BitAnd;
      case AssignOp::BitXor:
        return OpCode::BitXor;
      case AssignOp::BitOr:
        return OpCode::BitOr;
    }
    return OpCode::PushUndefined;
  }

  static OpCode binaryOpCode(BinaryOp op) {
    switch (op) {
      case BinaryOp::Add:
        return OpCode::Add;
      case BinaryOp::Subtract:
        return OpCode::Subtract;
      case BinaryOp::Multiply:
        return OpCode::Multiply;
      case BinaryOp::Divide:
        return OpCode::Divide;
      case BinaryOp::Remainder:
        return OpCode::Remainder;
      case BinaryOp::Power:
        return OpCode::Power;
      case BinaryOp::ShiftLeft:
        return OpCode::ShiftLeft;
      case BinaryOp::ShiftRight:
        return OpCode::ShiftRight;
      case BinaryOp::ShiftRightUnsigned:
        return OpCode::ShiftRightUnsigned;
      case BinaryOp::Less:
        return OpCode::Less;
      case BinaryOp::Greater:
        return OpCode::Greater;
      case BinaryOp::LessEqual:
        return OpCode::LessEqual;
      case BinaryOp::GreaterEqual:
        return OpCode::GreaterEqual;
      case BinaryOp::Equal:
        return OpCode::Equal;
      case BinaryOp::NotEqual:
        return OpCode::NotEqual;
      case BinaryOp::StrictEqual:
        return OpCode::StrictEqual;
      case BinaryOp::StrictNotEqual:
        return OpCode::StrictNotEqual;
      case BinaryOp::BitAnd:
        return OpCode::BitAnd;
      case BinaryOp::BitXor:
        return OpCode::BitXor;
      case BinaryOp::BitOr:
        return OpCode::BitOr;
      case BinaryOp::In:
      case BinaryOp::InstanceOf:
        break;  // 调用方已拒绝
    }
    return OpCode::PushUndefined;
  }

  const SourceFile& source_;
  GcHeap& heap_;
  std::vector<Diagnostic>& diagnostics_;
  ModuleMode mode_ = ModuleMode::Script;
  std::optional<std::uint32_t> exportsSlot_;
  BytecodeModule module_;
  std::vector<FunctionState> functions_;
  std::size_t currentFunction_ = 0;
};

}  // namespace

CompileResult compileProgram(const Program& program, const SourceFile& source, GcHeap& heap,
                             CompileOptions options) {
  CompileResult result;
  std::vector<Diagnostic> diagnostics;
  Compiler compiler(source, heap, diagnostics, options);
  result.module = compiler.compileProgram(program);
  result.diagnostics = std::move(diagnostics);
  return result;
}

CompileResult compileExpression(const Expr& expression, const SourceFile& source, GcHeap& heap) {
  CompileResult result;
  std::vector<Diagnostic> diagnostics;
  Compiler compiler(source, heap, diagnostics, CompileOptions{});
  result.module = compiler.compileExpression(expression);
  result.diagnostics = std::move(diagnostics);
  return result;
}

}  // namespace bmts
