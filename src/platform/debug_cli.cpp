#include "platform/debug_cli.h"

#include <algorithm>
#include <cctype>
#include <cstddef>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

#include "platform/debug_tools.h"
#include "runtime/utf16.h"
#include "vm/debugger.h"

namespace bmts {
namespace {

std::string trim(std::string_view text) {
  std::size_t begin = 0;
  std::size_t end = text.size();
  while (begin < end && std::isspace(static_cast<unsigned char>(text[begin])) != 0) {
    ++begin;
  }
  while (end > begin && std::isspace(static_cast<unsigned char>(text[end - 1])) != 0) {
    --end;
  }
  return std::string(text.substr(begin, end - begin));
}

std::string baseName(const std::string& path) {
  const std::size_t slash = path.find_last_of("/\\");
  return slash == std::string::npos ? path : path.substr(slash + 1);
}

std::string lineText(const DebugTarget& target, std::uint32_t line) {
  if (!target.source.has_value()) {
    return {};
  }
  return encodeUtf8(target.source->line(line));
}

void printLocation(std::ostream& out, const std::string& file, std::uint32_t line) {
  out << file << ':' << line;
}

class Repl {
 public:
  Repl(DebugTarget& target, const std::string& batchPath)
      : target_(target), batchPath_(batchPath) {}

  int run() {
    std::ifstream batch;
    if (!batchPath_.empty()) {
      batch.open(batchPath_);
      if (!batch) {
        std::cerr << "bmts: cannot read command file '" << batchPath_ << "'\n";
        return 2;
      }
    }
    std::istream& input = batchPath_.empty() ? std::cin : batch;
    std::string line;
    while (true) {
      std::cout << "(bmts) " << std::flush;
      if (!std::getline(input, line)) {
        std::cout << '\n';
        break;
      }
      if (!batchPath_.empty()) {
        std::cout << line << '\n';
      }
      if (handle(line)) {
        break;
      }
    }
    return 0;
  }

 private:
  // 返回 true 表示退出 REPL。
  bool handle(const std::string& raw) {
    const std::string command = trim(raw);
    if (command.empty()) {
      return false;
    }
    const std::size_t space = command.find_first_of(" \t");
    const std::string name = command.substr(0, space);
    const std::string argument =
        space == std::string::npos ? std::string{} : trim(command.substr(space + 1));

    if (name == "quit" || name == "q" || name == "exit") {
      return true;
    }
    if (name == "help" || name == "h") {
      printHelp();
      return false;
    }
    if (name == "break" || name == "b") {
      handleBreak(argument);
      return false;
    }
    if (name == "run" || name == "r") {
      handleRun();
      return false;
    }
    if (name == "continue" || name == "c") {
      resumeWith(StepMode::Continue);
      return false;
    }
    if (name == "next" || name == "n") {
      resumeWith(StepMode::Over);
      return false;
    }
    if (name == "step" || name == "s") {
      resumeWith(StepMode::Into);
      return false;
    }
    if (name == "finish" || name == "f") {
      resumeWith(StepMode::Out);
      return false;
    }
    if (name == "bt") {
      printBacktrace();
      return false;
    }
    if (name == "frame") {
      selectFrame(argument);
      return false;
    }
    if (name == "locals" || name == "l") {
      printLocals();
      return false;
    }
    if (name == "print" || name == "p") {
      printExpression(argument);
      return false;
    }
    if (name == "list") {
      printList(argument);
      return false;
    }
    std::cout << "unknown command '" << name << "' (type 'help')\n";
    return false;
  }

  void printHelp() {
    std::cout << "commands: break <file>:<line> | run | continue | next | step | finish\n"
              << "          bt | frame <n> | locals | print <expr> | list [line] | quit\n";
  }

  bool paused() const { return target_.debugger->stop().stopped; }

  void handleBreak(const std::string& argument) {
    if (argument.empty()) {
      std::cout << "usage: break <file>:<line> or break <line>\n";
      return;
    }
    std::string file = target_.path;
    std::string linePart = argument;
    const std::size_t colon = argument.rfind(':');
    if (colon != std::string::npos) {
      const std::string given = argument.substr(0, colon);
      if (given != target_.path && given != baseName(target_.path)) {
        std::cout << "breakpoints must target " << target_.path << '\n';
        return;
      }
      linePart = argument.substr(colon + 1);
    }
    const long parsed = std::strtol(linePart.c_str(), nullptr, 10);
    if (parsed <= 0) {
      std::cout << "invalid line '" << linePart << "'\n";
      return;
    }
    const auto line = static_cast<std::uint32_t>(parsed);
    if (std::find(lines_.begin(), lines_.end(), line) == lines_.end()) {
      lines_.push_back(line);
    }
    const std::vector<BreakpointStatus> statuses =
        target_.debugger->setBreakpoints(file, lines_);
    ++nextId_;
    for (const BreakpointStatus& status : statuses) {
      if (status.line != line) {
        continue;
      }
      std::cout << "breakpoint " << nextId_ << " at ";
      printLocation(std::cout, file, line);
      if (!status.verified) {
        std::cout << " (unverified: " << status.message << ')';
      }
      std::cout << '\n';
    }
  }

  void handleRun() {
    if (started_) {
      std::cout << (finished_ ? "program has already exited\n" : "program is already running\n");
      return;
    }
    started_ = true;
    selected_ = 0;
    report(target_.vm->run(*target_.module));
  }

  void resumeWith(StepMode mode) {
    if (!paused()) {
      std::cout << "program is not paused\n";
      return;
    }
    if (mode == StepMode::Continue) {
      target_.debugger->resumeContinue();
    } else {
      target_.debugger->resumeStep(mode);
    }
    report(target_.vm->resume());
  }

  void report(const RunResult& result) {
    if (result.status == RunStatus::Paused) {
      selected_ = 0;
      printStop();
      return;
    }
    finished_ = true;
    if (result.status == RunStatus::Failed) {
      std::cout << "runtime error: " << result.error << '\n';
      std::cout << "program exited with code 1\n";
    } else {
      std::cout << "program exited with code 0\n";
    }
  }

  void printStop() {
    const DebugStop& stop = target_.debugger->stop();
    std::cout << "paused at ";
    printLocation(std::cout, stop.location.file, stop.location.line);
    if (stop.reason != "breakpoint") {
      std::cout << " (" << stop.reason << ')';
    }
    std::cout << '\n';
    printSourceLine(stop.location.line);
  }

  void printSourceLine(std::uint32_t line) {
    if (line == 0) {
      return;
    }
    std::cout << std::setw(5) << line << " | " << lineText(target_, line) << '\n';
  }

  void printBacktrace() {
    if (!paused()) {
      std::cout << "program is not paused\n";
      return;
    }
    const std::vector<DebugFrameInfo> frames = target_.debugger->stackTrace();
    for (std::size_t index = 0; index < frames.size(); ++index) {
      const DebugFrameInfo& frame = frames[index];
      std::cout << '#' << index << "  " << encodeUtf8(frame.name) << "  ";
      printLocation(std::cout, frame.location.file, frame.location.line);
      std::cout << '\n';
    }
  }

  void selectFrame(const std::string& argument) {
    if (!paused()) {
      std::cout << "program is not paused\n";
      return;
    }
    const std::vector<DebugFrameInfo> frames = target_.debugger->stackTrace();
    const long index = std::strtol(argument.c_str(), nullptr, 10);
    if (argument.empty() || index < 0 || static_cast<std::size_t>(index) >= frames.size()) {
      std::cout << "invalid frame; use 'bt' to list frames\n";
      return;
    }
    selected_ = static_cast<std::size_t>(index);
    const DebugFrameInfo& frame = frames[selected_];
    std::cout << '#' << selected_ << " " << encodeUtf8(frame.name) << " at ";
    printLocation(std::cout, frame.location.file, frame.location.line);
    std::cout << '\n';
  }

  void printLocals() {
    if (!paused()) {
      std::cout << "program is not paused\n";
      return;
    }
    const std::vector<DebugFrameInfo> frames = target_.debugger->stackTrace();
    if (selected_ >= frames.size()) {
      selected_ = 0;
    }
    const std::vector<DebugVariable> variables =
        target_.debugger->locals(frames[selected_].index);
    if (variables.empty()) {
      std::cout << "(no locals)\n";
      return;
    }
    for (const DebugVariable& variable : variables) {
      std::cout << encodeUtf8(variable.name) << " = " << variable.value << '\n';
    }
  }

  void printExpression(const std::string& argument) {
    if (!paused()) {
      std::cout << "program is not paused\n";
      return;
    }
    if (argument.empty()) {
      std::cout << "usage: print <expression>\n";
      return;
    }
    Value value;
    std::string error;
    const Utf8DecodeResult decoded = decodeUtf8(argument);
    if (!target_.debugger->evaluate(decoded.text, value, error)) {
      std::cout << "error: " << error << '\n';
      return;
    }
    std::cout << Debugger::formatValue(value) << '\n';
  }

  void printList(const std::string& argument) {
    std::uint32_t center = 0;
    if (!argument.empty()) {
      const long parsed = std::strtol(argument.c_str(), nullptr, 10);
      if (parsed <= 0) {
        std::cout << "invalid line '" << argument << "'\n";
        return;
      }
      center = static_cast<std::uint32_t>(parsed);
    } else if (paused()) {
      const std::vector<DebugFrameInfo> frames = target_.debugger->stackTrace();
      if (selected_ < frames.size()) {
        center = frames[selected_].location.line;
      }
    }
    if (center == 0 || !target_.source.has_value()) {
      std::cout << "no current location; use 'list <line>'\n";
      return;
    }
    const std::uint32_t total = target_.source->lineCount();
    const std::uint32_t first = center > 2 ? center - 2 : 1;
    const std::uint32_t last = std::min(total, center + 2);
    for (std::uint32_t line = first; line <= last; ++line) {
      std::cout << (line == center ? '>' : ' ') << std::setw(4) << line << " | "
                << lineText(target_, line) << '\n';
    }
  }

  DebugTarget& target_;
  std::string batchPath_;
  std::vector<std::uint32_t> lines_;
  std::size_t nextId_ = 0;
  bool started_ = false;
  bool finished_ = false;
  std::size_t selected_ = 0;
};

}  // namespace

int runDebugCli(const std::string& path, const std::vector<std::string>& modulePaths,
                const std::string& batchPath) {
  DebugTarget target;
  if (!prepareDebugTarget(path, modulePaths, target)) {
    if (!target.loadError.empty()) {
      std::cerr << "bmts: " << target.loadError << '\n';
    } else {
      std::cout << target.renderDiagnostics();
    }
    return 1;
  }
  Repl repl(target, batchPath);
  return repl.run();
}

}  // namespace bmts
