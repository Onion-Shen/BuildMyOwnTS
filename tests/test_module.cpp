#include <cstddef>
#include <functional>
#include <string>
#include <string_view>
#include <vector>

#include "bytecode/compiler.h"
#include "common/source.h"
#include "harness.h"
#include "platform/static_modules.h"
#include "syntax/parser.h"
#include "vm/module.h"
#include "vm/vm.h"

namespace {

using namespace bmts;

struct RunOutcome {
  bool ok = false;
  std::string output;
  std::string error;
};

RunOutcome runScript(std::u16string_view text,
                     const std::function<void(Vm&)>& configure = {},
                     bool stressGc = false) {
  RunOutcome outcome;
  GcHeap heap;
  const SourceFile source("<module-test>", std::u16string(text));
  ParseResult parsed = parse(source);
  if (!parsed.diagnostics.empty() || parsed.program == nullptr) {
    outcome.error = "parse failure";
    return outcome;
  }
  CompileResult compiled = compileProgram(*parsed.program, source, heap);
  if (!compiled.diagnostics.empty()) {
    outcome.error = "compile failure";
    return outcome;
  }
  Vm vm(heap);
  vm.setOutput([&outcome](std::string_view text) { outcome.output.append(text); });
  if (stressGc) {
    vm.heap().setStressCollect(true);
  }
  if (configure) {
    configure(vm);
  }
  const RunResult result = vm.run(*compiled.module);
  outcome.ok = result.status == RunStatus::Completed;
  outcome.error = result.error;
  return outcome;
}

int g_counterInitCalls = 0;
int g_counterBump = 0;

bool counterBump(Vm&, const Value&, std::vector<Value>&, Value& result) {
  ++g_counterBump;
  result = Value::number(static_cast<double>(g_counterBump));
  return true;
}

bool counterInit(Vm& vm, GcRecord* exports) {
  ++g_counterInitCalls;
  return defineModuleFunction(vm, exports, u"bump", counterBump) &&
         defineModuleValue(exports, u"label", vm.makeString(u"counter"));
}

int g_stressInitCalls = 0;

bool identity(Vm&, const Value&, std::vector<Value>& args, Value& result) {
  result = args.empty() ? Value::undefined() : args[0];
  return true;
}

bool stressInit(Vm& vm, GcRecord* exports) {
  ++g_stressInitCalls;
  return defineModuleValue(exports, u"magic", Value::number(42.0)) &&
         defineModuleFunction(vm, exports, u"identity", identity);
}

bool throwingInit(Vm& vm, GcRecord*) { return vm.throwTypeError(u"boom"); }
bool silentFailureInit(Vm&, GcRecord*) { return false; }

bool staticModuleInit(Vm& vm, GcRecord* exports) {
  return defineModuleValue(exports, u"magic", Value::number(7.0));
}

const NativeModuleDescriptor kStaticDescriptor{"staticmod", "0.1.0", &staticModuleInit};

int g_installCalls = 0;
int g_installedInitCalls = 0;

bool doubleNumber(Vm&, const Value&, std::vector<Value>& args, Value& result) {
  result = Value::number(args.empty() ? 0.0 : args[0].asNumber() * 2.0);
  return true;
}

bool pluginInstall(Vm& vm) {
  ++g_installCalls;
  GcRecord* api = vm.makeObject();
  return vm.defineProperty(api, u"value", Value::number(5.0)) &&
         vm.defineProperty(api, u"twice", vm.makeNative(u"twice", doubleNumber)) &&
         vm.defineGlobal(u"pluginApi", Value::object(api));
}

bool pluginInit(Vm& vm, GcRecord* exports) {
  ++g_installedInitCalls;
  return defineModuleValue(exports, u"ok", Value::boolean(true));
}

const NativeModuleDescriptor kInstalledDescriptor{"installed", "1.0.0", &pluginInit,
                                                   &pluginInstall};
const NativeModuleDescriptor kGlobalOnlyDescriptor{"globalonly", "1.0.0", nullptr,
                                                    &pluginInstall};

bool failingInstall(Vm&) { return false; }
bool throwingInstall(Vm& vm) { return vm.throwTypeError(u"install boom"); }
bool otherInstall(Vm& vm) { return vm.defineGlobal(u"otherApi", Value::number(1.0)); }

bool dependentInit(Vm&, GcRecord* exports) {
  return defineModuleValue(exports, u"ok", Value::boolean(true));
}

const NativeModuleDescriptor kDependentDescriptor{"dependent", "1.0.0", &dependentInit,
                                                  nullptr};

bool parentInstall(Vm& vm) {
  return vm.registerModule(kDependentDescriptor) &&
         vm.defineGlobal(u"parentInstalled", Value::number(1.0));
}

const NativeModuleDescriptor kParentDescriptor{"parent", "1.0.0", nullptr,
                                               &parentInstall};

bool staticInstall(Vm& vm) {
  return vm.defineGlobal(u"staticInstalled", Value::number(9.0));
}

const NativeModuleDescriptor kStaticInstallDescriptor{"staticinstall", "0.1.0", nullptr,
                                                       &staticInstall};

void registerCounter(Vm& vm) {
  vm.registerModule(NativeModuleDescriptor{"counter", "1.0.0", &counterInit});
}

}  // namespace

BMTS_TEST(Module, require_instantiates_once_and_caches_exports) {
  g_counterInitCalls = 0;
  g_counterBump = 0;
  const RunOutcome outcome = runScript(
      u"const a = require(\"counter\");\n"
      u"const b = require(\"counter\");\n"
      u"console.log(a === b);\n"
      u"console.log(a.bump());\n"
      u"console.log(b.bump());\n"
      u"console.log(a.label);\n",
      registerCounter);
  BMTS_EXPECT_TRUE(outcome.ok);
  BMTS_EXPECT_EQ(outcome.output, std::string("true\n1\n2\ncounter\n"));
  BMTS_EXPECT_EQ(g_counterInitCalls, 1);
}

BMTS_TEST(Module, require_missing_module_throws_reference_error) {
  const RunOutcome outcome = runScript(u"require(\"nope\");\n");
  BMTS_EXPECT_FALSE(outcome.ok);
  BMTS_EXPECT_TRUE(outcome.error.find("cannot find module 'nope'") != std::string::npos);
  BMTS_EXPECT_TRUE(outcome.error.find("ReferenceError") != std::string::npos);
}

BMTS_TEST(Module, require_rejects_non_string_name) {
  const RunOutcome outcome = runScript(
      u"try {\n"
      u"  require(1);\n"
      u"} catch (error) {\n"
      u"  console.log(error.name);\n"
      u"}\n");
  BMTS_EXPECT_TRUE(outcome.ok);
  BMTS_EXPECT_EQ(outcome.output, std::string("TypeError\n"));
}

BMTS_TEST(Module, init_failure_propagates_thrown_error) {
  const RunOutcome outcome = runScript(
      u"try {\n"
      u"  require(\"bad\");\n"
      u"} catch (error) {\n"
      u"  console.log(error.message);\n"
      u"}\n",
      [](Vm& vm) {
        vm.registerModule(NativeModuleDescriptor{"bad", "1.0.0", &throwingInit});
      });
  BMTS_EXPECT_TRUE(outcome.ok);
  BMTS_EXPECT_EQ(outcome.output, std::string("boom\n"));
}

BMTS_TEST(Module, init_failure_without_error_gets_generic_message) {
  const RunOutcome outcome = runScript(
      u"try {\n"
      u"  require(\"silent\");\n"
      u"} catch (error) {\n"
      u"  console.log(error.message);\n"
      u"}\n",
      [](Vm& vm) {
        vm.registerModule(NativeModuleDescriptor{"silent", "1.0.0", &silentFailureInit});
      });
  BMTS_EXPECT_TRUE(outcome.ok);
  BMTS_EXPECT_EQ(outcome.output,
                 std::string("module 'silent' failed to initialize\n"));
}

BMTS_TEST(Module, exports_survive_stress_gc_and_init_runs_once) {
  g_stressInitCalls = 0;
  const RunOutcome outcome = runScript(
      u"let sum = 0;\n"
      u"let index = 0;\n"
      u"while (index < 300) {\n"
      u"  const mod = require(\"stressmod\");\n"
      u"  sum = sum + mod.magic + (mod.identity(1) === 1 ? 0 : 1000);\n"
      u"  index = index + 1;\n"
      u"}\n"
      u"console.log(sum);\n",
      [](Vm& vm) {
        vm.registerModule(NativeModuleDescriptor{"stressmod", "1.0.0", &stressInit});
      },
      true);
  BMTS_EXPECT_TRUE(outcome.ok);
  BMTS_EXPECT_EQ(outcome.output, std::string("12600\n"));
  BMTS_EXPECT_EQ(g_stressInitCalls, 1);
}

BMTS_TEST(Module, static_registration_feeds_require) {
  addStaticModule(&kStaticDescriptor);
  const RunOutcome outcome = runScript(
      u"console.log(require(\"staticmod\").magic);\n",
      [](Vm& vm) { (void)registerStaticModules(vm); });
  BMTS_EXPECT_TRUE(outcome.ok);
  BMTS_EXPECT_EQ(outcome.output, std::string("7\n"));
}

BMTS_TEST(Module, install_runs_at_registration_and_only_once) {
  g_installCalls = 0;
  g_installedInitCalls = 0;
  const RunOutcome outcome = runScript(
      u"console.log(pluginApi.value);\n"
      u"console.log(pluginApi.twice(pluginApi.value));\n"
      u"const mod = require(\"installed\");\n"
      u"console.log(mod.ok);\n",
      [](Vm& vm) {
        (void)vm.registerModule(kInstalledDescriptor);
        (void)vm.registerModule(kInstalledDescriptor);
      });
  BMTS_EXPECT_TRUE(outcome.ok);
  BMTS_EXPECT_EQ(outcome.output, std::string("5\n10\ntrue\n"));
  BMTS_EXPECT_EQ(g_installCalls, 1);
  BMTS_EXPECT_EQ(g_installedInitCalls, 1);
}

BMTS_TEST(Module, install_failure_reports_error) {
  GcHeap heap;
  Vm vm(heap);
  std::string error;
  const NativeModuleDescriptor failing{"installfail", "1.0.0", nullptr,
                                       &failingInstall};
  BMTS_EXPECT_FALSE(vm.registerModule(failing, &error));
  BMTS_EXPECT_TRUE(error.find("failed to install") != std::string::npos);

  error.clear();
  const NativeModuleDescriptor throwing{"installthrow", "1.0.0", nullptr,
                                         &throwingInstall};
  BMTS_EXPECT_FALSE(vm.registerModule(throwing, &error));
  BMTS_EXPECT_TRUE(error.find("install boom") != std::string::npos);
}

BMTS_TEST(Module, install_only_module_requires_empty_namespace) {
  g_installCalls = 0;
  const RunOutcome outcome = runScript(
      u"const scope = require(\"globalonly\");\n"
      u"console.log(Object.keys(scope).length);\n"
      u"console.log(pluginApi.value);\n",
      [](Vm& vm) { (void)vm.registerModule(kGlobalOnlyDescriptor); });
  BMTS_EXPECT_TRUE(outcome.ok);
  BMTS_EXPECT_EQ(outcome.output, std::string("0\n5\n"));
  BMTS_EXPECT_EQ(g_installCalls, 1);
}

BMTS_TEST(Module, duplicate_module_with_different_install_is_rejected) {
  GcHeap heap;
  Vm vm(heap);
  BMTS_EXPECT_TRUE(vm.registerModule(kInstalledDescriptor));
  std::string error;
  const NativeModuleDescriptor conflicting{"installed", "2.0.0", &pluginInit,
                                           &otherInstall};
  BMTS_EXPECT_FALSE(vm.registerModule(conflicting, &error));
  BMTS_EXPECT_TRUE(error.find("different hook") != std::string::npos);
}

BMTS_TEST(Module, install_can_register_dependencies) {
  const RunOutcome outcome = runScript(
      u"console.log(parentInstalled);\n"
      u"console.log(require(\"dependent\").ok);\n",
      [](Vm& vm) { (void)vm.registerModule(kParentDescriptor); });
  BMTS_EXPECT_TRUE(outcome.ok);
  BMTS_EXPECT_EQ(outcome.output, std::string("1\ntrue\n"));
}

BMTS_TEST(Module, static_install_runs_before_script) {
  addStaticModule(&kStaticInstallDescriptor);
  const RunOutcome outcome = runScript(
      u"console.log(staticInstalled);\n",
      [](Vm& vm) { (void)registerStaticModules(vm); });
  BMTS_EXPECT_TRUE(outcome.ok);
  BMTS_EXPECT_EQ(outcome.output, std::string("9\n"));
}
