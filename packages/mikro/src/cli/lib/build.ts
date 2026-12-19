import {existsSync} from 'node:fs'
import {stripTypeScriptTypes} from 'node:module'
import * as pathlib from 'node:path'

import {
  applyRewrites,
  type DeployedFile,
  type DuplicatePackage,
  findFileReads,
  type Rewrite,
  traceImports,
} from '@mikrojs/analyze-imports'
import {glob, mkdir, readdir, readFile, realpath, rm, stat, unlink, writeFile} from 'fs/promises'
import {
  concat,
  defer,
  EMPTY,
  filter,
  from,
  ignoreElements,
  mergeMap,
  type Observable,
  of,
  throwError,
} from 'rxjs'

import type {
  LogLevel,
  MikroEnv,
  MikroJSConfig,
  Minifier,
  MinifyLevel,
} from '../../_exports/index.ts'
import {isBuiltinModule} from '../../constants.ts'
import {
  allFeatures,
  builtinModules,
  isTableModule,
  isTypesOnlyModule,
  moduleFeature,
  requiredFeatures,
} from './capabilities.ts'
import {didYouMean} from './didYouMean.ts'
import {UserError} from './errorMessage.ts'
import {nativeModuleLabel} from './firmwareModules.ts'
import {loadMikroConfig} from './loadMikroConfig.ts'
import {minifyJs} from './minify.ts'
import {parseSize} from './parseSize.ts'

/** Console methods to mark as pure (side-effect-free) for each log level.
 * The minifier drops pure calls whose return value is unused, eliminating
 * both the call and its argument expressions. */
const LOG_LEVEL_PURE_FUNCS: Record<LogLevel, string[]> = {
  debug: [],
  info: ['console.debug'],
  warn: ['console.debug', 'console.log', 'console.info'],
  error: ['console.debug', 'console.log', 'console.info', 'console.warn'],
  none: ['console.debug', 'console.log', 'console.info', 'console.warn', 'console.error'],
}

// Lazy-load @mikrojs/native so commands that never compile bytecode or JSON
// (clean, console, env, list, erase, etc.) don't pay the addon load cost and,
// more importantly, don't silently hang at CLI startup if the .node file is
// stale or corrupt. Cached after first successful resolve so repeated calls
// during a single build run don't re-enter the loader.
type MikrojsNative = typeof import('@mikrojs/native')
let nativePromise: Promise<MikrojsNative> | null = null
function loadNative(): Promise<MikrojsNative> {
  if (!nativePromise) {
    nativePromise = import('@mikrojs/native').catch((err: unknown) => {
      // Reset so the next call can try again (e.g. after a rebuild).
      nativePromise = null
      const detail = err instanceof Error ? err.message : String(err)
      throw new UserError(
        `Failed to load @mikrojs/native (required for bytecode / JSON compilation). ` +
          `Try rebuilding the native addon: pnpm -F @mikrojs/native build:native\n\n` +
          `Underlying error: ${detail}`,
      )
    })
  }
  return nativePromise
}

/** How a builtin was imported. Dynamic-only imports never gate a deploy. */
type BuiltinImportKind = 'static' | 'dynamic'

/** An import of a native module (by its package specifier) and where its
 * C/C++ lives (`<package>/<dir>`), for messages. */
interface NativeImport {
  kind: BuiltinImportKind
  owner: string
}

/** Record a native module import, static winning over dynamic. */
function recordNative(
  imports: Map<string, NativeImport>,
  id: string,
  kind: BuiltinImportKind,
  owner: string,
): void {
  const seen = imports.get(id)
  if (seen === undefined || (kind === 'static' && seen.kind === 'dynamic')) {
    imports.set(id, {kind, owner})
  }
}

function unknownModuleError(name: string): string {
  if (isTypesOnlyModule(name)) {
    return `'mikro/${name}' exports types only. Import it with \`import type\`.`
  }
  const suggestion = didYouMean(name, builtinModules())
  return (
    `Unknown module 'mikro/${name}'` +
    (suggestion === undefined ? '' : `. Did you mean 'mikro/${suggestion}'?`)
  )
}

/** The build writes the deployed package.json itself, with only what the device
 *  needs, so the app's own cannot be imported. The importer is known for a relative import. */
function ownPackageJsonError(importer?: string) {
  const from = importer === undefined ? '' : ` from "${pathlib.relative(process.cwd(), importer)}"`
  return `Cannot import the app's package.json${from}. Import {app} from 'mikro/sys' to read its name and version.`
}

const isOwnPackageJson = (path: string) => path === pathlib.join(process.cwd(), 'package.json')

const isOwnPackageJsonImport = (specifier: string, fromDir: string) =>
  specifier.startsWith('.') && isOwnPackageJson(pathlib.resolve(fromDir, specifier))

/** esbuild plugin that marks mikrojs firmware builtins as external so the
 * on-device loader resolves them against the firmware instead of esbuild
 * trying to inline their source. Board and driver packages are ordinary JS
 * and bundle; only their native modules (exports that target C/C++) stay
 * external, each reported through `onNativeImport` with its import kind and
 * importer.
 * `mikro/*` names are validated against the capability table; each resolved
 * one is reported through `onBuiltinImport` with its import kind. */
function mikrojsExternalsPlugin(
  onBuiltinImport?: (name: string, kind: BuiltinImportKind) => void,
  onNativeImport?: (id: string, kind: BuiltinImportKind, owner: string) => void,
): import('esbuild').Plugin {
  return {
    name: 'mikrojs-externals',
    setup(build) {
      build.onResolve({filter: /^(mikro$|mikro\/|native:)/}, (args) => {
        const kind = args.kind === 'dynamic-import' ? 'dynamic' : 'static'
        if (args.path.startsWith('mikro/')) {
          const name = args.path.slice('mikro/'.length)
          if (!isTableModule(name)) {
            return {errors: [{text: unknownModuleError(name)}]}
          }
          onBuiltinImport?.(name, kind)
        }
        return {path: args.path, external: true}
      })
      // A relative import is refused here, where its importer is known.
      build.onResolve({filter: /^\..*package\.json$/}, (args) => {
        if (!isOwnPackageJsonImport(args.path, args.resolveDir)) return null
        return {errors: [{text: ownPackageJsonError(args.importer)}]}
      })
      // By the resolved path, so a package-name or `#` import of it is refused too.
      build.onLoad({filter: /[\\/]package\.json$/}, (args) => {
        if (!isOwnPackageJson(args.path)) return null
        return {errors: [{text: ownPackageJsonError()}]}
      })
      // A bare package specifier (scoped `@scope/...` or unscoped `name/...`)
      // that resolves to a native module is externalized: the firmware binds it.
      build.onResolve({filter: /^@?[^./]/}, (args) => {
        const fromDir = args.resolveDir || process.cwd()
        // A native module (its export targets C/C++): the firmware provides it.
        const owner = nativeModuleLabel(args.path, fromDir)
        if (owner !== undefined) {
          onNativeImport?.(args.path, args.kind === 'dynamic-import' ? 'dynamic' : 'static', owner)
          return {path: args.path, external: true}
        }
        return null
      })
    },
  }
}

/** A bundle reports its own folder as `import.meta.dirname`, which is the entry's.
 *  Point each module's back at the folder it deploys to unbundled. */
function moduleDirnamePlugin(entryDir: string): import('esbuild').Plugin {
  return {
    name: 'mikrojs-module-dirname',
    setup(build) {
      build.onLoad({filter: /\.[cm]?[jt]s$/}, async (args) => {
        const source = await readFile(args.path, 'utf-8')
        if (!source.includes('import.meta.dirname')) return null
        const folder = await deployFolder(pathlib.dirname(args.path))
        if (folder === undefined) return null
        const rel = pathlib.posix.relative(toPosix(entryDir), folder)
        if (rel === '') return null
        // Textual, so a string literal that spells it out changes too.
        const contents = source.replaceAll(
          /\bimport\.meta\.dirname\b/g,
          `(import.meta.dirname + ${JSON.stringify('/' + rel)})`,
        )
        return {contents, loader: /\.[cm]?ts$/.test(args.path) ? 'ts' : 'js'}
      })
    },
  }
}

/** Firmware features the built app needs, derived from its import graph and
 *  the config's feature floor. Carried on the `features` BuildEvent and the
 *  pack artifact so deploy can gate against the device's feature set. */
export interface BuildFeatures {
  /** Features required by statically imported gated modules. */
  imported: string[]
  /** `config.features` floor entries not already covered by an import.
   *  Gate a deploy like `imported`. */
  floor: string[]
  /** Features needed only by dynamic-only import()s. Never gate a deploy
   *  unless the floor also names them. */
  optional: string[]
  /** Feature → statically imported builtin modules that require it. */
  modules: Record<string, string[]>
  /** Native modules the app imports, by package specifier
   * (`@mikrojs/drivers/sh8601`), which only firmware built with them provides. */
  natives: NativeNeeds
}

export interface NativeNeeds {
  /** Statically imported native modules; gate a deploy. */
  imported: string[]
  /** Dynamically-only imported native modules. Never gate a deploy. */
  optional: string[]
  /** Specifier → where the module's C/C++ lives (`<package>/<dir>`), for messages. */
  owners: Record<string, string>
}

export type BuildEvent =
  | {type: 'phase'; phase: string}
  | {type: 'file'; path: string; size: number}
  | {type: 'done'}
  | ({type: 'features'} & BuildFeatures)
  /** What this build actually resolved to, once mikro.config.ts has been read.
   *  Emitted before any work, so a caller can report the settings that applied
   *  rather than re-deriving them from its own flags and missing the config. */
  | {
      type: 'settings'
      minify: boolean
      minifier: Minifier
      minifyLevel: MinifyLevel
      logLevel: LogLevel
      bundle: boolean
    }
  /** Packages the deploy tree holds more than once, by deploy path. A notice,
   *  not an error: the build still succeeds. Not emitted for bundled builds. */
  | {type: 'duplicatePackages'; packages: DuplicatePackage[]}

function phase(name: string): Observable<BuildEvent> {
  return of({type: 'phase' as const, phase: name})
}

function computeFeatures(
  builtinImports: Map<string, BuiltinImportKind> | undefined,
  nativeImports: Map<string, NativeImport> | undefined,
  configFloor: readonly string[] | undefined,
): BuildFeatures {
  const entries = [...(builtinImports ?? [])]
  const staticNames = entries.filter(([, kind]) => kind === 'static').map(([name]) => name)
  const dynamicNames = entries.filter(([, kind]) => kind === 'dynamic').map(([name]) => name)
  const imported = requiredFeatures(staticNames)
  const optional = requiredFeatures(dynamicNames).filter((f) => !imported.includes(f))
  const floorSet = new Set(configFloor ?? [])
  const floor = allFeatures().filter((f) => floorSet.has(f) && !imported.includes(f))
  const modules: Record<string, string[]> = {}
  for (const name of staticNames) {
    const feature = moduleFeature(name)
    if (feature !== undefined) (modules[feature] ??= []).push(name)
  }
  const natives: NativeNeeds = {imported: [], optional: [], owners: {}}
  for (const [id, {kind, owner}] of [...(nativeImports ?? [])].sort()) {
    natives[kind === 'static' ? 'imported' : 'optional'].push(id)
    natives.owners[id] = owner
  }
  return {imported, floor, optional, modules, natives}
}

async function collectOutputFiles(buildDir: string): Promise<BuildEvent[]> {
  const entries = await readdir(buildDir, {recursive: true})
  const events: BuildEvent[] = []
  for (const entry of entries) {
    if (entry === OUT_DIR_MARKER) continue
    const full = pathlib.join(buildDir, entry)
    const s = await stat(full)
    if (s.isFile()) {
      events.push({type: 'file', path: '/' + entry, size: s.size})
    }
  }
  return events
}

/** Marks an output directory as made by the build, so a later build may delete it. */
export const OUT_DIR_MARKER = '.mikro-build'

/** Delete buildDir before a build. With `marked`, refuse a non-empty directory
 *  without the marker, since it may hold the user's own files, and mark it again. */
async function emptyBuildDir(buildDir: string, marked: boolean): Promise<void> {
  if (marked) {
    const entries: string[] = await readdir(buildDir).catch((err: NodeJS.ErrnoException) => {
      if (err.code === 'ENOENT') return []
      throw err
    })
    if (entries.length > 0 && !entries.includes(OUT_DIR_MARKER)) {
      throw new UserError(
        `Refusing to delete ${buildDir}: it is not empty and has no ${OUT_DIR_MARKER} file, ` +
          'so it was not made by mikro build. Choose a new or empty output directory.',
      )
    }
  }
  await rm(buildDir, {force: true, recursive: true})
  if (marked) {
    await mkdir(buildDir, {recursive: true})
    await writeFile(
      pathlib.join(buildDir, OUT_DIR_MARKER),
      'Output of mikro build. This directory is deleted and recreated on every build.\n',
    )
  }
}

function duplicatePackagesEvent(duplicates: DuplicatePackage[]): Observable<BuildEvent> {
  if (duplicates.length === 0) return EMPTY
  return of({type: 'duplicatePackages' as const, packages: duplicates})
}

/** The deploy tree mirrors the project: each file keeps its cwd-relative path,
 *  and packages land under node_modules/ at its root. */
export async function trace(entries: string[]) {
  const nativeOwners = new Map<string, string>()
  const ownPackageJsonImporters = new Set<string>()
  const {files, problems, duplicatePackages, externals} = await traceImports(entries, {
    conditions: ['import'],
    assetExtensions: ['.txt'],
    // Every mikro/* name is the firmware's; unknown ones are rejected below.
    isExternal: (id, importer) => {
      if (isOwnPackageJsonImport(id, pathlib.dirname(importer))) {
        ownPackageJsonImporters.add(importer)
      }
      if (id.startsWith('mikro/') || isBuiltinModule(id)) return true
      if (!/^@?[^./]/.test(id)) return false
      const fromDir = pathlib.dirname(importer)
      // A native module (its export targets C/C++): the firmware provides it,
      // so nothing of it is traced or deployed.
      const owner = nativeModuleLabel(id, fromDir)
      if (owner !== undefined) {
        nativeOwners.set(id, owner)
        return true
      }
      // Board and driver packages are traced and deployed like any JS.
      return false
    },
  })
  const names = [...externals.keys()]
    .filter((id) => id.startsWith('mikro/'))
    .map((id) => id.slice('mikro/'.length))
  const unknown = names.filter((name) => !isTableModule(name))
  if (unknown.length > 0) {
    throw new UserError(unknown.map(unknownModuleError).join('\n'))
  }
  const builtinImports = new Map<string, BuiltinImportKind>(
    names.map((name) => [name, externals.get(`mikro/${name}`)!]),
  )
  for (const file of files.values()) {
    if (!('source' in file) || !isOwnPackageJson(file.source)) continue
    // A package-name or `#` import of it names no importer.
    if (ownPackageJsonImporters.size === 0) problems.push(ownPackageJsonError())
    for (const importer of ownPackageJsonImporters) problems.push(ownPackageJsonError(importer))
  }
  // `transform` applies rewrites to these only. Any other file would deploy with
  // its imports as written, which the device cannot load.
  for (const [path, file] of files) {
    if ('contents' in file || file.rewrites.length === 0) continue
    if (REWRITABLE.includes(pathlib.extname(file.source))) continue
    problems.push(
      `Cannot deploy "${path}": its imports have to be rewritten, and the build rewrites ` +
        `only ${REWRITABLE.join(', ')} files`,
    )
  }
  if (problems.length > 0) throw new UserError(problems.join('\n'))
  const nativeImports = new Map<string, NativeImport>()
  for (const [id, owner] of nativeOwners) {
    recordNative(nativeImports, id, externals.get(id) === 'dynamic' ? 'dynamic' : 'static', owner)
  }
  // Files the app reads with mikro/fs: they deploy as they are.
  const assets = [...files].filter(([, file]) => 'asset' in file).map(([path]) => path)
  // Real paths of the files that deploy as modules.
  const modules = [...files.values()].flatMap((file) =>
    'source' in file && !file.asset ? [file.source] : [],
  )
  return {files, duplicatePackages, builtinImports, nativeImports, assets, modules}
}

const REWRITABLE = ['.ts', '.js', '.mjs']

/** What `entries` need from the firmware to load: the features of the builtins
 *  and the package native modules they import statically. An import() is left
 *  to guards in the code. `mikro test` skips a file whose needs the device lacks. */
export async function firmwareNeeds(
  entries: string[],
): Promise<{features: string[]; natives: string[]}> {
  const {builtinImports, nativeImports} = await trace(entries)
  const builtins = [...builtinImports].filter(([, kind]) => kind === 'static')
  return {
    features: requiredFeatures(builtins.map(([name]) => name)),
    natives: [...nativeImports].filter(([, n]) => n.kind === 'static').map(([id]) => id),
  }
}

type TransformOptions = {
  minify: boolean
  minifier: Minifier
  minifyLevel: MinifyLevel
  pureFuncs?: string[]
}

/** Traces `entries` and writes every file that deploys into `buildDir`. */
function writeTraced(
  entries: string[],
  buildDir: string,
  options: TransformOptions,
  onImports: (
    builtins: Map<string, BuiltinImportKind>,
    natives: Map<string, NativeImport>,
    assets: string[],
    modules: string[],
  ) => void,
): Observable<BuildEvent> {
  return defer(() => trace(entries)).pipe(
    mergeMap(({files, duplicatePackages, builtinImports, nativeImports, assets, modules}) => {
      onImports(builtinImports, nativeImports, assets, modules)
      return concat(
        duplicatePackagesEvent(duplicatePackages),
        writeTracedFiles(files, buildDir, options),
      )
    }),
  )
}

function writeTracedFiles(
  files: Map<string, DeployedFile>,
  buildDir: string,
  options: TransformOptions,
) {
  return from(files).pipe(
    mergeMap(async ([path, file]) => {
      // A package.json the trace wrote, so the package is importable by name.
      if ('contents' in file) return output(buildDir, path, file.contents)
      // A file the app reads with mikro/fs deploys as it is.
      if (file.asset) return output(buildDir, path, await readFile(file.source))
      const {source, rewrites} = file
      const contents = await transform(source, await readFile(source), rewrites, options)
      return output(buildDir, path, contents)
    }),
    ignoreElements(),
  )
}

export function loadConfig(entry: string, env?: MikroEnv): Promise<MikroJSConfig | null> {
  return loadMikroConfig(pathlib.dirname(pathlib.resolve(entry)), env)
}

/** Default directory for file logging when the user opts in via
 * `logFile: true` or omits `logFile.dir`. Mirrored in the CLI's
 * `logs pull` command so it can locate the same file the firmware
 * writes to. */
const DEFAULT_LOG_DIR = '/appfs/logs'

// Matter takes at most 32 bytes per name, and the device's config reader takes
// no escapes.
function matterName(key: string, value: unknown): string {
  if (
    typeof value !== 'string' ||
    value === '' ||
    Buffer.byteLength(value) > 32 ||
    /["\\\p{Cc}]/u.test(value)
  ) {
    throw new UserError(
      `mikro.config.ts: ${key} must be 1 to 32 bytes, ` +
        'without quotes, backslashes or control characters',
    )
  }
  return value
}

// Strip host-only sections, normalize K/M-suffixed sizes, and flatten the
// `wifi`, `matter`, `logFile` and `watchdog` groups
// into dotted-key form so the device-side JSON parser (mik_app_config.cpp)
// can read them without a nested-object pass.
function serializeRuntimeConfig(config: MikroJSConfig): Record<string, unknown> {
  // `env` is resolved away at load time; drop it defensively so the override
  // map can never leak into the device JSON. `otaConfigSchema` is host-only
  // (the config schema ships in the manifest, not here). `board` and
  // `features` steer flash/build on the host and must not reach the device.
  const {
    sim: _sim,
    build: _build,
    env: _env,
    otaConfigSchema: _otaConfigSchema,
    board: _board,
    features: _features,
    wifi,
    matter,
    logFile,
    fsReadMax,
    onPanic,
    watchdog,
    ...rest
  } = config
  const out: Record<string, unknown> = {...rest}
  if (fsReadMax !== undefined) out.fsReadMax = parseSize(fsReadMax)
  if (wifi?.country) out['wifi.country'] = wifi.country
  if (wifi?.hostname) out['wifi.hostname'] = wifi.hostname
  for (const key of ['vendorName', 'productName'] as const) {
    const name = matter?.[key]
    if (name !== undefined) out[`matter.${key}`] = matterName(`matter.${key}`, name)
  }
  if (onPanic !== undefined) {
    out['onPanic.mode'] = onPanic.mode
    if (onPanic.delay !== undefined) out['onPanic.delay'] = onPanic.delay
    if (onPanic.mode === 'deepSleep') out['onPanic.duration'] = onPanic.duration
  }
  if (watchdog !== undefined) {
    // The device reads numbers only; `false` becomes the 0 it treats as disabled.
    if (watchdog.blocking !== undefined) {
      out['watchdog.blocking'] = watchdog.blocking === false ? 0 : watchdog.blocking
    }
    if (watchdog.feed !== undefined) out['watchdog.feed'] = watchdog.feed
    if (watchdog.awake !== undefined) out['watchdog.awake'] = watchdog.awake
  }
  if (logFile !== undefined) {
    const opts = logFile === true ? {} : logFile
    out['logFile.dir'] = opts.dir ?? DEFAULT_LOG_DIR
    if (opts.maxSize !== undefined) out['logFile.maxSize'] = parseSize(opts.maxSize)
    if (opts.flush !== undefined) out['logFile.flush'] = opts.flush
  }
  return out
}

export function build(
  entry: string,
  buildDir: string,
  options: {
    minify: boolean
    bytecode: boolean
    minifier?: Minifier
    minifyLevel?: MinifyLevel
    logLevel?: LogLevel
    bundle?: boolean
    /** Config environment to resolve from mikro.config.ts ('development' or
     * 'production'). Defaults to 'production'. */
    env?: MikroEnv
    /** buildDir was chosen by the user: only delete it if a previous build
     *  marked it (or it is empty), and mark it for the next one. */
    markOutDir?: boolean
    /** Version for the deployed package.json, over the project's. The device
     *  reports that version, so `ota pack --snapshot` passes its derived one. */
    version?: string
  },
): Observable<BuildEvent> {
  // Resolve the entry to a cwd-relative path so absolute paths (drag-and-drop,
  // tab completion) and `./`-prefixed paths build the same tree: the deploy
  // tree mirrors the project, so the entry's place in it is that path.
  entry = pathlib.relative(process.cwd(), pathlib.resolve(entry))
  const env = options.env ?? 'production'
  return defer(() => loadConfig(entry, env)).pipe(
    mergeMap((config) => {
      const shouldBundle = options.bundle ?? config?.build?.bundle ?? false
      const minifier = options.minifier ?? config?.build?.minifier ?? 'esbuild'
      const minifyLevel = options.minifyLevel ?? config?.build?.minifyLevel ?? 'default'
      // --loglevel, then mikro.config.ts, then per environment: production
      // drops console.debug, development and test keep every call.
      const logLevel =
        options.logLevel ?? config?.build?.logLevel ?? (env === 'production' ? 'info' : 'debug')
      const pureFuncs = LOG_LEVEL_PURE_FUNCS[logLevel]
      const entryJs = entry.replace(/\.ts$/, '.js')

      // Populated by whichever write path runs; read by the features event
      // emitted after it.
      let builtinImports: Map<string, BuiltinImportKind> | undefined
      let nativeImports: Map<string, NativeImport> | undefined
      // Deploy paths of the files that deploy as they are, not as bytecode.
      const plainFiles: string[] = []
      // Real paths of the app's modules, which build.include cannot list.
      const moduleSources = new Set<string>()

      const writeFilesUnbundled = writeTraced(
        [entry],
        buildDir,
        {minify: options.minify, minifier, minifyLevel, pureFuncs},
        (traced, natives, assets, modules) => {
          builtinImports = traced
          nativeImports = natives
          plainFiles.push(...assets)
          modules.forEach((m) => moduleSources.add(m))
        },
      )

      const writeFilesBundled = defer(async () => {
        const esbuild = await import('esbuild')
        const useEsbuildMinify = options.minify && minifier === 'esbuild'
        // Virtual outdir: write: false means esbuild never touches disk, but
        // splitting: true still needs an outdir to compute chunk paths.
        // Pairing it with outbase = dirname(entry) makes the entry chunk
        // land at `<outdir>/<entry-basename>.js` with shared chunks as
        // siblings, so relative() gives us clean, prefix-free paths.
        const virtualOutdir = pathlib.resolve(process.cwd(), '__mikro_bundle_out__')
        const entryDir = pathlib.dirname(entry)
        const bundleImports = new Map<string, BuiltinImportKind>()
        const bundleNatives = new Map<string, NativeImport>()
        builtinImports = bundleImports
        nativeImports = bundleNatives
        const result = await esbuild
          .build({
            entryPoints: [entry],
            // esbuild's service keeps the cwd it was started with; a later
            // build from another directory (tests, a multi-project session)
            // would resolve the entry against the stale one.
            absWorkingDir: process.cwd(),
            bundle: true,
            splitting: true,
            outdir: virtualOutdir,
            outbase: entryDir,
            write: false,
            metafile: true,
            minify: useEsbuildMinify,
            treeShaking: true,
            target: 'es2024',
            platform: 'neutral',
            format: 'esm',
            legalComments: 'none',
            logLevel: 'silent',
            plugins: [
              mikrojsExternalsPlugin(
                (name, kind) => {
                  // Static wins: a module imported both ways gates like a static one.
                  if (kind === 'static' || !bundleImports.has(name)) bundleImports.set(name, kind)
                },
                (id, kind, owner) => recordNative(bundleNatives, id, kind, owner),
              ),
              moduleDirnamePlugin(entryDir),
            ],
            ...(pureFuncs.length > 0 ? {pure: pureFuncs} : undefined),
          })
          .catch((err: unknown) => {
            // esbuild rejects with its own error carrying the message array;
            // rethrow just the texts so plugin errors surface cleanly.
            const errors = (err as {errors?: {text: string}[]} | null)?.errors
            if (errors && errors.length > 0) {
              throw new UserError(errors.map((e) => e.text).join('\n'))
            }
            throw err
          })
        if (result.errors.length > 0) {
          throw new UserError(result.errors.map((e) => e.text).join('\n'))
        }
        if (!result.outputFiles || result.outputFiles.length === 0) {
          throw new Error('esbuild produced no output')
        }
        const outputPrefix = pathlib.dirname(entryJs)
        for (const outFile of result.outputFiles) {
          let code = outFile.text
          if (options.minify && minifier !== 'esbuild') {
            code = await minifyJs(code, minifier, minifyLevel, pureFuncs)
          }
          const rel = pathlib.relative(virtualOutdir, outFile.path)
          const outputPath =
            outputPrefix === '.' || outputPrefix === '' ? rel : pathlib.join(outputPrefix, rel)
          await output(buildDir, outputPath, code)
        }
        const inputs = Object.keys(result.metafile.inputs)
        for (const input of inputs) moduleSources.add(pathlib.resolve(input))
        for (const [path, source] of await bundleReads(inputs)) {
          await output(buildDir, path, await readFile(source))
          plainFiles.push(path)
        }
      }).pipe(ignoreElements())

      const writeFiles = shouldBundle ? writeFilesBundled : writeFilesUnbundled

      const writeConfig = defer(() => {
        if (config === null) return EMPTY
        return output(buildDir, 'mikro.config.json', JSON.stringify(serializeRuntimeConfig(config)))
      })

      const pkgPath = pathlib.join(process.cwd(), 'package.json')
      let pkg: {name?: string; version?: string; type?: string} = {}
      // The device runs every file as ESM; without "type": "module", tsc and
      // Node tools read the app's files as CommonJS.
      const checkPackageJson = defer(async () => {
        pkg = JSON.parse(await readFile(pkgPath, 'utf-8'))
        if (pkg.type !== 'module') {
          throw new UserError(`Add "type": "module" to ${pkgPath}: Mikro.js apps are ES modules.`)
        }
      })

      // Write package.json at the root of the deploy tree with name, version,
      // type, and main
      const writePackageJson = defer(() => {
        return output(
          buildDir,
          'package.json',
          JSON.stringify({
            name: pkg.name,
            version: options.version ?? pkg.version,
            type: pkg.type,
            main: `./${entryJs}`,
          }),
        )
      })

      const writeIncluded = defer(async () => {
        plainFiles.push(
          ...(await writeIncludes(config?.build?.include ?? [], buildDir, moduleSources)),
        )
      })

      return concat(
        of<BuildEvent>({
          type: 'settings',
          minify: options.minify,
          minifier,
          minifyLevel,
          logLevel,
          bundle: shouldBundle,
        }),
        checkPackageJson.pipe(ignoreElements()),
        phase(shouldBundle ? 'Bundling' : 'Tracing imports'),
        defer(() => emptyBuildDir(buildDir, options.markOutDir === true)).pipe(ignoreElements()),
        writeFiles,
        // After writeFiles: both write paths populate builtinImports as they run.
        defer(() =>
          of<BuildEvent>({
            type: 'features',
            ...computeFeatures(builtinImports, nativeImports, config?.features),
          }),
        ),
        writePackageJson.pipe(ignoreElements()),
        writeConfig.pipe(ignoreElements()),
        writeIncluded.pipe(ignoreElements()),
        options.bytecode ? defer(() => compileAll(buildDir, plainFiles)) : EMPTY,
        defer(() => collectOutputFiles(buildDir)).pipe(mergeMap((events) => from(events))),
        of({type: 'done' as const}),
      )
    }),
  )
}

/**
 * Build multiple test files into one unbundled deploy tree. Writes a
 * synthesized package.json carrying a `tests` array that the firmware
 * supervisor uses as its sole "test mode" signal. Each path runs in
 * its own fresh runtime through one transport session.
 *
 * Always unbundled (bundling would defeat per-file isolation and
 * inflates deploy size via duplicated shared deps). No `main` field:
 * the supervisor drives iteration from `tests`, and leaving `main` out
 * makes the intent obvious to anyone reading the deployed bundle.
 */
export function buildTests(
  entries: string[],
  buildDir: string,
  options: {
    minify: boolean
    bytecode: boolean
    minifier?: Minifier
    minifyLevel?: MinifyLevel
    logLevel?: LogLevel
    /** Config environment to resolve from mikro.config.ts. Tests always build
     * in 'development'. */
    env?: MikroEnv
  },
): Observable<BuildEvent> {
  if (entries.length === 0) {
    return throwError(() => new Error('buildTests: no entries'))
  }
  // Same resolution as build(): an entry's cwd-relative path is its deploy path.
  entries = entries.map((e) => pathlib.relative(process.cwd(), pathlib.resolve(e)))
  // Load config from the first entry's directory; assume all tests share a project.
  return defer(() => loadConfig(entries[0]!, options.env)).pipe(
    mergeMap((config) => {
      const minifier = options.minifier ?? config?.build?.minifier ?? 'esbuild'
      const minifyLevel = options.minifyLevel ?? config?.build?.minifyLevel ?? 'default'
      const logLevel = options.logLevel ?? config?.build?.logLevel ?? 'debug'
      const pureFuncs = LOG_LEVEL_PURE_FUNCS[logLevel]

      const entryOutputs = entries.map((src) => src.replace(/\.ts$/, '.js'))

      // Populated by the trace inside writeFiles; read by the features event
      // emitted after it.
      let builtinImports: Map<string, BuiltinImportKind> | undefined
      let nativeImports: Map<string, NativeImport> | undefined

      // Deploy paths of the files that deploy as they are, not as bytecode.
      const plainFiles: string[] = []
      // Real paths of the app's modules, which build.include cannot list.
      const moduleSources = new Set<string>()

      const writeFiles = writeTraced(
        entries,
        buildDir,
        {minify: options.minify, minifier, minifyLevel, pureFuncs},
        (traced, natives, assets, modules) => {
          builtinImports = traced
          nativeImports = natives
          plainFiles.push(...assets)
          modules.forEach((m) => moduleSources.add(m))
        },
      )

      const writePackageJson = defer(async () => {
        const pkgPath = pathlib.join(process.cwd(), 'package.json')
        const pkg = JSON.parse(await readFile(pkgPath, 'utf-8'))
        const tests = entryOutputs.map((o) => `./${o}`)
        return output(
          buildDir,
          'package.json',
          JSON.stringify({
            name: pkg.name,
            version: pkg.version,
            type: pkg.type,
            tests,
          }),
        )
      })

      const writeConfig = defer(() => {
        if (config === null) return EMPTY
        return output(buildDir, 'mikro.config.json', JSON.stringify(serializeRuntimeConfig(config)))
      })

      const writeIncluded = defer(async () => {
        plainFiles.push(
          ...(await writeIncludes(config?.build?.include ?? [], buildDir, moduleSources)),
        )
      })

      return concat(
        phase('Tracing imports'),
        defer(() => rm(buildDir, {force: true, recursive: true})).pipe(ignoreElements()),
        writeFiles,
        defer(() =>
          of<BuildEvent>({
            type: 'features',
            ...computeFeatures(builtinImports, nativeImports, config?.features),
          }),
        ),
        writePackageJson.pipe(ignoreElements()),
        writeConfig.pipe(ignoreElements()),
        writeIncluded.pipe(ignoreElements()),
        options.bytecode ? defer(() => compileAll(buildDir, plainFiles)) : EMPTY,
        defer(() => collectOutputFiles(buildDir)).pipe(mergeMap((events) => from(events))),
        of({type: 'done' as const}),
      )
    }),
  )
}

function extractImports(source: string): string[] {
  const imports = new Set<string>()
  for (const match of source.matchAll(/from\s*["']([^"']+)["']/g)) {
    imports.add(match[1]!)
  }
  for (const match of source.matchAll(/import\s*["']([^"']+)["']/g)) {
    imports.add(match[1]!)
  }
  return [...imports]
}

async function findFilesByExt(dir: string, ext: string): Promise<string[]> {
  const entries = await readdir(dir, {withFileTypes: true})
  const files: string[] = []
  for (const entry of entries) {
    const fullPath = pathlib.join(dir, entry.name)
    if (entry.isDirectory()) {
      files.push(...(await findFilesByExt(fullPath, ext)))
    } else if (entry.name.endsWith(ext)) {
      files.push(fullPath)
    }
  }
  return files
}

function compileBytecode(buildDir: string, skip?: Set<string>) {
  return defer(() => findFilesByExt(buildDir, '.js')).pipe(
    mergeMap((files) => from(files)),
    filter((file) => !skip?.has(pathlib.resolve(file))),
    mergeMap(async (file) => {
      const {compileBytecode: nativeCompileBytecode} = await loadNative()
      const source = await readFile(file, 'utf-8')
      const imports = extractImports(source)
      // Rooted at the deploy tree, which the runtime resolves against the
      // device's app dir: the name is the project path ("/app/main.js").
      const relPath = pathlib.relative(buildDir, file)
      const moduleName = `/${relPath}`
      const moduleDir = pathlib.dirname(moduleName)
      const externals = imports.map((imp) => {
        if (imp.startsWith('.')) {
          return pathlib.join(moduleDir, imp)
        }
        return imp
      })
      const outFile = file.replace(/\.js$/, '.bjs')
      const bytecode = nativeCompileBytecode(source, moduleName, externals)
      await writeFile(outFile, bytecode)
      await unlink(file)
    }, 4),
  )
}

function compileJson(buildDir: string, keepPlain: Set<string>) {
  return defer(() => findFilesByExt(buildDir, '.json')).pipe(
    mergeMap((files) => from(files)),
    filter((file) => !keepPlain.has(pathlib.resolve(file))),
    mergeMap(async (file) => {
      const {jsonToBjson} = await loadNative()
      const json = await readFile(file, 'utf-8')
      const bjson = jsonToBjson(json)
      const outFile = file.replace(/\.json$/, '.bjson')
      await writeFile(outFile, bjson)
      await unlink(file)
    }, 4),
  )
}

/** Compiles the JS and JSON in `buildDir` to bytecode, except `plain` (deploy
 *  paths) and the package.json and mikro.config.json the device reads. */
function compileAll(buildDir: string, plain: string[]): Observable<BuildEvent> {
  const keepPlain = new Set(
    ['package.json', 'mikro.config.json', ...plain].map((path) => pathlib.resolve(buildDir, path)),
  )
  return concat(
    phase('Compiling bytecode'),
    compileJson(buildDir, keepPlain).pipe(ignoreElements()),
    compileBytecode(buildDir, keepPlain).pipe(ignoreElements()),
  )
}

function outsideProject(path: string) {
  return pathlib.isAbsolute(path) || path === '..' || path.startsWith('..' + pathlib.sep)
}

const toPosix = (path: string) => path.split(pathlib.sep).join('/')

/** Where the files of `dir` deploy, as an unbundled build lays them out: an app
 *  folder at its project path, a package's under node_modules/<name>/.
 *  Undefined for a folder in no named package. */
async function deployFolder(dir: string): Promise<string | undefined> {
  const rel = pathlib.relative(process.cwd(), dir)
  if (!outsideProject(rel) && !rel.split(pathlib.sep).includes('node_modules')) {
    return toPosix(rel)
  }
  for (let pkg = dir; pkg !== pathlib.dirname(pkg); pkg = pathlib.dirname(pkg)) {
    const pjson = pathlib.join(pkg, 'package.json')
    if (!existsSync(pjson)) continue
    const {name} = JSON.parse(await readFile(pjson, 'utf-8')) as {name?: unknown}
    if (typeof name !== 'string') continue
    return pathlib.posix.join('node_modules', name, toPosix(pathlib.relative(pkg, dir)))
  }
  return undefined
}

/** Files the bundled modules read with mikro/fs, by deploy path. A bundled
 *  module keeps the folder it deploys to unbundled as import.meta.dirname
 *  (moduleDirnamePlugin), so each file deploys there too. */
async function bundleReads(inputs: string[]): Promise<Map<string, string>> {
  const files = new Map<string, string>()
  const problems: string[] = []
  const modules = new Set(
    inputs.filter((i) => /\.[cm]?[jt]s$/.test(i)).map((i) => pathlib.resolve(i)),
  )
  for (const input of inputs) {
    if (!/\.[cm]?[jt]s$/.test(input)) continue
    const module = pathlib.resolve(input)
    const moduleDir = pathlib.dirname(module)
    for (const read of await findFileReads(module, await readFile(module, 'utf-8'))) {
      const fromModule = read.from === 'module'
      const source = pathlib.resolve(fromModule ? moduleDir : process.cwd(), read.path)
      const shown = toPosix(pathlib.relative(process.cwd(), source))
      const folder = fromModule ? await deployFolder(moduleDir) : '.'
      const path =
        folder === undefined
          ? undefined
          : pathlib.posix.normalize(pathlib.posix.join(folder, read.path))
      // The file must deploy where the module reads it: in the app, or in the
      // module's own package.
      const at = await deployFolder(pathlib.dirname(source))
      if (
        path === undefined ||
        at === undefined ||
        pathlib.posix.join(at, pathlib.basename(source)) !== path
      ) {
        const where =
          fromModule && (folder ?? '').startsWith('node_modules/')
            ? 'its package'
            : 'the app directory'
        problems.push(`Cannot deploy "${shown}", read in "${input}": it is outside ${where}`)
        continue
      }
      const kind = await stat(source).catch((err: NodeJS.ErrnoException) => {
        if (err.code === 'ENOENT' || err.code === 'ENOTDIR') return undefined
        throw err
      })
      if (!kind?.isFile()) {
        problems.push(
          `Cannot deploy "${shown}", read in "${input}": ` +
            (kind === undefined ? 'there is no such file' : 'it is not a file'),
        )
        continue
      }
      // Bundled, it is not on the device to read; unbundled, it deploys built.
      if (modules.has(source)) {
        problems.push(`Cannot deploy "${shown}": it is imported as a module and read as a file`)
        continue
      }
      const other = files.get(path)
      if (other !== undefined && other !== source) {
        const otherShown = toPosix(pathlib.relative(process.cwd(), other))
        problems.push(`Cannot deploy "${shown}" and "${otherShown}": both deploy to "${path}"`)
        continue
      }
      files.set(path, source)
    }
  }
  if (problems.length > 0) throw new UserError(problems.join('\n'))
  return files
}

/** Copies the files `patterns` (build.include) match into `buildDir` at their
 *  project paths, and returns those paths. Runs after everything else is
 *  written, so it can refuse to replace a file the build wrote. `modules` are
 *  the real paths of the app's modules. */
async function writeIncludes(
  patterns: string[],
  buildDir: string,
  modules: Set<string>,
): Promise<string[]> {
  const files = new Map<string, string>()
  for (const pattern of patterns) {
    let matched = false
    for await (const entry of glob(pattern, {withFileTypes: true})) {
      if (!entry.isFile()) continue
      const source = pathlib.resolve(entry.parentPath, entry.name)
      const path = pathlib.relative(process.cwd(), source)
      if (outsideProject(path)) {
        throw new UserError(
          `build.include: "${pattern}" matches "${source}", which is outside the project`,
        )
      }
      matched = true
      files.set(path.split(pathlib.sep).join('/'), source)
    }
    if (!matched) throw new UserError(`build.include: "${pattern}" matches no files`)
  }
  for (const [path, source] of files) {
    if (modules.has(await realpath(source))) {
      throw new UserError(
        `build.include: "${path}" is part of the built app, so it cannot be included`,
      )
    }
    const dest = pathlib.join(buildDir, path)
    if (existsSync(dest)) {
      // Read and listed: the file is in place already.
      if ((await readFile(dest)).equals(await readFile(source))) continue
      throw new UserError(
        `build.include: "${path}" is part of the built app, so it cannot be included`,
      )
    }
    await output(buildDir, path, await readFile(source))
  }
  return [...files.keys()]
}

/** The contents a traced source file deploys with. `rewrites` are offsets into
 *  the source: stripping types keeps every offset, minifying does not, so the
 *  order below matters. */
async function transform(
  source: string,
  contents: Buffer,
  rewrites: Rewrite[],
  options: TransformOptions,
): Promise<string | Buffer> {
  const parsedPath = pathlib.parse(source)
  if (REWRITABLE.includes(parsedPath.ext)) {
    let code = contents.toString()
    if (parsedPath.ext === '.ts') code = stripTypeScriptTypes(code, {mode: 'strip'})
    code = applyRewrites(code, rewrites)
    if (options.minify) {
      code = await minifyJs(code, options.minifier, options.minifyLevel, options.pureFuncs)
    }
    return code
  }
  return contents
}

async function output(outputPath: string, filePath: string, contents: Buffer | string) {
  const dest = pathlib.join(outputPath, filePath)
  const dirname = pathlib.dirname(dest)
  await mkdir(dirname, {recursive: true})
  return writeFile(dest, contents)
}
