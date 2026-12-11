// 与 `bmts --debug-serve` 的内部协议：每行一个 JSON 对象。
// 请求/响应按 id 关联；事件直接回调，适配器负责翻译成 DAP。

import { spawn } from 'node:child_process';
import type { ChildProcessWithoutNullStreams } from 'node:child_process';
import { createInterface } from 'node:readline';

interface PendingRequest {
  resolve: (result: unknown) => void;
  reject: (error: Error) => void;
}

interface WireMessage {
  id?: number;
  method?: string;
  params?: unknown;
  result?: unknown;
  error?: string;
  event?: string;
}

export class VmClient {
  #child: ChildProcessWithoutNullStreams;
  #pending: Map<number, PendingRequest> = new Map();
  #nextId = 1;
  #closed = false;
  #onEvent: (event: string, params: Record<string, unknown>) => void;

  constructor(
    binary: string,
    target: string,
    cwd: string,
    onEvent: (event: string, params: Record<string, unknown>) => void,
  ) {
    this.#onEvent = onEvent;
    this.#child = spawn(binary, ['--debug-serve', target], {
      cwd,
      stdio: ['pipe', 'pipe', 'pipe'],
    });
    const lines = createInterface({ input: this.#child.stdout });
    lines.on('line', (line: string) => {
      if (process.env.DAP_DEBUG === '1') {
        process.stderr.write(`[vm <-] ${line}\n`);
      }
      this.#handleLine(line);
    });
    let stderr = '';
    this.#child.stderr.on('data', (chunk: Buffer) => {
      stderr += chunk.toString('utf8');
    });
    this.#child.on('error', (error: Error) => {
      this.#failAll(new Error(`failed to start '${binary}': ${error.message}`));
    });
    this.#child.on('exit', (code: number | null) => {
      this.#closed = true;
      const suffix = stderr.trim();
      // stderr 是编译诊断等人类可读信息的通道，作为一条退出说明交给上层。
      this.#failAll(
        new Error(
          `bmts debug server exited (${code === null ? 'signal' : String(code)})` +
            (suffix === '' ? '' : `: ${suffix}`),
        ),
      );
    });
  }

  request(method: string, params?: Record<string, unknown>): Promise<unknown> {
    if (this.#closed) {
      return Promise.reject(new Error('debug server is not running'));
    }
    const id = this.#nextId++;
    return new Promise<unknown>((resolve, reject) => {
      this.#pending.set(id, { resolve, reject });
      const line = JSON.stringify({ id, method, params });
      if (process.env.DAP_DEBUG === '1') {
        process.stderr.write(`[vm ->] ${line}\n`);
      }
      this.#child.stdin.write(`${line}\n`);
    });
  }

  dispose(): void {
    if (this.#closed) {
      return;
    }
    this.#closed = true;
    try {
      this.#child.stdin.write(`${JSON.stringify({ id: this.#nextId++, method: 'disconnect' })}\n`);
      this.#child.stdin.end();
    } catch {
      // stdin 可能已经关闭；随后 kill 兜底。
    }
    this.#child.kill();
    this.#failAll(new Error('debug session was closed'));
  }

  #handleLine(line: string): void {
    if (line.trim() === '') {
      return;
    }
    let message: WireMessage;
    try {
      message = JSON.parse(line) as WireMessage;
    } catch {
      return;
    }
    if (typeof message.event === 'string') {
      this.#onEvent(message.event, (message.params ?? {}) as Record<string, unknown>);
      return;
    }
    if (typeof message.id !== 'number') {
      return;
    }
    const pending = this.#pending.get(message.id);
    if (pending === undefined) {
      return;
    }
    this.#pending.delete(message.id);
    if (typeof message.error === 'string') {
      pending.reject(new Error(message.error));
    } else {
      pending.resolve(message.result ?? {});
    }
  }

  #failAll(error: Error): void {
    for (const pending of this.#pending.values()) {
      pending.reject(error);
    }
    this.#pending.clear();
  }
}
