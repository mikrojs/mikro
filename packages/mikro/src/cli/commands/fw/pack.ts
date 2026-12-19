import {existsSync} from 'node:fs'
import {readFile} from 'node:fs/promises'
import * as pathlib from 'node:path'

import {archiveName} from '@mikrojs/firmware/boards'
import type {InferValue} from '@optique/core/parser'
import {stat} from 'fs/promises'
import {create as tarCreate} from 'tar'

import {agentResult, isAgentMode} from '../../lib/agent.ts'
import {selectBoards} from '../../lib/boardsConfig.ts'
import {displayPath} from '../../lib/displayPath.ts'
import {UserError} from '../../lib/errorMessage.ts'
import {readFlasherArgs} from '../../lib/esptool.ts'
import {formatSize} from '../../lib/formatSize.ts'
import {imageFiles, rp2ImageChip, writeGenericBoard} from '../../lib/fwImage.ts'
import {sha256File} from '../../lib/ota.ts'
import {buildBoardImages, configuredPackage} from './build.ts'
import type {args} from './pack.args.ts'
import {buildFirmware, failFw, pickBoard} from './shared.ts'

type Args = InferValue<typeof args>

/** The name the build gave the firmware, from the firmware.json it writes next
 *  to flasher_args.json; undefined when it has none (or an older
 *  @mikrojs/firmware wrote no firmware.json). */
async function builtName(buildDir: string): Promise<string | undefined> {
  const file = pathlib.join(buildDir, 'firmware.json')
  if (!existsSync(file)) return undefined
  let json: {name?: unknown}
  try {
    json = JSON.parse(await readFile(file, 'utf8')) as typeof json
  } catch (e) {
    throw new UserError(`${file} is not valid JSON: ${(e as Error).message}`)
  }
  const {name} = json
  return typeof name === 'string' ? name : undefined
}

/** The image in `dir` packed as `mikro flash --from` reads it: flasher_args.json,
 *  the files it flashes at their paths, and firmware.json (imageFiles). */
async function packImage(
  dir: string,
  name: string | undefined,
  out: string | undefined,
  image?: string,
) {
  const [chip, files] = await Promise.all([
    rp2ImageChip(dir) ?? readFlasherArgs(dir).then((args) => args.chip),
    imageFiles(dir),
  ])
  // Default to the working directory, like `mikro ota pack`, named after the
  // firmware and the chip, then `+no-ble` for one of a board's other images.
  const archive = `${archiveName(name, chip)}${image ? `+${image}` : ''}`
  const outPath = out ?? pathlib.resolve(`${archive}.tar.gz`)
  await tarCreate({file: outPath, cwd: dir, gzip: {level: 9}, portable: true, noMtime: true}, files)
  const [checksum, info] = await Promise.all([sha256File(outPath), stat(outPath)])
  return {outPath, chip, name, checksum, size: info.size}
}

type Artifact = Awaited<ReturnType<typeof packImage>>

function printArtifact(artifact: Artifact): void {
  // eslint-disable-next-line no-console
  console.log(`Packed firmware for ${artifact.name ?? artifact.chip}`)
  // eslint-disable-next-line no-console
  console.log(`  file      ${displayPath(artifact.outPath)}`)
  // eslint-disable-next-line no-console
  console.log(`  checksum  ${artifact.checksum}`)
  // eslint-disable-next-line no-console
  console.log(`  size      ${formatSize(artifact.size)}`)
}

/** A board package packs its boards' images as `fw build` writes them, so
 *  the archives and the published package hold the same files. A board that
 *  runs a generic image gets its firmware.json and no archive. */
async function packBoards(
  configured: NonNullable<Awaited<ReturnType<typeof configuredPackage>>>,
  config: Args,
  jsonOutput: boolean,
): Promise<void> {
  const all = [...configured.boards, ...configured.generic]
  const selected = selectBoards(all, config.board === '' ? await pickBoard(all) : config.board)
  const boards = configured.boards.filter((b) => selected.includes(b))
  const generic = configured.generic.filter((b) => selected.includes(b))
  const archives = boards.reduce((n, b) => n + 1 + b.images.length, 0)
  if (config.out !== undefined && archives !== 1) {
    throw new UserError(
      archives === 0
        ? '--out names an archive, and a board that runs a generic image has none: pick a board with an image of its own with --board.'
        : '--out names one archive: pick a board without other images with --board.',
    )
  }
  for (const board of generic) await writeGenericBoard(board, configured.packageDir)
  const images =
    boards.length === 0
      ? []
      : await buildBoardImages(
          configured.packageDir,
          boards,
          'fw pack',
          jsonOutput,
          config.parallel,
        )
  if (images === undefined) return
  const artifacts: Artifact[] = []
  for (const image of images) {
    artifacts.push(await packImage(image.dir, image.name, config.out))
    for (const other of image.images ?? []) {
      artifacts.push(await packImage(other.dir, image.name, config.out, other.name))
    }
  }
  if (jsonOutput) {
    agentResult('fw pack', {
      archives: artifacts.map(({outPath, chip, name, checksum, size}) => ({
        path: outPath,
        chip,
        name,
        checksum,
        size,
      })),
      generic: generic.map(({name, firmware}) => ({name, firmware})),
    })
  } else {
    for (const board of generic) {
      // eslint-disable-next-line no-console
      console.log(`${board.name} runs ${board.firmware}, which mikro ships: nothing to pack`)
    }
    artifacts.forEach(printArtifact)
  }
}

export async function run(config: Args): Promise<void> {
  const jsonOutput = isAgentMode()
  try {
    const projectDir = process.cwd()
    const configured = await configuredPackage(projectDir)
    if (configured !== undefined) {
      await packBoards(configured, config, jsonOutput)
      return
    }
    if (config.board !== undefined) {
      throw new UserError(
        '--board picks a board of a board package, and this has no boards.config.ts.',
      )
    }
    if (config.parallel !== undefined) {
      throw new UserError(
        "--parallel builds a board package's images at once, and this has no boards.config.ts.",
      )
    }
    const buildDir = buildFirmware(projectDir, 'fw pack', jsonOutput)
    if (buildDir === undefined) return
    const artifact = await packImage(buildDir, await builtName(buildDir), config.out)
    if (jsonOutput) {
      agentResult('fw pack', {
        path: artifact.outPath,
        chip: artifact.chip,
        name: artifact.name,
        checksum: artifact.checksum,
        size: artifact.size,
      })
    } else {
      printArtifact(artifact)
    }
  } catch (err) {
    failFw('fw pack', err, jsonOutput)
  }
}
