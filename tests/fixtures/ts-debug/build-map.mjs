// 生成测试夹具的 .js.map：每个夹具的 .ts 与 .js 行号一一对应，所以每条映射都是行首列。
// 规范要求映射串用 base64 VLQ；这里的差分序列是固定的：
//   第 1 行 "AAAA"（生成列 0、源 0、原始行 0、原始列 0）
//   之后每行 "AACA"（原始行 +1，其余不变）
// 重新生成：node tests/fixtures/ts-debug/build-map.mjs
import { readFileSync, writeFileSync } from 'node:fs';
import { dirname, join } from 'node:path';
import { fileURLToPath } from 'node:url';

const here = dirname(fileURLToPath(import.meta.url));
const fixtures = ['app', 'throw'];

for (const name of fixtures) {
  const tsSource = readFileSync(join(here, `${name}.ts`), 'utf8');
  const jsSource = readFileSync(join(here, `${name}.js`), 'utf8');
  const tsLines = tsSource.split('\n');
  const jsLines = jsSource.split('\n');
  if (tsLines.length !== jsLines.length) {
    throw new Error(`${name}.ts has ${tsLines.length} lines, ${name}.js has ${jsLines.length}`);
  }
  const mappings = jsLines.map((_, index) => (index === 0 ? 'AAAA' : 'AACA')).join(';');
  const payload = {
    version: 3,
    file: `${name}.js`,
    sourceRoot: '',
    sources: [`${name}.ts`],
    sourcesContent: [tsSource],
    names: [],
    mappings,
  };
  writeFileSync(join(here, `${name}.js.map`), `${JSON.stringify(payload, null, 2)}\n`);
}
