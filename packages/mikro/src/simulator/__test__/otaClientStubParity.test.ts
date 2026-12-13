/**
 * The sim's `native:mikro/ota_client` stub must export every name the firmware
 * module exports. One missing name does not degrade a feature: `mikro/ota`
 * and `mikro/ota/client` read them all when they initialise, so the import
 * throws and the app never runs. That is how the whole policy surface went missing
 * from the stub when the client was ported to C++ without anything noticing.
 *
 * Compares the export names in the stub's embedded source against the ambient
 * declare block in @mikrojs/native/runtime/internal.d.ts, which is the firmware
 * contract. Names only, as with the nvs_kv parity test.
 */
import {readFileSync} from 'node:fs'
import {dirname, join} from 'node:path'
import {fileURLToPath} from 'node:url'

import {describe, expect, it} from 'vitest'

const __dirname = dirname(fileURLToPath(import.meta.url))

function declaredExports(): string[] {
  const dts = readFileSync(
    join(__dirname, '../../../..', '@mikrojs/native/runtime/internal.d.ts'),
    'utf-8',
  )
  const block = dts.match(/declare module 'native:mikro\/ota_client' \{([\s\S]*?)\n\}/)
  expect(block, 'native:mikro/ota_client declare block not found in internal.d.ts').not.toBeNull()
  return [...block![1]!.matchAll(/export (?:function|const) (\w+)/g)].map((m) => m[1]!)
}

function stubExports(): string[] {
  const stub = readFileSync(join(__dirname, '../builtins/ota-client.ts'), 'utf-8')
  const template = stub.match(/source:\s*`([\s\S]*?)`,\n/)
  expect(template, 'embedded stub source not found in ota-client.ts').not.toBeNull()
  return [...template![1]!.matchAll(/export function (\w+)/g)].map((m) => m[1]!)
}

function otaModuleNames(): string[] {
  const loader = readFileSync(
    join(__dirname, '../../../..', '@mikrojs/native/src/modules.cpp'),
    'utf-8',
  )
  const block = loader.match(/static int ota_module_init[\s\S]*?names\[\] = \{([^}]*)\}/)
  expect(block, 'ota_module_init names[] not found in modules.cpp').not.toBeNull()
  const names = [...block![1]!.matchAll(/"(\w+)"/g)].map((m) => m[1]!)
  expect(names.length).toBeGreaterThan(0)
  return names
}

describe('native:mikro/ota_client sim stub parity', () => {
  it('stub exports match the firmware module contract', () => {
    expect(stubExports().sort()).toEqual(declaredExports().sort())
  })

  it('covers every name the mikro/ota module reads', () => {
    for (const name of otaModuleNames()) expect(stubExports()).toContain(name)
  })

  // mikro/ota is built in C, so nothing type-checks its object against `Ota`.
  it('builds mikro/ota with the members of interface Ota, in order', () => {
    const types = readFileSync(
      join(__dirname, '../../../..', '@mikrojs/native/runtime/ota/types.ts'),
      'utf-8',
    )
    const block = types.match(/\nexport interface Ota \{([\s\S]*?)\n\}/)
    expect(block, 'interface Ota not found in runtime/ota/types.ts').not.toBeNull()
    const members = [...block![1]!.matchAll(/^ {2}(\w+)[(<]/gm)].map((m) => m[1]!)
    expect(otaModuleNames()).toEqual(members)
  })
})
