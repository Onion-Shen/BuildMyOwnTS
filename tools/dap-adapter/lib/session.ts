// DAP 会话：把面向 TS 源码的请求翻译成 bmts 的 NDJSON 调试协议。
// 断点反向映射与栈帧正向映射都在这里完成；VM 永远只看到生成文件的行号。

import { existsSync } from 'node:fs';
import { basename, isAbsolute, resolve } from 'node:path';

import type { DapMessage, DapWriter } from './dap.ts';
import { normalizePath, samePath, SourceMapFile } from './source-map.ts';
import { VmClient } from './vm-client.ts';

interface VmBreakpoint {
  line: number;
  verified: boolean;
  message: string;
}

interface LineState {
  requested: number;
  current: number | null;
  sourceKey: string | null;
  candidate: number | null;
  verified: boolean;
  message: string;
}

interface FileState {
  key: string;
  path: string;
  sourceKey: string | null;
  lines: LineState[];
}

interface VmFrame {
  index: number;
  name: string;
  file: string;
  line: number;
  column: number;
}

interface ClientLocation {
  file: string;
  line: number;
  column: number;
}

const MAX_SLIDE_ROUNDS = 25;
const MAX_SLIDE_LINES = 100;

export class DapSession {
  #writer: DapWriter;
  #cwd: string;
  #vm: VmClient | null = null;
  #vmTargetFile: string | null = null;
  #sourceMap: SourceMapFile | null = null;
  #files: Map<string, FileState> = new Map();
  #stopOnEntry = false;
  #started = false;
  #ended = false;
  #syncing: Promise<void> = Promise.resolve();

  constructor(writer: DapWriter) {
    this.#writer = writer;
    this.#cwd = process.cwd();
  }

  get ended(): boolean {
    return this.#ended;
  }

  dispose(): void {
    if (this.#vm !== null) {
      this.#vm.dispose();
      this.#vm = null;
    }
    this.#ended = true;
  }

  async handle(message: DapMessage): Promise<void> {
    if (message.type !== 'request') {
      return;
    }
    const command = typeof message.command === 'string' ? message.command : '';
    const args = (message.arguments ?? {}) as Record<string, unknown>;
    try {
      switch (command) {
        case 'initialize':
          this.#handleInitialize(message);
          return;
        case 'launch':
          await this.#handleLaunch(message, args);
          return;
        case 'attach':
          this.#writer.error(message, 'attach is not supported; use a launch configuration');
          return;
        case 'setBreakpoints':
          await this.#handleSetBreakpoints(message, args);
          return;
        case 'setFunctionBreakpoints':
        case 'setDataBreakpoints':
          this.#writer.response(message, { breakpoints: [] });
          return;
        case 'setExceptionBreakpoints':
          await this.#handleSetExceptionBreakpoints(message, args);
          return;
        case 'configurationDone':
          await this.#handleConfigurationDone(message);
          return;
        case 'threads':
          this.#writer.response(message, { threads: [{ id: 1, name: 'main' }] });
          return;
        case 'stackTrace':
          await this.#handleStackTrace(message, args);
          return;
        case 'scopes':
          await this.#handleScopes(message, args);
          return;
        case 'variables':
          await this.#handleVariables(message, args);
          return;
        case 'evaluate':
          await this.#handleEvaluate(message, args);
          return;
        case 'continue':
          await this.#handleResume(message, args, 'continue');
          return;
        case 'next':
          await this.#handleResume(message, args, 'next');
          return;
        case 'stepIn':
          await this.#handleResume(message, args, 'stepIn');
          return;
        case 'stepOut':
          await this.#handleResume(message, args, 'stepOut');
          return;
        case 'pause':
          await this.#handlePause(message);
          return;
        case 'disconnect':
          await this.#handleDisconnect(message);
          return;
        case 'terminate':
          await this.#handleDisconnect(message);
          return;
        case 'loadedSources':
          this.#writer.response(message, { sources: [] });
          return;
        case 'source':
          this.#handleSource(message, args);
          return;
        default:
          this.#writer.error(message, `unsupported debug command '${command}'`);
          return;
      }
    } catch (error) {
      const text = error instanceof Error ? error.message : String(error);
      this.#writer.error(message, text);
    }
  }

  #handleInitialize(message: DapMessage): void {
    this.#writer.response(message, {
      supportsConfigurationDoneRequest: true,
      supportsEvaluateForHovers: true,
      supportsSetBreakpoints: true,
      supportsConditionalBreakpoints: false,
      supportsHitConditionalBreakpoints: false,
      supportsLogPoints: false,
      supportsTerminateRequest: false,
      supportsRestartRequest: false,
      exceptionBreakpointFilters: [
        { filter: 'all', label: 'All Exceptions', default: false },
        { filter: 'uncaught', label: 'Uncaught Exceptions', default: true },
      ],
    });
    this.#writer.event('initialized');
  }

  async #handleLaunch(message: DapMessage, args: Record<string, unknown>): Promise<void> {
    if (this.#vm !== null) {
      throw new Error('debug session has already been launched');
    }
    const programArg = typeof args.program === 'string' ? args.program : '';
    if (programArg === '') {
      throw new Error("launch requires a 'program' path");
    }
    if (typeof args.cwd === 'string' && args.cwd !== '') {
      this.#cwd = resolve(this.#cwd, args.cwd);
    }
    const program = isAbsolute(programArg) ? programArg : resolve(this.#cwd, programArg);
    let target = program;
    if (program.endsWith('.ts')) {
      target = `${program.slice(0, -3)}.js`;
      if (!existsSync(target)) {
        throw new Error(
          `compiled file '${target}' does not exist; compile the TypeScript source with tsc first`,
        );
      }
    }
    const mapPath = `${target}.map`;
    this.#sourceMap = existsSync(mapPath) ? SourceMapFile.load(mapPath) : null;
    this.#stopOnEntry = args.stopOnEntry === true;

    const binary =
      typeof args.runtime === 'string' && args.runtime !== ''
        ? args.runtime
        : (process.env.BMTS_BIN ?? 'bmts');
    const vm = new VmClient(binary, target, this.#cwd, (event, params) => {
      this.#handleVmEvent(event, params);
    });
    this.#vm = vm;
    let initialized: { file?: string; lines?: number };
    try {
      initialized = (await vm.request('initialize')) as { file?: string; lines?: number };
    } catch (error) {
      vm.dispose();
      this.#vm = null;
      throw error;
    }
    const reported = typeof initialized.file === 'string' ? initialized.file : target;
    this.#vmTargetFile = isAbsolute(reported) ? reported : resolve(this.#cwd, reported);
    this.#started = false;

    // 断点可能先于 launch 到达；拿到模块信息后按 source map 重新解析一遍。
    for (const file of this.#files.values()) {
      file.sourceKey = this.#sourceKeyFor(file.path);
      file.lines = file.lines.map((line) => this.#initialLineState(file.path, line.requested));
    }

    await this.#syncBreakpoints();
    this.#writer.response(message, {});
  }

  async #handleSetBreakpoints(
    message: DapMessage,
    args: Record<string, unknown>,
  ): Promise<void> {
    const source = (args.source ?? {}) as Record<string, unknown>;
    const rawPath = typeof source.path === 'string' ? source.path : '';
    if (rawPath === '') {
      throw new Error('setBreakpoints requires source.path');
    }
    const path = isAbsolute(rawPath) ? normalizePath(rawPath) : normalizePath(resolve(this.#cwd, rawPath));
    const requested = Array.isArray(args.breakpoints) ? args.breakpoints : [];
    const lines: number[] = [];
    for (const entry of requested) {
      if (typeof entry === 'object' && entry !== null) {
        const line = (entry as Record<string, unknown>).line;
        if (typeof line === 'number' && Number.isFinite(line) && line > 0) {
          lines.push(Math.floor(line));
        }
      }
    }
    const key = path.toLowerCase();
    const state: FileState = {
      key,
      path,
      sourceKey: this.#sourceKeyFor(path),
      lines: lines.map((line) => this.#initialLineState(path, line)),
    };
    this.#files.set(key, state);

    await this.#syncBreakpoints();

    this.#writer.response(message, {
      breakpoints: state.lines.map((line) => ({
        verified: line.verified,
        line: line.current ?? line.requested,
        source: { name: basename(state.path), path: state.path },
        ...(line.message === '' ? {} : { message: line.message }),
      })),
    });
  }

  async #handleSetExceptionBreakpoints(
    message: DapMessage,
    args: Record<string, unknown>,
  ): Promise<void> {
    const filters = Array.isArray(args.filters) ? args.filters.filter((item): item is string => typeof item === 'string') : [];
    if (this.#vm !== null) {
      await this.#vm.request('setExceptionBreakpoints', { filters });
    }
    this.#writer.response(message, { breakpoints: [] });
  }

  async #handleConfigurationDone(message: DapMessage): Promise<void> {
    if (this.#vm === null || this.#started) {
      this.#writer.response(message, {});
      return;
    }
    this.#started = true;
    this.#writer.response(message, {});
    try {
      await this.#vm.request('run', { stopOnEntry: this.#stopOnEntry });
    } catch (error) {
      const text = error instanceof Error ? error.message : String(error);
      this.#writer.event('output', { category: 'stderr', output: `${text}\n` });
      if (!this.#ended) {
        this.#ended = true;
        this.#writer.event('terminated');
      }
    }
  }

  async #handleStackTrace(message: DapMessage, args: Record<string, unknown>): Promise<void> {
    const vm = this.#requireVm();
    const result = (await vm.request('stackTrace')) as { frames?: VmFrame[] };
    const frames = Array.isArray(result.frames) ? result.frames : [];
    this.#writer.response(message, {
      stackFrames: frames.map((frame, index) => {
        const location = this.#toClientLocation(frame.file, frame.line, frame.column);
        return {
          id: index + 1,
          name: frame.name,
          source: { name: basename(location.file), path: location.file },
          line: location.line,
          column: location.column,
          presentationHint: index === 0 ? 'normal' : 'subtle',
        };
      }),
      totalFrames: frames.length,
    });
  }

  async #handleScopes(message: DapMessage, args: Record<string, unknown>): Promise<void> {
    const vm = this.#requireVm();
    const frameId = typeof args.frameId === 'number' ? args.frameId : 0;
    if (frameId < 1) {
      throw new Error('invalid frameId');
    }
    const result = (await vm.request('scopes', { frameId: frameId - 1 })) as {
      scopes?: { name: string; variablesReference: number }[];
    };
    const scopes = (result.scopes ?? []).map((scope) => ({
      ...scope,
      expensive: false,
      presentationHint: 'locals',
    }));
    this.#writer.response(message, { scopes });
  }

  async #handleVariables(message: DapMessage, args: Record<string, unknown>): Promise<void> {
    const vm = this.#requireVm();
    const reference = typeof args.variablesReference === 'number' ? args.variablesReference : 0;
    const result = (await vm.request('variables', { variablesReference: reference })) as {
      variables?: { name: string; value: string; type: string; variablesReference: number }[];
    };
    const variables = (result.variables ?? []).map((variable) => ({
      name: variable.name,
      value: variable.value,
      type: variable.type,
      variablesReference: variable.variablesReference,
      evaluateName: variable.name,
    }));
    this.#writer.response(message, { variables });
  }

  async #handleEvaluate(message: DapMessage, args: Record<string, unknown>): Promise<void> {
    const vm = this.#requireVm();
    const expression = typeof args.expression === 'string' ? args.expression : '';
    if (expression === '') {
      throw new Error('evaluate requires an expression');
    }
    const frameId = typeof args.frameId === 'number' ? args.frameId : 1;
    if (frameId !== 1) {
      throw new Error('evaluation is only supported in the top frame');
    }
    const result = (await vm.request('evaluate', { expression })) as {
      value?: string;
      type?: string;
      variablesReference?: number;
    };
    this.#writer.response(message, {
      result: result.value ?? '',
      type: result.type ?? '',
      variablesReference: result.variablesReference ?? 0,
    });
  }

  async #handleResume(
    message: DapMessage,
    args: Record<string, unknown>,
    method: 'continue' | 'next' | 'stepIn' | 'stepOut',
  ): Promise<void> {
    const vm = this.#requireVm();
    await vm.request(method);
    this.#writer.response(message, method === 'continue' ? { allThreadsContinued: true } : {});
  }

  async #handlePause(message: DapMessage): Promise<void> {
    const vm = this.#requireVm();
    await vm.request('pause');
    this.#writer.response(message, {});
  }

  async #handleDisconnect(message: DapMessage): Promise<void> {
    const vm = this.#vm;
    this.#vm = null;
    this.#ended = true;
    if (vm !== null) {
      try {
        await vm.request('disconnect');
      } catch {
        // 会话可能已经结束；dispose 会兜底关闭子进程。
      }
      vm.dispose();
    }
    this.#writer.response(message, {});
  }

  #handleSource(message: DapMessage, args: Record<string, unknown>): void {
    const source = (args.source ?? {}) as Record<string, unknown>;
    const path = typeof source.path === 'string' ? source.path : '';
    const index = this.#sourceMap?.sources.findIndex((item) => samePath(item, path)) ?? -1;
    const content = index >= 0 ? (this.#sourceMap?.sourcesContent[index] ?? null) : null;
    if (content === null) {
      throw new Error(`source content is not available for '${path}'`);
    }
    this.#writer.response(message, { content });
  }

  #requireVm(): VmClient {
    if (this.#vm === null) {
      throw new Error('debug session has not been launched');
    }
    return this.#vm;
  }

  #sourceKeyFor(path: string): string | null {
    return this.#sourceMap?.resolveSource(path) ?? null;
  }

  #initialLineState(path: string, line: number): LineState {
    if (this.#vmTargetFile === null) {
      return {
        requested: line,
        current: line,
        sourceKey: null,
        candidate: null,
        verified: false,
        message: 'debug session has not been launched',
      };
    }
    const sourceKey = this.#sourceKeyFor(path);
    if (sourceKey !== null && this.#sourceMap !== null) {
      const direct = this.#sourceMap.generatedFor(sourceKey, line);
      if (direct !== null) {
        return {
          requested: line,
          current: line,
          sourceKey,
          candidate: direct.line,
          verified: false,
          message: '',
        };
      }
      const next = this.#sourceMap.nextMappedLine(sourceKey, line);
      if (next !== null && next - line <= MAX_SLIDE_LINES) {
        const generated = this.#sourceMap.generatedFor(sourceKey, next);
        if (generated !== null) {
          return {
            requested: line,
            current: next,
            sourceKey,
            candidate: generated.line,
            verified: false,
            message: `moved to line ${next}: no executable code at line ${line}`,
          };
        }
      }
      return {
        requested: line,
        current: line,
        sourceKey,
        candidate: null,
        verified: false,
        message: 'no executable code at this line',
      };
    }
    if (samePath(path, this.#vmTargetFile)) {
      return {
        requested: line,
        current: line,
        sourceKey: null,
        candidate: line,
        verified: false,
        message: '',
      };
    }
    return {
      requested: line,
      current: line,
      sourceKey: null,
      candidate: null,
      verified: false,
      message:
        this.#sourceMap === null
          ? 'no source map for this file; launch the compiled .js or provide a .js.map'
          : 'breakpoints must target the running file',
    };
  }

  // 断点集合在 VM 中是「整文件替换」的，所以每次都把已映射的行合并后整体发送。
  #syncBreakpoints(): Promise<void> {
    const run = this.#syncing.then(async () => {
      const vm = this.#vm;
      if (vm === null || this.#vmTargetFile === null) {
        return;
      }
      const sourceMap = this.#sourceMap;
      for (let round = 0; round < MAX_SLIDE_ROUNDS; round += 1) {
        const union = new Set<number>();
        for (const file of this.#files.values()) {
          for (const line of file.lines) {
            line.verified = false;
            if (line.candidate !== null) {
              union.add(line.candidate);
            }
          }
        }
        const result = (await vm.request('setBreakpoints', {
          file: this.#vmTargetFile,
          lines: [...union].sort((left, right) => left - right),
        })) as { breakpoints?: VmBreakpoint[] };
        const executable = new Set<number>();
        for (const breakpoint of result.breakpoints ?? []) {
          if (breakpoint.verified) {
            executable.add(breakpoint.line);
          }
        }

        let changed = false;
        for (const file of this.#files.values()) {
          for (const line of file.lines) {
            if (line.candidate === null) {
              continue;
            }
            if (executable.has(line.candidate)) {
              line.verified = true;
              line.message =
                line.current !== null && line.current !== line.requested
                  ? `moved to line ${line.current}: no executable code at line ${line.requested}`
                  : '';
              continue;
            }
            if (line.sourceKey === null || sourceMap === null) {
              line.candidate = null;
              line.message = 'no executable code at this line';
              changed = true;
              continue;
            }
            const start = (line.current ?? line.requested) + 1;
            const next = sourceMap.nextMappedLine(line.sourceKey, start);
            if (next === null || next - line.requested > MAX_SLIDE_LINES) {
              line.candidate = null;
              line.message = 'no executable code at this line';
              changed = true;
              continue;
            }
            const generated = sourceMap.generatedFor(line.sourceKey, next);
            line.current = next;
            line.candidate = generated?.line ?? null;
            line.message = `moved to line ${next}: no executable code at line ${line.requested}`;
            changed = true;
          }
        }
        if (!changed) {
          return;
        }
      }
    });
    this.#syncing = run.catch(() => {
      // 让后续请求还能继续尝试；错误由当前请求的调用方处理。
    });
    return run;
  }

  #toClientLocation(file: string, line: number, column: number): ClientLocation {
    if (this.#sourceMap !== null && this.#vmTargetFile !== null && samePath(file, this.#vmTargetFile)) {
      const original = this.#sourceMap.originalAt(line, column);
      if (original !== null) {
        return { file: original.path, line: original.line, column: original.column + 1 };
      }
    }
    return { file, line, column: column + 1 };
  }

  #handleVmEvent(event: string, params: Record<string, unknown>): void {
    if (this.#ended) {
      return;
    }
    if (event === 'output') {
      const category = typeof params.category === 'string' ? params.category : 'stdout';
      const text = typeof params.text === 'string' ? params.text : '';
      this.#writer.event('output', { category, output: text });
      return;
    }
    if (event === 'stopped') {
      const reason = typeof params.reason === 'string' ? params.reason : 'pause';
      const file = typeof params.file === 'string' ? params.file : '';
      const line = typeof params.line === 'number' ? params.line : 0;
      const column = typeof params.column === 'number' ? params.column : 0;
      const location = this.#toClientLocation(file, line, column);
      this.#writer.event('stopped', {
        reason: reason === 'debugger' ? 'breakpoint' : reason,
        description: `Paused at ${basename(location.file)}:${location.line} (${reason})`,
        threadId: 1,
        allThreadsStopped: true,
        preserveFocusHint: false,
      });
      return;
    }
    if (event === 'exited') {
      const code = typeof params.code === 'number' ? params.code : 0;
      this.#writer.event('exited', { exitCode: code });
      return;
    }
    if (event === 'terminated') {
      this.#ended = true;
      this.#writer.event('terminated');
    }
  }
}
