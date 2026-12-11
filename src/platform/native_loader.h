#pragma once

#include <string>

namespace bmts {

class Vm;

// 把动态库路径加载并注册进 VM。库必须导出：
//   bmts_native_module_abi()  —— 返回 kNativeModuleAbiVersion
//   bmts_native_module()      —— 返回模块描述符
// 成功后句柄保留到进程结束（模块可能被脚本一直引用，不做卸载）。
// 失败返回 false，error 说明系统错误、缺符号或 ABI 不匹配。
bool loadNativeModule(Vm& vm, const std::string& path, std::string& error);

}  // namespace bmts
