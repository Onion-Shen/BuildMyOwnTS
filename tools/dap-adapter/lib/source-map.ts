// Source Map v3 的最小实现：只做行级正反映射，够调试器用即可。
// 规范里行列是 0 基；这里对外统一用 1 基行、0 基列，调用方不需要记两套约定。

import { readFileSync } from 'node:fs';
import { dirname, isAbsolute, resolve } from 'node:path';

export interface OriginalLocation {
  path: string;
  line: number; // 1 基
  column: number; // 0 基
  sourceIndex: number;
}

export interface GeneratedLocation {
  line: number; // 1 基
  column: number; // 0 基
}

interface Segment {
  generatedLine: number; // 1 基
  generatedColumn: number; // 0 基
  sourceIndex: number;
  originalLine: number; // 1 基
  originalColumn: number; // 0 基
}

const BASE64 = 'ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/';

function decodeVlq(text: string, start: { index: number }): number {
  let result = 0;
  let shift = 0;
  while (start.index < text.length) {
    const digit = BASE64.indexOf(text[start.index] ?? '');
    start.index += 1;
    if (digit < 0) {
      throw new Error('invalid source map VLQ');
    }
    const continuation = (digit & 32) !== 0;
    result += (digit & 31) << shift;
    shift += 5;
    if (!continuation) {
      const negative = (result & 1) === 1;
      result >>>= 1;
      return negative ? -result : result;
    }
  }
  throw new Error('truncated source map VLQ');
}

export function normalizePath(path: string): string {
  return path.replace(/\\/g, '/');
}

export function samePath(left: string, right: string): boolean {
  const a = normalizePath(left);
  const b = normalizePath(right);
  if (process.platform === 'linux') {
    return a === b;
  }
  return a.toLowerCase() === b.toLowerCase();
}

export class SourceMapFile {
  readonly mapPath: string;
  readonly generatedPath: string;
  readonly sources: string[];
  readonly sourcesContent: (string | null)[];
  #segments: Segment[] = [];
  #byGeneratedLine: Map<number, Segment[]> = new Map();
  #byOriginal: Map<string, Map<number, GeneratedLocation>> = new Map();
  #originalLines: Map<string, number[]> = new Map();

  constructor(mapPath: string, payload: Record<string, unknown>) {
    this.mapPath = mapPath;
    const mapDir = dirname(mapPath);
    const sourceRoot =
      typeof payload.sourceRoot === 'string' ? payload.sourceRoot : '';
    const rawSources = Array.isArray(payload.sources) ? payload.sources : [];
    const rawContent = Array.isArray(payload.sourcesContent) ? payload.sourcesContent : [];
    this.sources = rawSources.map((source: unknown) => {
      const text = typeof source === 'string' ? source : '';
      const combined = sourceRoot === '' ? text : `${sourceRoot.replace(/\/?$/, '/')}${text}`;
      return normalizePath(isAbsolute(combined) ? combined : resolve(mapDir, combined));
    });
    this.sourcesContent = rawSources.map((_, index: number) => {
      const content = rawContent[index];
      return typeof content === 'string' ? content : null;
    });
    const mappings = typeof payload.mappings === 'string' ? payload.mappings : '';
    this.#decode(mappings);
    this.#buildIndexes();
  }

  static load(mapPath: string): SourceMapFile | null {
    try {
      const payload = JSON.parse(readFileSync(mapPath, 'utf8')) as Record<string, unknown>;
      if (payload.version !== 3 || typeof payload.mappings !== 'string') {
        return null;
      }
      return new SourceMapFile(mapPath, payload);
    } catch {
      return null;
    }
  }

  #decode(mappings: string): void {
    let sourceIndex = 0;
    let originalLine = 0;
    let originalColumn = 0;
    const lines = mappings.split(';');
    for (let lineIndex = 0; lineIndex < lines.length; lineIndex += 1) {
      let generatedColumn = 0;
      const line = lines[lineIndex] ?? '';
      if (line === '') {
        continue;
      }
      for (const rawSegment of line.split(',')) {
        if (rawSegment === '') {
          continue;
        }
        const cursor = { index: 0 };
        generatedColumn += decodeVlq(rawSegment, cursor);
        if (cursor.index >= rawSegment.length) {
          continue;
        }
        sourceIndex += decodeVlq(rawSegment, cursor);
        originalLine += decodeVlq(rawSegment, cursor);
        originalColumn += decodeVlq(rawSegment, cursor);
        if (sourceIndex < 0 || sourceIndex >= this.sources.length || originalLine < 0) {
          continue;
        }
        this.#segments.push({
          generatedLine: lineIndex + 1,
          generatedColumn,
          sourceIndex,
          originalLine: originalLine + 1,
          originalColumn,
        });
      }
    }
  }

  #buildIndexes(): void {
    for (const segment of this.#segments) {
      let segments = this.#byGeneratedLine.get(segment.generatedLine);
      if (segments === undefined) {
        segments = [];
        this.#byGeneratedLine.set(segment.generatedLine, segments);
      }
      segments.push(segment);

      const sourcePath = this.sources[segment.sourceIndex];
      if (sourcePath === undefined) {
        continue;
      }
      let lines = this.#byOriginal.get(sourcePath);
      if (lines === undefined) {
        lines = new Map();
        this.#byOriginal.set(sourcePath, lines);
      }
      const existing = lines.get(segment.originalLine);
      const candidate: GeneratedLocation = {
        line: segment.generatedLine,
        column: segment.generatedColumn,
      };
      if (
        existing === undefined ||
        candidate.line < existing.line ||
        (candidate.line === existing.line && candidate.column < existing.column)
      ) {
        lines.set(segment.originalLine, candidate);
      }

      let sorted = this.#originalLines.get(sourcePath);
      if (sorted === undefined) {
        sorted = [];
        this.#originalLines.set(sourcePath, sorted);
      }
      if (sorted.length === 0 || sorted[sorted.length - 1] !== segment.originalLine) {
        if (!sorted.includes(segment.originalLine)) {
          sorted.push(segment.originalLine);
        }
      }
    }
    for (const segments of this.#byGeneratedLine.values()) {
      segments.sort((left, right) => left.generatedColumn - right.generatedColumn);
    }
    for (const lines of this.#originalLines.values()) {
      lines.sort((left, right) => left - right);
    }
  }

  hasSource(path: string): boolean {
    return this.sources.some((source) => samePath(source, path));
  }

  resolveSource(path: string): string | null {
    for (const source of this.sources) {
      if (samePath(source, path)) {
        return source;
      }
    }
    return null;
  }

  originalAt(generatedLine: number, generatedColumn: number): OriginalLocation | null {
    let line = generatedLine;
    let segments = this.#byGeneratedLine.get(line);
    while ((segments === undefined || segments.length === 0) && line > 1) {
      line -= 1;
      segments = this.#byGeneratedLine.get(line);
    }
    if (segments === undefined || segments.length === 0) {
      return null;
    }
    let chosen: Segment | undefined;
    for (const segment of segments) {
      if (segment.generatedColumn <= generatedColumn) {
        chosen = segment;
      } else {
        break;
      }
    }
    chosen ??= segments[0];
    if (chosen === undefined) {
      return null;
    }
    const path = this.sources[chosen.sourceIndex];
    if (path === undefined) {
      return null;
    }
    return {
      path,
      line: chosen.originalLine,
      column: chosen.originalColumn,
      sourceIndex: chosen.sourceIndex,
    };
  }

  generatedFor(sourcePath: string, originalLine: number): GeneratedLocation | null {
    const resolved = this.resolveSource(sourcePath);
    if (resolved === null) {
      return null;
    }
    const lines = this.#byOriginal.get(resolved);
    const location = lines?.get(originalLine);
    return location === undefined ? null : { line: location.line, column: location.column };
  }

  // 返回不小于 line 的下一条有映射的原始行，用于断点滑动。
  nextMappedLine(sourcePath: string, line: number): number | null {
    const resolved = this.resolveSource(sourcePath);
    if (resolved === null) {
      return null;
    }
    const lines = this.#originalLines.get(resolved);
    if (lines === undefined) {
      return null;
    }
    let low = 0;
    let high = lines.length;
    while (low < high) {
      const mid = (low + high) >> 1;
      if ((lines[mid] ?? 0) < line) {
        low = mid + 1;
      } else {
        high = mid;
      }
    }
    return lines[low] ?? null;
  }
}
