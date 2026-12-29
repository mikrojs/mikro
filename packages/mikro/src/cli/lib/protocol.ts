/**
 * Unified MIK Protocol — TLV-framed messaging between CLI and device.
 *
 * Frame format: [type: u8][length: u32le][payload: bytes]  (5-byte header)
 *
 * Replaces the previous separate REPL, deploy, and config protocols with
 * a single framing scheme. The device sends MSG_READY, carrying its
 * identity, once per boot when it opens the protocol session, and again in
 * reply to every CMD_HELLO. A host that connects after the boot has missed
 * the announcement, so the CLI drives the handshake with CMD_HELLO instead
 * of waiting for one. Nothing in a MSG_READY says which of the two it is.
 */

import {decode as decodeCbor} from 'cbor2'

// ── Escape hatch ───────────────────────────────────────────────────
// Raw CTRL_R byte triggers hard restart regardless of protocol state.
export const CTRL_R = 0x12

// ── Device → CLI message types ─────────────────────────────────────

export const MSG_READY = 0x01
export const MSG_LOG = 0x02
export const MSG_WARN = 0x03
export const MSG_ERROR = 0x04
export const MSG_RESULT = 0x05
export const MSG_INFO = 0x06
export const MSG_COMPLETIONS = 0x07
export const MSG_EVAL_ERROR = 0x08
export const MSG_PROMPT = 0x09
export const MSG_TEST = 0x0b
export const MSG_DEBUG = 0x0c
/** Emitted once after the last test file's run_done when the device drove
 *  a supervisor-mode manifest. Signals "no more tests coming" to the CLI. */
export const MSG_MANIFEST_DONE = 0x0d

export const MSG_OK = 0x80
export const MSG_ERR = 0x81
export const MSG_CHECKSUM_RESULT = 0x82
export const MSG_CONFIG_ENTRIES = 0x83
/** Chunk of file bytes streamed in response to CMD_FS_GET. Repeated
 *  zero-or-more times before a terminal MSG_OK. */
export const MSG_FS_CHUNK = 0x84

// ── CLI → Device command types ─────────────────────────────────────

export const CMD_EVAL = 0x10
export const CMD_COMPLETE = 0x11
export const CMD_DIRECTIVE = 0x13
export const CMD_EXIT = 0x14
export const CMD_HELLO = 0x15

/** Begins a streaming file PUT. Payload: u16le name_len | name | u32le total_size.
 *  Device opens the staged file and replies OK; body arrives in one or more
 *  CMD_DEPLOY_PUT_CHUNK frames so no single TLV frame ever exceeds the USJ
 *  RX ring. */
export const CMD_DEPLOY_PUT = 0x20
export const CMD_DEPLOY_DONE = 0x21
export const CMD_DEPLOY_ABORT = 0x22
export const CMD_DEPLOY_ERASE = 0x23
/** Appends body bytes to the file opened by the preceding CMD_DEPLOY_PUT.
 *  Payload is raw file data; device fwrites + replies OK per chunk and
 *  closes the file when total_remaining reaches zero. */
export const CMD_DEPLOY_PUT_CHUNK = 0x24
// 0x25 retired: deploy env mutation now flows through CMD_CONFIG_SET/DELETE.
export const CMD_DEPLOY_KEEP = 0x26
export const CMD_DEPLOY_CHECKSUM = 0x27
export const CMD_RESTART = 0x28
export const CMD_RUNTIME_PAUSE = 0x29
export const CMD_RUNTIME_RESUME = 0x2a
/** Pull a file off the device. Payload: u16le path_len | path.
 *  Device streams MSG_FS_CHUNK frames followed by a terminating MSG_OK,
 *  or MSG_ERR on failure. */
export const CMD_FS_GET = 0x2b
/** Clear the on-device log files (log.txt + log.txt.1). No payload.
 *  Device suspends the logger, deletes both files, reopens a fresh
 *  log.txt, and replies MSG_OK. No-op (still OK) when file logging is
 *  disabled. */
export const CMD_LOG_RESET = 0x2c
/** Stage a streamed `.tgz` build for install at the next boot. The device
 *  verifies the SHA-256 now (so a corrupt upload fails synchronously) and the
 *  boot reconcile installs it on a clean heap: no trial, no rollback baseline.
 *  The build must already be staged via CMD_DEPLOY_PUT('/.mikro/upload.tgz', size) +
 *  CMD_DEPLOY_PUT_CHUNK frames. Payload: u16le checksum_len | checksum. */
export const CMD_DEPLOY_BUILD = 0x2d
/** Report and clear the outcome of the last CMD_DEPLOY_BUILD boot install.
 *  No payload. Reply is MSG_OK with: u8 status (0 none | 1 ok | 2 fail)
 *  | u16le chk_len | chk | u16le reason_len | reason
 *  | u16le detail_len | detail. */
export const CMD_DEPLOY_RESULT = 0x2e
/** Every checksum the device holds, in one reply. No payload. Reply is MSG_OK
 *  with: u16le file_count | one `<sha256 hex>  <name>\n` line per manifest
 *  entry whose file is on disk; see {@link parseChecksumListPayload}. */
export const CMD_DEPLOY_CHECKSUM_LIST = 0x2f
/** KEEP for several files. Payload: repeated u16le name_len | name. The
 *  device stages them in order and stops at the first failure, which its
 *  MSG_ERR names. */
export const CMD_DEPLOY_KEEP_MANY = 0x30
/** Remove every file under the app filesystem root: the app, its staging and
 *  rollback copies and all the app wrote. No payload. */
export const CMD_DEPLOY_ERASE_ALL = 0x31

/** Revision of the command set, which the device reports in MSG_READY as
 *  `proto`. Absent means 0. 1: CMD_DEPLOY_CHECKSUM_LIST and
 *  CMD_DEPLOY_KEEP_MANY. 2: CMD_DEPLOY_ERASE_ALL, and the app in /build: deploy
 *  names are relative to it. 3: CMD_MATTER_DECOMMISSION, and Matter reads the
 *  mik.sys `matter_code` key. 4: MSG_READY's features name ip and neopixel,
 *  which older firmware has without listing them. 5: CMD_CONFIG_COMPARE.
 *  Deploys need 2. Mirrors MIK_PROTO_REV. */
export const PROTOCOL_REV = 5

export const CMD_CONFIG_LIST = 0x40
export const CMD_CONFIG_SET = 0x41
export const CMD_CONFIG_DELETE = 0x42
/** KV provisioning: write/delete a kv string value (stored as a CBOR
 *  text-string blob). A leading namespace byte selects the store:
 *  0 = "mik.kv" (app data), 1 = "mik.sys" (runtime/provisioning state,
 *  never synced or cleared by deploys). */
export const CMD_KV_SET = 0x43
export const CMD_KV_DELETE = 0x44
/** Is the env var's stored value this one? Works for secrets, whose value is
 *  never sent back. Payload: u16le key_len | key | u16le val_len | value. Reply
 *  is MSG_OK with u8 same. */
export const CMD_CONFIG_COMPARE = 0x45
/** Matter images only: runs matter.decommission() once Matter has started.
 *  Replies MSG_OK, MSG_ERR "NotStarted" when Matter is not running, or MSG_ERR
 *  with why the provisioned code could not be erased; other firmware does not answer. */
export const CMD_MATTER_DECOMMISSION = 0x50

/** Largest value CMD_KV_SET carries, in UTF-8 bytes. Mirrors the firmware's
 *  buffer in mik_config.cpp (keep the two in sync): sized for a 4 KiB config
 *  document plus its {version, doc} envelope, the largest value this path
 *  sees. The simulator enforces the same limit so a seed that deploys there
 *  also deploys over a real cable. */
export const KV_VALUE_MAX_BYTES = 4608

/** Namespace selector for CMD_KV_SET / CMD_KV_DELETE. */
export type KvNamespace = 'kv' | 'sys'

function kvNamespaceByte(namespace: KvNamespace): number {
  return namespace === 'sys' ? 1 : 0
}

/** Env entry flags */
export const ENV_FLAG_SECRET = 0x01

// ── Frame format ───────────────────────────────────────────────────

/** Header size: 1 byte type + 4 bytes u32le length */
export const HEADER_SIZE = 5

/** Sane ceiling on frame payload size. The wire format allows up to 4 GB, but
 * any MIK frame the CLI receives in practice is at most a few KB. This guards
 * against false-positive frame starts when the byte stream contains raw
 * boot-log text that happens to coincide with a valid message-type byte —
 * e.g. the banner's trailing `\r\n` is `0d 0a`, and `0x0d` (MSG_MANIFEST_DONE)
 * would otherwise have the parser read `0a 31 38 36` ("\n186") as a
 * ~907 MB length and stall forever waiting for the payload. */
export const MAX_FRAME_PAYLOAD = 256 * 1024

/** CR and tab are message types too. Boot text ending in one, followed by a
 * frame with a 0 to 3 byte payload, reads as a length under MAX_FRAME_PAYLOAD.
 * The device sends these two with no or a short payload, so cap them; other
 * types carry payloads too large to bound this way. */
const MAX_PAYLOAD_BY_TYPE: Record<number, number> = {
  [MSG_MANIFEST_DONE]: 0,
  [MSG_PROMPT]: 32,
}

export interface Frame {
  type: number
  payload: Buffer
}

/** Build a TLV frame: [type: u8][length: u32le][payload] */
export function buildFrame(type: number, payload: string | Buffer = Buffer.alloc(0)): Buffer {
  const data = typeof payload === 'string' ? Buffer.from(payload, 'utf-8') : payload
  const frame = Buffer.alloc(HEADER_SIZE + data.length)
  frame[0] = type
  frame.writeUInt32LE(data.length, 1)
  data.copy(frame, HEADER_SIZE)
  return frame
}

/** Parse a single TLV frame from a buffer at the given offset.
 *  Returns null if the buffer doesn't contain a complete frame. The payload
 *  is a view into `buf`, so the caller must not write to `buf` afterwards. */
export function parseFrame(buf: Buffer, offset = 0): {frame: Frame; bytesConsumed: number} | null {
  if (offset + HEADER_SIZE > buf.length) return null

  const type = buf[offset]!
  const length = buf.readUInt32LE(offset + 1)

  if (offset + HEADER_SIZE + length > buf.length) return null

  const payload = buf.subarray(offset + HEADER_SIZE, offset + HEADER_SIZE + length)
  return {frame: {type, payload}, bytesConsumed: HEADER_SIZE + length}
}

// ── CLI → Device command builders ──────────────────────────────────

export function buildEvalCommand(code: string): Buffer {
  return buildFrame(CMD_EVAL, code)
}

export function buildCompleteCommand(partial: string): Buffer {
  return buildFrame(CMD_COMPLETE, partial)
}

export function buildDirectiveCommand(directive: string): Buffer {
  return buildFrame(CMD_DIRECTIVE, directive)
}

export function buildExitCommand(): Buffer {
  return buildFrame(CMD_EXIT)
}

export function buildHelloCommand(): Buffer {
  return buildFrame(CMD_HELLO)
}

export function buildRestartCommand(): Buffer {
  return buildFrame(CMD_RESTART)
}

export function buildRuntimePauseCommand(): Buffer {
  return buildFrame(CMD_RUNTIME_PAUSE)
}

export function buildRuntimeResumeCommand(): Buffer {
  return buildFrame(CMD_RUNTIME_RESUME)
}

/** Build CMD_FS_GET payload: u16le path_len | path */
export function buildFsGetCommand(path: string): Buffer {
  const pathBytes = Buffer.from(path, 'utf-8')
  const payload = Buffer.alloc(2 + pathBytes.length)
  payload.writeUInt16LE(pathBytes.length, 0)
  pathBytes.copy(payload, 2)
  return buildFrame(CMD_FS_GET, payload)
}

/** Build CMD_LOG_RESET (no payload). */
export function buildLogResetCommand(): Buffer {
  return buildFrame(CMD_LOG_RESET)
}

// ── Deploy command builders ────────────────────────────────────────

/** Build a DEPLOY_PUT (begin) payload: u16le name_len | name | u32le total_size.
 *  The file body itself is NOT included — it follows in CMD_DEPLOY_PUT_CHUNK
 *  frames built via {@link buildDeployPutChunkCommand}. Splitting the body
 *  across multiple commands keeps any single TLV frame well under the
 *  device's USJ RX ring, regardless of file size. */
export function buildDeployPutCommand(filename: string, totalSize: number): Buffer {
  const nameBytes = Buffer.from(filename, 'utf-8')
  const payload = Buffer.alloc(2 + nameBytes.length + 4)
  let offset = 0
  payload.writeUInt16LE(nameBytes.length, offset)
  offset += 2
  nameBytes.copy(payload, offset)
  offset += nameBytes.length
  payload.writeUInt32LE(totalSize, offset)
  return buildFrame(CMD_DEPLOY_PUT, payload)
}

/** Build a DEPLOY_PUT_CHUNK frame: payload is raw body bytes (slice of file
 *  data). The host sends one CHUNK per ~2 KB of body and awaits MSG_OK
 *  between frames so the device's RX ring can never overrun. */
export function buildDeployPutChunkCommand(data: Buffer): Buffer {
  return buildFrame(CMD_DEPLOY_PUT_CHUNK, data)
}

export function buildDeployDoneCommand(): Buffer {
  return buildFrame(CMD_DEPLOY_DONE)
}

export function buildDeployAbortCommand(): Buffer {
  return buildFrame(CMD_DEPLOY_ABORT)
}

export function buildDeployEraseCommand(): Buffer {
  return buildFrame(CMD_DEPLOY_ERASE)
}

export function buildDeployEraseAllCommand(): Buffer {
  return buildFrame(CMD_DEPLOY_ERASE_ALL)
}

/** Build DEPLOY_KEEP_MANY payload: repeated u16le name_len | name */
export function buildDeployKeepManyCommand(filenames: string[]): Buffer {
  const parts: Buffer[] = []
  for (const filename of filenames) {
    const nameBytes = Buffer.from(filename, 'utf-8')
    const len = Buffer.alloc(2)
    len.writeUInt16LE(nameBytes.length, 0)
    parts.push(len, nameBytes)
  }
  return buildFrame(CMD_DEPLOY_KEEP_MANY, Buffer.concat(parts))
}

/** Build CMD_DEPLOY_CHECKSUM_LIST (no payload). */
export function buildDeployChecksumListCommand(): Buffer {
  return buildFrame(CMD_DEPLOY_CHECKSUM_LIST)
}

/** The checksums a device holds, from the CMD_DEPLOY_CHECKSUM_LIST reply. */
export interface DeviceChecksums {
  /** File entries in the device's manifest, on disk or not. */
  fileCount: number
  /** Lowercase hex SHA-256 by file name, for the files on disk. */
  hashes: Map<string, string>
}

/** Parse the CMD_DEPLOY_CHECKSUM_LIST reply payload: u16le file_count | lines
 *  of `<64 hex>  <name>`, the format of the `.checksums` manifest. */
export function parseChecksumListPayload(payload: Buffer): DeviceChecksums {
  const fileCount = payload.length >= 2 ? payload.readUInt16LE(0) : 0
  const hashes = new Map<string, string>()
  for (const line of payload.subarray(2).toString('utf-8').split('\n')) {
    if (line.length >= 67 && line[64] === ' ' && line[65] === ' ') {
      hashes.set(line.slice(66), line.slice(0, 64))
    }
  }
  return {fileCount, hashes}
}

/** Build DEPLOY_BUILD payload: u16le checksum_len | checksum (lowercase hex).
 *  The `.tgz` itself is streamed beforehand via CMD_DEPLOY_PUT('/.mikro/upload.tgz')
 *  + CMD_DEPLOY_PUT_CHUNK frames; this command verifies and stages it for
 *  install at the next boot. */
export function buildDeployBuildCommand(checksum: string): Buffer {
  const chkBytes = Buffer.from(checksum, 'utf-8')
  const payload = Buffer.alloc(2 + chkBytes.length)
  payload.writeUInt16LE(chkBytes.length, 0)
  chkBytes.copy(payload, 2)
  return buildFrame(CMD_DEPLOY_BUILD, payload)
}

/** Build CMD_DEPLOY_RESULT (no payload). */
export function buildDeployResultCommand(): Buffer {
  return buildFrame(CMD_DEPLOY_RESULT)
}

/** Outcome of a staged build's boot install, as reported by
 *  CMD_DEPLOY_RESULT. `none` means the device has no outcome recorded. */
export type DeployInstallResult =
  | {status: 'none'}
  | {status: 'ok'; checksum: string}
  | {status: 'fail'; checksum: string; reason: string; detail: string}

/** Parse the CMD_DEPLOY_RESULT reply payload: u8 status | u16le chk_len | chk
 *  | u16le reason_len | reason | u16le detail_len | detail. */
export function parseDeployResultPayload(payload: Buffer): DeployInstallResult {
  const status = payload.length > 0 ? payload[0] : 0
  let offset = 1
  const readString = (): string => {
    if (offset + 2 > payload.length) return ''
    const len = payload.readUInt16LE(offset)
    offset += 2
    const s = payload.subarray(offset, offset + len).toString('utf-8')
    offset += len
    return s
  }
  const checksum = readString()
  const reason = readString()
  const detail = readString()
  if (status === 1) return {status: 'ok', checksum}
  if (status === 2) return {status: 'fail', checksum, reason, detail}
  return {status: 'none'}
}

// ── Config command builders ────────────────────────────────────────

export function buildConfigListCommand(): Buffer {
  return buildFrame(CMD_CONFIG_LIST)
}

/** Build CONFIG_SET payload: u8 flags | u16le key_len | key | u16le val_len | value */
export function buildConfigSetCommand(key: string, value: string, secret: boolean): Buffer {
  const keyBytes = Buffer.from(key, 'utf-8')
  const valBytes = Buffer.from(value, 'utf-8')
  const payload = Buffer.alloc(1 + 2 + keyBytes.length + 2 + valBytes.length)
  let offset = 0
  payload[offset++] = secret ? ENV_FLAG_SECRET : 0x00
  payload.writeUInt16LE(keyBytes.length, offset)
  offset += 2
  keyBytes.copy(payload, offset)
  offset += keyBytes.length
  payload.writeUInt16LE(valBytes.length, offset)
  offset += 2
  valBytes.copy(payload, offset)
  return buildFrame(CMD_CONFIG_SET, payload)
}

/** Build CONFIG_COMPARE payload: u16le key_len | key | u16le val_len | value */
export function buildConfigCompareCommand(key: string, value: string): Buffer {
  const parts = [key, value].flatMap((text) => {
    const bytes = Buffer.from(text, 'utf-8')
    const len = Buffer.alloc(2)
    len.writeUInt16LE(bytes.length, 0)
    return [len, bytes]
  })
  return buildFrame(CMD_CONFIG_COMPARE, Buffer.concat(parts))
}

/** Build CONFIG_DELETE payload: u16le key_len | key */
export function buildConfigDeleteCommand(key: string): Buffer {
  const keyBytes = Buffer.from(key, 'utf-8')
  const payload = Buffer.alloc(2 + keyBytes.length)
  payload.writeUInt16LE(keyBytes.length, 0)
  keyBytes.copy(payload, 2)
  return buildFrame(CMD_CONFIG_DELETE, payload)
}

/** Build KV_SET payload: u8 ns | u16le key_len | key | u16le val_len | value */
export function buildKvSetCommand(key: string, value: string, namespace: KvNamespace): Buffer {
  const keyBytes = Buffer.from(key, 'utf-8')
  const valBytes = Buffer.from(value, 'utf-8')
  const payload = Buffer.alloc(1 + 2 + keyBytes.length + 2 + valBytes.length)
  let offset = 0
  payload[offset++] = kvNamespaceByte(namespace)
  payload.writeUInt16LE(keyBytes.length, offset)
  offset += 2
  keyBytes.copy(payload, offset)
  offset += keyBytes.length
  payload.writeUInt16LE(valBytes.length, offset)
  offset += 2
  valBytes.copy(payload, offset)
  return buildFrame(CMD_KV_SET, payload)
}

export function buildMatterDecommissionCommand(): Buffer {
  return buildFrame(CMD_MATTER_DECOMMISSION)
}

/** Build KV_DELETE payload: u8 ns | u16le key_len | key */
export function buildKvDeleteCommand(key: string, namespace: KvNamespace): Buffer {
  const keyBytes = Buffer.from(key, 'utf-8')
  const payload = Buffer.alloc(1 + 2 + keyBytes.length)
  payload[0] = kvNamespaceByte(namespace)
  payload.writeUInt16LE(keyBytes.length, 1)
  keyBytes.copy(payload, 3)
  return buildFrame(CMD_KV_DELETE, payload)
}

// ── Message parsing ────────────────────────────────────────────────

export type MessageType =
  | 'ready'
  | 'log'
  | 'warn'
  | 'error'
  | 'result'
  | 'info'
  | 'debug'
  | 'completions'
  | 'eval_error'
  | 'prompt'
  | 'ok'
  | 'err'
  | 'checksum_result'
  | 'config_entries'
  | 'fs_chunk'
  | 'test'
  | 'manifest_done'

const MSG_TYPE_MAP: Record<number, MessageType> = {
  [MSG_READY]: 'ready',
  [MSG_LOG]: 'log',
  [MSG_WARN]: 'warn',
  [MSG_ERROR]: 'error',
  [MSG_RESULT]: 'result',
  [MSG_INFO]: 'info',
  [MSG_DEBUG]: 'debug',
  [MSG_COMPLETIONS]: 'completions',
  [MSG_EVAL_ERROR]: 'eval_error',
  [MSG_PROMPT]: 'prompt',
  [MSG_OK]: 'ok',
  [MSG_ERR]: 'err',
  [MSG_CHECKSUM_RESULT]: 'checksum_result',
  [MSG_CONFIG_ENTRIES]: 'config_entries',
  [MSG_FS_CHUNK]: 'fs_chunk',
  [MSG_TEST]: 'test',
  [MSG_MANIFEST_DONE]: 'manifest_done',
}

export interface Message {
  type: MessageType
  payload: Buffer
}

/** Parse a frame into a typed message. Returns null for unknown types. */
export function frameToMessage(frame: Frame): Message | null {
  const type = MSG_TYPE_MAP[frame.type]
  if (!type) return null
  return {type, payload: frame.payload}
}

export interface CompletionResult {
  prefix: string
  items: string[]
}

/** Parse a CBOR-encoded completions message payload */
export function parseCompletions(data: Uint8Array): CompletionResult | null {
  try {
    const parsed = decodeCbor(data) as CompletionResult
    if (typeof parsed.prefix === 'string' && Array.isArray(parsed.items)) {
      return parsed
    }
    return null
  } catch {
    return null
  }
}

// ── Valid device→CLI message type set ──────────────────────────────

/** All known device→CLI message type bytes */
const VALID_MSG_TYPES = new Set(Object.keys(MSG_TYPE_MAP).map(Number))

// ── Frame parser ───────────────────────────────────────────────────

/** Result of feeding data to the FrameParser: complete frames + any raw bytes */
export interface ParseResult {
  frames: Frame[]
  /** Raw bytes skipped before valid frames (boot logs, stray bytes) */
  raw: Buffer | null
}

/** Accumulates incoming data and yields complete frames.
 *  Bytes with unknown type values are collected as raw output.
 *  The buffer is only ever replaced, never written to, so the frame payloads
 *  handed out (views into it) stay valid. */
export class FrameParser {
  private buf: Buffer = Buffer.alloc(0)

  /** Feed data and return complete frames + any raw bytes that were skipped.
   *  The chunk is used in place: the caller must not reuse it. */
  feed(data: Buffer | Uint8Array): ParseResult {
    const incoming = Buffer.isBuffer(data)
      ? data
      : Buffer.from(data.buffer, data.byteOffset, data.byteLength)
    this.buf = this.buf.length > 0 ? Buffer.concat([this.buf, incoming]) : incoming
    const frames: Frame[] = []
    const rawRuns: Buffer[] = []

    let offset = 0
    // Start of the current run of raw bytes, or -1 outside one
    let rawStart = -1
    for (;;) {
      if (offset + HEADER_SIZE > this.buf.length) break

      const type = this.buf[offset]!
      if (
        !VALID_MSG_TYPES.has(type) ||
        this.buf.readUInt32LE(offset + 1) > (MAX_PAYLOAD_BY_TYPE[type] ?? MAX_FRAME_PAYLOAD)
      ) {
        // Not a frame start (an unknown type, or a length over the type's cap as
        // in boot-log text): the run of such bytes goes out as raw output in one piece.
        if (rawStart < 0) rawStart = offset
        offset++
        continue
      }
      if (rawStart >= 0) {
        rawRuns.push(this.buf.subarray(rawStart, offset))
        rawStart = -1
      }

      const result = parseFrame(this.buf, offset)
      if (!result) break
      frames.push(result.frame)
      offset += result.bytesConsumed
    }
    if (rawStart >= 0) rawRuns.push(this.buf.subarray(rawStart, offset))

    // Keep unconsumed bytes
    if (offset > 0) this.buf = this.buf.subarray(offset)

    return {frames, raw: rawRuns.length > 0 ? Buffer.concat(rawRuns) : null}
  }

  /** Drain and return the internal buffer (for displaying stale data) */
  flush(): Buffer {
    const data = this.buf
    this.buf = Buffer.alloc(0)
    return data
  }

  /** Reset internal buffer */
  reset(): void {
    this.buf = Buffer.alloc(0)
  }
}

// ── Incomplete expression detection ────────────────────────────────

/** Returns true if the code has unmatched brackets/parens/braces,
 *  unterminated strings, or template literals. */
export function isIncomplete(code: string): boolean {
  let level = 0
  let inSingleQuote = false
  let inDoubleQuote = false
  let inTemplate = false
  let inLineComment = false
  let inBlockComment = false
  let escape = false

  for (let i = 0; i < code.length; i++) {
    const c = code[i]!

    if (escape) {
      escape = false
      continue
    }

    if (c === '\\' && (inSingleQuote || inDoubleQuote || inTemplate)) {
      escape = true
      continue
    }

    if (inLineComment) {
      if (c === '\n') inLineComment = false
      continue
    }

    if (inBlockComment) {
      if (c === '*' && i + 1 < code.length && code[i + 1] === '/') {
        inBlockComment = false
        i++
      }
      continue
    }

    if (inSingleQuote) {
      if (c === "'") inSingleQuote = false
      continue
    }

    if (inDoubleQuote) {
      if (c === '"') inDoubleQuote = false
      continue
    }

    if (inTemplate) {
      if (c === '`') {
        inTemplate = false
      } else if (c === '$' && i + 1 < code.length && code[i + 1] === '{') {
        level++
        i++
      } else if (c === '}' && level > 0) {
        level--
      }
      continue
    }

    // Not inside any string or comment
    if (c === '/' && i + 1 < code.length) {
      if (code[i + 1] === '/') {
        inLineComment = true
        i++
        continue
      }
      if (code[i + 1] === '*') {
        inBlockComment = true
        i++
        continue
      }
    }

    if (c === "'") {
      inSingleQuote = true
    } else if (c === '"') {
      inDoubleQuote = true
    } else if (c === '`') {
      inTemplate = true
    } else if (c === '(' || c === '[' || c === '{') {
      level++
    } else if (c === ')' || c === ']' || c === '}') {
      level--
    }
  }

  return level > 0 || inSingleQuote || inDoubleQuote || inTemplate || inBlockComment
}
