#!/usr/bin/env node
/**
 * Print the builtin module lists derived from runtime/modules.json for CMake.
 *
 * Usage: node modules-list.js --host | --features=<feature>,<feature>...
 *
 * - `--host`: the host/sim build: every module
 * - `--features`: device builds: the firmware features the build has (may be
 *   empty, `--features=`). A module with a `feature` is included iff the list
 *   names it. `wifi` needs `ip`.
 *
 * Prints one JSON object on stdout, each value a semicolon-separated CMake list:
 * - `bytecode`: bytecode module names (mikrojs_generate_bytecode MODULES)
 * - `native`: native module ids (mikrojs_force_include_modules)
 * - `features`: the firmware features of the build, in table order (for
 *   MIK_FW_FEATURES)
 * - `needs`: `<name>=native:mikro/<native>` for each bytecode module with a
 *   `native`, the module it imports (mikrojs_generate_bytecode NEEDS); the
 *   host build lists them too, where the native module is absent or a sim stub
 *
 * Fields of a runtime/modules.json entry:
 * - `name`: the module name; the import specifier is `mikro/<name>`
 * - `bytecode: false`: served from C, no bytecode bundle
 * - `native`: id of the self-registering native module that is force-included
 *   on device (MIK_REGISTER_MODULE / MIK__REGISTER_PUBLIC_MODULE)
 * - `feature`: the firmware feature the module needs; the module is compiled
 *   only into builds with that feature (types, MSG_READY)
 * - `public: false`: internal, no `mikro/<name>` export subpath
 *
 * Order matters: it is the order of the generated builtin table. `ble` stays
 * last among the bytecode modules, where CONFIG_BT_ENABLED used to append it.
 */
import {readFileSync} from 'node:fs'
import {fileURLToPath} from 'node:url'

const modulesJsonPath = fileURLToPath(new URL('../runtime/modules.json', import.meta.url))
const {modules} = JSON.parse(readFileSync(modulesJsonPath, 'utf8'))
const known = [...new Set(modules.filter((m) => m.feature).map((m) => m.feature))]

function fail(message) {
  process.stderr.write(`modules-list.js: ${message}\n`)
  process.exit(1)
}

const host = process.argv.includes('--host')
const flag = process.argv.find((a) => a.startsWith('--features='))
if (!host && flag === undefined) fail('device builds must pass --features=<list>')
const asked = host ? known : flag.slice('--features='.length).split(',').filter(Boolean)
const unknown = asked.filter((f) => !known.includes(f))
if (unknown.length > 0) fail(`unknown features: ${unknown.join(', ')} (known: ${known.join(', ')})`)
// The WiFi stack carries IP: an image cannot have wifi without ip.
if (asked.includes('wifi') && !asked.includes('ip')) fail('wifi needs ip')

const on = new Set(asked)
const included = modules.filter((m) => !m.feature || on.has(m.feature))
const bytecode = included.filter((m) => m.bytecode !== false).map((m) => m.name)
const native = included.filter((m) => m.native).map((m) => m.native)
const needs = included
  .filter((m) => m.bytecode !== false && m.native)
  .map((m) => `${m.name}=native:mikro/${m.native}`)
const features = known.filter((f) => on.has(f))

process.stdout.write(
  JSON.stringify({
    bytecode: bytecode.join(';'),
    native: native.join(';'),
    features: features.join(';'),
    needs: needs.join(';'),
  }),
)
