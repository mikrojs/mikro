import {existsSync} from 'node:fs'
import * as fs from 'node:fs/promises'
import * as path from 'node:path'

import {chipFamily, UF2_FILE} from '@mikrojs/firmware'
import {
  type BoardProblem,
  checkBoardPackage,
  type ConfiguredBoard,
  type ConfiguredGenericBoard,
  type ConfiguredImage,
  FULL_IMAGE,
  loadBoards,
  readFirmwareJson,
  readGenericBoardJson,
} from '@mikrojs/firmware/boards'

import {boardBuildDir, RP2_BUILT_UF2, staleImage} from './boards.ts'
import {UserError} from './errorMessage.ts'
import {readFlasherArgs} from './esptool.ts'
import {checkFirmwareCompat} from './firmwareCompat.ts'

/** The chip of the image in `dir` when its firmware.json says it is an RP2
 *  image, which has no flasher_args.json. */
export function rp2ImageChip(dir: string): string | undefined {
  const read = readFirmwareJson(path.join(dir, 'firmware.json'))
  return read.ok && chipFamily(read.value.chip) === 'rp2' ? read.value.chip : undefined
}

/** The files under `dir/sub`, relative to `dir`. */
async function filesUnder(dir: string, sub: string): Promise<string[]> {
  if (!existsSync(path.join(dir, sub))) return []
  const entries = await fs.readdir(path.join(dir, sub), {recursive: true, withFileTypes: true})
  return entries
    .filter((e) => e.isFile())
    .map((e) => path.relative(dir, path.join(e.parentPath, e.name)))
    .sort()
}

/** The files of the image in `dir`, relative to it: flasher_args.json, the
 *  files it flashes, and firmware.json (which builds before it lack). An RP2
 *  image: firmware.json, the UF2 and the licence notices. */
export async function imageFiles(dir: string): Promise<string[]> {
  if (rp2ImageChip(dir) !== undefined) {
    return ['firmware.json', UF2_FILE, ...(await filesUnder(dir, 'licenses'))]
  }
  const flasherArgs = await readFlasherArgs(dir)
  return [
    'flasher_args.json',
    ...(existsSync(path.join(dir, 'firmware.json')) ? ['firmware.json'] : []),
    ...flasherArgs.files.map((file) => path.relative(dir, file.filename)),
  ]
}

/** What macOS's Finder leaves in a folder it has shown: not the user's, and
 *  replaced with the folder. */
const FINDER_FILES = new Set(['.DS_Store'])

/** The board a firmware.json names, an image's or a generic board's. */
function boardNameIn(file: string): string | undefined {
  const image = readFirmwareJson(file)
  if (image.ok) return image.value.name
  const generic = readGenericBoardJson(file)
  return generic.ok ? generic.value.name : undefined
}

/** Whether `child` is `parent` or inside it. */
function within(child: string, parent: string): boolean {
  const rel = path.relative(parent, child)
  return rel !== '..' && !rel.startsWith(`..${path.sep}`) && !path.isAbsolute(rel)
}

/** Copy the image in `buildDir` (imageFiles) into `dir`. An RP2 build names
 *  its UF2 after the project, and the image after UF2_FILE. */
async function copyImage(buildDir: string, dir: string): Promise<void> {
  if (rp2ImageChip(buildDir) !== undefined) {
    await fs.mkdir(dir, {recursive: true})
    await fs.copyFile(path.join(buildDir, RP2_BUILT_UF2), path.join(dir, UF2_FILE))
    await fs.copyFile(path.join(buildDir, 'firmware.json'), path.join(dir, 'firmware.json'))
    await fs.cp(path.join(buildDir, 'licenses'), path.join(dir, 'licenses'), {recursive: true})
    return
  }
  for (const file of await imageFiles(buildDir)) {
    await fs.mkdir(path.dirname(path.join(dir, file)), {recursive: true})
    await fs.copyFile(path.join(buildDir, file), path.join(dir, file))
  }
}

const OWN_FOLDER = 'Set "dist" in boards.config.ts to a folder of its own, such as dist-fw.'

/**
 * Check a board's folder before `mikro fw build` builds its images, which
 * replace the folder once they are all built (`full/` and one folder beside it
 * per other image), so a failed build leaves the last images. It must hold
 * nothing but this board's images: not one of `builds` or a folder around one,
 * not the firmware project or a folder around it, no other board's image, no
 * other files. What Finder leaves is fine.
 */
export async function checkBoardFolder(
  board: {name: string; boardDir: string},
  builds: string[],
  projectDir: string,
): Promise<void> {
  const dir = path.resolve(board.boardDir)
  if (
    builds.some((b) => within(path.resolve(b), dir) || within(dir, path.resolve(b))) ||
    within(path.resolve(projectDir), dir)
  ) {
    throw new UserError(
      `The image folder ${dir} holds more than the images, and mikro fw build replaces the ` +
        `whole folder. ${OWN_FOLDER}`,
    )
  }
  if (existsSync(dir)) {
    const entries = (await fs.readdir(dir)).filter((e) => !FINDER_FILES.has(e))
    // This board's images, current or no longer configured, go too
    const images = entries.filter((e) => existsSync(path.join(dir, e, 'firmware.json')))
    const others = images.filter(
      (e) => boardNameIn(path.join(dir, e, 'firmware.json')) !== board.name,
    )
    if (others.length > 0) {
      throw new UserError(
        `${dir} holds the images of other boards (${others.join(', ')}), and mikro fw ` +
          'build replaces the whole folder. Delete them if the package no longer has those boards.',
      )
    }
    const rest = entries.filter((e) => !images.includes(e))
    if (rest.includes('firmware.json')) {
      throw new UserError(
        `${dir} holds an image in the layout from before full/, with firmware.json directly ` +
          'in the folder. Empty the folder, then build again: mikro fw build writes each image ' +
          'to a folder of its own (full/, and one beside it for each other image).',
      )
    }
    if (rest.length > 0) {
      throw new UserError(
        `${dir} holds more than images (${rest.join(', ')}), and mikro fw build replaces the ` +
          `whole folder. ${OWN_FOLDER}`,
      )
    }
  }
}

/**
 * Check the folder of one image of a board (`full`, or `no-ble`) before
 * `mikro fw build --image` builds it; the new image replaces it once built,
 * leaving the others. It must not hold the build or the firmware project, and
 * if it has anything in it, it must be an image of this board.
 */
export async function checkImageFolder(
  board: {name: string; boardDir: string},
  image: string,
  buildDir: string,
  projectDir: string,
): Promise<void> {
  const dir = path.join(path.resolve(board.boardDir), image)
  const build = path.resolve(buildDir)
  if (within(build, dir) || within(dir, build) || within(path.resolve(projectDir), dir)) {
    throw new UserError(
      `The image folder ${dir} holds more than the image, and mikro fw build replaces the ` +
        `whole folder. ${OWN_FOLDER}`,
    )
  }
  if (existsSync(dir) && (await fs.readdir(dir)).some((e) => !FINDER_FILES.has(e))) {
    if (boardNameIn(path.join(dir, 'firmware.json')) !== board.name) {
      throw new UserError(
        `${dir} holds something other than an image of ${board.name}, and mikro fw build ` +
          'replaces the whole folder.',
      )
    }
  }
}

/** Replace a board's folder with its images: the full one, built in
 *  `fullBuild`, in `full/`, and each of its others in a folder beside it. */
export async function writeBoardImages(
  board: {boardDir: string},
  fullBuild: string,
  imageBuilds: {name: string; buildDir: string}[],
): Promise<void> {
  await fs.rm(board.boardDir, {recursive: true, force: true})
  await copyImage(fullBuild, path.join(board.boardDir, FULL_IMAGE))
  for (const {name, buildDir} of imageBuilds) {
    await copyImage(buildDir, path.join(board.boardDir, name))
  }
}

/** Replace the folder of a board that runs a generic image with its
 *  firmware.json: its name and description, and the generic board. */
export async function writeGenericBoard(
  board: ConfiguredGenericBoard,
  packageDir: string,
): Promise<string> {
  await checkBoardFolder(board, [], packageDir)
  const dir = path.join(board.boardDir, FULL_IMAGE)
  await fs.rm(board.boardDir, {recursive: true, force: true})
  await fs.mkdir(dir, {recursive: true})
  const {name, description, firmware} = board
  await fs.writeFile(
    path.join(dir, 'firmware.json'),
    `${JSON.stringify({name, description, firmware}, null, 2)}\n`,
  )
  return dir
}

/** Replace the folder of one image of a board with the image built in
 *  `buildDir`. */
export async function writeBoardImage(
  board: {boardDir: string},
  image: string,
  buildDir: string,
): Promise<string> {
  const dir = path.join(board.boardDir, image)
  await fs.rm(dir, {recursive: true, force: true})
  await copyImage(buildDir, dir)
  return dir
}

/** Whether two feature lists hold the same features. */
function sameFeatures(a: string[], b: string[]): boolean {
  return a.length === b.length && a.every((feature) => b.includes(feature))
}

/** Images that don't match their board in boards.config.ts: another name or
 *  chip, other images than the config lists, or an image without the features
 *  it asks for, or with just the full image's (built before the config
 *  changed, or asking for what the full image already is). An image not built
 *  is checkBoardPackage's to report. */
export function configuredImageProblems(
  packageDir: string,
  boards: ConfiguredBoard[],
): BoardProblem[] {
  const built = loadBoards(packageDir).boards
  const problems: BoardProblem[] = []
  for (const board of boards) {
    const full = built.find((i) => i.key === board.key)
    if (full === undefined) continue
    const problem = (message: string) => problems.push({specifier: board.specifier, message})
    if (full.name !== board.name || full.chip !== board.chip) {
      problem(
        `the image is ${full.name} for ${full.chip}, but boards.config.ts has ` +
          `${board.name} for ${board.chip}; run \`mikro fw build\``,
      )
    }
    const names = (list: string[]) => (list.length > 0 ? list.join(', ') : 'none')
    const listed = (full.images ?? []).map((i) => i.name).sort()
    const wanted = board.images.map((i) => i.name).sort()
    if (listed.join() !== wanted.join()) {
      problem(
        `the other images built are ${names(listed)}, but boards.config.ts has ` +
          `${names(wanted)}; run \`mikro fw build\``,
      )
    }
    for (const configured of board.images) {
      const image = full.images?.find((i) => i.name === configured.name)
      if (image === undefined) continue
      for (const message of featureProblems(configured, image.features)) problem(message)
      if (full.features !== undefined && sameFeatures(image.features, full.features)) {
        problem(
          `the ${configured.name} image has the same features as the full image ` +
            `(${names(full.features)}); leave it out of "images"`,
        )
      }
    }
  }
  return problems
}

/** Boards whose folder holds the other kind than boards.config.ts has (an
 *  image where it runs a generic one, or the other way round), or a generic
 *  board's firmware.json that doesn't match the config. Not built is
 *  checkBoardPackage's to report. */
export function genericBoardProblems(
  packageDir: string,
  boards: ConfiguredBoard[],
  generic: ConfiguredGenericBoard[],
): BoardProblem[] {
  const loaded = loadBoards(packageDir)
  const problems: BoardProblem[] = []
  for (const board of generic) {
    const problem = (message: string) => problems.push({specifier: board.specifier, message})
    const written = loaded.generic.find((b) => b.key === board.key)
    if (loaded.boards.some((b) => b.key === board.key)) {
      problem(
        `boards.config.ts runs ${board.firmware}, but an image is built; run \`mikro fw build\``,
      )
    } else if (
      written !== undefined &&
      (written.name !== board.name ||
        written.firmware !== board.firmware ||
        written.description !== board.description)
    ) {
      problem(
        `the firmware.json has ${written.name} running ${written.firmware}, but ` +
          `boards.config.ts has ${board.name} running ${board.firmware}; run \`mikro fw build\``,
      )
    }
  }
  for (const board of boards) {
    if (loaded.generic.some((b) => b.key === board.key)) {
      problems.push({
        specifier: board.specifier,
        message:
          'boards.config.ts builds an image, but the folder runs a generic one; run `mikro fw build`',
      })
    }
  }
  return problems
}

/** Features an image has that its config switches off, or lacks that it
 *  switches on. */
function featureProblems(configured: ConfiguredImage, features: string[]): string[] {
  return Object.entries(configured.features)
    .filter(([feature, on]) => features.includes(feature) !== on)
    .map(([feature, on]) => `the ${configured.name} image ${on ? 'lacks' : 'has'} ${feature}`)
}

/** What is wrong with one image `mikro fw build --image` wrote: not an image
 *  of the board, or without the features its config asks for. The board's
 *  other images may not be built, so the package as a whole is `fw check`'s. */
export function builtImageProblems(board: ConfiguredBoard, image: string): BoardProblem[] {
  const read = readFirmwareJson(path.join(board.boardDir, image, 'firmware.json'))
  const problems = (messages: string[]) =>
    messages.map((message) => ({specifier: board.specifier, message}))
  if (!read.ok) return problems([read.message])
  if (read.value.name !== board.name || read.value.chip !== board.chip) {
    return problems([
      `the ${image} image is ${read.value.name} for ${read.value.chip}, but boards.config.ts ` +
        `has ${board.name} for ${board.chip}`,
    ])
  }
  const configured = board.images.find((i) => i.name === image)
  return problems(configured ? featureProblems(configured, read.value.features ?? []) : [])
}

/**
 * Everything wrong with a board package's images: checkBoardPackage's list,
 * plus what depends on this CLI (images from a version it doesn't accept, and
 * images older than their last build).
 */
export function boardPackageProblems(packageDir: string): BoardProblem[] {
  const problems = checkBoardPackage(packageDir)
  for (const board of loadBoards(packageDir).boards) {
    const compat = checkFirmwareCompat(board.version)
    if (compat.status === 'incompatible') {
      problems.push({
        specifier: board.specifier,
        message: `${board.name} was built with ${board.version}, which this CLI (${compat.cliVersion}) does not accept (${compat.requiredRange})`,
      })
    }
    const buildDir = boardBuildDir(packageDir, board.key)
    const stale = staleImage({name: board.name, chip: board.chip, dir: board.dir, buildDir})
    if (stale) problems.push({specifier: board.specifier, message: stale})
  }
  return problems
}
