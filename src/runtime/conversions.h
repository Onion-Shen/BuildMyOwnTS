#pragma once

#include <string>

#include "runtime/value.h"

namespace bmts {

// ECMAScript 抽象操作的最小实现，供 VM 与反汇编器共用。
// M3 只有原始值（数字/字符串/布尔/null/undefined），对象分支留空或给默认结果，
// 等 M6 对象模型落地后在这里补齐 ToPrimitive。

[[nodiscard]] bool toBoolean(const Value& value);
[[nodiscard]] double toNumber(const Value& value);
[[nodiscard]] std::u16string toString(const Value& value);
[[nodiscard]] std::u16string typeOf(const Value& value);

// 数字 → 字符串（JS String(double) 的规则）：最短往返十进制，指数范围
// (-7, 21) 之外用科学计数法，指数不带前导零。
[[nodiscard]] std::string numberToString(double value);

// 宽松相等（==）。M3 仅实现原始值之间的规则。
[[nodiscard]] bool looseEquals(const Value& left, const Value& right);

// 关系比较（< 与 <=）。两者都是字符串时按 UTF-16 码元字典序，否则转数字；
// NaN 使比较结果为 false。
[[nodiscard]] bool lessThan(const Value& left, const Value& right);
[[nodiscard]] bool lessEqual(const Value& left, const Value& right);

}  // namespace bmts
