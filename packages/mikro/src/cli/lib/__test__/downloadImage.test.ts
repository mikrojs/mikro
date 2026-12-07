import {createHash} from 'node:crypto'
import {
  existsSync,
  mkdirSync,
  mkdtempSync,
  readFileSync,
  realpathSync,
  rmSync,
  writeFileSync,
} from 'node:fs'
import {tmpdir} from 'node:os'
import * as pathlib from 'node:path'

import {create as tarCreate} from 'tar'
import {afterAll, afterEach, beforeEach, expect, test, vi} from 'vitest'

const cache = vi.hoisted(() => ({dir: ''}))
vi.mock('../envPaths.ts', () => ({
  paths: {
    get cache() {
      return cache.dir
    },
  },
}))

// firmware.ts reads the cache folder when it loads
const root = realpathSync(mkdtempSync(pathlib.join(tmpdir(), 'download-image-')))
cache.dir = pathlib.join(root, 'cache')
const {downloadImage} = await import('../firmware.ts')

let tempDir: string
let tarball: Buffer
let sha256: string
const url = 'https://downloads.example.com/firmware/0.21.0/esp32c6-generic+no-ble-abc.tar.gz'

beforeEach(async () => {
  tempDir = mkdtempSync(pathlib.join(root, 'test-'))
  const image = pathlib.join(tempDir, 'image')
  mkdirSync(image)
  writeFileSync(pathlib.join(image, 'flasher_args.json'), '{}')
  writeFileSync(pathlib.join(image, 'app.bin'), 'app')
  const file = pathlib.join(tempDir, 'image.tar.gz')
  await tarCreate({file, cwd: image, gzip: true}, ['flasher_args.json', 'app.bin'])
  tarball = readFileSync(file)
  sha256 = createHash('sha256').update(tarball).digest('hex')
})

afterEach(() => {
  vi.unstubAllGlobals()
  rmSync(tempDir, {recursive: true, force: true})
  rmSync(cache.dir, {recursive: true, force: true})
})

afterAll(() => {
  rmSync(root, {recursive: true, force: true})
})

function serve(body: Buffer, status = 200) {
  const fetch = vi.fn(async () => new Response(new Uint8Array(body), {status}))
  vi.stubGlobal('fetch', fetch)
  return fetch
}

test('downloads the image once, into a folder named after the image under its hash', async () => {
  const fetch = serve(tarball)
  const archive = {url, sha256, size: tarball.length}
  const dir = await downloadImage(archive, '/pkg/dist-fw/esp32c6-generic/no-ble', 'esp32c6-generic')
  expect(dir).toBe(pathlib.join(cache.dir, 'firmware', 'images', sha256, 'no-ble'))
  expect(readFileSync(pathlib.join(dir, 'app.bin'), 'utf8')).toBe('app')

  // The next flash takes it from the cache
  await downloadImage(archive, '/pkg/dist-fw/esp32c6-generic/no-ble', 'esp32c6-generic')
  expect(fetch).toHaveBeenCalledTimes(1)
})

test('two flashes downloading the same image at once both get it whole', async () => {
  serve(tarball)
  const archive = {url, sha256, size: tarball.length}
  const dirs = await Promise.all(
    [1, 2].map(() => downloadImage(archive, '/pkg/no-ble', 'esp32c6-generic')),
  )
  expect(dirs[0]).toBe(dirs[1])
  expect(readFileSync(pathlib.join(dirs[0]!, 'app.bin'), 'utf8')).toBe('app')
})

test('refuses a download whose hash is not the one firmware.json names, and keeps nothing', async () => {
  serve(tarball)
  const archive = {url, sha256: 'b'.repeat(64), size: tarball.length}
  await expect(downloadImage(archive, '/pkg/no-ble', 'esp32c6-generic')).rejects.toThrow(
    `The no-ble image of esp32c6-generic from ${url} has the SHA-256 ${sha256}, not ${'b'.repeat(64)}.`,
  )
  expect(existsSync(pathlib.join(cache.dir, 'firmware', 'images', 'b'.repeat(64), 'no-ble'))).toBe(
    false,
  )
})

test('names the image when the download fails, with the cause', async () => {
  serve(Buffer.from('gone'), 404)
  const error = await downloadImage({url, sha256, size: 1}, '/pkg/no-ble', 'esp32c6-generic').catch(
    (e: unknown) => e,
  )
  expect(error).toMatchObject({
    message: `Could not download the no-ble image of esp32c6-generic from ${url}.`,
    cause: expect.objectContaining({message: expect.stringContaining('404')}),
  })
})
