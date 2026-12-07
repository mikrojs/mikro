import {execFile} from 'node:child_process'
import {createWriteStream, existsSync} from 'node:fs'
import * as fs from 'node:fs/promises'
import * as path from 'node:path'
import {pipeline} from 'node:stream/promises'
import {promisify} from 'node:util'

import type {ImageArchive} from '@mikrojs/firmware/boards'

import {paths} from './envPaths.ts'
import {UserError} from './errorMessage.ts'
import {formatSize} from './formatSize.ts'
import {sha256File} from './ota.ts'

const execFileAsync = promisify(execFile)

const CACHE_DIR = path.join(paths.cache, 'firmware')

/** Chip identifier (e.g. "esp32c3", "esp32c6"). */
export type Chip = string

async function downloadUrl(url: string, destPath: string): Promise<void> {
  const res = await fetch(url, {redirect: 'follow'})
  if (!res.ok || !res.body) {
    if (res.body) await res.text()
    throw new UserError(`Failed to download ${url}: ${res.status} ${res.statusText}`)
  }
  await fs.mkdir(path.dirname(destPath), {recursive: true})
  const fileStream = createWriteStream(destPath)
  await pipeline(res.body, fileStream)
}

/**
 * The folder of the firmware archive at `url` (a .tar.gz as `mikro fw pack`
 * writes it), downloaded and extracted into the cache on every flash, since the
 * file at a URL like `.../releases/latest/download/...` can change.
 */
export async function resolveFrom(
  url: string,
  onProgress?: (message: string) => void,
): Promise<string> {
  const cacheKey = url.replace(/[^a-zA-Z0-9_.-]/g, '_')
  const extractedDir = path.join(CACHE_DIR, `ext-${cacheKey}`)
  onProgress?.(`Downloading firmware from ${url}…`)
  const archivePath = path.join(CACHE_DIR, `ext-${cacheKey}.tar.gz`)
  await downloadUrl(url, archivePath)

  await fs.rm(extractedDir, {recursive: true, force: true})
  await fs.mkdir(extractedDir, {recursive: true})
  await execFileAsync('tar', ['xzf', archivePath, '-C', extractedDir])
  await fs.rm(archivePath)

  return extractedDir
}

/**
 * The folder of an image whose package holds only its firmware.json: its
 * archive, downloaded once into the cache under its hash, checked against that
 * hash and extracted. The folder keeps the name of the image's folder in the
 * package (`full`, `no-ble`).
 */
export async function downloadImage(
  archive: ImageArchive,
  imageDir: string,
  boardName: string,
  onProgress?: (message: string) => void,
): Promise<string> {
  const image = path.basename(imageDir)
  const dir = path.join(CACHE_DIR, 'images', archive.sha256, image)
  if (existsSync(path.join(dir, 'flasher_args.json'))) return dir

  onProgress?.(`Downloading the ${image} image of ${boardName} (${formatSize(archive.size)})…`)
  // A folder of this flash's own beside `dir`, so the rename stays on one disk
  await fs.mkdir(path.dirname(dir), {recursive: true})
  const partial = await fs.mkdtemp(`${dir}.partial-`)
  const file = `${partial}.tar.gz`
  try {
    await downloadUrl(archive.url, file).catch((cause: unknown) => {
      throw new UserError(
        `Could not download the ${image} image of ${boardName} from ${archive.url}.`,
        {cause},
      )
    })
    const sha256 = await sha256File(file)
    if (sha256 !== archive.sha256) {
      throw new UserError(
        `The ${image} image of ${boardName} from ${archive.url} has the SHA-256 ${sha256}, ` +
          `not ${archive.sha256}. Try again; if it fails again, the file on the server is wrong.`,
      )
    }
    await execFileAsync('tar', ['xzf', file, '-C', partial])
    // Into place whole, never replacing: a flash of the same image running at
    // the same time may be reading `dir`, and the one that got there first
    // put the same files in it, as the hash names it
    await fs.rename(partial, dir).catch((e: unknown) => {
      if (!existsSync(path.join(dir, 'flasher_args.json'))) throw e
    })
  } finally {
    await Promise.all([fs.rm(partial, {recursive: true, force: true}), fs.rm(file, {force: true})])
  }
  return dir
}
