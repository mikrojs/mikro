import {createHash} from 'node:crypto'
import {mkdtemp, rm, writeFile} from 'node:fs/promises'
import {tmpdir} from 'node:os'
import * as pathlib from 'node:path'

import {encode as encodeCbor} from 'cbor2'
import pkg from 'mikro/package.json' with {type: 'json'}
import {firstValueFrom, lastValueFrom, Subject, toArray} from 'rxjs'
import {inc} from 'semver'
import {afterEach, describe, expect, it, vi} from 'vitest'

import {UserError} from '../errorMessage.ts'
import {FirmwareIncompatibleError} from '../firmwareCompat.ts'
import {
  buildFrame,
  CMD_CONFIG_COMPARE,
  CMD_CONFIG_DELETE,
  CMD_CONFIG_LIST,
  CMD_CONFIG_SET,
  CMD_DEPLOY_ABORT,
  CMD_DEPLOY_BUILD,
  CMD_DEPLOY_CHECKSUM_LIST,
  CMD_DEPLOY_DONE,
  CMD_DEPLOY_KEEP_MANY,
  CMD_DEPLOY_PUT,
  CMD_DEPLOY_PUT_CHUNK,
  CMD_DEPLOY_RESULT,
  CMD_DIRECTIVE,
  CMD_EVAL,
  CMD_EXIT,
  CMD_HELLO,
  CMD_MATTER_DECOMMISSION,
  CMD_RESTART,
  CMD_RUNTIME_PAUSE,
  CMD_RUNTIME_RESUME,
  HEADER_SIZE,
  MSG_CONFIG_ENTRIES,
  MSG_ERR,
  MSG_LOG,
  MSG_OK,
  MSG_READY,
  PROTOCOL_REV,
} from '../protocol.ts'
import {
  connectRepl as connectReplImpl,
  type ConnectReplOptions,
  type DeployEvent,
  type DeployFile,
  type DeployOptions,
  DeviceTimeoutError,
  type ReplEvent,
  type ReplSession,
} from '../session.ts'
import type {Transport} from '../transport.ts'

// Track every session opened by a test so we can close any that the test
// itself didn't get to (e.g. on assertion failure or vitest test-timeout).
// Without this an abandoned awaitReady$ inside session.deploy() can fire its
// 10s timeout after the test process has moved on, surfacing as an uncaught
// DeviceTimeoutError that kills the run.
const openSessions = new Set<ReplSession>()

function connectRepl(transport: Transport, options?: ConnectReplOptions): ReplSession {
  const session = connectReplImpl(transport, options)
  openSessions.add(session)
  return session
}

afterEach(() => {
  for (const session of openSessions) session.close()
  openSessions.clear()
  vi.restoreAllMocks()
})

const CLI_VERSION = pkg.version

/** Create a mock transport for testing */
function createMockTransport() {
  const written: Uint8Array[] = []
  const dataSubject = new Subject<Uint8Array>()

  const transport: Transport = {
    write(data: Uint8Array): Promise<void> {
      written.push(new Uint8Array(data))
      return Promise.resolve()
    },
    data: dataSubject.asObservable(),
    close() {
      dataSubject.complete()
    },
  }

  function send(data: Buffer | Uint8Array) {
    dataSubject.next(new Uint8Array(data))
  }

  return {
    transport,
    written,
    send,
    sendFrame(type: number, payload: string | Buffer = Buffer.alloc(0)) {
      send(buildFrame(type, payload))
    },
    complete() {
      dataSubject.complete()
    },
  }
}

/** Parse the type byte from a written frame */
function parseWrittenType(data: Uint8Array): number {
  return data[0]!
}

/** Parse the payload from a written frame */
function parseWrittenPayload(data: Uint8Array): string {
  const len = data[1]! | (data[2]! << 8) | (data[3]! << 16) | (data[4]! << 24)
  return Buffer.from(data.subarray(HEADER_SIZE, HEADER_SIZE + len)).toString('utf-8')
}

/** The device's CHECKSUM_LIST reply for `files`: u16le count | manifest lines. */
function checksumList(files: DeployFile[], fileCount = files.length): Buffer {
  const count = Buffer.alloc(2)
  count.writeUInt16LE(fileCount)
  const lines = files.map(
    (f) => `${createHash('sha256').update(f.data).digest('hex')}  ${f.path}\n`,
  )
  return Buffer.concat([count, Buffer.from(lines.join(''))])
}

describe('session', () => {
  describe('connectRepl', () => {
    it('emits ready event from MSG_READY', () => {
      const {transport, sendFrame} = createMockTransport()
      const session = connectRepl(transport)
      const events: ReplEvent[] = []

      session.messages$.subscribe((e) => events.push(e))
      sendFrame(
        MSG_READY,
        Buffer.from(encodeCbor({chip: 'esp32c6', id: 'aa:bb:cc:dd:ee:ff', v: '0.1.0'})),
      )

      expect(events.length).to.equal(1)
      expect(events[0]!.type).to.equal('ready')
      if (events[0]!.type === 'ready') {
        expect(events[0]!.chip).to.equal('esp32c6')
        expect(events[0]!.id).to.equal('aa:bb:cc:dd:ee:ff')
        expect(events[0]!.version).to.equal('0.1.0')
      }

      session.close()
    })

    it('decodes board and features from MSG_READY', () => {
      const {transport, sendFrame} = createMockTransport()
      const session = connectRepl(transport)
      const events: ReplEvent[] = []

      session.messages$.subscribe((e) => events.push(e))
      sendFrame(
        MSG_READY,
        Buffer.from(
          encodeCbor({
            chip: 'esp32c6',
            board: 'c6-neo',
            features: ['wifi', 'i2s'],
            natives: ['c6-neo/ring-fx'],
          }),
        ),
      )

      expect(events.length).to.equal(1)
      if (events[0]!.type === 'ready') {
        expect(events[0]!.board).to.equal('c6-neo')
        expect(events[0]!.features).to.deep.equal(['wifi', 'i2s'])
        expect(events[0]!.natives).to.deep.equal(['c6-neo/ring-fx'])
      }

      session.close()
    })

    it('leaves board, features and natives undefined on legacy firmware', () => {
      const {transport, sendFrame} = createMockTransport()
      const session = connectRepl(transport)
      const events: ReplEvent[] = []

      session.messages$.subscribe((e) => events.push(e))
      sendFrame(MSG_READY, Buffer.from(encodeCbor({chip: 'esp32c6', id: 'aa'})))

      expect(events.length).to.equal(1)
      if (events[0]!.type === 'ready') {
        expect(events[0]!.board).to.be.undefined
        expect(events[0]!.features).to.be.undefined
        expect(events[0]!.natives).to.be.undefined
      }

      session.close()
    })

    it('emits ready event with version null for old firmware', () => {
      const {transport, sendFrame} = createMockTransport()
      const session = connectRepl(transport)
      const events: ReplEvent[] = []

      session.messages$.subscribe((e) => events.push(e))
      sendFrame(MSG_READY, Buffer.from(encodeCbor({chip: 'esp32c6', id: 'aa:bb:cc:dd:ee:ff'})))

      expect(events.length).to.equal(1)
      if (events[0]!.type === 'ready') {
        expect(events[0]!.version).to.be.null
      }

      session.close()
    })

    it('emits log/warn/error events', () => {
      const {transport, sendFrame} = createMockTransport()
      const session = connectRepl(transport)
      const events: ReplEvent[] = []

      session.messages$.subscribe((e) => events.push(e))
      sendFrame(MSG_LOG, 'hello')

      expect(events.length).to.equal(1)
      expect(events[0]).to.deep.equal({type: 'log', text: 'hello'})

      session.close()
    })

    it('emits raw events for non-TLV bytes', () => {
      const {transport, send} = createMockTransport()
      const session = connectRepl(transport)
      const events: ReplEvent[] = []

      session.messages$.subscribe((e) => events.push(e))
      // Send raw boot text followed by a valid frame
      const raw = Buffer.from('boot: mikrojs v1.0\n')
      const frame = buildFrame(MSG_READY, Buffer.from(encodeCbor({})))
      send(Buffer.concat([raw, frame]))

      // Should get raw event then ready event
      const rawEvents = events.filter((e) => e.type === 'raw')
      const readyEvents = events.filter((e) => e.type === 'ready')
      expect(rawEvents.length).to.be.greaterThanOrEqual(1)
      expect(readyEvents.length).to.equal(1)

      session.close()
    })

    it('emits disconnect on transport complete', () => {
      const {transport, complete} = createMockTransport()
      const session = connectRepl(transport)
      const events: ReplEvent[] = []

      session.messages$.subscribe((e) => events.push(e))
      complete()

      expect(events.some((e) => e.type === 'disconnect')).to.be.true
    })

    it('emits disconnect with the cause when the transport errors', () => {
      const data = new Subject<Uint8Array>()
      const transport: Transport = {
        write: () => Promise.resolve(),
        data: data.asObservable(),
        close() {},
      }
      const session = connectRepl(transport)
      const events: ReplEvent[] = []
      let completed = false

      session.messages$.subscribe({next: (e) => events.push(e), complete: () => (completed = true)})
      data.error(new Error('Device not configured'))

      expect(events.at(-1)).toEqual({type: 'disconnect', error: 'Device not configured'})
      expect(completed).toBe(true)
    })

    it('does not leave a rejection unhandled when a fire-and-forget write fails', async () => {
      const unhandled = vi.fn()
      process.on('unhandledRejection', unhandled)
      try {
        const data = new Subject<Uint8Array>()
        const transport: Transport = {
          write: () => Promise.reject(new Error('Device not configured, cannot drain')),
          data: data.asObservable(),
          close() {},
        }
        const session = connectRepl(transport)

        session.eval('1')
        session.directive('help')
        session.complete('con')
        session.exit()
        session.restart()
        await new Promise((resolve) => setTimeout(resolve, 0))

        expect(unhandled).not.toHaveBeenCalled()
      } finally {
        process.off('unhandledRejection', unhandled)
      }
    })
  })

  describe('matterDecommission', () => {
    function setup() {
      const mock = createMockTransport()
      const session = connectRepl(mock.transport)
      session.messages$.subscribe(() => {})
      mock.sendFrame(MSG_READY, Buffer.from(encodeCbor({chip: 'test', id: '00', v: CLI_VERSION})))
      return {...mock, session}
    }

    async function answer(
      written: Uint8Array[],
      sendFrame: (type: number, payload?: string | Buffer) => void,
      type: number,
      payload?: string,
    ) {
      await vi.waitFor(() =>
        expect(written.map(parseWrittenType)).toContain(CMD_MATTER_DECOMMISSION),
      )
      sendFrame(type, payload)
    }

    it('resolves done on MSG_OK and waits for the ready after the reset', async () => {
      const {session, written, sendFrame} = setup()
      const pending = session.matterDecommission()
      await answer(written, sendFrame, MSG_OK)
      expect(await pending).toBe('done')
      // The ready from before the reset no longer counts as the device being up.
      const ready = firstValueFrom(session.awaitReady$())
      const first = await Promise.race([
        ready.then(() => 'ready'),
        new Promise((resolve) => setTimeout(() => resolve('waiting'), 20)),
      ])
      expect(first).toBe('waiting')
      expect(written.map(parseWrittenType)).not.toContain(CMD_RESTART)
      ready.catch(() => {})
    })

    it('resolves not-started on MSG_ERR NotStarted', async () => {
      const {session, written, sendFrame} = setup()
      const pending = session.matterDecommission()
      await answer(written, sendFrame, MSG_ERR, 'NotStarted')
      expect(await pending).toBe('not-started')
    })

    it('rejects with the device message on another MSG_ERR', async () => {
      const {session, written, sendFrame} = setup()
      const pending = session.matterDecommission().catch((err: unknown) => err)
      await answer(written, sendFrame, MSG_ERR, 'could not erase the pairing code: ESP_FAIL')
      const err = await pending
      expect(err).toBeInstanceOf(UserError)
      expect((err as Error).message).toContain('could not erase the pairing code')
    })
  })

  describe('a device that goes away during a request', () => {
    it('rejects with a UserError naming the request when the device disconnects', async () => {
      const {transport, sendFrame, complete} = createMockTransport()
      const session = connectRepl(transport)
      sendFrame(MSG_READY, Buffer.from(encodeCbor({chip: 'test', id: '00', v: CLI_VERSION})))

      const pending = session.logsReset().catch((err: unknown) => err)
      await new Promise((resolve) => setTimeout(resolve, 0))
      complete()
      const error = await pending

      expect(error).toBeInstanceOf(UserError)
      expect((error as Error).message).toMatch(/^The device disconnected during /)
    })

    it('does not leave the response unhandled when the write fails first', async () => {
      const unhandled = vi.fn()
      process.on('unhandledRejection', unhandled)
      try {
        const data = new Subject<Uint8Array>()
        const writeError = new UserError('Lost the serial connection while writing')
        let ready = false
        const transport: Transport = {
          // The port's error ends the data stream before the drain callback rejects.
          write: () => {
            if (!ready) return Promise.resolve()
            data.error(new Error('Device not configured'))
            return new Promise((_, reject) => setTimeout(() => reject(writeError), 0))
          },
          data: data.asObservable(),
          close() {},
        }
        const session = connectRepl(transport)
        data.next(
          new Uint8Array(
            buildFrame(
              MSG_READY,
              Buffer.from(encodeCbor({chip: 'test', id: '00', v: CLI_VERSION})),
            ),
          ),
        )
        ready = true

        const error = await session.fsGet('/appfs/logs/log.txt').catch((err: unknown) => err)
        await new Promise((resolve) => setTimeout(resolve, 0))

        expect(error).toBe(writeError)
        expect(unhandled).not.toHaveBeenCalled()
      } finally {
        process.off('unhandledRejection', unhandled)
      }
    })
  })

  describe('REPL commands', () => {
    it('eval sends CMD_EVAL frame', () => {
      const {transport, written} = createMockTransport()
      const session = connectRepl(transport)
      session.messages$.subscribe(() => {})

      session.eval('1+1')

      expect(written.length).to.equal(1)
      expect(parseWrittenType(written[0]!)).to.equal(CMD_EVAL)
      expect(parseWrittenPayload(written[0]!)).to.equal('1+1')

      session.close()
    })

    it('directive sends CMD_DIRECTIVE frame', () => {
      const {transport, written} = createMockTransport()
      const session = connectRepl(transport)
      session.messages$.subscribe(() => {})

      session.directive('.mem')

      expect(parseWrittenType(written[0]!)).to.equal(CMD_DIRECTIVE)
      expect(parseWrittenPayload(written[0]!)).to.equal('.mem')

      session.close()
    })

    it('exit sends CMD_EXIT frame', () => {
      const {transport, written} = createMockTransport()
      const session = connectRepl(transport)
      session.messages$.subscribe(() => {})

      session.exit()

      expect(parseWrittenType(written[0]!)).to.equal(CMD_EXIT)
      session.close()
    })

    it('restart sends CMD_RESTART frame', () => {
      const {transport, written} = createMockTransport()
      const session = connectRepl(transport)
      session.messages$.subscribe(() => {})

      session.restart()

      expect(parseWrittenType(written[0]!)).to.equal(CMD_RESTART)
      session.close()
    })
  })

  describe('request/response', () => {
    /** Send MSG_READY so session.ready resolves (required before deploy/config).
     *  Uses the CLI's own version so the firmware-compat check passes. */
    function sendReady(sendFrame: (type: number, payload?: string | Buffer) => void) {
      sendFrame(
        MSG_READY,
        Buffer.from(
          encodeCbor({chip: 'test', id: '00:00:00:00:00:00', v: CLI_VERSION, proto: PROTOCOL_REV}),
        ),
      )
    }

    it('deploy resolves on MSG_OK', async () => {
      const {transport, sendFrame} = createMockTransport()
      const session = connectRepl(transport)
      session.messages$.subscribe(() => {})

      sendReady(sendFrame)

      // Auto-respond to each command with MSG_OK.
      // Deploy with one file + restart:false sends:
      //   PAUSE, PUT-begin /app/main.js, PUT_CHUNK,
      //   PUT-begin /.checksums, PUT_CHUNK,
      //   DONE, RESUME
      let okCount = 0
      const autoRespond = setInterval(() => {
        if (okCount < 7) {
          sendFrame(MSG_OK)
          okCount++
        }
      }, 5)

      const last = await lastValueFrom(
        session.deploy({
          files: [{path: '/app/main.js', data: Buffer.from('hi')}],
          force: true,
          restart: false,
        }),
      )

      clearInterval(autoRespond)
      expect(last.type).to.equal('complete')
      if (last.type === 'complete') {
        expect(last.deployed).to.be.true
        expect(last.stats.put).to.equal(1)
      }

      session.close()
    })

    it('no-op deploy with restart:true resumes the runtime', async () => {
      // Regression: a pre-deploy PAUSE + no-changes + restart:true would
      // leave the device paused (no RESTART issued, finally skipped RESUME
      // because it checked shouldRestart instead of actual-restart).
      const {transport, written, sendFrame} = createMockTransport()
      const session = connectRepl(transport)
      session.messages$.subscribe(() => {})

      sendReady(sendFrame)

      // Respond per frame type: PAUSE/ABORT/RESUME → OK, CHECKSUM_LIST → unchanged.
      const files = [{path: '/app/main.js', data: Buffer.from('hi')}]
      let lastSeen = 0
      const autoRespond = setInterval(() => {
        while (lastSeen < written.length) {
          const type = parseWrittenType(written[lastSeen]!)
          if (type === CMD_DEPLOY_CHECKSUM_LIST) {
            sendFrame(MSG_OK, checksumList(files))
          } else if (type === CMD_RESTART) {
            // fire-and-forget on device; nothing to send back
          } else {
            sendFrame(MSG_OK)
          }
          lastSeen++
        }
      }, 5)

      const last = await lastValueFrom(session.deploy({files, restart: true}))

      clearInterval(autoRespond)
      expect(last.type).to.equal('complete')
      if (last.type === 'complete') {
        expect(last.deployed).to.be.false
      }

      const types = written.map(parseWrittenType)
      expect(types).to.deep.equal([
        CMD_RUNTIME_PAUSE,
        CMD_DEPLOY_CHECKSUM_LIST,
        CMD_DEPLOY_ABORT,
        CMD_RUNTIME_RESUME,
      ])

      session.close()
    })

    it('deploy resumes the device when the pause is never acked', async () => {
      const {transport, written, sendFrame} = createMockTransport()
      const session = connectRepl(transport)
      session.messages$.subscribe(() => {})

      sendReady(sendFrame)

      // The device answered the handshake but is now stuck in a blocking JS
      // turn, so nothing acks CMD_RUNTIME_PAUSE. It still lands eventually,
      // so the deploy has to leave a RESUME behind it or the app stays frozen.
      vi.useFakeTimers()
      try {
        const settled = lastValueFrom(
          session.deploy({
            files: [{path: '/app/main.js', data: Buffer.from('hi')}],
            restart: false,
          }),
        ).then(
          () => null,
          (err: unknown) => err,
        )
        await vi.advanceTimersByTimeAsync(31_000)

        const err = await settled
        expect(err).to.be.instanceOf(DeviceTimeoutError)
        expect((err as DeviceTimeoutError).context).to.equal('runtime pause')
        expect(written.map(parseWrittenType)).to.deep.equal([CMD_RUNTIME_PAUSE, CMD_RUNTIME_RESUME])
      } finally {
        vi.useRealTimers()
      }

      session.close()
    })

    it('deploy with restart:true does not send RESUME', async () => {
      const {transport, written, sendFrame} = createMockTransport()
      const session = connectRepl(transport)
      session.messages$.subscribe(() => {})

      sendReady(sendFrame)

      let lastSeen = 0
      const autoRespond = setInterval(() => {
        while (lastSeen < written.length) {
          const type = parseWrittenType(written[lastSeen]!)
          if (type !== CMD_RESTART) sendFrame(MSG_OK)
          lastSeen++
        }
      }, 5)

      await lastValueFrom(
        session.deploy({
          files: [{path: '/app/main.js', data: Buffer.from('hi')}],
          force: true,
          restart: true,
        }),
      )

      clearInterval(autoRespond)
      const types = written.map(parseWrittenType)
      expect(types).to.not.include(CMD_RUNTIME_RESUME)
      expect(types[0]).to.equal(CMD_RUNTIME_PAUSE)
      expect(types[types.length - 1]).to.equal(CMD_RESTART)

      session.close()
    })

    it('deploy rejects on MSG_ERR', async () => {
      const {transport, sendFrame} = createMockTransport()
      const session = connectRepl(transport)
      session.messages$.subscribe(() => {})

      sendReady(sendFrame)

      // Respond to first command with error after a tick
      setTimeout(() => sendFrame(MSG_ERR, 'disk full'), 5)

      await expect(
        lastValueFrom(
          session.deploy({
            files: [{path: '/app/main.js', data: Buffer.from('hi')}],
            force: true,
            restart: false,
          }),
        ),
      ).rejects.toThrow('disk full')

      session.close()
    })

    /** Deploy one file against a device that answers `failOn` with a
     *  storage-full error; returns the rejection and the command types sent. */
    async function deployToFullDevice(failOn: number, message: string, force: boolean) {
      const files = [{path: '/app/a.js', data: Buffer.from('a')}]
      const {transport, written, sendFrame} = createMockTransport()
      const session = connectRepl(transport)
      session.messages$.subscribe(() => {})

      sendReady(sendFrame)

      let lastSeen = 0
      const autoRespond = setInterval(() => {
        while (lastSeen < written.length) {
          const type = parseWrittenType(written[lastSeen]!)
          // One more file than the build, so KEEP_MANY runs.
          if (type === CMD_DEPLOY_CHECKSUM_LIST) sendFrame(MSG_OK, checksumList(files, 2))
          else if (type === failOn) sendFrame(MSG_ERR, message)
          else sendFrame(MSG_OK)
          lastSeen++
        }
      }, 5)

      const err: unknown = await lastValueFrom(session.deploy({files, force, restart: false})).then(
        () => undefined,
        (e: unknown) => e,
      )

      clearInterval(autoRespond)
      session.close()
      return {err, types: written.map(parseWrittenType)}
    }

    it('explains a full app storage when a PUT chunk cannot be written', async () => {
      const {err, types} = await deployToFullDevice(
        CMD_DEPLOY_PUT_CHUNK,
        'write failed: No space left on device',
        true,
      )

      expect(err).to.be.instanceOf(UserError)
      expect((err as UserError).message).to.include("The device's app storage is full")
      expect(((err as UserError).cause as Error).message).to.equal(
        "deploy put chunk '/app/a.js' @0: write failed: No space left on device",
      )
      expect(types).to.deep.equal([
        CMD_RUNTIME_PAUSE,
        CMD_DEPLOY_PUT,
        CMD_DEPLOY_PUT_CHUNK,
        CMD_DEPLOY_ABORT,
        CMD_RUNTIME_RESUME,
      ])
    })

    it('aborts on any other staging error and passes it through unchanged', async () => {
      // Seen on an esp32c6 with a full storage: EIO, not ENOSPC.
      const {err, types} = await deployToFullDevice(
        CMD_DEPLOY_KEEP_MANY,
        '/app/a.js: create directory failed: I/O error',
        false,
      )

      expect((err as Error).message).to.equal(
        'deploy keep: /app/a.js: create directory failed: I/O error',
      )
      expect(types).to.deep.equal([
        CMD_RUNTIME_PAUSE,
        CMD_DEPLOY_CHECKSUM_LIST,
        CMD_DEPLOY_KEEP_MANY,
        CMD_DEPLOY_ABORT,
        CMD_RUNTIME_RESUME,
      ])
    })

    it('deployBuild streams the tgz then stages it', async () => {
      const dir = await mkdtemp(pathlib.join(tmpdir(), 'mikro-build-'))
      const tgzPath = pathlib.join(dir, 'app.tgz')
      await writeFile(tgzPath, Buffer.from('fake-tgz-bytes'))

      try {
        const {transport, written, sendFrame} = createMockTransport()
        const session = connectRepl(transport)
        session.messages$.subscribe(() => {})

        sendReady(sendFrame)

        // Reply OK to every command (pause, put-begin, put-chunk, build, resume).
        let lastSeen = 0
        const autoRespond = setInterval(() => {
          while (lastSeen < written.length) {
            if (parseWrittenType(written[lastSeen]!) !== CMD_RESTART) sendFrame(MSG_OK)
            lastSeen++
          }
        }, 5)

        const events = await lastValueFrom(
          session.deployBuild(tgzPath, 'a'.repeat(64), {restart: false}).pipe(toArray()),
        )

        clearInterval(autoRespond)
        // One build upload, never a per-file event naming the staging path.
        expect(events.map((e) => e.type)).to.deep.equal([
          'connecting',
          'uploading_build',
          'complete',
        ])
        const last = events.at(-1)!
        if (last.type === 'complete') expect(last.deployed).to.be.true

        const types = written.map(parseWrittenType)
        expect(types).to.deep.equal([
          CMD_RUNTIME_PAUSE,
          CMD_DEPLOY_PUT,
          CMD_DEPLOY_PUT_CHUNK,
          CMD_DEPLOY_BUILD,
          CMD_RUNTIME_RESUME,
        ])

        // PUT-begin targets the build staging name; BUILD carries the checksum.
        const putPayload = Buffer.from(written[1]!.subarray(HEADER_SIZE))
        const nameLen = putPayload.readUInt16LE(0)
        expect(putPayload.subarray(2, 2 + nameLen).toString('utf-8')).to.equal('/.mikro/upload.tgz')
        const buildPayload = Buffer.from(written[3]!.subarray(HEADER_SIZE))
        const chkLen = buildPayload.readUInt16LE(0)
        expect(buildPayload.subarray(2, 2 + chkLen).toString('utf-8')).to.equal('a'.repeat(64))

        session.close()
      } finally {
        await rm(dir, {recursive: true, force: true})
      }
    })

    /** Encode a CMD_DEPLOY_RESULT reply the way the firmware does:
     *  u8 status | u16le len + bytes for checksum, reason, detail. */
    function deployResultPayload(
      status: number,
      checksum: string,
      reason = '',
      detail = '',
    ): Buffer {
      const fields = [checksum, reason, detail].map((s) => Buffer.from(s, 'utf-8'))
      const payload = Buffer.alloc(1 + fields.reduce((n, f) => n + 2 + f.length, 0))
      payload[0] = status
      let offset = 1
      for (const f of fields) {
        payload.writeUInt16LE(f.length, offset)
        offset += 2
        f.copy(payload, offset)
        offset += f.length
      }
      return payload
    }

    /** Drive the mock device through a deployBuild restart: OK every command,
     *  answer CMD_DEPLOY_RESULT with `result`, come back with a fresh READY
     *  once the post-restart blackout (1s) has passed, and never answer
     *  CMD_RESTART or CMD_HELLO with a stray OK (a stray OK would be consumed
     *  as the result read's reply). Returns a stop function. */
    function autoRespondWithRestart(
      written: Uint8Array[],
      sendFrame: (type: number, payload?: string | Buffer) => void,
      result: Buffer,
    ): () => void {
      let lastSeen = 0
      let restartAt: number | null = null
      let readySent = false
      const interval = setInterval(() => {
        while (lastSeen < written.length) {
          const type = parseWrittenType(written[lastSeen]!)
          if (type === CMD_RESTART) {
            restartAt = Date.now()
          } else if (type === CMD_DEPLOY_RESULT) {
            sendFrame(MSG_OK, result)
          } else if (type !== CMD_HELLO) {
            sendFrame(MSG_OK)
          }
          lastSeen++
        }
        if (restartAt !== null && !readySent && Date.now() - restartAt > 1100) {
          readySent = true
          sendReady(sendFrame)
        }
      }, 25)
      return () => clearInterval(interval)
    }

    it('deployBuild with restart:true restarts, then reads the install result', async () => {
      const dir = await mkdtemp(pathlib.join(tmpdir(), 'mikro-build-'))
      const tgzPath = pathlib.join(dir, 'app.tgz')
      await writeFile(tgzPath, Buffer.from('fake-tgz-bytes'))

      try {
        const {transport, written, sendFrame} = createMockTransport()
        const session = connectRepl(transport)
        session.messages$.subscribe(() => {})

        sendReady(sendFrame)

        const stop = autoRespondWithRestart(
          written,
          sendFrame,
          deployResultPayload(1, 'b'.repeat(64)),
        )

        const last = await lastValueFrom(
          session.deployBuild(tgzPath, 'b'.repeat(64), {restart: true}),
        )

        stop()
        expect(last.type).to.equal('complete')
        const types = written.map(parseWrittenType)
        expect(types).to.not.include(CMD_RUNTIME_RESUME)
        expect(types).to.include(CMD_RESTART)
        expect(types[types.length - 1]).to.equal(CMD_DEPLOY_RESULT)

        session.close()
      } finally {
        await rm(dir, {recursive: true, force: true})
      }
    })

    it('deployBuild rejects when the boot install failed', async () => {
      const dir = await mkdtemp(pathlib.join(tmpdir(), 'mikro-build-'))
      const tgzPath = pathlib.join(dir, 'app.tgz')
      await writeFile(tgzPath, Buffer.from('fake-tgz-bytes'))

      try {
        const {transport, written, sendFrame} = createMockTransport()
        const session = connectRepl(transport)
        session.messages$.subscribe(() => {})

        sendReady(sendFrame)

        const stop = autoRespondWithRestart(
          written,
          sendFrame,
          deployResultPayload(2, 'c'.repeat(64), 'install-failed', 'unpack build'),
        )

        await expect(
          lastValueFrom(session.deployBuild(tgzPath, 'c'.repeat(64), {restart: true})),
        ).rejects.toThrow('install failed: install-failed (unpack build)')

        stop()
        // The device rebooted, so the finally block must not send RESUME.
        expect(written.map(parseWrittenType)).to.not.include(CMD_RUNTIME_RESUME)

        session.close()
      } finally {
        await rm(dir, {recursive: true, force: true})
      }
    })

    it('deployBuild rejects on MSG_ERR from the stage step', async () => {
      const dir = await mkdtemp(pathlib.join(tmpdir(), 'mikro-build-'))
      const tgzPath = pathlib.join(dir, 'app.tgz')
      await writeFile(tgzPath, Buffer.from('fake-tgz-bytes'))

      try {
        const {transport, written, sendFrame} = createMockTransport()
        const session = connectRepl(transport)
        session.messages$.subscribe(() => {})

        sendReady(sendFrame)

        // OK for pause/put/chunk; ERR for the BUILD stage; OK for the
        // resume issued by the finally block.
        let lastSeen = 0
        const autoRespond = setInterval(() => {
          while (lastSeen < written.length) {
            const type = parseWrittenType(written[lastSeen]!)
            if (type === CMD_DEPLOY_BUILD) sendFrame(MSG_ERR, 'corrupt build')
            else if (type !== CMD_RESTART) sendFrame(MSG_OK)
            lastSeen++
          }
        }, 5)

        await expect(
          lastValueFrom(session.deployBuild(tgzPath, 'c'.repeat(64), {restart: false})),
        ).rejects.toThrow('corrupt build')

        clearInterval(autoRespond)
        expect(written.map(parseWrittenType)).to.include(CMD_RUNTIME_RESUME)

        session.close()
      } finally {
        await rm(dir, {recursive: true, force: true})
      }
    })

    it('deployBuild refuses firmware below protocol revision 2', async () => {
      const dir = await mkdtemp(pathlib.join(tmpdir(), 'mikro-build-'))
      const tgzPath = pathlib.join(dir, 'app.tgz')
      await writeFile(tgzPath, Buffer.from('fake-tgz-bytes'))

      try {
        const {transport, written, sendFrame} = createMockTransport()
        const session = connectRepl(transport)
        session.messages$.subscribe(() => {})

        sendFrame(
          MSG_READY,
          Buffer.from(
            encodeCbor({chip: 'test', id: '00:00:00:00:00:00', v: CLI_VERSION, proto: 1}),
          ),
        )

        await expect(
          lastValueFrom(session.deployBuild(tgzPath, 'd'.repeat(64), {restart: false})),
        ).rejects.toThrow('Flash newer firmware')
        expect(written).to.have.length(0)

        session.close()
      } finally {
        await rm(dir, {recursive: true, force: true})
      }
    })

    it('config.list resolves with entries', async () => {
      const {transport, sendFrame} = createMockTransport()
      const session = connectRepl(transport)
      session.messages$.subscribe(() => {})

      sendReady(sendFrame)

      setTimeout(
        () =>
          sendFrame(
            MSG_CONFIG_ENTRIES,
            Buffer.from(encodeCbor([{key: 'WIFI', value: 'mynet', secret: false}])),
          ),
        5,
      )

      const entries = await session.config.list()
      expect(entries.length).to.equal(1)
      expect(entries[0]!.key).to.equal('WIFI')

      session.close()
    })

    it('config.set resolves on MSG_OK', async () => {
      const {transport, sendFrame} = createMockTransport()
      const session = connectRepl(transport)
      session.messages$.subscribe(() => {})

      sendReady(sendFrame)
      setTimeout(() => sendFrame(MSG_OK), 5)
      await session.config.set('KEY', 'val', false)

      session.close()
    })

    it('config.delete resolves on MSG_OK', async () => {
      const {transport, sendFrame} = createMockTransport()
      const session = connectRepl(transport)
      session.messages$.subscribe(() => {})

      sendReady(sendFrame)
      setTimeout(() => sendFrame(MSG_OK), 5)
      await session.config.delete('KEY')

      session.close()
    })
  })

  describe('incremental deploy', () => {
    type Respond = (
      type: number,
      payload: Buffer,
      sendFrame: (type: number, payload?: string | Buffer) => void,
    ) => void

    /** Run a deploy against a device that answers each written frame through
     *  `respond`; returns the events or rejection, and the frames written. */
    async function runDeploy(
      options: Parameters<ReplSession['deploy']>[0],
      respond: Respond,
      ready: Record<string, unknown> = {proto: PROTOCOL_REV},
    ) {
      const {transport, written, sendFrame} = createMockTransport()
      const session = connectRepl(transport)
      session.messages$.subscribe(() => {})
      sendFrame(
        MSG_READY,
        Buffer.from(encodeCbor({chip: 'test', id: '00:00:00:00:00:00', v: CLI_VERSION, ...ready})),
      )

      let lastSeen = 0
      const autoRespond = setInterval(() => {
        while (lastSeen < written.length) {
          const frame = written[lastSeen]!
          respond(parseWrittenType(frame), Buffer.from(frame.subarray(HEADER_SIZE)), sendFrame)
          lastSeen++
        }
      }, 5)
      const outcome = await lastValueFrom(session.deploy(options).pipe(toArray())).then(
        (events) => ({events, err: undefined}),
        (err: unknown) => ({events: [] as DeployEvent[], err}),
      )
      clearInterval(autoRespond)
      session.close()
      const frames = written.map((f) => ({
        type: parseWrittenType(f),
        payload: Buffer.from(f.subarray(HEADER_SIZE)),
      }))
      return {...outcome, last: outcome.events.at(-1), frames, types: frames.map((f) => f.type)}
    }

    function app(count: number, name = (i: number) => `/app/mod${i}.js`): DeployFile[] {
      return Array.from({length: count}, (_, i) => ({
        path: name(i),
        data: Buffer.from(`export const v${i} = ${i}\n`),
      }))
    }

    /** Names in a KEEP_MANY payload. */
    function keepNames(payload: Buffer): string[] {
      const names: string[] = []
      for (let offset = 0; offset < payload.length;) {
        const len = payload.readUInt16LE(offset)
        names.push(payload.subarray(offset + 2, offset + 2 + len).toString('utf-8'))
        offset += 2 + len
      }
      return names
    }

    /** The key of a CONFIG_SET (offset 1, after the flags) or CONFIG_DELETE payload. */
    function configKey(payload: Buffer, offset: number): string {
      const len = payload.readUInt16LE(offset)
      return payload.subarray(offset + 2, offset + 2 + len).toString('utf-8')
    }

    it('decodes the protocol revision from MSG_READY', () => {
      const {transport, sendFrame} = createMockTransport()
      const session = connectRepl(transport)
      const events: ReplEvent[] = []
      session.messages$.subscribe((e) => events.push(e))

      sendFrame(MSG_READY, Buffer.from(encodeCbor({chip: 'esp32c6', proto: 1})))
      sendFrame(MSG_READY, Buffer.from(encodeCbor({chip: 'esp32c6'})))

      expect(events.map((e) => (e.type === 'ready' ? e.protocolRev : null))).to.deep.equal([
        1,
        undefined,
      ])
      session.close()
    })

    it('finds nothing changed in one round trip, whatever the file count', async () => {
      const files = app(40)
      const {last, types} = await runDeploy({files, restart: false}, (type, _, sendFrame) => {
        if (type === CMD_DEPLOY_CHECKSUM_LIST) sendFrame(MSG_OK, checksumList(files))
        else sendFrame(MSG_OK)
      })

      expect(last).to.deep.equal({type: 'complete', deployed: false, stats: {put: 0, kept: 40}})
      expect(types).to.deep.equal([
        CMD_RUNTIME_PAUSE,
        CMD_DEPLOY_CHECKSUM_LIST,
        CMD_DEPLOY_ABORT,
        CMD_RUNTIME_RESUME,
      ])
    })

    it('keeps the unchanged files with one KEEP_MANY and puts the rest', async () => {
      const files = app(3)
      // The device holds mod0 and mod1 as built, and an older mod2.
      const onDevice = [files[0]!, files[1]!, {path: '/app/mod2.js', data: Buffer.from('old')}]
      const {last, types, frames} = await runDeploy(
        {files, restart: false},
        (type, _, sendFrame) => {
          if (type === CMD_DEPLOY_CHECKSUM_LIST) sendFrame(MSG_OK, checksumList(onDevice))
          else sendFrame(MSG_OK)
        },
      )

      expect(last).to.deep.equal({type: 'complete', deployed: true, stats: {put: 1, kept: 2}})
      // KEEP_MANY, PUT mod2, PUT the manifest, DONE.
      expect(types).to.deep.equal([
        CMD_RUNTIME_PAUSE,
        CMD_DEPLOY_CHECKSUM_LIST,
        CMD_DEPLOY_KEEP_MANY,
        CMD_DEPLOY_PUT,
        CMD_DEPLOY_PUT_CHUNK,
        CMD_DEPLOY_PUT,
        CMD_DEPLOY_PUT_CHUNK,
        CMD_DEPLOY_DONE,
        CMD_RUNTIME_RESUME,
      ])
      const keep = frames.find((f) => f.type === CMD_DEPLOY_KEEP_MANY)!
      expect(keepNames(keep.payload)).to.deep.equal(['/app/mod0.js', '/app/mod1.js'])
    })

    it('deploys when the device holds a file the build no longer has', async () => {
      const files = app(1)
      const {last, types} = await runDeploy({files, restart: false}, (type, _, sendFrame) => {
        if (type === CMD_DEPLOY_CHECKSUM_LIST) sendFrame(MSG_OK, checksumList(files, 2))
        else sendFrame(MSG_OK)
      })

      expect(last).to.deep.equal({type: 'complete', deployed: true, stats: {put: 0, kept: 1}})
      expect(types).to.include(CMD_DEPLOY_KEEP_MANY)
      expect(types).to.include(CMD_DEPLOY_DONE)
    })

    it('splits KEEP_MANY so no frame exceeds a PUT chunk', async () => {
      const files = app(200, (i) => `/app/${'x'.repeat(40)}${i}.js`)
      const {last, frames} = await runDeploy({files, restart: false}, (type, _, sendFrame) => {
        if (type === CMD_DEPLOY_CHECKSUM_LIST) sendFrame(MSG_OK, checksumList(files, 201))
        else sendFrame(MSG_OK)
      })

      expect(last).to.deep.equal({type: 'complete', deployed: true, stats: {put: 0, kept: 200}})
      const keeps = frames.filter((f) => f.type === CMD_DEPLOY_KEEP_MANY)
      expect(keeps.length).to.be.greaterThan(1)
      for (const keep of keeps) expect(keep.payload.length).to.be.at.most(2048)
      expect(keeps.flatMap((k) => keepNames(k.payload))).to.deep.equal(files.map((f) => f.path))
    })

    it('puts every file when the device cannot list its checksums', async () => {
      const files = app(2)
      const {last, types} = await runDeploy({files, restart: false}, (type, _, sendFrame) => {
        if (type === CMD_DEPLOY_CHECKSUM_LIST) sendFrame(MSG_ERR, 'out of memory')
        else sendFrame(MSG_OK)
      })

      expect(last).to.deep.equal({type: 'complete', deployed: true, stats: {put: 2, kept: 0}})
      expect(types).to.not.include(CMD_DEPLOY_KEEP_MANY)
    })

    it('refuses a deploy on firmware below protocol revision 2', async () => {
      const {err, types} = await runDeploy(
        {files: app(1), restart: false},
        (_, __, sendFrame) => sendFrame(MSG_OK),
        {proto: 1},
      )

      expect(err).to.be.instanceOf(UserError)
      expect((err as UserError).message).to.include('Flash newer firmware')
      expect(types).to.deep.equal([])
    })

    it('explains a full app storage when KEEP_MANY cannot stage a file', async () => {
      const files = app(1)
      const {err, types} = await runDeploy({files, restart: false}, (type, _, sendFrame) => {
        if (type === CMD_DEPLOY_CHECKSUM_LIST) sendFrame(MSG_OK, checksumList(files, 2))
        else if (type === CMD_DEPLOY_KEEP_MANY) {
          sendFrame(MSG_ERR, '/app/mod0.js: create directory failed: No space left on device')
        } else sendFrame(MSG_OK)
      })

      expect(err).to.be.instanceOf(UserError)
      expect((err as UserError).message).to.include('second copy of the app')
      expect(((err as UserError).cause as Error).message).to.equal(
        'deploy keep: /app/mod0.js: create directory failed: No space left on device',
      )
      expect(types).to.deep.equal([
        CMD_RUNTIME_PAUSE,
        CMD_DEPLOY_CHECKSUM_LIST,
        CMD_DEPLOY_KEEP_MANY,
        CMD_DEPLOY_ABORT,
        CMD_RUNTIME_RESUME,
      ])
    })

    describe('env', () => {
      const LOCAL = [
        {key: 'SAME', value: 'a', secret: false},
        {key: 'NEW', value: 'b', secret: false},
        {key: 'TOKEN', value: 's', secret: true},
      ]

      // A secret is listed without its value.
      const ON_DEVICE = [
        {key: 'SAME', value: 'a', secret: false},
        {key: 'TOKEN', value: '', secret: true},
        {key: 'STALE', value: 'x', secret: false},
      ]

      async function deployEnv(
        options: Partial<DeployOptions>,
        ready = {proto: 4},
        onDevice = ON_DEVICE,
      ) {
        const files = app(1)
        const {events, frames} = await runDeploy(
          {files, ...options, restart: false},
          (type, _, sendFrame) => {
            if (type === CMD_DEPLOY_CHECKSUM_LIST) sendFrame(MSG_OK, checksumList(files))
            else if (type === CMD_CONFIG_LIST) {
              sendFrame(MSG_CONFIG_ENTRIES, Buffer.from(encodeCbor(onDevice)))
            } else if (type === CMD_CONFIG_SET || type === CMD_CONFIG_DELETE) {
              sendFrame(MSG_OK, Buffer.from([1]))
            } else if (type === CMD_CONFIG_COMPARE) {
              sendFrame(MSG_OK, Buffer.from([0]))
            } else sendFrame(MSG_OK)
          },
          ready,
        )
        const keys = (type: number, at: number) =>
          frames.filter((f) => f.type === type).map((f) => configKey(f.payload, at))
        return {
          events,
          set: keys(CMD_CONFIG_SET, 1),
          deleted: keys(CMD_CONFIG_DELETE, 0),
          compared: keys(CMD_CONFIG_COMPARE, 0),
        }
      }

      it('sets what the device does not hold and keeps its other variables', async () => {
        const {events, set, deleted} = await deployEnv({envVars: LOCAL})
        expect(set).to.deep.equal(['NEW', 'TOKEN'])
        expect(deleted).to.deep.equal([])
        expect(events).to.deep.include({
          type: 'env_changed',
          changed: ['NEW', 'TOKEN'],
          removed: [],
        })
      })

      it('deletes the other variables with pruneEnv', async () => {
        const {deleted} = await deployEnv({envVars: LOCAL, pruneEnv: true})
        expect(deleted).to.deep.equal(['STALE'])
      })

      it('reports differences without writing them', async () => {
        const {events, set, deleted} = await deployEnv({compareEnv: LOCAL})
        expect(set).to.deep.equal([])
        expect(deleted).to.deep.equal([])
        expect(events).to.deep.include({
          type: 'env_diff',
          diff: {missing: ['NEW'], different: [], unknown: ['TOKEN'], extra: ['STALE']},
        })
      })

      it('asks newer firmware whether a secret is the same', async () => {
        const {events, compared} = await deployEnv({compareEnv: LOCAL}, {proto: PROTOCOL_REV})
        expect(compared).to.deep.equal(['TOKEN'])
        expect(events).to.deep.include({
          type: 'env_diff',
          diff: {missing: ['NEW'], different: ['TOKEN'], unknown: [], extra: ['STALE']},
        })
      })

      it('leaves written variables out of the differences', async () => {
        const {events} = await deployEnv({envVars: LOCAL, compareEnv: LOCAL})
        expect(events).to.deep.include({
          type: 'env_diff',
          diff: {missing: [], different: [], unknown: [], extra: ['STALE']},
        })
      })
    })
  })

  // Everything downstream — the registry sync rules, the re-seed guard in
  // postFlash, the revision `/name set` writes — reads its input from here, and
  // none of it was exercised against a real MSG_READY carrying a name.
  describe('ready frame name pair', () => {
    function readyWith(name?: string) {
      const {transport, sendFrame} = createMockTransport()
      const session = connectRepl(transport, {compat: 'report'})
      session.messages$.subscribe(() => {})
      const ready = firstValueFrom(session.awaitReady$(1000))
      const info: Record<string, string> = {chip: 'test', id: '0', v: CLI_VERSION}
      if (name !== undefined) info.name = name
      sendFrame(MSG_READY, Buffer.from(encodeCbor(info)))
      return ready
    }

    it('decodes a name and its revision', async () => {
      const ready = await readyWith('[7,"kitchen"]')
      expect(ready.name).to.equal('kitchen')
      expect(ready.nameRev).to.equal(7)
      expect(ready.nameCorrupt).to.be.undefined
    })

    // Firmware predating name sync sends no name key at all. That is rev 0 and
    // never-named, which is what lets a flash seed one.
    it('treats an absent name field as never named', async () => {
      const ready = await readyWith()
      expect(ready.name).to.be.undefined
      expect(ready.nameRev).to.equal(0)
      expect(ready.nameCorrupt).to.be.undefined
    })

    it('keeps the revision of a cleared name so the clear can propagate', async () => {
      const ready = await readyWith('[4]')
      expect(ready.name).to.be.undefined
      expect(ready.nameRev).to.equal(4)
    })

    it('flags an unreadable pair rather than reporting revision 0', async () => {
      const ready = await readyWith('not json{')
      expect(ready.nameCorrupt).to.equal(true)
    })
  })

  describe('firmware compat policy', () => {
    /** Outside any ^x.y range the CLI can ever be in. */
    const INCOMPATIBLE_VERSION = '0.0.1'
    /** In-range but not equal: next patch of the CLI's own version. */
    const NEWER_IN_RANGE = inc(CLI_VERSION, 'patch')!

    function awaitReadyWith(version: string, compat?: ConnectReplOptions['compat'], fw?: string) {
      const {transport, sendFrame} = createMockTransport()
      const session = connectRepl(transport, compat ? {compat} : undefined)
      session.messages$.subscribe(() => {})
      const ready = firstValueFrom(session.awaitReady$(1000))
      sendFrame(
        MSG_READY,
        Buffer.from(encodeCbor({chip: 'test', id: '0', v: version, ...(fw ? {fw} : {})})),
      )
      return ready
    }

    it("'enforce' (default) rejects awaitReady$ on incompatible firmware", async () => {
      await expect(awaitReadyWith(INCOMPATIBLE_VERSION)).rejects.toBeInstanceOf(
        FirmwareIncompatibleError,
      )
    })

    it('decodes the fw identity into the ready event', async () => {
      const ready = await awaitReadyWith(CLI_VERSION, undefined, 'acme-sensor-fw')
      expect(ready.fw).to.equal('acme-sensor-fw')
    })

    it('marks the error with customFw when the device reports custom firmware', async () => {
      // No prebuilt exists for chip 'test', so any reported identity is
      // custom. The message must carry the rebuild hint, not the default
      // "flash to update device" advice.
      const err: unknown = await awaitReadyWith(INCOMPATIBLE_VERSION, undefined, 'acme-sensor-fw')
        .then(() => null)
        .catch((e: unknown) => e)
      expect(err).toBeInstanceOf(FirmwareIncompatibleError)
      const incompat = err as FirmwareIncompatibleError
      expect(incompat.customFw).to.equal('acme-sensor-fw')
      expect(incompat.message).to.contain('custom firmware ("acme-sensor-fw")')
      expect(incompat.message).not.to.contain('to update device')
    })

    it('leaves customFw unset when the device reports no identity', async () => {
      const err: unknown = await awaitReadyWith(INCOMPATIBLE_VERSION)
        .then(() => null)
        .catch((e: unknown) => e)
      expect(err).toBeInstanceOf(FirmwareIncompatibleError)
      expect((err as FirmwareIncompatibleError).customFw).toBeUndefined()
    })

    it("'report' resolves silently and attaches the incompatible advisory", async () => {
      const stderr = vi.spyOn(process.stderr, 'write').mockImplementation(() => true)

      const ready = await awaitReadyWith(INCOMPATIBLE_VERSION, 'report')

      expect(ready.advisory?.kind).to.equal('incompatible')
      expect(ready.advisory?.message).to.contain('not compatible')
      expect(stderr).not.toHaveBeenCalled()
    })

    it("'report' stays silent on the soft update_available advisory", async () => {
      const stderr = vi.spyOn(process.stderr, 'write').mockImplementation(() => true)

      const ready = await awaitReadyWith(NEWER_IN_RANGE, 'report')

      expect(ready.advisory?.kind).to.equal('device_newer')
      expect(stderr).not.toHaveBeenCalled()
    })

    it("'best-effort' warns on stderr once and proceeds on incompatible firmware", async () => {
      const stderr = vi.spyOn(process.stderr, 'write').mockImplementation(() => true)

      const ready = await awaitReadyWith(INCOMPATIBLE_VERSION, 'best-effort')

      expect(ready.advisory?.kind).to.equal('incompatible')
      expect(stderr).toHaveBeenCalledTimes(1)
      expect(String(stderr.mock.calls[0]![0])).to.contain('Attempting anyway')
    })
  })
})
