#pragma once

#include <string>

#include "syntax/ast.h"

namespace bmts {

// 生成稳定的缩进式文本表示，供 CLI 与测试使用。
// 只读取 AST，不修改任何状态；数值与字符串的格式在文档中固定。
std::string formatAst(const Program& program);
std::string formatAst(const Stmt& stmt);
std::string formatAst(const Expr& expr);

}  // namespace bmts
