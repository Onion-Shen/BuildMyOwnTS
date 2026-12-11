# TypeScript debug fixtures

`app.ts` / `throw.ts` 与同名 `.js` 行号一一对应，供 DAP 适配器测试使用。
各自的 `.js.map` 由 `build-map.mjs` 生成（每条生成行映射到同名原始行的行首）：

```bash
node build-map.mjs
```

真实工程用 tsc 产出等价文件：

```bash
tsc --target es2015 --module es2015 --sourceMap app.ts throw.ts
```

测试只需要 Source Map v3 的行级映射，因此不依赖现场安装 tsc；如果手工修改
对应 `.ts`/`.js`，必须保持行数一致并重新运行 `build-map.mjs`。
