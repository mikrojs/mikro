/**
 * Board packages: prebuilt firmware images that a package declares with a
 * `firmware` condition on its exports, pointing at the image's firmware.json:
 *
 *   "./t-display": {"firmware": "./dist-fw/t-display/full/firmware.json", "default": "./dist/t-display/index.js"}
 *
 * The image folder holds what `mikro fw build` copies out of a build:
 * firmware.json (written by the mikrojs component's CMake), flasher_args.json
 * and the files it lists; for an RP2 chip, firmware.json and the UF2 (UF2_FILE).
 * When the image folder is `full/`, the board's other images (`no-ble`) sit
 * in folders beside it, one image per folder, each with a firmware.json of its
 * own. A board names itself: the name in firmware.json is the name its
 * firmware reports as sys.board.name. A `firmware` target counts
 * as a board only if its firmware.json parses, so another tool's `firmware`
 * condition is reported, not taken for a board.
 *
 * The generic images are boards too, in mikro (`mikro/esp32c6-generic`).
 *
 * The package's boards.config.ts says what `mikro fw build` builds; its
 * exports must match it (checkBoardsConfig). Apps never read the config.
 */
import {existsSync, readdirSync, readFileSync} from 'node:fs'
import {basename, dirname, isAbsolute, join, relative, resolve, sep} from 'node:path'

import {array, enumOf, object, optional, type Schema, string, validate} from '@mikrojs/schema'

import {ALL_CHIPS, type AnyChip, type Chip, chipFamily, CHIPS, UF2_FILE} from './index.ts'

/** A board's image, as its firmware.json describes it. */
export interface BoardImage {
  /** The name the firmware reports: `@acme/devboard`, `esp32c6-generic`. */
  name: string
  description?: string
  chip: string
  /** The Mikro.js version the image was built with. */
  version: string
  /** The specifier of the export that declares the board: `@acme/boards/t-display`. */
  specifier: string
  /** That export's key: `.`, `./t-display`. */
  key: string
  packageName: string
  packageDir: string
  /** The image folder: firmware.json, flasher_args.json and the files it lists. */
  dir: string
  /** The features the image has (`wifi`, `ble`, …); absent in images from
   *  before firmware.json listed them. */
  features?: string[]
  /** The board's other images, besides the full one: the folders beside
   *  `dir` (when it is `full/`) whose firmware.json names the same board. */
  images?: ImageInfo[]
  /** False when only the other images are built: the board's name, chip and
   *  version come from them, and `dir` holds no image. */
  fullBuilt?: false
}

/** One of a board's images besides the full one. */
export interface ImageInfo {
  /** `no-ble`, `no-ble+no-wifi`: what it leaves out or adds. */
  name: string
  features: string[]
  dir: string
}

/** Something wrong with one of a package's `firmware` exports. */
export interface BoardProblem {
  /** The export's specifier, or the package name for a package-wide problem. */
  specifier: string
  message: string
}

/** A `firmware` entry of a package's exports. */
export interface FirmwareExport {
  key: string
  specifier: string
  /** The target as written, and resolved against the package. */
  target: string
  file: string
}

/** The form of a board name: a package name, optionally with /<board>. The
 *  device keeps it in a 64-byte buffer, and a registry checks the same form
 *  (docs/registry-spec.md, "Board names"). */
const BOARD_NAME_RE =
  /^(@[a-z0-9][a-z0-9._-]*\/)?[a-z0-9][a-z0-9._-]*(\/[a-z0-9]([a-z0-9.-]*[a-z0-9])?)?$/
const MAX_BOARD_NAME_LENGTH = 63

const FirmwareJson = object({
  name: string(),
  description: optional(string()),
  chip: enumOf(ALL_CHIPS.map((chip) => ({value: chip}))),
  version: string(),
  features: optional(array(string())),
})

/** The firmware.json of a board that runs a generic image: no image of its
 *  own, the generic board's name in `firmware`. */
const GenericFirmwareJson = object({
  name: string(),
  description: optional(string()),
  firmware: string(),
})

/** A board that runs one of the generic images, as its firmware.json says.
 *  `mikro flash` flashes that image with the board's name written into it. */
export interface GenericBoard {
  name: string
  description?: string
  /** The generic board whose image it runs: `esp32-generic`. */
  firmware: string
  specifier: string
  key: string
  packageName: string
  packageDir: string
}

/** An image name: what it leaves out (`no-ble`) or adds, joined with `+`. */
const IMAGE_NAME_RE = /^(no-)?[a-z0-9]+(\+(no-)?[a-z0-9]+)*$/

/** The full image's folder in the board's, and its name for `--features`. */
export const FULL_IMAGE = 'full'

interface PackageJson {
  name?: string
  description?: string
  exports?: unknown
  publishConfig?: {exports?: unknown}
  files?: unknown
}

/** A board's name in file and artifact names: `@acme/pi` becomes `acme-pi`. */
export function boardFileName(name: string): string {
  return name.replace(/^@/, '').replaceAll('/', '-')
}

/**
 * The name of an image's archive, without `.tar.gz`: `mikro-fw-<name>-<chip>`,
 * or `mikro-fw-<chip>` for firmware without a name. The chip is left out when
 * the name already ends with it (`seeed-xiao-esp32c6`) or is `<chip>-generic`,
 * so the chip is always the last word, or the one before `generic`.
 * `mikro fw pack` names archives this way, and the CI artifact of a build has
 * the same name.
 */
export function archiveName(name: string | undefined, chip: string): string {
  if (name === undefined) return `mikro-fw-${chip}`
  const fileName = boardFileName(name)
  return fileName.endsWith(`-${chip}`) || fileName === chip || fileName === `${chip}-generic`
    ? `mikro-fw-${fileName}`
    : `mikro-fw-${fileName}-${chip}`
}

function readPackageJson(
  packageDir: string,
): {ok: true; value: PackageJson} | {ok: false; message: string} {
  const file = join(packageDir, 'package.json')
  try {
    return {ok: true, value: JSON.parse(readFileSync(file, 'utf8')) as PackageJson}
  } catch (e) {
    return {ok: false, message: `cannot read ${file}: ${(e as Error).message}`}
  }
}

function isObject(value: unknown): value is Record<string, unknown> {
  return typeof value === 'object' && value !== null && !Array.isArray(value)
}

/** The `firmware` condition of each export entry, by key. An exports object
 *  whose keys are conditions, not subpaths, is the `.` entry. */
function firmwareTargets(exports: unknown): Map<string, unknown> {
  const targets = new Map<string, unknown>()
  if (!isObject(exports)) return targets
  const keys = Object.keys(exports)
  const entries =
    keys.length > 0 && keys.every((key) => !key.startsWith('.'))
      ? [['.', exports] as const]
      : Object.entries(exports)
  for (const [key, value] of entries) {
    if (isObject(value) && Object.hasOwn(value, 'firmware')) targets.set(key, value.firmware)
  }
  return targets
}

/** The package's `firmware` exports, and the ones that can't name a board. */
export function firmwareExports(packageDir: string): {
  entries: FirmwareExport[]
  problems: BoardProblem[]
} {
  const read = readPackageJson(packageDir)
  if (!read.ok) return {entries: [], problems: [{specifier: packageDir, message: read.message}]}
  const pkg = read.value
  const packageName = pkg.name ?? packageDir
  const entries: FirmwareExport[] = []
  const problems: BoardProblem[] = []
  for (const [key, target] of firmwareTargets(pkg.exports)) {
    const specifier = key === '.' ? packageName : `${packageName}/${key.replace(/^\.\//, '')}`
    if (key.includes('*')) {
      problems.push({
        specifier,
        message: `the "firmware" condition of "${key}" is under a pattern, which can't be listed; export each board by name`,
      })
    } else if (typeof target !== 'string') {
      problems.push({specifier, message: `the "firmware" condition of "${key}" is not a path`})
    } else {
      entries.push({key, specifier, target, file: resolve(packageDir, target)})
    }
  }
  return {entries, problems}
}

type ImageJson = Pick<BoardImage, 'name' | 'description' | 'chip' | 'version' | 'features'>
type GenericJson = Pick<GenericBoard, 'name' | 'description' | 'firmware'>

/** A firmware.json's content, or why it can't be read. */
function readJson(file: string): {ok: true; value: unknown} | {ok: false; message: string} {
  if (!existsSync(file)) return {ok: false, message: `not built: ${file} does not exist`}
  try {
    return {ok: true, value: JSON.parse(readFileSync(file, 'utf8')) as unknown}
  } catch (e) {
    return {ok: false, message: `${file} is not valid JSON: ${(e as Error).message}`}
  }
}

/** Whether a firmware.json is a generic board's: no image, a `firmware` instead. */
function isGenericJson(json: unknown): boolean {
  return isObject(json) && Object.hasOwn(json, 'firmware')
}

/** `json` checked against `schema` and the board-name form, or why it isn't. */
function checkedJson<T extends {name: string}>(
  schema: Schema,
  json: unknown,
  file: string,
): {ok: true; value: T} | {ok: false; message: string} {
  const invalid = validate(schema, json, '')
  if (invalid) {
    const {message, path} = invalid.error
    return {ok: false, message: `${file}${path ? ` (${path.slice(1)})` : ''}: ${message}`}
  }
  const value = json as T
  if (!BOARD_NAME_RE.test(value.name) || value.name.length > MAX_BOARD_NAME_LENGTH) {
    return {
      ok: false,
      message: `${file}: "${value.name}" is not a board name (at most ${MAX_BOARD_NAME_LENGTH} characters, the form of a package name with an optional /<board>)`,
    }
  }
  return {ok: true, value}
}

function imageJson(
  json: unknown,
  file: string,
): {ok: true; value: ImageJson} | {ok: false; message: string} {
  if (isGenericJson(json)) {
    return {ok: false, message: `${file} is a board that runs a generic image, not an image`}
  }
  const read = checkedJson<ImageJson>(FirmwareJson, json, file)
  if (!read.ok) return read
  const {name, description, chip, version, features} = read.value
  return {ok: true, value: {name, description, chip, version, features}}
}

function genericJson(
  json: unknown,
  file: string,
): {ok: true; value: GenericJson} | {ok: false; message: string} {
  const read = checkedJson<GenericJson>(GenericFirmwareJson, json, file)
  if (!read.ok) return read
  const {name, description, firmware} = read.value
  return {ok: true, value: {name, description, firmware}}
}

/** What an image's firmware.json says, or why it can't describe an image. */
export function readFirmwareJson(
  file: string,
): {ok: true; value: ImageJson} | {ok: false; message: string} {
  const json = readJson(file)
  return json.ok ? imageJson(json.value, file) : json
}

/** What the firmware.json of a board that runs a generic image says, or why
 *  it isn't one. */
export function readGenericBoardJson(
  file: string,
): {ok: true; value: GenericJson} | {ok: false; message: string} {
  const json = readJson(file)
  return json.ok ? genericJson(json.value, file) : json
}

type FoundImage = {image: ImageInfo; json: ImageJson}

/** The images in the folders beside a full image's `full/` folder, named like
 *  an image, sorted by folder. */
function imageFolders(dir: string): FoundImage[] {
  const boardDir = dirname(dir)
  if (basename(dir) !== FULL_IMAGE || !existsSync(boardDir)) return []
  const found: FoundImage[] = []
  for (const entry of readdirSync(boardDir, {withFileTypes: true})) {
    if (!entry.isDirectory() || entry.name === FULL_IMAGE || !IMAGE_NAME_RE.test(entry.name)) {
      continue
    }
    const read = readFirmwareJson(join(boardDir, entry.name, 'firmware.json'))
    if (!read.ok) continue
    const image = {
      name: entry.name,
      features: read.value.features ?? [],
      dir: join(boardDir, entry.name),
    }
    found.push({image, json: read.value})
  }
  return found.sort((a, b) => a.image.name.localeCompare(b.image.name))
}

/** A board's other images: those beside its full image that are images of
 *  the same board. */
function sameBoard(found: FoundImage[], name: string, chip: string): ImageInfo[] {
  return found.filter(({json}) => json.name === name && json.chip === chip).map((f) => f.image)
}

/** A board with only its other images built: theirs, or why it can't be when
 *  they are images of different boards (some built before the config changed). */
function otherImagesBoard(
  file: string,
  found: FoundImage[],
): {ok: true; value: ImageJson & {images: ImageInfo[]}} | {ok: false; message: string} {
  const {name, description, chip, version} = found[0]!.json
  const images = sameBoard(found, name, chip)
  if (images.length === found.length) {
    return {ok: true, value: {name, description, chip, version, images}}
  }
  const list = found.map(({image, json}) => `${image.name} is ${json.name} for ${json.chip}`)
  return {
    ok: false,
    message:
      `not built: ${file} does not exist, and the other images are of different boards ` +
      `(${list.join(', ')}); run \`mikro fw build\``,
  }
}

/** The boards a package declares: those with an image of their own in
 *  `boards`, those that run a generic image in `generic`, and the `firmware`
 *  exports that are neither (not built, or not a Mikro.js firmware.json). */
export function loadBoards(packageDir: string): {
  boards: BoardImage[]
  generic: GenericBoard[]
  problems: BoardProblem[]
} {
  const {entries, problems} = firmwareExports(packageDir)
  const pkg = readPackageJson(packageDir)
  const packageName = (pkg.ok ? pkg.value.name : undefined) ?? packageDir
  const boards: BoardImage[] = []
  const generic: GenericBoard[] = []
  for (const {key, specifier, file} of entries) {
    const json = readJson(file)
    // Only other images built (`mikro fw build --image`): the board's name
    // and chip come from them
    const others = json.ok || existsSync(file) ? [] : imageFolders(dirname(file))
    if (others.length > 0) {
      const read = otherImagesBoard(file, others)
      if (read.ok) {
        const dir = dirname(file)
        boards.push({...read.value, fullBuilt: false, specifier, key, packageName, packageDir, dir})
      } else {
        problems.push({specifier, message: read.message})
      }
    } else if (!json.ok) {
      problems.push({specifier, message: json.message})
    } else if (isGenericJson(json.value)) {
      const read = genericJson(json.value, file)
      if (read.ok) generic.push({...read.value, specifier, key, packageName, packageDir})
      else problems.push({specifier, message: read.message})
    } else {
      const read = imageJson(json.value, file)
      if (read.ok) {
        const dir = dirname(file)
        const images =
          basename(dir) === FULL_IMAGE
            ? sameBoard(imageFolders(dir), read.value.name, read.value.chip)
            : undefined
        boards.push({...read.value, images, specifier, key, packageName, packageDir, dir})
      } else {
        problems.push({specifier, message: read.message})
      }
    }
  }
  return {boards, generic, problems}
}

/** Whether npm publishes `path` (relative to the package) under this `files`
 *  list. Glob entries are taken as covering it: they need npm's matcher. */
function coveredByFiles(files: unknown, path: string): boolean {
  if (!Array.isArray(files)) return false
  return files.some((entry) => {
    if (typeof entry !== 'string') return false
    if (/[*?[{]/.test(entry)) return true
    const prefix = entry.replace(/^\.\//, '').replace(/\/$/, '')
    return path === prefix || path.startsWith(`${prefix}/`)
  })
}

/**
 * Everything wrong with a board package's `firmware` exports, for
 * `mikro fw check` and `mikro fw build`: images missing or not parsing,
 * files flasher_args.json lists missing, images outside the package or not
 * published, two boards with one name, and `publishConfig.exports` pointing
 * elsewhere. Checks that depend on the CLI (the version it accepts, a newer
 * build) are the caller's.
 */
export function checkBoardPackage(packageDir: string): BoardProblem[] {
  const read = readPackageJson(packageDir)
  if (!read.ok) return [{specifier: packageDir, message: read.message}]
  const pkg = read.value
  const {entries} = firmwareExports(packageDir)
  const {boards, generic, problems} = loadBoards(packageDir)
  const packageName = pkg.name ?? packageDir

  for (const {specifier, target, file} of entries) {
    const inPackage = relative(packageDir, dirname(file))
    if (inPackage.startsWith('..') || inPackage.startsWith(sep)) {
      problems.push({specifier, message: `${target} is outside the package`})
      continue
    }
    if (!coveredByFiles(pkg.files, inPackage.split(sep).join('/'))) {
      problems.push({
        specifier,
        message: `the image folder ${inPackage} is not in "files", so it isn't published`,
      })
    }
  }

  for (const board of boards) {
    if (board.fullBuilt === false) {
      const read = readJson(join(board.dir, 'firmware.json'))
      if (!read.ok) problems.push({specifier: board.specifier, message: read.message})
    }
    const full = board.fullBuilt === false ? [] : [board.dir]
    for (const dir of [...full, ...(board.images ?? []).map((image) => image.dir)]) {
      // An RP2 image is its firmware.json and a UF2
      if (chipFamily(board.chip) === 'rp2') {
        const uf2 = join(dir, UF2_FILE)
        if (!existsSync(uf2)) {
          problems.push({specifier: board.specifier, message: `${uf2} does not exist`})
        }
        continue
      }
      const flasherArgs = join(dir, 'flasher_args.json')
      if (!existsSync(flasherArgs)) {
        problems.push({specifier: board.specifier, message: `${flasherArgs} does not exist`})
        continue
      }
      let flash: {flash_files?: Record<string, string>}
      try {
        flash = JSON.parse(readFileSync(flasherArgs, 'utf8')) as typeof flash
      } catch (e) {
        problems.push({
          specifier: board.specifier,
          message: `${flasherArgs} is not valid JSON: ${(e as Error).message}`,
        })
        continue
      }
      for (const file of Object.values(flash.flash_files ?? {})) {
        if (!existsSync(join(dir, file))) {
          problems.push({specifier: board.specifier, message: `${join(dir, file)} does not exist`})
        }
      }
    }
  }

  const byName = new Map<string, {specifier: string}>()
  for (const board of [...boards, ...generic]) {
    const other = byName.get(board.name)
    if (other) {
      problems.push({
        specifier: board.specifier,
        message: `${other.specifier} and ${board.specifier} are both named "${board.name}"`,
      })
    }
    byName.set(board.name, board)
  }

  if (pkg.publishConfig?.exports !== undefined) {
    const published = firmwareTargets(pkg.publishConfig.exports)
    const own = firmwareTargets(pkg.exports)
    for (const key of new Set([...own.keys(), ...published.keys()])) {
      if (own.get(key) !== published.get(key)) {
        problems.push({
          specifier: key === '.' ? packageName : `${packageName}/${key.replace(/^\.\//, '')}`,
          message: `the "firmware" condition of "${key}" differs between "exports" and "publishConfig.exports"`,
        })
      }
    }
  }
  return problems
}

/** The chips a board can be built for. */
export type {Chip} from './index.ts'

/** The features an image can leave out or add, and the ESP-IDF setting that
 *  switches each. */
const FEATURE_SETTINGS = {
  ble: 'CONFIG_BT_ENABLED',
  matter: 'CONFIG_MIKROJS_MATTER',
  wifi: 'CONFIG_MIKROJS_WIFI',
} as const

/** What a Matter image adds to its setting: BLE commissioning, and a partition
 *  table with room for the stack. */
const MATTER_SDKCONFIG = join(import.meta.dirname, '..', 'sdkconfig.matter')
const MATTER_PARTITIONS = join(import.meta.dirname, '..', 'partitions_matter.csv')

/** A feature an image can leave out or add. */
export type Feature = keyof typeof FEATURE_SETTINGS

/** An image of a board besides the full one: features switched off (`false`)
 *  or on (`true`) compared with the full image. */
export type ImageFeatures = Partial<Record<Feature, boolean>>

/** An image's name: `{ble: false}` is `no-ble`, `{ble: false, wifi: false}`
 *  is `no-ble+no-wifi`, a feature switched on is its own name. */
export function imageName(features: ImageFeatures): string {
  return Object.entries(features)
    .sort(([a], [b]) => a.localeCompare(b))
    .map(([feature, on]) => (on ? feature : `no-${feature}`))
    .join('+')
}

/** `name` with its parts in imageName's order, so `no-wifi+no-ble` is
 *  `no-ble+no-wifi`. */
export function sortImageName(name: string): string {
  const feature = (part: string) => part.replace(/^no-/, '')
  return name
    .split('+')
    .sort((a, b) => feature(a).localeCompare(feature(b)))
    .join('+')
}

/** A board in boards.config.ts. Paths are relative to the package. */
export interface BoardConfig {
  /** The chip the board is built around. */
  chip: AnyChip
  /** The Pico SDK board (PICO_BOARD) of an RP2 board: `pico2`, `pico2_w`.
   *  RP2 boards take none of the ESP-IDF fields below. */
  picoBoard?: string
  /** The name the firmware reports as sys.board.name. Default: the specifier
   *  of the board's export (`@acme/devboard`, `@acme/boards/t-display`). */
  name?: string
  /** Shown when `mikro flash` asks which board to flash. Default: the
   *  package's description. */
  description?: string
  /** ESP-IDF settings (sdkconfig fragments), applied after the firmware's own. */
  sdkconfig?: string | readonly string[]
  /** A partition table (CSV) to use instead of the firmware's. */
  partitions?: string
  /** Native modules to compile in, by the specifiers apps import. */
  nativeModules?: readonly string[]
  /** A firmware project (a folder with a CMakeLists.txt) to build instead of
   *  the one `mikro fw build` generates. It brings its own settings,
   *  partition table and native modules. */
  project?: string
  /** Images to build besides the full one, each with features switched off
   *  or on: `[{ble: false}, {ble: false, wifi: false}]`. */
  images?: readonly ImageFeatures[]
  /** Only for a board on the generic firmware (GenericBoardConfig). */
  firmware?: never
}

/** The generic boards, one per chip: the firmware a board on the generic
 *  firmware runs. */
const GENERIC_FIRMWARE = CHIPS.map((chip) => `${chip}-generic` as const)
export type GenericFirmware = (typeof GENERIC_FIRMWARE)[number]

function isGenericFirmware(name: unknown): name is GenericFirmware {
  return (GENERIC_FIRMWARE as readonly unknown[]).includes(name)
}

/** A board in boards.config.ts that runs one of the generic images, such as a
 *  board whose drivers are all JavaScript. `mikro flash` writes its name into
 *  the image. */
export interface GenericBoardConfig {
  /** The generic board whose image it runs: `esp32-generic`. */
  firmware: GenericFirmware
  /** The name the device reports as sys.board.name. Default: the specifier of
   *  the board's export. */
  name?: string
  /** Shown when `mikro flash` asks which board to flash. Default: the
   *  package's description. */
  description?: string
  // The generic board's, so not set here
  chip?: never
  sdkconfig?: never
  partitions?: never
  nativeModules?: never
  project?: never
  images?: never
}

/** boards.config.ts: the boards a package builds, keyed by the export that
 *  declares each, `.` or `./<board>`. */
export interface BoardsConfig {
  /** Where the images go, relative to the package: `<dist>/full/` for the
   *  board at `.`, `<dist>/<board>/full/` for the others, and each other image
   *  in a folder beside `full/`. Default: `dist-fw`. */
  dist?: string
  boards: Record<string, BoardConfig | GenericBoardConfig>
}

/** A board from boards.config.ts, with defaults filled in and paths resolved. */
export interface ConfiguredBoard {
  /** The export key: `.`, `./t-display`. */
  key: string
  specifier: string
  name: string
  description?: string
  chip: AnyChip
  /** The Pico SDK board of an RP2 board. */
  picoBoard?: string
  /** Absolute paths. */
  sdkconfig: string[]
  partitions?: string
  nativeModules: string[]
  project?: string
  /** The `firmware` target the board's export must have: `./dist-fw/t-display/full/firmware.json`. */
  target: string
  /** The board's folder: the full image in `full/`, the others beside it.
   *  `mikro fw build` replaces it whole. */
  boardDir: string
  /** The images besides the full one. */
  images: ConfiguredImage[]
}

/** A board from boards.config.ts that runs a generic image. `mikro fw build`
 *  writes its firmware.json to `target`, which names the generic board. */
export interface ConfiguredGenericBoard {
  key: string
  specifier: string
  name: string
  description?: string
  firmware: GenericFirmware
  /** The generic board's chip. */
  chip: Chip
  target: string
  boardDir: string
}

/** An image from `images` in boards.config.ts. */
export interface ConfiguredImage {
  /** `no-ble`: the image's folder in the board's, and its name everywhere else. */
  name: string
  features: ImageFeatures
  /** The sdkconfig lines that switch its features. */
  settings: string[]
  /** A partition table the image needs instead of the board's. */
  partitions?: string
  dir: string
}

const DEFAULT_DIST = 'dist-fw'
/** The one package whose boards may be RP2: its builds run in the Mikro.js repository. */
const RP2_BOARDS_PACKAGE = 'mikro'

const BOARD_KEYS = [
  'chip',
  'picoBoard',
  'name',
  'description',
  'sdkconfig',
  'partitions',
  'nativeModules',
  'project',
  'images',
]
const GENERIC_BOARD_KEYS = ['firmware', 'name', 'description']
/** `./<board>`: one segment, in the form of a board name's last part. */
const SUBPATH_RE = /^\.\/[a-z0-9]([a-z0-9.-]*[a-z0-9])?$/

function isStringArray(value: unknown): value is string[] {
  return Array.isArray(value) && value.every((v) => typeof v === 'string')
}

/** The exports block that declares `boards`, for messages. */
function exportsSnippet(boards: {key: string; target: string}[]): string {
  return boards.map((b) => `  "${b.key}": {"firmware": "${b.target}"}`).join(',\n')
}

/**
 * The boards in a package's boards.config.ts (`config`, its default export),
 * and everything wrong with it: fields that don't check out, files it names
 * that don't exist, names a device can't take, and `exports` that don't match
 * (a board without its `firmware` export, one pointing elsewhere, or a
 * `firmware` export the config doesn't have). Boards with an image of their own
 * are in `boards`, boards that run a generic image in `generic`.
 */
export function checkBoardsConfig(
  packageDir: string,
  config: unknown,
): {boards: ConfiguredBoard[]; generic: ConfiguredGenericBoard[]; problems: BoardProblem[]} {
  const read = readPackageJson(packageDir)
  if (!read.ok) {
    return {boards: [], generic: [], problems: [{specifier: packageDir, message: read.message}]}
  }
  const pkg = read.value
  const packageName = pkg.name ?? packageDir
  const problems: BoardProblem[] = []
  // Stops at a problem that leaves nothing to check, keeping the ones found so far
  const fail = (message: string) => ({
    boards: [],
    generic: [],
    problems: [...problems, {specifier: packageName, message}],
  })
  if (pkg.name === undefined) return fail('package.json has no "name"')
  if (!isObject(config))
    return fail('boards.config.ts must export default defineBoards({boards: {...}})')
  for (const key of Object.keys(config)) {
    if (key !== 'dist' && key !== 'boards') {
      problems.push({specifier: packageName, message: `boards.config.ts: unknown field "${key}"`})
    }
  }
  const dist = config.dist ?? DEFAULT_DIST
  if (typeof dist !== 'string' || dist === '' || isAbsolute(dist)) {
    return fail('boards.config.ts: "dist" must be a folder in the package')
  }
  const distDir = resolve(packageDir, dist)
  const distInPackage = relative(packageDir, distDir)
  if (distInPackage === '' || distInPackage.startsWith('..')) {
    return fail('boards.config.ts: "dist" must be a folder in the package')
  }
  const distPath = distInPackage.split(sep).join('/')
  if (!isObject(config.boards) || Object.keys(config.boards).length === 0) {
    return fail('boards.config.ts: "boards" must name at least one board')
  }
  const keys = Object.keys(config.boards)
  if (keys.includes('.') && keys.length > 1) {
    return fail(
      'boards.config.ts: a package has one board at "." or boards at "./<board>", not both',
    )
  }

  const boards: ConfiguredBoard[] = []
  const generic: ConfiguredGenericBoard[] = []
  for (const [key, board] of Object.entries(config.boards)) {
    const sub = key.slice(2)
    const specifier = key === '.' ? packageName : `${packageName}/${sub}`
    const at = `boards.config.ts, board "${key}"`
    const problem = (message: string) => problems.push({specifier, message: `${at}: ${message}`})
    if (key !== '.' && !SUBPATH_RE.test(key)) {
      problem('a board is "." or "./<board>", lowercase letters, digits, "." and "-"')
      continue
    }
    if (!isObject(board)) {
      problem('expected an object')
      continue
    }
    const {name, description} = board
    if (name !== undefined && typeof name !== 'string') problem('"name" must be a string')
    if (description !== undefined && typeof description !== 'string') {
      problem('"description" must be a string')
    }
    const boardName = typeof name === 'string' ? name : specifier
    if (!BOARD_NAME_RE.test(boardName) || boardName.length > MAX_BOARD_NAME_LENGTH) {
      problem(
        `"${boardName}" is not a board name (at most ${MAX_BOARD_NAME_LENGTH} characters, the ` +
          'form of a package name with an optional /<board>)' +
          (typeof name === 'string' ? '' : '; set "name"'),
      )
    }
    const target = `./${distPath}/${key === '.' ? '' : `${sub}/`}${FULL_IMAGE}/firmware.json`
    const boardDir = key === '.' ? distDir : join(distDir, sub)
    const boardDescription = typeof description === 'string' ? description : pkg.description

    if (Object.hasOwn(board, 'firmware')) {
      const {firmware} = board
      for (const field of Object.keys(board)) {
        if (GENERIC_BOARD_KEYS.includes(field)) continue
        problem(
          BOARD_KEYS.includes(field)
            ? `a board that runs a generic image gets "${field}" from it; leave out "${field}"`
            : `unknown field "${field}"`,
        )
      }
      if (!isGenericFirmware(firmware)) {
        problem(`"firmware" must be one of ${GENERIC_FIRMWARE.join(', ')}`)
        continue
      }
      generic.push({
        key,
        specifier,
        name: boardName,
        description: boardDescription,
        firmware,
        chip: CHIPS[GENERIC_FIRMWARE.indexOf(firmware)]!,
        target,
        boardDir,
      })
      continue
    }

    for (const field of Object.keys(board)) {
      if (!BOARD_KEYS.includes(field)) problem(`unknown field "${field}"`)
    }
    const {chip, picoBoard, sdkconfig, partitions, nativeModules, project, images} = board
    if (typeof chip !== 'string' || chipFamily(chip) === undefined) {
      problem(`"chip" must be one of ${ALL_CHIPS.join(', ')}`)
      continue
    }
    // An RP2 board builds ports/rp2 with the Pico SDK: a PICO_BOARD and nothing of ESP-IDF's
    if (chipFamily(chip) === 'rp2') {
      // ports/rp2 builds only inside the Mikro.js repository, so only mikro's own boards can be RP2
      if (pkg.name !== RP2_BOARDS_PACKAGE) {
        problem(
          `an ${chip} board builds only from the Mikro.js repository; board packages are ESP32 only`,
        )
        continue
      }
      if (typeof picoBoard !== 'string' || picoBoard === '') {
        problem(`an ${chip} board needs "picoBoard", the Pico SDK board (PICO_BOARD), like "pico2"`)
      }
      const esp = ['sdkconfig', 'partitions', 'nativeModules', 'project', 'images']
      for (const field of esp.filter((f) => Object.hasOwn(board, f))) {
        problem(`an ${chip} board builds with the Pico SDK, not ESP-IDF; leave out "${field}"`)
      }
      boards.push({
        key,
        specifier,
        name: boardName,
        description: boardDescription,
        chip: chip as AnyChip,
        ...(typeof picoBoard === 'string' ? {picoBoard} : {}),
        sdkconfig: [],
        nativeModules: [],
        target,
        boardDir,
        images: [],
      })
      continue
    } else if (picoBoard !== undefined) {
      problem(`"picoBoard" is for RP2 boards; leave it out for ${chip}`)
    }
    if (sdkconfig !== undefined && typeof sdkconfig !== 'string' && !isStringArray(sdkconfig)) {
      problem('"sdkconfig" must be a path or a list of paths')
    }
    if (partitions !== undefined && typeof partitions !== 'string') {
      problem('"partitions" must be a path')
    }
    if (nativeModules !== undefined && !isStringArray(nativeModules)) {
      problem('"nativeModules" must be a list of import specifiers')
    }
    if (project !== undefined && typeof project !== 'string') problem('"project" must be a path')
    if (
      typeof project === 'string' &&
      (sdkconfig !== undefined || partitions !== undefined || nativeModules !== undefined)
    ) {
      problem(
        'a board with "project" takes its settings, partition table and native modules from ' +
          'that project; leave out "sdkconfig", "partitions" and "nativeModules"',
      )
    }
    const configuredImages: ConfiguredImage[] = []
    if (images !== undefined) {
      if (!Array.isArray(images)) problem('"images" must be a list, like [{ble: false}]')
      else if (typeof project === 'string') {
        problem('a board with "project" builds one image; leave out "images"')
      } else {
        for (const features of images as unknown[]) {
          const entries = isObject(features) ? Object.entries(features) : []
          if (
            entries.length === 0 ||
            !entries.every(
              ([f, on]) => Object.hasOwn(FEATURE_SETTINGS, f) && typeof on === 'boolean',
            )
          ) {
            problem(
              `each image switches features off or on, like {ble: false}; the features are ` +
                `${Object.keys(FEATURE_SETTINGS).join(', ')}`,
            )
            continue
          }
          const imageFeatures = features as ImageFeatures
          // CHIP's BLE commissioning needs the full image's BLE and WiFi
          const matter = Object.hasOwn(imageFeatures, 'matter')
          if (matter && (imageFeatures.matter !== true || entries.length > 1)) {
            problem('a Matter image is {matter: true}, with no other feature')
            continue
          }
          const image = imageName(imageFeatures)
          if (configuredImages.some((other) => other.name === image)) {
            problem(`two images are ${image}`)
            continue
          }
          configuredImages.push({
            name: image,
            features: imageFeatures,
            settings: [
              ...entries.map(
                ([f, on]) => `${FEATURE_SETTINGS[f as Feature]}=${on === true ? 'y' : 'n'}`,
              ),
              ...(matter ? [readFileSync(MATTER_SDKCONFIG, 'utf8').trimEnd()] : []),
            ],
            partitions: matter ? MATTER_PARTITIONS : undefined,
            dir: '',
          })
        }
      }
    }
    const files = [
      ...(typeof sdkconfig === 'string' ? [sdkconfig] : isStringArray(sdkconfig) ? sdkconfig : []),
      ...(typeof partitions === 'string' ? [partitions] : []),
      ...(typeof project === 'string' ? [join(project, 'CMakeLists.txt')] : []),
    ]
    for (const file of files) {
      if (!existsSync(resolve(packageDir, file))) problem(`${file} does not exist`)
    }
    boards.push({
      key,
      specifier,
      name: boardName,
      description: boardDescription,
      chip: chip as AnyChip,
      sdkconfig: (typeof sdkconfig === 'string'
        ? [sdkconfig]
        : isStringArray(sdkconfig)
          ? sdkconfig
          : []
      ).map((file) => resolve(packageDir, file)),
      partitions: typeof partitions === 'string' ? resolve(packageDir, partitions) : undefined,
      nativeModules: isStringArray(nativeModules) ? nativeModules : [],
      project: typeof project === 'string' ? resolve(packageDir, project) : undefined,
      target,
      boardDir,
      images: configuredImages.map((image) => ({...image, dir: join(boardDir, image.name)})),
    })
  }

  const byName = new Map<string, {key: string}>()
  for (const board of [...boards, ...generic]) {
    const other = byName.get(board.name)
    if (other) {
      problems.push({
        specifier: board.specifier,
        message: `boards.config.ts: boards "${other.key}" and "${board.key}" are both named "${board.name}"`,
      })
    }
    byName.set(board.name, board)
  }

  // The exports must declare exactly the configured boards, where the config
  // puts their images.
  const targets = firmwareTargets(pkg.exports)
  const missing = [...boards, ...generic].filter((board) => {
    const target = targets.get(board.key)
    return (
      typeof target !== 'string' ||
      resolve(packageDir, target) !== resolve(packageDir, board.target)
    )
  })
  for (const board of missing) {
    const target = targets.get(board.key)
    problems.push({
      specifier: board.specifier,
      message:
        target === undefined
          ? `"exports" has no "firmware" condition for "${board.key}"`
          : `the "firmware" condition of "${board.key}" is ${JSON.stringify(target)}, but boards.config.ts puts the image at "${board.target}"`,
    })
  }
  for (const key of targets.keys()) {
    if (!Object.hasOwn(config.boards, key)) {
      problems.push({
        specifier: key === '.' ? packageName : `${packageName}/${key.replace(/^\.\//, '')}`,
        message: `"${key}" has a "firmware" condition in "exports", but boards.config.ts has no board "${key}"`,
      })
    }
  }
  if (missing.length > 0) {
    problems.push({
      specifier: packageName,
      message: `add these to "exports" in package.json (next to any other conditions of the same export):\n${exportsSnippet(missing)}`,
    })
  }
  return {boards, generic, problems}
}
