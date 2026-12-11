add_library(bmts_core STATIC
  bytecode/bytecode.cpp
  bytecode/closure.cpp
  bytecode/compiler.cpp
  bytecode/disassembler.cpp
  common/diagnostic.cpp
  common/source.cpp
  platform/static_modules.cpp
  runtime/conversions.cpp
  runtime/gc.cpp
  runtime/object.cpp
  runtime/string.cpp
  runtime/utf16.cpp
  runtime/value.cpp
  syntax/ast.cpp
  syntax/ast_printer.cpp
  syntax/lexer.cpp
  syntax/parser.cpp
  syntax/token.cpp
  vm/builtins.cpp
  vm/debugger.cpp
  vm/module.cpp
  vm/vm.cpp
)

target_include_directories(bmts_core PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(bmts_core PRIVATE bmts_warnings)
if(TARGET bmts_sanitizers)
  target_link_libraries(bmts_core PUBLIC bmts_sanitizers)
endif()

# 宿主平台层：文件系统模块加载器与 JSON。核心库不接触文件系统，
# 因此加载器、CLI 与测试都链接这个静态库而不是塞进 bmts_core。
add_library(bmts_host STATIC
  platform/json_lite.cpp
  platform/module_loader.cpp
)
target_include_directories(bmts_host PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(bmts_host PUBLIC bmts_core)
target_link_libraries(bmts_host PRIVATE bmts_warnings)

# 动态加载只属于 CLI 平台层；核心库保持与操作系统无关。
add_executable(bmts
  main.cpp
  platform/debug_cli.cpp
  platform/debug_server.cpp
  platform/debug_tools.cpp
  platform/native_loader.cpp
)
# 模块宿主必须导出完整运行时 ABI。静态库默认只拉入被引用的成员，
# 因此用 WHOLE_ARCHIVE，否则模块可能缺符号（如 defineModuleValue）。
target_link_libraries(bmts PRIVATE
  "$<LINK_LIBRARY:WHOLE_ARCHIVE,bmts_core>"
  "$<LINK_LIBRARY:WHOLE_ARCHIVE,bmts_stdlib>"
  bmts_host
  bmts_warnings
)
target_compile_definitions(bmts PRIVATE BMTS_VERSION="${PROJECT_VERSION}")

# 动态模块从宿主进程解析 bmts_core 符号（POSIX 的 dlopen 约定）：可执行文件
# 必须导出符号，且模块自身不静态链接核心库，避免出现两份 VM 类型。
set_target_properties(bmts PROPERTIES ENABLE_EXPORTS TRUE)

if(CMAKE_SYSTEM_NAME STREQUAL "iOS")
  target_compile_definitions(bmts PRIVATE BMTS_PLATFORM_IOS)
endif()
