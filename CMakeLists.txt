cmake_minimum_required(VERSION 3.28)

project(BuildMyOwnTS VERSION 0.1.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

option(BMTS_BUILD_TESTS "Build the test suite" ON)
option(BMTS_WERROR "Treat compiler warnings as errors" ON)
option(BMTS_SANITIZE "Build with AddressSanitizer + UndefinedBehaviorSanitizer" OFF)

# 严格警告只作用于本项目代码。解释器本身零第三方依赖；测试使用仓库内的
# harness（tests/harness.h），CMake 仅作为构建工具，不进入产物依赖。
add_library(bmts_warnings INTERFACE)
if(MSVC)
  target_compile_options(bmts_warnings INTERFACE
    /W4
    /permissive-
    /utf-8        # 源码含中文注释，必须按 UTF-8 解析
    /Zc:__cplusplus
  )
else()
  target_compile_options(bmts_warnings INTERFACE
    -Wall
    -Wextra
    -Wpedantic
    -Wshadow
    -Wconversion
    -Wsign-conversion
    -Wnon-virtual-dtor
    -Wold-style-cast
    -Wcast-qual
  )
endif()

if(BMTS_WERROR)
  if(MSVC)
    target_compile_options(bmts_warnings INTERFACE /WX)
  else()
    target_compile_options(bmts_warnings INTERFACE -Werror)
  endif()
endif()

# Debug 的语义与 Release 完全相同，Sanitizer 只增加检查，不改变行为。
# 仅 Clang/GCC 提供 ASan+UBSan；MSVC 等平台忽略该选项（构建仍然有效）。
if(BMTS_SANITIZE)
  if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
    add_library(bmts_sanitizers INTERFACE)
    target_compile_options(bmts_sanitizers INTERFACE
      -fsanitize=address,undefined
      -fno-omit-frame-pointer
      -fno-sanitize-recover=undefined
    )
    target_link_options(bmts_sanitizers INTERFACE -fsanitize=address,undefined)
  else()
    message(STATUS "BMTS_SANITIZE=ON is ignored: only Clang and GCC are supported")
  endif()
endif()

add_subdirectory(plugins)
add_subdirectory(src)

if(BMTS_BUILD_TESTS)
  enable_testing()
  add_subdirectory(tests)
endif()
