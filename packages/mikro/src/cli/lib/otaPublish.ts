import {basename} from 'node:path'

import {readFile} from 'fs/promises'

import {UserError} from './errorMessage.ts'
import type {OtaManifest} from './ota.ts'

export interface PublishInput {
  registry: string
  checksum: string
  size: number
  manifest: OtaManifest
  /** Optional free-text note stored with the build (e.g. what changed). */
  note?: string
  /** Create the app on first publish instead of failing on an unknown slug. */
  create?: boolean
  /** Channel to serve the build on. Absent = stored but served to nobody. */
  channel?: string
}

/** A described HTTP request, kept separate from execution so request shaping is
 * unit-testable without a network. */
export interface UploadRequestPlan {
  url: string
  method: 'POST'
  headers: Record<string, string>
  /** Multipart form fields (the file is added separately at execution time). */
  fields: {
    app: string
    version: string
    checksum: string
    size: string
    firmwareVersion: string
    bytecodeVersion: string
    /** Omitted from the form when absent. */
    note?: string
    /** Truthy flag field; omitted from the form when absent. */
    create?: string
    /** Channel to serve on; omitted from the form when absent (store-only). */
    channel?: string
    /** Source repository URL (from the manifest); omitted when absent. */
    repository?: string
    /** Path of the app within the repository (from the manifest); omitted when absent. */
    directory?: string
    /** Commit SHA the build was packed from (from the manifest); omitted when absent. */
    commit?: string
    /** Truthy flag: the repository was dirty at pack time; omitted when clean. */
    dirty?: string
    /** Serialized config schema JSON (from the manifest); omitted when absent. */
    configSchema?: string
  }
}

/** API version path segment. The user configures only the registry origin; the
 *  client appends this so `/api/v1` never has to be part of `--registry`. */
const API_PREFIX = 'api/v1'

/** Join a base registry URL with a path, tolerating a trailing slash on the base. */
export function joinUrl(base: string, path: string): string {
  return `${base.replace(/\/+$/, '')}/${path.replace(/^\/+/, '')}`
}

function authHeaders(token: string): Record<string, string> {
  return {authorization: `Bearer ${token}`}
}

/** Build the upload request (multipart: file + metadata). */
export function buildUploadRequest(input: PublishInput, token: string): UploadRequestPlan {
  return {
    url: joinUrl(input.registry, `${API_PREFIX}/builds`),
    method: 'POST',
    headers: authHeaders(token),
    fields: {
      app: input.manifest.app,
      version: input.manifest.version,
      checksum: input.checksum,
      size: String(input.size),
      firmwareVersion: input.manifest.firmwareVersion,
      bytecodeVersion: String(input.manifest.bytecodeVersion),
      note: input.note,
      create: input.create === true ? '1' : undefined,
      channel: input.channel,
      // Where the build came from, all of it read back off the artifact, so a
      // --tarball push reports the same source as the pack that produced it.
      repository: input.manifest.repository,
      directory: input.manifest.directory,
      commit: input.manifest.commit,
      dirty: input.manifest.dirty === true ? '1' : undefined,
      configSchema:
        input.manifest.configSchema !== undefined
          ? JSON.stringify(input.manifest.configSchema)
          : undefined,
    },
  }
}

export interface FetchResponse {
  ok: boolean
  status: number
  text(): Promise<string>
}

export type FetchLike = (url: string, init: RequestInit) => Promise<FetchResponse>

/** POST and return the registry's advisory `warnings`, if the body carries
 *  any (schema-change notes, the release compat report). */
async function send(fetchImpl: FetchLike, url: string, init: RequestInit): Promise<string[]> {
  const res = await fetchImpl(url, init)
  const body = await res.text().catch(() => '')
  if (!res.ok) {
    const detail = body ? `: ${body}` : ''
    throw new UserError(`Registry request to ${url} failed with ${res.status}${detail}`)
  }
  return warningsFrom(parseBody(body))
}

function parseBody(body: string): unknown {
  try {
    return JSON.parse(body) as unknown
  } catch {
    return undefined
  }
}

function warningsFrom(parsed: unknown): string[] {
  if (typeof parsed !== 'object' || parsed === null) return []
  const warnings = (parsed as {warnings?: unknown}).warnings
  if (!Array.isArray(warnings)) return []
  return warnings.filter((w): w is string => typeof w === 'string')
}

/** The lines push and release print for a registry's schema warnings. The
 *  "requires an operator" text does not say that it holds the release back
 *  (registry spec, offer rule 5), so a note after them does. */
export function formatWarnings(warnings: readonly string[]): string[] {
  const lines = warnings.map((warning) => `  warning: ${warning}`)
  if (warnings.some((warning) => warning.startsWith('requires an operator:'))) {
    lines.push(
      '  A device that these changes affect is not offered this release until its config',
      '  is set or corrected in the registry. Other devices get the release as usual.',
    )
  }
  return lines
}

/**
 * Upload the build to the registry. HTTP is confined to the injected
 * `fetchImpl` (defaults to global fetch) so callers can mock it.
 */
export async function publishBuild(
  input: PublishInput,
  buildPath: string,
  token: string,
  fetchImpl: FetchLike = fetch as unknown as FetchLike,
): Promise<{warnings: string[]}> {
  const upload = buildUploadRequest(input, token)
  const form = new FormData()
  form.set('app', upload.fields.app)
  form.set('version', upload.fields.version)
  form.set('checksum', upload.fields.checksum)
  form.set('size', upload.fields.size)
  form.set('firmwareVersion', upload.fields.firmwareVersion)
  form.set('bytecodeVersion', upload.fields.bytecodeVersion)
  if (upload.fields.note !== undefined) form.set('note', upload.fields.note)
  if (upload.fields.create !== undefined) form.set('create', upload.fields.create)
  if (upload.fields.channel !== undefined) form.set('channel', upload.fields.channel)
  if (upload.fields.repository !== undefined) form.set('repository', upload.fields.repository)
  if (upload.fields.directory !== undefined) form.set('directory', upload.fields.directory)
  if (upload.fields.commit !== undefined) form.set('commit', upload.fields.commit)
  if (upload.fields.dirty !== undefined) form.set('dirty', upload.fields.dirty)
  if (upload.fields.configSchema !== undefined) form.set('configSchema', upload.fields.configSchema)
  const bytes = await readFile(buildPath)
  form.set('build', new Blob([bytes], {type: 'application/gzip'}), basename(buildPath))
  const warnings = await send(fetchImpl, upload.url, {
    method: upload.method,
    headers: upload.headers,
    body: form,
  })
  return {warnings}
}

export interface ReleaseInput {
  registry: string
  app: string
  version: string
  channel: string
}

/** A described release request, kept separate from execution for testability. */
export interface ReleaseRequestPlan {
  url: string
  method: 'POST'
  headers: Record<string, string>
  body: string
}

/** Build the release request (JSON: point a channel at a published build). */
export function buildReleaseRequest(input: ReleaseInput, token: string): ReleaseRequestPlan {
  return {
    url: joinUrl(input.registry, `${API_PREFIX}/releases`),
    method: 'POST',
    headers: {...authHeaders(token), 'content-type': 'application/json'},
    body: JSON.stringify({app: input.app, version: input.version, channel: input.channel}),
  }
}

/** Point a channel at an already-published build. Returns how many stored builds
 *  the channel was pointed at: one per firmware range of `(app, version)`, not
 *  a device count. */
export async function releaseBuild(
  input: ReleaseInput,
  token: string,
  fetchImpl: FetchLike = fetch as unknown as FetchLike,
): Promise<{released: number; warnings: string[]}> {
  const plan = buildReleaseRequest(input, token)
  const res = await fetchImpl(plan.url, {
    method: plan.method,
    headers: plan.headers,
    body: plan.body,
  })
  const body = await res.text().catch(() => '')
  if (!res.ok) {
    const detail = body ? `: ${body}` : ''
    throw new UserError(`Registry request to ${plan.url} failed with ${res.status}${detail}`)
  }
  // An unparseable body is tolerated: `released` stays 0 and the caller
  // reports that.
  const parsed = parseBody(body)
  const count = (parsed as {released?: unknown} | undefined)?.released
  return {released: typeof count === 'number' ? count : 0, warnings: warningsFrom(parsed)}
}
