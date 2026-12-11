// 适配器端到端测试：用脚本化 DAP 客户端驱动真实的 bmts 调试服务器。
// 需要 BMTS_BIN 指向构建好的 bmts；ctest 会传入，手动运行时回退到 build/debug/bmts。

import { spawn } from 'node:child_process';
import type { ChildProcessWithoutNullStreams } from 'node:child_process';
import { existsSync } from 'node:fs';
import { dirname, join } from 'node:path';
import { fileURLToPath } from 'node:url';
import assert from 'node:assert/strict';
import test from 'node:test';

const here = dirname(fileURLToPath(import.meta.url));
const repoRoot = join(here, '..', '..', '..');
const adapterPath = join(repoRoot, 'tools', 'dap-adapter', 'main.ts');
const fixtureDir = join(repoRoot, 'tests', 'fixtures', 'ts-debug');
const appTs = join(fixtureDir, 'app.ts');
const throwTs = join(fixtureDir, 'throw.ts');
const bmts =
  process.env.BMTS_BIN ??
  [join(repoRoot, 'build', 'debug', 'src', 'bmts'), join(repoRoot, 'build', 'release', 'src', 'bmts')].find(
    (candidate) => existsSync(candidate),
  ) ??
  join(repoRoot, 'build', 'debug', 'src', 'bmts');
const skip = !existsSync(bmts) ? `bmts binary not found at ${bmts}` : false;

interface DapResponse {
  request_seq: number;
  success: boolean;
  command: string;
  body?: Record<string, unknown>;
  message?: string;
}

interface DapEvent {
  event: string;
  body?: Record<string, unknown>;
}

class DapTestClient {
  #child: ChildProcessWithoutNullStreams;
  #buffer = Buffer.alloc(0);
  #seq = 1;
  #pending: Map<number, { resolve: (response: DapResponse) => void; reject: (error: Error) => void }> =
    new Map();
  #events: Map<string, DapEvent[]> = new Map();
  #waiters: Map<string, ((event: DapEvent) => void)[]> = new Map();

  constructor() {
    this.#child = spawn(process.execPath, [adapterPath], {
      stdio: ['pipe', 'pipe', 'inherit'],
      env: { ...process.env, BMTS_BIN: bmts },
    });
    this.#child.stdout.on('data', (chunk: Buffer) => {
      this.#buffer = Buffer.concat([this.#buffer, chunk]);
      this.#drain();
    });
    this.#child.on('exit', () => {
      for (const pending of this.#pending.values()) {
        pending.reject(new Error('adapter exited'));
      }
      this.#pending.clear();
    });
  }

  request(command: string, args?: Record<string, unknown>): Promise<DapResponse> {
    const seq = this.#seq++;
    const message = { seq, type: 'request', command, arguments: args ?? {} };
    const body = Buffer.from(JSON.stringify(message), 'utf8');
    this.#child.stdin.write(`Content-Length: ${body.length}\r\n\r\n`);
    this.#child.stdin.write(body);
    return new Promise<DapResponse>((resolve, reject) => {
      this.#pending.set(seq, { resolve, reject });
    }).then((response) => {
      assert.equal(response.success, true, response.message ?? `${command} failed`);
      return response;
    });
  }

  waitEvent(name: string, timeoutMs = 5000): Promise<DapEvent> {
    const queued = this.#events.get(name);
    if (queued !== undefined && queued.length > 0) {
      const event = queued.shift() as DapEvent;
      return Promise.resolve(event);
    }
    return new Promise<DapEvent>((resolve, reject) => {
      const timer = setTimeout(() => reject(new Error(`timed out waiting for event '${name}'`)), timeoutMs);
      const waiters = this.#waiters.get(name) ?? [];
      waiters.push((event) => {
        clearTimeout(timer);
        resolve(event);
      });
      this.#waiters.set(name, waiters);
    });
  }

  async close(): Promise<void> {
    try {
      this.#child.stdin.end();
    } catch {
      // 已退出。
    }
    await new Promise<void>((resolve) => {
      if (this.#child.exitCode !== null) {
        resolve();
        return;
      }
      this.#child.once('exit', () => resolve());
      this.#child.kill();
    });
  }

  #drain(): void {
    while (true) {
      const headerEnd = this.#buffer.indexOf('\r\n\r\n');
      if (headerEnd < 0) {
        return;
      }
      const header = this.#buffer.subarray(0, headerEnd).toString('ascii');
      const match = /content-length:\s*(\d+)/i.exec(header);
      if (match === null) {
        this.#buffer = this.#buffer.subarray(headerEnd + 4);
        continue;
      }
      const length = Number.parseInt(match[1] ?? '0', 10);
      const start = headerEnd + 4;
      if (this.#buffer.length < start + length) {
        return;
      }
      const payload = JSON.parse(this.#buffer.subarray(start, start + length).toString('utf8')) as
        | DapResponse
        | (DapEvent & { type: 'event' });
      if (process.env.DAP_DEBUG === '1') {
        console.error(`[dap <-] ${JSON.stringify(payload)}`);
      }
      this.#buffer = this.#buffer.subarray(start + length);
      if ((payload as DapResponse).request_seq !== undefined) {
        const response = payload as DapResponse;
        const pending = this.#pending.get(response.request_seq);
        if (pending !== undefined) {
          this.#pending.delete(response.request_seq);
          pending.resolve(response);
        }
        continue;
      }
      const event = payload as DapEvent;
      const waiters = this.#waiters.get(event.event);
      if (waiters !== undefined && waiters.length > 0) {
        const waiter = waiters.shift() as (value: DapEvent) => void;
        waiter(event);
      } else {
        const queued = this.#events.get(event.event) ?? [];
        queued.push(event);
        this.#events.set(event.event, queued);
      }
    }
  }
}

async function startSession(program = appTs): Promise<DapTestClient> {
  const client = new DapTestClient();
  await client.request('initialize', {
    clientID: 'bmts-test',
    adapterID: 'bmts',
    linesStartAt1: true,
    columnsStartAt1: true,
    pathFormat: 'path',
  });
  await client.waitEvent('initialized');
  await client.request('launch', {
    program,
    cwd: fixtureDir,
    runtime: bmts,
    stopOnEntry: false,
  });
  return client;
}

test('breakpoint on a TypeScript line maps to the compiled JavaScript line', { skip }, async () => {
  const client = await startSession();
  try {
    const response = await client.request('setBreakpoints', {
      source: { path: appTs },
      breakpoints: [{ line: 9 }],
    });
    const breakpoints = response.body?.breakpoints as { verified: boolean; line: number }[];
    assert.equal(breakpoints.length, 1);
    assert.equal(breakpoints[0]?.verified, true);
    assert.equal(breakpoints[0]?.line, 9);

    await client.request('configurationDone');
    const stopped = await client.waitEvent('stopped');
    assert.equal(stopped.body?.reason, 'breakpoint');

    const stack = await client.request('stackTrace', { threadId: 1 });
    const frames = stack.body?.stackFrames as { id: number; name: string; source: { path: string }; line: number }[];
    assert.ok(frames.length >= 1);
    assert.equal(frames[0]?.source.path, appTs);
    assert.equal(frames[0]?.line, 9);

    const scopes = await client.request('scopes', { frameId: frames[0]?.id });
    const locals = (scopes.body?.scopes as { variablesReference: number }[])[0];
    const variables = await client.request('variables', {
      variablesReference: locals?.variablesReference,
    });
    const names = (variables.body?.variables as { name: string; value: string }[]).map(
      (variable) => `${variable.name}=${variable.value}`,
    );
    assert.ok(names.includes('total=0'), names.join(','));
    assert.ok(names.includes('item=1'), names.join(','));

    const evaluated = await client.request('evaluate', {
      expression: 'items.length',
      frameId: 1,
    });
    assert.equal(evaluated.body?.result, '3');

    await client.request('continue');
    await client.waitEvent('stopped');
    await client.request('continue');
    await client.waitEvent('stopped');
    await client.request('continue');
    const exited = await client.waitEvent('exited');
    assert.equal(exited.body?.exitCode, 0);
    await client.waitEvent('terminated');
  } finally {
    await client.close();
  }
});

test('unmapped and non-executable lines slide or report verification details', { skip }, async () => {
  const client = await startSession();
  try {
    const response = await client.request('setBreakpoints', {
      source: { path: appTs },
      breakpoints: [{ line: 5 }, { line: 999 }],
    });
    const breakpoints = response.body?.breakpoints as {
      verified: boolean;
      line: number;
      message?: string;
    }[];
    assert.equal(breakpoints.length, 2);
    assert.equal(breakpoints[0]?.verified, true);
    assert.equal(breakpoints[0]?.line, 6);
    assert.match(breakpoints[0]?.message ?? '', /moved to line 6/);
    assert.equal(breakpoints[1]?.verified, false);
    assert.match(breakpoints[1]?.message ?? '', /no executable code/);

    await client.request('configurationDone');
    const stopped = await client.waitEvent('stopped');
    assert.equal(stopped.body?.reason, 'breakpoint');
    const stack = await client.request('stackTrace', { threadId: 1 });
    const frame = (stack.body?.stackFrames as { line: number }[])[0];
    assert.equal(frame?.line, 6);
  } finally {
    await client.close();
  }
});

test('object handles expand and evaluate runs in the paused frame', { skip }, async () => {
  const client = await startSession();
  try {
    await client.request('setBreakpoints', {
      source: { path: appTs },
      breakpoints: [{ line: 11 }],
    });
    await client.request('configurationDone');
    await client.waitEvent('stopped');
    const stack = await client.request('stackTrace', { threadId: 1 });
    const frames = stack.body?.stackFrames as { id: number; line: number }[];
    assert.equal(frames[0]?.line, 11);

    const scopes = await client.request('scopes', { frameId: frames[0]?.id });
    const locals = (scopes.body?.scopes as { variablesReference: number }[])[0];
    const variables = await client.request('variables', {
      variablesReference: locals?.variablesReference,
    });
    const items = (variables.body?.variables as { name: string; variablesReference: number }[]).find(
      (variable) => variable.name === 'items',
    );
    assert.ok(items !== undefined);
    assert.ok((items?.variablesReference ?? 0) > 0);

    const expanded = await client.request('variables', {
      variablesReference: items?.variablesReference,
    });
    const children = (expanded.body?.variables as { name: string; value: string }[]).map(
      (variable) => `${variable.name}=${variable.value}`,
    );
    assert.ok(children.includes('length=3'), children.join(','));
    assert.ok(children.includes('0=1'), children.join(','));

    const evaluated = await client.request('evaluate', {
      expression: 'items.join("-") + ":" + total',
      frameId: 1,
    });
    assert.equal(evaluated.body?.result, '"1-2-3:12"');
  } finally {
    await client.close();
  }
});

test('stepIn, next and stepOut follow the TypeScript stack', { skip }, async () => {
  const client = await startSession();
  try {
    await client.request('setBreakpoints', {
      source: { path: appTs },
      breakpoints: [{ line: 9 }],
    });
    await client.request('configurationDone');
    await client.waitEvent('stopped');

    await client.request('stepIn', { threadId: 1 });
    const entered = await client.waitEvent('stopped');
    assert.equal(entered.body?.reason, 'step');
    let stack = await client.request('stackTrace', { threadId: 1 });
    let frames = stack.body?.stackFrames as { name: string; line: number; source: { path: string } }[];
    assert.equal(frames[0]?.name, 'double');
    assert.equal(frames[0]?.line, 2);
    assert.equal(frames[0]?.source.path, appTs);
    assert.equal(frames[1]?.line, 9);

    await client.request('next', { threadId: 1 });
    await client.waitEvent('stopped');
    stack = await client.request('stackTrace', { threadId: 1 });
    frames = stack.body?.stackFrames as { line: number }[];
    assert.equal(frames[0]?.line, 3);

    await client.request('stepOut', { threadId: 1 });
    await client.waitEvent('stopped');
    stack = await client.request('stackTrace', { threadId: 1 });
    frames = stack.body?.stackFrames as { line: number }[];
    assert.equal(frames.length, 1);
    assert.equal(frames[0]?.line, 9);

    await client.request('setBreakpoints', {
      source: { path: appTs },
      breakpoints: [],
    });
    await client.request('continue', { threadId: 1 });
    const exited = await client.waitEvent('exited');
    assert.equal(exited.body?.exitCode, 0);
    await client.waitEvent('terminated');
  } finally {
    await client.close();
  }
});

test('exception breakpoints pause before THROW and forward output', { skip }, async () => {
  const client = await startSession(throwTs);
  try {
    await client.request('setExceptionBreakpoints', { filters: ['all'] });
    await client.request('configurationDone');

    const before = await client.waitEvent('output');
    assert.equal(before.body?.category, 'stdout');
    assert.equal(before.body?.output, 'before\n');

    const stopped = await client.waitEvent('stopped');
    assert.equal(stopped.body?.reason, 'exception');
    const stack = await client.request('stackTrace', { threadId: 1 });
    const frames = stack.body?.stackFrames as { name: string; line: number; source: { path: string } }[];
    assert.equal(frames[0]?.name, 'fail');
    assert.equal(frames[0]?.line, 2);
    assert.equal(frames[0]?.source.path, throwTs);

    await client.request('continue', { threadId: 1 });
    const failure = await client.waitEvent('output');
    assert.equal(failure.body?.category, 'stderr');
    assert.match(String(failure.body?.output), /Error: boom/);
    const exited = await client.waitEvent('exited');
    assert.equal(exited.body?.exitCode, 1);
    await client.waitEvent('terminated');
  } finally {
    await client.close();
  }
});
