// DAP over stdio：Content-Length 头 + UTF-8 JSON 体。
// 只实现适配器需要的最小子集；帧边界按字节处理，避免把多字节字符切坏。

import type { Readable, Writable } from 'node:stream';

export interface DapMessage {
  seq: number;
  type: string;
  [key: string]: unknown;
}

export class DapReader {
  #stream: Readable;
  #onMessage: (message: DapMessage) => void;
  #buffer: Buffer = Buffer.alloc(0);

  constructor(stream: Readable, onMessage: (message: DapMessage) => void) {
    this.#stream = stream;
    this.#onMessage = onMessage;
    stream.on('data', (chunk: Buffer) => {
      this.#buffer = Buffer.concat([this.#buffer, chunk]);
      this.#drain();
    });
  }

  #drain(): void {
    while (true) {
      const headerEnd = this.#buffer.indexOf('\r\n\r\n');
      if (headerEnd < 0) {
        return;
      }
      const header = this.#buffer.subarray(0, headerEnd).toString('ascii');
      let length = -1;
      for (const line of header.split('\r\n')) {
        const match = /^content-length:\s*(\d+)\s*$/i.exec(line);
        if (match !== null) {
          length = Number.parseInt(match[1] ?? '', 10);
        }
      }
      if (!Number.isFinite(length) || length < 0) {
        // 坏帧无法恢复，丢弃头部后继续，让客户端看到超时而不是静默卡死。
        this.#buffer = this.#buffer.subarray(headerEnd + 4);
        continue;
      }
      const bodyStart = headerEnd + 4;
      if (this.#buffer.length < bodyStart + length) {
        return;
      }
      const body = this.#buffer.subarray(bodyStart, bodyStart + length).toString('utf8');
      this.#buffer = this.#buffer.subarray(bodyStart + length);
      try {
        this.#onMessage(JSON.parse(body) as DapMessage);
      } catch {
        // 单条坏 JSON 不应终止会话；与 DAP 客户端保持一致的最小容错。
      }
    }
  }
}

export class DapWriter {
  #stream: Writable;
  #seq = 1;

  constructor(stream: Writable) {
    this.#stream = stream;
  }

  nextSeq(): number {
    return this.#seq++;
  }

  send(message: DapMessage): void {
    const body = Buffer.from(JSON.stringify(message), 'utf8');
    this.#stream.write(`Content-Length: ${body.length}\r\n\r\n`);
    this.#stream.write(body);
  }

  response(request: DapMessage, body: unknown): void {
    this.send({
      seq: this.nextSeq(),
      type: 'response',
      request_seq: request.seq,
      success: true,
      command: request.command,
      ...(body === undefined ? {} : { body }),
    });
  }

  error(request: DapMessage, message: string): void {
    this.send({
      seq: this.nextSeq(),
      type: 'response',
      request_seq: request.seq,
      success: false,
      command: request.command,
      message,
    });
  }

  event(name: string, body?: unknown): void {
    this.send({
      seq: this.nextSeq(),
      type: 'event',
      event: name,
      ...(body === undefined ? {} : { body }),
    });
  }
}
