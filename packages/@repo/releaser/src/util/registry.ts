// Registry existence checks. Queries the registry HTTP API directly via
// `fetch` (Node >= 24 global) so we don't depend on an `npm`/`pnpm` binary
// being on PATH — this is a pnpm workspace, and npm is not guaranteed present.

const DEFAULT_REGISTRY = 'https://registry.npmjs.org'

// Where to look up published versions. Defaults to the public npm registry
// (where this project publishes); `npm_config_registry` overrides it so a
// custom registry configured for the run is honored.
function registryBase(): string {
  return process.env.npm_config_registry || DEFAULT_REGISTRY
}

// Build the version-manifest URL. Each path segment is URL-encoded, so a
// scoped name (`@scope/pkg`) becomes `%40scope%2Fpkg` — the registry accepts
// it and it can't break on slashes or other reserved characters.
export function packageVersionUrl(registry: string, name: string, version: string): string {
  return `${packageUrl(registry, name)}/${encodeURIComponent(version)}`
}

export function packageUrl(registry: string, name: string): string {
  return `${registry.replace(/\/+$/, '')}/${encodeURIComponent(name)}`
}

// True when the exact name@version exists on the registry. Uses HEAD: we only
// need the status, not the manifest body. 404 → not published; 2xx →
// published. Any other status (auth, outage, rate limit) is a real error and
// propagates rather than being silently read as "not published", which would
// risk a duplicate publish or a silently skipped one.
export async function isPublished(name: string, version: string): Promise<boolean> {
  const res = await fetch(packageVersionUrl(registryBase(), name, version), {method: 'HEAD'})
  if (res.status === 404) return false
  if (res.ok) return true
  throw new Error(`registry lookup for ${name}@${version} failed: HTTP ${res.status}`)
}

interface Packument {
  versions?: Record<string, {dist?: {tarball?: string}}>
}

export function tarballUrl(packument: Packument, version: string): string | undefined {
  return packument.versions?.[version]?.dist?.tarball
}

// Why name@version can't be installed yet, or undefined once it can. Failed
// reads are reasons, not errors, so a CDN hiccup doesn't fail the release.
export async function notInstallableReason(
  name: string,
  version: string,
): Promise<string | undefined> {
  const res = await fetch(packageUrl(registryBase(), name), {
    headers: {
      accept: 'application/vnd.npm.install-v1+json; q=1.0, application/json; q=0.8',
      'cache-control': 'no-cache',
    },
  }).catch((e: unknown) => e as Error)
  if (res instanceof Error) return `request failed: ${res.message}`
  if (!res.ok) return `install metadata answers HTTP ${res.status}`
  const packument = (await res.json().catch(() => ({}))) as Packument
  const tarball = tarballUrl(packument, version)
  if (!tarball) return 'not in the install metadata yet'
  const tar = await fetch(tarball, {method: 'HEAD'}).catch((e: unknown) => e as Error)
  if (tar instanceof Error) return `tarball request failed: ${tar.message}`
  if (!tar.ok) return `tarball answers HTTP ${tar.status}`
  return undefined
}

// Read uncached, so a tag moved moments ago is seen.
export async function readDistTags(name: string): Promise<Record<string, string>> {
  const url = `${registryBase().replace(/\/+$/, '')}/-/package/${encodeURIComponent(name)}/dist-tags`
  const res = await fetch(url, {headers: {'cache-control': 'no-cache'}})
  if (!res.ok) throw new Error(`reading the dist-tags of ${name} failed: HTTP ${res.status}`)
  return (await res.json()) as Record<string, string>
}
