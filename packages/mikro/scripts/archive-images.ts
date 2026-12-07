/* eslint-disable no-console */
// For the release, before `pnpm publish`: packs every generic image in
// dist-fw/ into <out>/firmware/<version>/<board>+<image>-<sha12>.tar.gz, writes
// where it will be downloaded from into the image's firmware.json (`archive`),
// and removes the image's other files, so mikro ships only the firmware.json.
// The release uploads <out> to the bucket behind FIRMWARE_BASE_URL. The hash in
// the name means a key never holds other bytes, so a rerun can't break the
// hashes of a version already published.
//
//   FIRMWARE_BASE_URL=https://downloads.example.com/ node scripts/archive-images.ts <out>
import {createHash} from 'node:crypto'
import {readdirSync, readFileSync, renameSync, rmSync, statSync, writeFileSync} from 'node:fs'
import {mkdir} from 'node:fs/promises'
import {dirname, join} from 'node:path'

import {boardFileName, FULL_IMAGE, loadBoards} from '@mikrojs/firmware/boards'
import {create as tarCreate} from 'tar'

const [out] = process.argv.slice(2)
const base = process.env.FIRMWARE_BASE_URL
if (out === undefined || base === undefined || !base.startsWith('https://')) {
  console.error('Usage: FIRMWARE_BASE_URL=https://… node scripts/archive-images.ts <out>')
  process.exit(1)
}
const baseUrl = base.endsWith('/') ? base : `${base}/`

const packageDir = join(import.meta.dirname, '..')
const {version} = JSON.parse(readFileSync(join(packageDir, 'package.json'), 'utf8')) as {
  version: string
}
const {boards, problems} = loadBoards(packageDir)
if (problems.length > 0 || boards.length === 0) {
  console.error('mikro: no images to archive; run `mikro fw check`')
  process.exit(1)
}

for (const board of boards) {
  for (const {name, dir} of [{name: FULL_IMAGE, dir: board.dir}, ...(board.images ?? [])]) {
    const firmwareJson = join(dir, 'firmware.json')
    const json = JSON.parse(readFileSync(firmwareJson, 'utf8')) as Record<string, unknown>
    if (json.archive !== undefined) {
      console.error(`mikro: ${firmwareJson} is archived already`)
      process.exit(1)
    }
    const flasherArgs = JSON.parse(readFileSync(join(dir, 'flasher_args.json'), 'utf8')) as {
      flash_files: Record<string, string>
    }
    // What `mikro fw pack` packs, as `mikro flash --from` reads it
    const files = ['flasher_args.json', 'firmware.json', ...Object.values(flasherArgs.flash_files)]
    const tmp = join(out, `${boardFileName(board.name)}+${name}.tar.gz`)
    await mkdir(out, {recursive: true})
    await tarCreate({file: tmp, cwd: dir, gzip: {level: 9}, portable: true, noMtime: true}, files)
    const sha256 = createHash('sha256').update(readFileSync(tmp)).digest('hex')
    const key = `firmware/${version}/${boardFileName(board.name)}+${name}-${sha256.slice(0, 12)}.tar.gz`
    await mkdir(dirname(join(out, key)), {recursive: true})
    const archived = join(out, key)
    renameSync(tmp, archived)

    const archive = {url: `${baseUrl}${key}`, sha256, size: statSync(archived).size}
    for (const entry of readdirSync(dir)) {
      if (entry !== 'firmware.json') rmSync(join(dir, entry), {recursive: true})
    }
    writeFileSync(firmwareJson, `${JSON.stringify({...json, archive}, null, 2)}\n`)
    console.log(`${key} (${archive.size} bytes)`)
  }
}
