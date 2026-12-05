import {mkdirSync, mkdtempSync, writeFileSync} from 'node:fs'
import {tmpdir} from 'node:os'
import * as pathlib from 'node:path'

import {RuleTester} from '@typescript-eslint/rule-tester'
import {afterAll, describe, it} from 'vitest'

import {preferTsExtension} from './prefer-ts-extension.ts'

RuleTester.afterAll = afterAll
RuleTester.describe = describe
RuleTester.it = it

const ruleTester = new RuleTester()

const dir = mkdtempSync(pathlib.join(tmpdir(), 'prefer-ts-extension-'))
mkdirSync(pathlib.join(dir, 'lib'))
for (const file of ['util.ts', 'view.tsx', 'glue.js', 'lib/shared.ts']) {
  writeFileSync(pathlib.join(dir, file), '')
}
const filename = pathlib.join(dir, 'main.ts')
const libFilename = pathlib.join(dir, 'lib', 'nested.ts')

ruleTester.run('prefer-ts-extension', preferTsExtension, {
  valid: [
    {code: "import {x} from './util.ts'", filename},
    {code: "import {x} from './glue.js'", filename},
    {code: "import {x} from './missing.js'", filename},
    {code: "import {x} from 'pkg/file.js'", filename},
    {code: 'const m = await import(name)', filename},
  ],
  invalid: [
    {
      code: "import {x} from './util.js'",
      output: "import {x} from './util.ts'",
      filename,
      errors: [{messageId: 'preferTs'}],
    },
    {
      code: 'import {View} from "./view.js"',
      output: 'import {View} from "./view.tsx"',
      filename,
      errors: [{messageId: 'preferTs'}],
    },
    {
      code: "export {x} from '../util.js'",
      output: "export {x} from '../util.ts'",
      filename: libFilename,
      errors: [{messageId: 'preferTs'}],
    },
    {
      code: "export * from './lib/shared.js'",
      output: "export * from './lib/shared.ts'",
      filename,
      errors: [{messageId: 'preferTs'}],
    },
    {
      code: "const m = await import('./util.js')",
      output: "const m = await import('./util.ts')",
      filename,
      errors: [{messageId: 'preferTs'}],
    },
    {
      code: "type T = typeof import('./util.js')",
      output: "type T = typeof import('./util.ts')",
      filename,
      errors: [{messageId: 'preferTs'}],
    },
  ],
})
