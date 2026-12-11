// bmts DAP 适配器入口：stdin/stdout 只跑 DAP 帧，日志一律走 stderr。
// 启动方式：node tools/dap-adapter/main.ts（Node ≥ 22.18，原生类型剥离）。

import { DapReader, DapWriter } from './lib/dap.ts';
import { DapSession } from './lib/session.ts';

const writer = new DapWriter(process.stdout);
const session = new DapSession(writer);

let queue: Promise<void> = Promise.resolve();
new DapReader(process.stdin, (message) => {
  queue = queue.then(async () => {
    await session.handle(message);
  });
});

let shuttingDown = false;
const shutdown = (): void => {
  if (shuttingDown) {
    return;
  }
  shuttingDown = true;
  session.dispose();
};

process.stdin.on('end', () => {
  void queue.finally(() => {
    shutdown();
    process.exit(process.exitCode ?? 0);
  });
});
process.on('SIGTERM', () => {
  shutdown();
  process.exit(0);
});
process.on('SIGINT', () => {
  shutdown();
  process.exit(0);
});
