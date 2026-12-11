# 06 · 对象模型、原型链与 ES6 class

M6 在 M5 的调用帧与闭包之上加入对象：对象字面量、数组（含空洞）、成员读写、方法调用的接收者、`new`/`instanceof`/`in`、rest 参数、`for-in`/`for-of`，以及 `class` 声明与表达式。本章解释运行时数据结构、字节码约定、编译降级方式与当前限制。

## 1. 运行时对象模型

### 1.1 所有对象共用一个基类

`src/runtime/object.h`：

```cpp
class GcRecord : public GcObject {
  GcRecord* prototype_;
  std::vector<std::pair<std::u16string, Property>> properties_;
};

class GcArray final : public GcRecord { /* 稠密元素 + present_ 空洞位图 */ };
```

`GcClosure` 也改为继承 `GcRecord`，因此函数天然可以有属性（`f.prototype`、`f.name` 等）。这样做的收益：

- 原型链、属性读写、GC 遍历只有一套实现；
- 数组、函数、普通对象都能作为 `in`/`instanceof` 的左操作数；
- 以后加入内置对象（M7）时不需要再造一种对象表示。

`Property` 目前只实现**数据属性**：

```cpp
struct Property {
  Value value;
  bool enumerable = true;
  bool writable = true;
  bool configurable = true;
};
```

访问器（getter/setter）在 parser 中能识别，但对象字面量与 class 的编译器都会给出明确诊断，不会静默忽略。

### 1.2 属性表是有序数组，不是哈希表

属性按插入顺序保存在 `vector<pair<u16string, Property>>` 中：

- 查找、定义、删除都是线性扫描，教学实现优先保证可观察语义；
- 插入顺序稳定，`for-in` 与反汇编调试更容易解释；
- 同名属性更新原位，不改变枚举顺序；删除后重新定义会排到末尾。

`lookupProperty` 沿原型链向上查找，返回 `{ owner, property }`。写属性使用以下规则：

1. 对象自身已有该属性：若 `writable`，原位更新；
2. 只有原型链上有：若原型属性 `writable`，在**接收者**上新建自有属性；
3. 原型属性不可写：静默失败（严格模式尚未实现）；
4. `null`/`undefined` 上写属性：`TypeError`。

### 1.3 数组：稠密存储 + 空洞位图

```cpp
std::vector<Value> elements_;
std::vector<bool> present_;
```

- `[1, 2, , 4]` 的长度是 4，下标 2 是空洞；
- `2 in arr` 为 `false`，读取空洞得到 `undefined`；
- `delete arr[2]` 保留长度、把位置标成空洞；
- `arr.length = n` 截断或扩展，扩展出的位置是空洞；
- 合法数组下标是规范化的十进制（无前导零、< 2³²−1）；`"01"` 是普通命名属性，不是下标；
- 稠密存储上限为 `kMaxArrayLength = 2²⁴`：超出上限的 `length`/下标赋值以 `RangeError: invalid array length` 失败，避免一次赋值耗尽内存；
- `length` 是虚拟属性：不可枚举、可写、不可配置。

`GcArray::defineOwnProperty` 统一处理 `length` 与下标，因此 `arr.length = "x"` 会以 `RangeError: invalid array length` 失败。

### 1.4 GC 可见性

`GcRecord::trace` 访问原型与所有属性值；`GcArray::trace` 再遍历元素。字符串键以 `std::u16string` 直接存放在属性表里（不是 GC 对象），字符串值则是 `GcString`，会被访问者标记。

## 2. 新增字节码

| 指令 | 栈效果 | 说明 |
| --- | --- | --- |
| `CALL_METHOD argc` | `[receiver, callee, args…] → [result]` | 以 receiver 作为被调函数的 `this` |
| `CALL_ARGS` / `CALL_METHOD_ARGS` | `[callee, argv]` / `[receiver, callee, argv] → [result]` | 实参已物化为数组（含展开） |
| `NEW argc` / `NEW_ARGS` | `[callee, args…] / [callee, argv] → [result]` | 创建实例并执行构造器 |
| `SUPER_CALL argc` / `SUPER_CALL_ARGS` | 同 `CALL_METHOD` 形态，但允许类构造器 | `super(...)` |
| `LOAD_SUPER` | `[] → [home.prototype]` | 读取当前闭包 home object 的父原型 |
| `SET_HOME` | `[closure, home] → [closure]` | 记录方法闭包的 home object |
| `INHERIT_HOME` | `[closure] → [closure]` | 箭头函数复制外层 home object |
| `SET_PROTOTYPE` | `[object, proto] → [object]` | 设置原型（对象或 `null`） |
| `OBJECT_ASSIGN` | `[target, source] → [target]` | 复制自有可枚举属性（对象展开） |
| `NEW_ARRAY` | `[] → [array]` | 空数组 |
| `ARRAY_APPEND` | `[array, value] → [array]` | 追加元素 |
| `ARRAY_ELIDE` | `[array] → [array]` | 追加空洞 |
| `ARRAY_APPEND_ALL` | `[array, iterable] → [array]` | 数组展开/字符串逐码点展开 |
| `NEW_OBJECT` | `[] → [object]` | 空对象 |
| `GET_PROPERTY` | `[object, key] → [value]` | 原型链查找；字符串支持下标与 `length` |
| `SET_PROPERTY` | `[object, key, value] → [value]` | 写属性；保留左值以便链式赋值 |
| `DELETE_PROPERTY` | `[object, key] → [bool]` | 删除自有属性 |
| `IN` | `[key, object] → [bool]` | 原型链上是否存在该键 |
| `INSTANCE_OF` | `[object, constructor] → [bool]` | 沿对象原型链查找 `constructor.prototype` |
| `OWN_KEYS` | `[object] → [keys]` | 自有可枚举键（数组下标在前） |
| `ITERATE` | `[iterable] → [array]` | 读取 `@@iterator` 并按协议收集（M7）；数组/字符串由内置迭代器处理 |
| `DUP2` | `[a, b] → [a, b, a, b]` | 成员复合赋值/自增需要同时保留对象与键 |

## 3. 编译器的对象与成员翻译

### 3.1 对象/数组字面量

对象字面量从空对象开始，每个属性执行：

```text
NEW_OBJECT
DUP                 ; 保留对象作为后续属性的接收者
<key>
<value>
SET_PROPERTY
POP                 ; 丢掉 SET_PROPERTY 留下的值
```

方法简写编译成普通闭包；`get`/`set` 报 `getters and setters are not supported yet`。

数组字面量从空数组开始：普通元素 `ARRAY_APPEND`，空洞 `ARRAY_ELIDE`，`...expr` 编译为 `ARRAY_APPEND_ALL`。展开源必须是数组或字符串，否则运行时 `TypeError: value is not iterable`。

### 3.2 成员读写

`obj.name` 直接压字符串常量；`obj[expr]` 编译表达式。`GET_PROPERTY` 对字符串额外支持：

- `s.length` → UTF-16 码元数；
- `s[i]` → 单个码元组成的字符串（与 JS 下标语义一致）。

`a.b += 1` 需要对象与键各求值一次：

```text
<object>
<key>
DUP2
GET_PROPERTY
<1>
ADD
SET_PROPERTY
```

后缀自增还要把旧值暂存到隐藏槽位，因为 `SET_PROPERTY` 会消耗对象与键。

### 3.3 方法调用

`a.b(args)` 与 `a[b](args)` 编译为：

```text
<object>
DUP
<key>
GET_PROPERTY      ; [object, callee]
<args…>
CALL_METHOD argc
```

`CALL_METHOD` 把栈上的 receiver 写进被调函数的 `this` 槽位。普通 `CALL` 写 `undefined`，`NEW` 写新建实例，箭头函数继续用词法 `this`。

### 3.4 默认参数与 rest 参数

`function f(a, b = a + 1, ...rest)`：

- 每个位置参数（含默认参数）都有固定槽位，记入 `FunctionProto.parameterSlots`；进入帧时所有位置槽都按实参绑定，缺省的保持 `undefined`；
- `FunctionProto.arity` 只用于 `fn.length`：停在第一个默认参数或 rest 之前；
- 默认值编译成函数序言：`LOAD_LOCAL slot; PUSH_UNDEFINED; STRICT_EQUAL; JUMP_IF_FALSE skip; <默认表达式>; STORE_LOCAL slot; skip:`，按声明顺序求值，可以引用前面的参数；
- `rest` 占普通槽位，`FunctionProto.restSlot` 记录下标；进入帧时把位置参数之后的剩余实参复制进新建的 `GcArray`；
- 函数闭包在创建时定义不可枚举的 `length` 属性（值为 `arity`），因此 `f.length` 与 JS 一致。

## 4. 构造、原型与 class

### 4.1 每个非箭头函数都有 prototype

`MAKE_CLOSURE` 创建闭包时：

- 非箭头函数额外创建一个普通对象，定义为 `fn.prototype`（不可枚举、可写、不可配置）；
- 该对象带 `fn.prototype.constructor = fn`（不可枚举、可写、可配置）；
- 箭头函数没有 `prototype`，因此 `new (() => {})` 会在运行时以 `TypeError: value is not a constructor` 失败。

### 4.2 `new` 的执行顺序

`NEW argc` / `NEW_ARGS`（实参含展开）：

1. 弹出 callee；闭包或原生函数都可构造，箭头函数与普通值报 `TypeError: value is not a constructor`；
2. 查找 `prototype` 属性；非对象视为 `null` 原型；
3. 创建 `GcRecord(prototype)` 作为接收者；
4. 以该接收者执行构造器（原生构造器走 `invokeNative`，返回对象则替换实例）；
5. 构造器返回对象则采用返回值；返回原始值则丢弃，采用第 3 步的实例。

因此下面两个结果都正确：

```js
function A() { this.x = 1; }
new A().x;                    // 1

function B() { return { y: 2 }; }
new B().y;                    // 2
```

### 4.3 `instanceof` 与 `in`

- `obj instanceof C`：取 `C.prototype`，沿 `obj` 的原型链查找同一对象；右侧不是闭包或 prototype 不是对象时抛 `TypeError`；
- `"key" in obj`：对象沿原型链查找；字符串按 `length`/下标判断；其他原始值抛 `TypeError`。

### 4.4 class 的编译过程

`class Point { constructor(x) {...} sum() {...} static origin() {...} }` 依次生成：

1. 一个隐藏槽位保存类构造器，一个隐藏槽位保存原型对象；
2. 类名在该隐藏槽位上建立**临时内部绑定**，构造器与方法因此都能引用 `Point`（类表达式也一样，但名字不泄漏到外部）；
3. 编译构造器闭包；没有显式构造器时合成一个 `PUSH_UNDEFINED; RETURN` 的默认构造器；
4. `NEW_OBJECT` 创建 class 自己的原型对象，替换构造器默认的 `prototype`；
5. 建立 `constructor.prototype` 与 `prototype.constructor` 双向链接；
6. 普通方法写到原型对象，`static` 方法写到构造器本身；
7. 把构造器写入类名的外层绑定。

类声明是词法绑定：块内提升但处于 TDZ，`class C {}` 之前的读取会得到 `cannot access 'C' before initialization`。类表达式内部的具名绑定只在该类内部可见。

class 构造器在 `FunctionProto` 上带 `isClassConstructor` 标记，普通 `CALL`/`CALL_METHOD` 会以 `TypeError: class constructor cannot be invoked without 'new'` 失败；只有 `NEW` 能执行它。

### 4.5 继承与 `super`

`class B extends A` 在类编译阶段多做三件事：

1. 求值 `extends` 表达式并暂存到 `<super>` 槽位（类名在类体内才可见，因此先于内部绑定求值）；
2. `SET_PROTOTYPE` 把 `B.prototype.__proto__` 指向 `A.prototype`，把 `B.__proto__` 指向 `A`，静态方法与 `instanceof` 因此沿链工作；
3. 每个类方法/构造器在创建闭包后记录 **home object**：实例方法指向类原型，静态方法指向类构造器。箭头函数通过 `INHERIT_HOME` 复制外层闭包的 home object，所以箭头函数里的 `super` 仍是词法的。

`super` 的编译结果：

| 语法 | 字节码 |
| --- | --- |
| `super(...)` | `this; LOAD_SUPER; "constructor"; GET_PROPERTY; <args>; SUPER_CALL argc` |
| `super(...arr)` | 同上，末尾改为 `SUPER_CALL_ARGS` |
| `super.m(args)` | `this; LOAD_SUPER; "m"; GET_PROPERTY; <args>; CALL_METHOD argc` |
| `super[key]` | `LOAD_SUPER` 后按普通成员读取 |

`LOAD_SUPER` 读取当前闭包的 home object 的 `prototype`（没有则为 `null`），因此方法调用时 receiver 仍是 `this`，而查表发生在父原型上。`super()` 只允许出现在派生类构造器中，并且 `SUPER_CALL` 允许普通调用路径执行 `isClassConstructor`；派生类默认构造器等价于 `constructor(...args) { super(...args); }`，由 `restSlot` + `SUPER_CALL_ARGS` 转发全部实参。

限制：派生构造器中的 `this` 在 `super()` 之前已经指向新建实例（没有「未初始化 this」哨兵），所以 `super()` 之前访问 `this` 不会抛 `ReferenceError`。

## 5. `for-in` / `for-of` 的降级

两者都先求值右侧一次，放进隐藏序列槽位，再用隐藏下标槽位循环：

```text
<right>
ITERATE | OWN_KEYS     ; for-of / for-in
STORE_LOCAL seq
0
STORE_LOCAL index

start:
  LOAD_LOCAL index
  LOAD_LOCAL seq
  "length"
  GET_PROPERTY
  LESS
  JUMP_IF_FALSE end
  <target = seq[index]>
  <body>
continue:
  index += 1
  JUMP start
end:
```

- `for-of` 走 `@@iterator` 协议（M7）：数组、字符串与自定义可迭代对象统一处理；字符串按 Unicode 码点切分（代理对不会拆开）；
- `for-in` 使用 `OWN_KEYS`，数组按升序下标、再按命名属性；
- 目标可以是声明（`var`/`let`/`const`）或标识符/成员表达式；
- 成员目标每轮重新求值对象与键；
- `continue` 跳到下标自增处，不是循环开头。

## 6. 当前限制

M6 有意保留的缺口（M10 已补齐 `extends`/`super`、展开实参与默认参数）：

| 输入 | 诊断/行为 |
| --- | --- |
| `{ get x() {} }`、class 访问器 | `getters and setters are not supported yet` / `class getters and setters are not supported yet` |
| class 字段 `x = 1` | parser 尚不接受 |
| `static prototype()` / 重复 `constructor` | `a class may not have a static property named 'prototype'` / `a class may only have one constructor` |
| 派生构造器在 `super()` 前读 `this` | 不抛错：`this` 已指向新建实例 |

语义偏差：

- **`for-in` 只枚举自有属性**：规范会沿原型链枚举可枚举属性；M6 的 `OWN_KEYS` 不向上遍历；
- **循环 `let`/`const` 没有每轮独立绑定**：闭包捕获的是同一个 cell（与 M5 的 `for (let i ...)` 偏差一致）；
- **class 成员是可枚举数据属性**：规范中方法与 `prototype.constructor` 不可枚举；当前通过 `SET_PROPERTY` 定义，属性描述符语法尚未落地；
- **内置库随里程碑扩展**：M10 已加入 `filter`/`reduce`/`sort`/`flat` 等数组方法、`replace`/`padStart` 等字符串方法与 `JSON`（见 [07-builtins.md](07-builtins.md)），包装对象与访问器仍未实现；
- **对象键的 ToPropertyKey 是子集**：对象键统一变为 `"[object Object]"`，不调用 `toString`/`valueOf`；
- **对象字面量的 `__proto__` 按普通属性处理**：不会修改新对象的原型；
- **没有 `Object.setPrototypeOf` 入口**：M6 只能通过构造函数/class 的 `prototype` 属性建立原型链；
- **循环上限**：调用帧上限仍为 10000；数组规范下标仍按 2³²−1 判定，但稠密存储上限为 2²⁴。

## 7. 测试

- `tests/test_vm.cpp`
  - 对象字面量、方法简写、成员读写/删除/`in`、复合赋值与前后缀自增；
  - 数组长度、空洞、`in`、展开元素；
  - `for-of` 数组/字符串/Unicode 码点/rest 参数/固定参数 + rest/带标签 `continue`；
  - `for-in` 自有可枚举键；
  - `new`、构造器返回对象、`instanceof`、原型方法、箭头函数中的词法 `this`、class 构造器禁止普通调用；
  - class 构造器/实例方法/静态方法/默认构造器/类表达式/类名自引用/字符串 `"constructor"`；
  - `extends` 原型链、`super(...)`/`super.m()`、静态 `super`、派生类默认构造器转发实参、箭头函数中的词法 `super`；
  - 默认参数按顺序求值、可引用前序参数、`length` 只计首个默认参数之前的位置参数；
  - 展开实参（`CALL_ARGS`/`NEW_ARGS`/`SUPER_CALL_ARGS`）与对象字面量展开（`OBJECT_ASSIGN`）；
  - 两个同级函数捕获同一外层变量（验证 `parentFunction` 解析，而不是假设函数表相邻）。
- `tests/test_gc.cpp`：对象图（原型、属性字符串、数组元素）在 `collect()` 后仍存活。
- `tests/test_bytecode.cpp`：对象/class/spread 相关诊断。
- CLI：`cli.disasm_objects`、`cli.run_objects`、`cli.disasm_classes`、`cli.run_classes`。

## 8. 下一章

M7 已接入内置对象、迭代协议与异常（见 [07-builtins.md](07-builtins.md)）：`ITERATE` 现在统一读取 `@@iterator`，数组/字符串不再是特判分支；属性读写遇到不可写属性仍静默失败。

GC 正式版在 **M8（已完成）** 落地：根扫描、可复用灰色栈、阈值自动回收与逐指令压力测试，见 [08-gc.md](08-gc.md)；`extends`/`super`、属性描述符与访问器随 ES6 覆盖面补齐继续推进。
