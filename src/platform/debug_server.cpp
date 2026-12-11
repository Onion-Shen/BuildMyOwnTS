#include "platform/debug_server.h"

#include <atomic>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <iostream>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#include "platform/debug_tools.h"
#include "platform/json_lite.h"
#include "runtime/conversions.h"
#include "runtime/utf16.h"
#include "vm/debugger.h"

namespace bmts {
namespace {

using jsonlite::Value;

// 帧局部变量的 variablesReference 偏移；普通对象句柄从 1 开始，不会冲突。
constexpr double kFrameReferenceBase = 1000000.0;

struct PauseBridge {
  std::atomic<Debugger*> debugger{nullptr};
  std::atomic<bool> active{true};
  std::mutex writeMutex;
};

class RequestQueue {
 public:
  void push(std::string line) {
    {
      std::lock_guard<std::mutex> lock(mutex_);
      lines_.push_back(std::move(line));
    }
    ready_.notify_one();
  }

  void close() {
    {
      std::lock_guard<std::mutex> lock(mutex_);
      closed_ = true;
    }
    ready_.notify_one();
  }

  std::optional<std::string> pop() {
    std::unique_lock<std::mutex> lock(mutex_);
    ready_.wait(lock, [this] { return closed_ || !lines_.empty(); });
    if (lines_.empty()) {
      return std::nullopt;
    }
    std::string line = std::move(lines_.front());
    lines_.pop_front();
    return line;
  }

 private:
  std::mutex mutex_;
  std::condition_variable ready_;
  std::deque<std::string> lines_;
  bool closed_ = false;
};

std::optional<double> idOf(const Value& request) {
  const Value* id = request.find("id");
  if (id == nullptr || !id->isNumber()) {
    return std::nullopt;
  }
  return id->number;
}

Value response(double id, Value result) {
  return jsonlite::object(
      {{"id", jsonlite::makeNumber(id)}, {"result", std::move(result)}});
}

Value errorResponse(double id, std::string message) {
  return jsonlite::object(
      {{"id", jsonlite::makeNumber(id)}, {"error", jsonlite::makeString(std::move(message))}});
}

Value event(std::string name, Value params) {
  return jsonlite::object(
      {{"event", jsonlite::makeString(std::move(name))}, {"params", std::move(params)}});
}

class Server {
 public:
  explicit Server(DebugTarget& target) : target_(target) {
    bridge_->debugger.store(target_.debugger.get());
  }

  ~Server() {
    bridge_->active.store(false);
    bridge_->debugger.store(nullptr);
  }

  int run() {
    if (target_.ready()) {
      target_.vm->setOutput([this](std::string_view text) {
        emit(event("output", jsonlite::object(
                                  {{"category", jsonlite::makeString("stdout")},
                                   {"text", jsonlite::makeString(std::string(text))}})));
      });
    }

    RequestQueue queue;
    std::thread reader([this, &queue] {
      std::string line;
      while (std::getline(std::cin, line)) {
        if (!line.empty() && line.back() == '\r') {
          line.pop_back();
        }
        if (line.empty()) {
          continue;
        }
        if (handleAsync(line)) {
          continue;
        }
        queue.push(line);
      }
      queue.close();
    });

    while (true) {
      std::optional<std::string> line = queue.pop();
      if (!line.has_value()) {
        break;
      }
      if (!dispatch(*line)) {
        break;
      }
    }
    bridge_->debugger.store(nullptr);
    reader.detach();
    return 0;
  }

 private:
  void emit(const Value& message) {
    std::lock_guard<std::mutex> lock(bridge_->writeMutex);
    std::cout << message.dump() << '\n' << std::flush;
  }

  // 读线程只处理 pause：执行线程可能正卡在 runLoop 里。
  bool handleAsync(const std::string& line) {
    std::optional<Value> request = Value::parse(line);
    if (!request.has_value() || !request->isObject()) {
      return false;
    }
    const Value* method = request->find("method");
    if (method == nullptr || !method->isString() || method->text != "pause") {
      return false;
    }
    Debugger* debugger = bridge_->debugger.load();
    if (debugger != nullptr) {
      debugger->requestPause();
    }
    if (!bridge_->active.load()) {
      return true;
    }
    if (const std::optional<double> id = idOf(*request); id.has_value()) {
      emit(response(*id, jsonlite::object({{"ok", jsonlite::makeBool(true)}})));
    }
    return true;
  }

  // 返回 false 表示会话结束。
  bool dispatch(const std::string& line) {
    std::optional<Value> request = Value::parse(line);
    if (!request.has_value() || !request->isObject()) {
      emit(event("output", jsonlite::object(
                                {{"category", jsonlite::makeString("stderr")},
                                 {"text", jsonlite::makeString("invalid JSON request\n")}})));
      return true;
    }
    const std::optional<double> id = idOf(*request);
    const Value* methodValue = request->find("method");
    if (methodValue == nullptr || !methodValue->isString()) {
      if (id.has_value()) {
        emit(errorResponse(*id, "missing method"));
      }
      return true;
    }
    const std::string& method = methodValue->text;
    const Value* paramsValue = request->find("params");
    const Value emptyParams = jsonlite::makeObject();
    const Value& params = paramsValue != nullptr && paramsValue->isObject() ? *paramsValue
                                                                           : emptyParams;
    const auto fail = [&](std::string message) {
      if (id.has_value()) {
        emit(errorResponse(*id, std::move(message)));
      }
    };

    if (method == "disconnect") {
      if (id.has_value()) {
        emit(response(*id, jsonlite::object({{"ok", jsonlite::makeBool(true)}})));
      }
      return false;
    }
    if (!target_.ready()) {
      std::string message = target_.loadError;
      if (message.empty()) {
        message = target_.renderDiagnostics();
      }
      if (message.empty()) {
        message = "the debug target failed to compile";
      }
      fail(std::move(message));
      return true;
    }
    if (method == "initialize") {
      if (id.has_value()) {
        emit(response(*id, jsonlite::object(
                               {{"file", jsonlite::makeString(target_.path)},
                                {"lines", jsonlite::makeNumber(
                                              static_cast<double>(target_.source->lineCount()))}})));
      }
      return true;
    }
    if (method == "setBreakpoints") {
      handleSetBreakpoints(params, fail, id);
      return true;
    }
    if (method == "setExceptionBreakpoints") {
      bool enabled = false;
      if (const Value* filters = params.find("filters");
          filters != nullptr && filters->isArray()) {
        for (const Value& filter : filters->items) {
          if (filter.isString() && (filter.text == "all" || filter.text == "uncaught")) {
            enabled = true;
          }
        }
      }
      enabled = params.boolOr("enabled", enabled);
      target_.debugger->setExceptionBreakpoints(enabled);
      if (id.has_value()) {
        emit(response(*id, jsonlite::object({{"ok", jsonlite::makeBool(true)}})));
      }
      return true;
    }
    if (method == "threads") {
      if (id.has_value()) {
        emit(response(*id, jsonlite::object(
                               {{"threads", jsonlite::makeArray({jsonlite::object(
                                                 {{"id", jsonlite::makeNumber(1)},
                                                  {"name", jsonlite::makeString("main")}})})}})));
      }
      return true;
    }
    if (method == "run") {
      if (started_) {
        fail("program already started");
        return true;
      }
      started_ = true;
      const bool stopOnEntry = params.boolOr("stopOnEntry", false);
      target_.debugger->setStopOnEntry(stopOnEntry);
      if (id.has_value()) {
        emit(response(*id, jsonlite::object({{"ok", jsonlite::makeBool(true)}})));
      }
      report(target_.vm->run(*target_.module));
      return true;
    }
    if (method == "continue" || method == "next" || method == "stepIn" ||
        method == "stepOut") {
      if (!target_.debugger->stop().stopped) {
        fail("program is not paused");
        return true;
      }
      if (method == "continue") {
        target_.debugger->resumeContinue();
      } else if (method == "next") {
        target_.debugger->resumeStep(StepMode::Over);
      } else if (method == "stepIn") {
        target_.debugger->resumeStep(StepMode::Into);
      } else {
        target_.debugger->resumeStep(StepMode::Out);
      }
      if (id.has_value()) {
        emit(response(*id, jsonlite::object({{"ok", jsonlite::makeBool(true)}})));
      }
      report(target_.vm->resume());
      return true;
    }
    if (method == "stackTrace") {
      handleStackTrace(params, fail, id);
      return true;
    }
    if (method == "scopes") {
      handleScopes(params, fail, id);
      return true;
    }
    if (method == "variables") {
      handleVariables(params, fail, id);
      return true;
    }
    if (method == "evaluate") {
      handleEvaluate(params, fail, id);
      return true;
    }
    fail("unknown method '" + method + "'");
    return true;
  }

  void handleSetBreakpoints(const Value& params, const auto& fail,
                            const std::optional<double>& id) {
    std::string file = params.stringOr("file", target_.path);
    std::vector<std::uint32_t> lines;
    if (const Value* list = params.find("lines"); list != nullptr && list->isArray()) {
      for (const Value& item : list->items) {
        if (item.isNumber() && item.number > 0) {
          lines.push_back(static_cast<std::uint32_t>(item.number));
        }
      }
    }
    const std::vector<BreakpointStatus> statuses =
        target_.debugger->setBreakpoints(file, lines);
    std::vector<Value> results;
    results.reserve(statuses.size());
    for (const BreakpointStatus& status : statuses) {
      results.push_back(jsonlite::object(
          {{"line", jsonlite::makeNumber(static_cast<double>(status.line))},
           {"verified", jsonlite::makeBool(status.verified)},
           {"message", jsonlite::makeString(status.message)}}));
    }
    (void)fail;
    if (id.has_value()) {
      emit(response(*id, jsonlite::object({{"breakpoints", jsonlite::makeArray(results)}})));
    }
  }

  void handleStackTrace(const Value& params, const auto& fail, const std::optional<double>& id) {
    (void)params;
    (void)fail;
    std::vector<Value> frames;
    for (const DebugFrameInfo& frame : target_.debugger->stackTrace()) {
      frames.push_back(jsonlite::object(
          {{"index", jsonlite::makeNumber(static_cast<double>(frame.index))},
           {"name", jsonlite::makeString(encodeUtf8(frame.name))},
           {"file", jsonlite::makeString(frame.location.file)},
           {"line", jsonlite::makeNumber(static_cast<double>(frame.location.line))},
           {"column", jsonlite::makeNumber(static_cast<double>(frame.location.column))}}));
    }
    if (id.has_value()) {
      emit(response(*id, jsonlite::object({{"frames", jsonlite::makeArray(frames)}})));
    }
  }

  void handleScopes(const Value& params, const auto& fail, const std::optional<double>& id) {
    (void)fail;
    const double frameId = params.numberOr("frameId", 0.0);
    const auto frameIndex = static_cast<std::size_t>(frameId);
    if (frameIndex >= target_.vm->frameCount()) {
      if (id.has_value()) {
        emit(errorResponse(*id, "invalid frame"));
      }
      return;
    }
    const double reference = kFrameReferenceBase + frameId;
    if (id.has_value()) {
      emit(response(*id, jsonlite::object(
                             {{"scopes", jsonlite::makeArray({jsonlite::object(
                                             {{"name", jsonlite::makeString("Locals")},
                                              {"variablesReference",
                                               jsonlite::makeNumber(reference)}})})}})));
    }
  }

  void handleVariables(const Value& params, const auto& fail, const std::optional<double>& id) {
    (void)fail;
    const double reference = params.numberOr("variablesReference", 0.0);
    std::vector<DebugVariable> variables;
    if (reference >= kFrameReferenceBase) {
      const auto frameIndex = static_cast<std::size_t>(reference - kFrameReferenceBase);
      variables = target_.debugger->locals(frameIndex);
    } else if (reference > 0.0) {
      variables =
          target_.debugger->properties(static_cast<std::uint64_t>(reference));
    }
    std::vector<Value> results;
    results.reserve(variables.size());
    for (const DebugVariable& variable : variables) {
      results.push_back(jsonlite::object(
          {{"name", jsonlite::makeString(encodeUtf8(variable.name))},
           {"value", jsonlite::makeString(variable.value)},
           {"type", jsonlite::makeString(variable.type)},
           {"variablesReference", jsonlite::makeNumber(static_cast<double>(variable.handle))}}));
    }
    if (id.has_value()) {
      emit(response(*id, jsonlite::object({{"variables", jsonlite::makeArray(results)}})));
    }
  }

  void handleEvaluate(const Value& params, const auto& fail, const std::optional<double>& id) {
    (void)fail;
    const std::string expression = params.stringOr("expression");
    if (expression.empty()) {
      if (id.has_value()) {
        emit(errorResponse(*id, "missing expression"));
      }
      return;
    }
    bmts::Value value;
    std::string error;
    if (!target_.debugger->evaluate(decodeUtf8(expression).text, value, error)) {
      if (id.has_value()) {
        emit(errorResponse(*id, error));
      }
      return;
    }
    const std::uint64_t handle = target_.debugger->handleFor(value);
    if (id.has_value()) {
      emit(response(*id, jsonlite::object(
                             {{"value", jsonlite::makeString(Debugger::formatValue(value))},
                              {"type", jsonlite::makeString(
                                           value.isObject() ? "object" : encodeUtf8(typeOf(value)))},
                              {"variablesReference",
                               jsonlite::makeNumber(static_cast<double>(handle))}})));
    }
  }

  void report(const RunResult& result) {
    if (result.status == RunStatus::Paused) {
      const DebugStop& stop = target_.debugger->stop();
      emit(event("stopped", jsonlite::object(
                                {{"reason", jsonlite::makeString(stop.reason)},
                                 {"file", jsonlite::makeString(stop.location.file)},
                                 {"line", jsonlite::makeNumber(
                                              static_cast<double>(stop.location.line))},
                                 {"column", jsonlite::makeNumber(
                                                static_cast<double>(stop.location.column))},
                                 {"depth", jsonlite::makeNumber(
                                               static_cast<double>(stop.depth))}})));
      return;
    }
    if (result.status == RunStatus::Failed) {
      emit(event("output", jsonlite::object(
                                {{"category", jsonlite::makeString("stderr")},
                                 {"text", jsonlite::makeString(result.error + "\n")}})));
    }
    emit(event("exited", jsonlite::object(
                              {{"code", jsonlite::makeNumber(
                                            result.status == RunStatus::Failed ? 1.0 : 0.0)}})));
    emit(event("terminated", jsonlite::object({})));
  }

  DebugTarget& target_;
  std::shared_ptr<PauseBridge> bridge_ = std::make_shared<PauseBridge>();
  bool started_ = false;
};

}  // namespace

int runDebugServer(const std::string& path, const std::vector<std::string>& modulePaths) {
  DebugTarget target;
  (void)prepareDebugTarget(path, modulePaths, target);
  Server server(target);
  return server.run();
}

}  // namespace bmts
