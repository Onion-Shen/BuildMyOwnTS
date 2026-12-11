# 测试使用仓库内的零依赖 harness（tests/harness.h），不拉取任何第三方库。
add_executable(bmts_tests
  harness.cpp
  test_ast_printer.cpp
  test_bytecode.cpp
  test_debugger.cpp
  test_diagnostic.cpp
  test_gc.cpp
  test_lexer.cpp
  test_module.cpp
  test_modules.cpp
  test_parser.cpp
  test_source.cpp
  test_utf16.cpp
  test_value.cpp
  test_vm.cpp
)
target_link_libraries(bmts_tests PRIVATE
  "$<LINK_LIBRARY:WHOLE_ARCHIVE,bmts_core>"
  "$<LINK_LIBRARY:WHOLE_ARCHIVE,bmts_stdlib>"
  bmts_host
)
target_include_directories(bmts_tests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
target_compile_definitions(bmts_tests PRIVATE
  BMTS_FIXTURE_DIR="${CMAKE_CURRENT_SOURCE_DIR}/fixtures")

add_test(NAME unit COMMAND bmts_tests)

add_test(NAME cli.version COMMAND bmts version)
set_tests_properties(cli.version PROPERTIES PASS_REGULAR_EXPRESSION "bmts ${PROJECT_VERSION}")

add_test(NAME cli.check_ok COMMAND bmts check ${CMAKE_CURRENT_SOURCE_DIR}/fixtures/hello.ts)
set_tests_properties(cli.check_ok PROPERTIES
  PASS_REGULAR_EXPRESSION "hello.ts: [0-9]+ UTF-16 code units, [0-9]+ lines")

add_test(NAME cli.check_invalid COMMAND bmts check ${CMAKE_CURRENT_SOURCE_DIR}/fixtures/invalid_utf8.ts)
set_tests_properties(cli.check_invalid PROPERTIES WILL_FAIL TRUE)

add_test(NAME cli.tokens COMMAND bmts tokens ${CMAKE_CURRENT_SOURCE_DIR}/fixtures/hello.ts)
set_tests_properties(cli.tokens PROPERTIES PASS_REGULAR_EXPRESSION "Keyword +const")

add_test(NAME cli.check_lex_error COMMAND bmts check ${CMAKE_CURRENT_SOURCE_DIR}/fixtures/lex_error.ts)
set_tests_properties(cli.check_lex_error PROPERTIES WILL_FAIL TRUE)

add_test(NAME cli.ast COMMAND bmts ast ${CMAKE_CURRENT_SOURCE_DIR}/fixtures/hello.ts)
set_tests_properties(cli.ast PROPERTIES PASS_REGULAR_EXPRESSION "VariableStmt const")

add_test(NAME cli.check_parse_error COMMAND bmts check ${CMAKE_CURRENT_SOURCE_DIR}/fixtures/syntax_error.ts)
set_tests_properties(cli.check_parse_error PROPERTIES WILL_FAIL TRUE)

add_test(NAME cli.disasm COMMAND bmts disasm ${CMAKE_CURRENT_SOURCE_DIR}/fixtures/expressions.ts)
set_tests_properties(cli.disasm PROPERTIES PASS_REGULAR_EXPRESSION "MULTIPLY")

add_test(NAME cli.run COMMAND bmts run ${CMAKE_CURRENT_SOURCE_DIR}/fixtures/expressions.ts)

add_test(NAME cli.disasm_script COMMAND bmts disasm ${CMAKE_CURRENT_SOURCE_DIR}/fixtures/script.ts)
set_tests_properties(cli.disasm_script PROPERTIES PASS_REGULAR_EXPRESSION "STORE_LOCAL")

add_test(NAME cli.run_script COMMAND bmts run ${CMAKE_CURRENT_SOURCE_DIR}/fixtures/script.ts)

add_test(NAME cli.disasm_functions COMMAND bmts disasm ${CMAKE_CURRENT_SOURCE_DIR}/fixtures/functions.ts)
set_tests_properties(cli.disasm_functions PROPERTIES PASS_REGULAR_EXPRESSION "LOAD_UPVALUE")

add_test(NAME cli.run_functions COMMAND bmts run ${CMAKE_CURRENT_SOURCE_DIR}/fixtures/functions.ts)

add_test(NAME cli.disasm_objects COMMAND bmts disasm ${CMAKE_CURRENT_SOURCE_DIR}/fixtures/objects.ts)
set_tests_properties(cli.disasm_objects PROPERTIES PASS_REGULAR_EXPRESSION "SET_PROPERTY")

add_test(NAME cli.run_objects COMMAND bmts run ${CMAKE_CURRENT_SOURCE_DIR}/fixtures/objects.ts)

add_test(NAME cli.disasm_classes COMMAND bmts disasm ${CMAKE_CURRENT_SOURCE_DIR}/fixtures/classes.ts)
set_tests_properties(cli.disasm_classes PROPERTIES PASS_REGULAR_EXPRESSION "CALL_METHOD")

add_test(NAME cli.run_classes COMMAND bmts run ${CMAKE_CURRENT_SOURCE_DIR}/fixtures/classes.ts)

add_test(NAME cli.run_es6 COMMAND bmts run ${CMAKE_CURRENT_SOURCE_DIR}/fixtures/es6.ts)
set_tests_properties(cli.run_es6 PROPERTIES
  PASS_REGULAR_EXPRESSION "Rex speaks woof\r?\n3 4 13\r?\n\\{\"a\":1,\"b\":2\\}\r?\n1,2,3\r?\n005\r?\n\\{\"ok\":true\\}")

add_test(NAME cli.disasm_exceptions COMMAND bmts disasm ${CMAKE_CURRENT_SOURCE_DIR}/fixtures/exceptions.ts)
set_tests_properties(cli.disasm_exceptions PROPERTIES PASS_REGULAR_EXPRESSION "ENTER_TRY")

add_test(NAME cli.run_exceptions COMMAND bmts run ${CMAKE_CURRENT_SOURCE_DIR}/fixtures/exceptions.ts)
set_tests_properties(cli.run_exceptions PROPERTIES PASS_REGULAR_EXPRESSION "ReferenceError")

# 源码模块：ESM/CJS、package.json exports、循环依赖与缺失模块。
add_test(NAME cli.run_modules_esm
  COMMAND bmts run ${CMAKE_CURRENT_SOURCE_DIR}/fixtures/modules/entry_esm.mjs)
set_tests_properties(cli.run_modules_esm PROPERTIES
  PASS_REGULAR_EXPRESSION "6 2 3 8")

add_test(NAME cli.run_modules_cjs
  COMMAND bmts run ${CMAKE_CURRENT_SOURCE_DIR}/fixtures/modules/entry_cjs.cjs)
set_tests_properties(cli.run_modules_cjs PROPERTIES
  PASS_REGULAR_EXPRESSION "cjs ran object true")

add_test(NAME cli.run_modules_package
  COMMAND bmts run ${CMAKE_CURRENT_SOURCE_DIR}/fixtures/modules/pkg/entry.mjs)
set_tests_properties(cli.run_modules_package PROPERTIES
  PASS_REGULAR_EXPRESSION "demo 7 8")

add_test(NAME cli.run_modules_cycle
  COMMAND bmts run ${CMAKE_CURRENT_SOURCE_DIR}/fixtures/modules/entry_cycle.mjs)
set_tests_properties(cli.run_modules_cycle PROPERTIES
  PASS_REGULAR_EXPRESSION "b sees function")

add_test(NAME cli.run_modules_missing
  COMMAND bmts run ${CMAKE_CURRENT_SOURCE_DIR}/fixtures/modules/entry_missing.mjs)
set_tests_properties(cli.run_modules_missing PROPERTIES WILL_FAIL TRUE)

add_test(NAME cli.disasm_modules_esm
  COMMAND bmts disasm ${CMAKE_CURRENT_SOURCE_DIR}/fixtures/modules/entry_esm.mjs)
set_tests_properties(cli.disasm_modules_esm PROPERTIES
  PASS_REGULAR_EXPRESSION "IMPORT_MODULE")

add_test(NAME cli.disasm_builtins COMMAND bmts disasm ${CMAKE_CURRENT_SOURCE_DIR}/fixtures/builtins.ts)
set_tests_properties(cli.disasm_builtins PROPERTIES PASS_REGULAR_EXPRESSION "ITERATE")

add_test(NAME cli.run_builtins COMMAND bmts run ${CMAKE_CURRENT_SOURCE_DIR}/fixtures/builtins.ts)
set_tests_properties(cli.run_builtins PROPERTIES PASS_REGULAR_EXPRESSION "6:4")

add_test(NAME cli.eval_closure COMMAND bmts eval "(function (n) { let f = () => n + 1; return f(); })(41)")
set_tests_properties(cli.eval_closure PROPERTIES PASS_REGULAR_EXPRESSION "^42")

add_test(NAME cli.eval_call_error COMMAND bmts eval "(1)()")
set_tests_properties(cli.eval_call_error PROPERTIES WILL_FAIL TRUE)

add_test(NAME cli.eval COMMAND bmts eval "40 + 2")
set_tests_properties(cli.eval PROPERTIES PASS_REGULAR_EXPRESSION "^42")

add_test(NAME cli.eval_error COMMAND bmts eval "missing + 1")
set_tests_properties(cli.eval_error PROPERTIES WILL_FAIL TRUE)

# M9：原生扩展模块。模块不链接核心库，符号从宿主可执行文件解析；
# Windows 的导入库机制与之不同，这里只在 POSIX 上构建动态库测试。
if(NOT WIN32)
  add_library(bmts_test_mathx MODULE native/mathx_module.cpp)
  target_include_directories(bmts_test_mathx PRIVATE ${PROJECT_SOURCE_DIR}/src)
  target_link_libraries(bmts_test_mathx PRIVATE bmts_warnings)
  if(TARGET bmts_sanitizers)
    target_link_libraries(bmts_test_mathx PRIVATE bmts_sanitizers)
  endif()
  if(APPLE)
    target_link_options(bmts_test_mathx PRIVATE "LINKER:-undefined,dynamic_lookup")
  endif()

  add_test(NAME cli.run_native_module COMMAND bmts run
    --module $<TARGET_FILE:bmts_test_mathx>
    ${CMAKE_CURRENT_SOURCE_DIR}/fixtures/native_module.ts)
  set_tests_properties(cli.run_native_module PROPERTIES
    PASS_REGULAR_EXPRESSION "1\\.0\\.0\r?\n8\r?\n6\r?\n10\r?\n1\\.0\\.0\r?\n21")

  add_test(NAME cli.run_native_module_missing COMMAND bmts run
    --module ${CMAKE_CURRENT_SOURCE_DIR}/fixtures/does_not_exist${CMAKE_SHARED_MODULE_SUFFIX}
    ${CMAKE_CURRENT_SOURCE_DIR}/fixtures/native_module.ts)
  set_tests_properties(cli.run_native_module_missing PROPERTIES WILL_FAIL TRUE)
endif()

# 调试器 golden 测试：CLI 批处理模式与 NDJSON 服务器共用同一份归一化脚本。
add_test(NAME cli.debug_batch COMMAND ${CMAKE_COMMAND}
  -DBMTS_BIN=$<TARGET_FILE:bmts>
  -DMODE=cli
  -DFIXTURE_DIR=${CMAKE_CURRENT_SOURCE_DIR}/fixtures
  -DAPP=${CMAKE_CURRENT_SOURCE_DIR}/fixtures/debug_app.js
  -DINPUT=${CMAKE_CURRENT_SOURCE_DIR}/fixtures/debug_commands.txt
  -DGOLDEN=${CMAKE_CURRENT_SOURCE_DIR}/fixtures/debug_expected.txt
  -P ${CMAKE_CURRENT_SOURCE_DIR}/run_debug_case.cmake)

add_test(NAME cli.debug_server COMMAND ${CMAKE_COMMAND}
  -DBMTS_BIN=$<TARGET_FILE:bmts>
  -DMODE=server
  -DFIXTURE_DIR=${CMAKE_CURRENT_SOURCE_DIR}/fixtures
  -DAPP=${CMAKE_CURRENT_SOURCE_DIR}/fixtures/debug_app.js
  -DINPUT=${CMAKE_CURRENT_SOURCE_DIR}/fixtures/debug_server_input.ndjson
  -DGOLDEN=${CMAKE_CURRENT_SOURCE_DIR}/fixtures/debug_server_expected.txt
  -P ${CMAKE_CURRENT_SOURCE_DIR}/run_debug_case.cmake)

add_test(NAME cli.debug_syntax_error COMMAND bmts debug
  ${CMAKE_CURRENT_SOURCE_DIR}/fixtures/syntax_error.ts)
set_tests_properties(cli.debug_syntax_error PROPERTIES WILL_FAIL TRUE)

# DAP 适配器端到端测试：需要 Node ≥ 22.18（原生类型剥离），缺失或过旧时跳过。
find_program(BMTS_NODE NAMES node)
if(BMTS_NODE)
  execute_process(
    COMMAND "${BMTS_NODE}" -e
      "const [a,b]=process.versions.node.split('.').map(Number);process.exit(a>22||(a===22&&b>=18)?0:1)"
    RESULT_VARIABLE BMTS_NODE_OK)
  if(BMTS_NODE_OK EQUAL 0)
    add_test(NAME cli.dap_adapter
      COMMAND ${CMAKE_COMMAND} -E env BMTS_BIN=$<TARGET_FILE:bmts>
        "${BMTS_NODE}" --test ${CMAKE_SOURCE_DIR}/tools/dap-adapter/test/session.test.ts)
    set_tests_properties(cli.dap_adapter PROPERTIES
      WORKING_DIRECTORY ${CMAKE_SOURCE_DIR})
  else()
    message(STATUS "Node ${BMTS_NODE} is older than 22.18; skipping cli.dap_adapter")
  endif()
else()
  message(STATUS "node not found; skipping cli.dap_adapter")
endif()
