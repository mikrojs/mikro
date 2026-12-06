declare type FormatString = string & {}

declare module '*.txt' {
  const mod: string
  export default mod
}

/* @mikrojs/native runtime files that import `native:mikro/observable` can get
 * pulled into mikrojs's typecheck through `_exports/*` and need the ambient
 * resolvable from this package too. The
 * authoritative declaration lives in @mikrojs/native/runtime/internal.d.ts;
 * this mirror keeps mikrojs's tsc from going to `any`. */
declare module 'native:mikro/observable' {
  export {from, Observable, of} from '@mikrojs/native/runtime/observable/types'
}

declare interface LogFn {
  (fmt: FormatString, ...args: any[]): void

  (...args: any[]): void
}

declare function setInterval(
  // eslint-disable-next-line @typescript-eslint/no-unsafe-function-type
  handler: string | Function,
  timeout?: number,
  ...arguments: any[]
): number
declare function setTimeout(
  // eslint-disable-next-line @typescript-eslint/no-unsafe-function-type
  handler: string | Function,
  timeout?: number,
  ...arguments: any[]
): number
declare function clearInterval(id: number | undefined): void
declare function clearTimeout(id: number | undefined): void

declare function btoa(data: string): string
declare function atob(data: string): string

declare let global: typeof globalThis
declare let console: {
  debug: LogFn
  log: LogFn
  info: LogFn
  error: LogFn
  warn: LogFn
}

declare class AbortError extends Error {
  constructor(message?: string)
  readonly name: 'AbortError'
}

declare class TimeoutError extends Error {
  constructor(message?: string)
  readonly name: 'TimeoutError'
}

declare class AbortSignal {
  readonly aborted: boolean
  readonly reason: unknown
  throwIfAborted(): void
  onabort: (() => void) | null
  addEventListener(type: 'abort', fn: () => void): void
  removeEventListener(type: 'abort', fn: () => void): void
  static abort(reason?: unknown): AbortSignal
  static timeout(ms: number): AbortSignal
  static any(signals: AbortSignal[]): AbortSignal
}

declare class AbortController {
  readonly signal: AbortSignal
  abort(reason?: unknown): void
}

declare interface ImportMetaEnv {
  [key: string]: string | undefined
}

declare interface ImportMeta {
  /** The module's URL. */
  readonly url: string
  /** True for the entry module. */
  readonly main: boolean
  /** The module's folder, as a path `mikro/fs` accepts. Below it, files sit
   *  where they are in the project. */
  readonly dirname: string
  readonly basename: string
  readonly path: string
  readonly env: Readonly<ImportMetaEnv>
}

declare class TextEncoder {
  encode(input?: string): Uint8Array
}

declare class TextDecoder {
  constructor(label?: 'utf-8' | 'utf8')
  decode(input?: ArrayBufferView | ArrayBuffer, options?: {stream?: boolean}): string
}
