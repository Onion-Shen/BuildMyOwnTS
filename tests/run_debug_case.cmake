# 运行 CLI 调试器或 NDJSON 调试服务器，并把输出与 golden 文本比较。
# 输入中的绝对 fixture 路径统一归一化为 tests/fixtures/，保证 golden 可移植。
if(NOT DEFINED BMTS_BIN OR NOT DEFINED APP OR NOT DEFINED INPUT OR NOT DEFINED GOLDEN OR
   NOT DEFINED FIXTURE_DIR OR NOT DEFINED MODE)
  message(FATAL_ERROR "missing arguments: BMTS_BIN/APP/INPUT/GOLDEN/FIXTURE_DIR/MODE")
endif()

if(MODE STREQUAL "cli")
  execute_process(
    COMMAND "${BMTS_BIN}" debug --batch "${INPUT}" "${APP}"
    OUTPUT_VARIABLE actual
    ERROR_VARIABLE errors
    RESULT_VARIABLE result)
elseif(MODE STREQUAL "server")
  execute_process(
    COMMAND "${BMTS_BIN}" --debug-serve "${APP}"
    INPUT_FILE "${INPUT}"
    OUTPUT_VARIABLE actual
    ERROR_VARIABLE errors
    RESULT_VARIABLE result)
else()
  message(FATAL_ERROR "unknown MODE '${MODE}'")
endif()

if(NOT result EQUAL 0)
  message(FATAL_ERROR "${MODE} exited with ${result}: ${errors}")
endif()

string(REPLACE "${FIXTURE_DIR}/" "tests/fixtures/" actual "${actual}")
file(READ "${GOLDEN}" expected)
if(NOT actual STREQUAL expected)
  message(FATAL_ERROR "output mismatch for ${MODE}\n--- expected ---\n${expected}\n--- actual ---\n${actual}")
endif()
