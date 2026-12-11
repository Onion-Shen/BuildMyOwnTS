# bmts DAP adapter

把 bmts 的 NDJSON 调试协议翻译成 Debug Adapter Protocol，供 VS Code 等客户端使用。
Node ≥ 22.18（原生 TypeScript 类型剥离），零 npm 依赖。

## 运行

```bash
BMTS_BIN=/abs/build/debug/src/bmts node tools/dap-adapter/main.ts
```

`BMTS_BIN` 指向构建出的 `bmts`；也可以在 launch 配置里用 `runtime` 覆盖。

## 调试 TypeScript

解释器只执行 JS，因此先用 tsc 生成 `.js` 与 `.js.map`：

```bash
tsc --target es2015 --module es2015 --sourceMap --outDir out src/app.ts
```

VS Code `launch.json`（需要客户端扩展把 `bmts` 注册为调试类型；本仓库不内置扩展）：

```json
{
  "type": "bmts",
  "request": "launch",
  "name": "Debug TS with bmts",
  "program": "${workspaceFolder}/out/app.js",
  "cwd": "${workspaceFolder}",
  "stopOnEntry": false,
  "runtime": "/abs/path/build/debug/src/bmts"
}
```

`program` 指向 `.ts` 时，适配器会改用同目录的 `.js`；`.js` 必须预先编译。
`source.path` 统一按绝对值处理，`.js.map` 缺失时只能调试 JS 行号。

## 设置环境变量 DAP_DEBUG=1

会把 VM 的 NDJSON 收发打印到 stderr，便于排查协议问题。

## 测试

```bash
BMTS_BIN=/abs/build/debug/src/bmts node --test tools/dap-adapter/test/session.test.ts
```

测试会启动真实的 `bmts --debug-serve`，覆盖 TS 断点映射、不可执行行滑动、
Into/Over/Out、异常断点与输出转发、栈/作用域/变量展开及暂停帧求值。
ctest 中的 `cli.dap_adapter` 在 Node ≥ 22.18 时自动启用。

完整设计见 [docs/11-debugger.md](../../docs/11-debugger.md)。
