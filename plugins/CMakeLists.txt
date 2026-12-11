# 第一方插件库：与核心分离编译，只通过 vm/module.h 与 Vm 服务面接触。
# 静态库必须整体归档链接，否则插件翻译单元里的 BMTS_STATIC_NATIVE_MODULE
# 初始化器会被链接器丢弃。
add_library(bmts_stdlib STATIC
  stdlib/math.cpp
)

target_include_directories(bmts_stdlib PRIVATE ${PROJECT_SOURCE_DIR}/src)
target_link_libraries(bmts_stdlib PRIVATE bmts_warnings)
if(TARGET bmts_sanitizers)
  target_link_libraries(bmts_stdlib PUBLIC bmts_sanitizers)
endif()
