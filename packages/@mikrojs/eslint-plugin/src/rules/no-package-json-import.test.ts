import {RuleTester} from '@typescript-eslint/rule-tester'
import {afterAll, describe, it} from 'vitest'

import {noPackageJsonImport} from './no-package-json-import.ts'

RuleTester.afterAll = afterAll
RuleTester.describe = describe
RuleTester.it = it

const ruleTester = new RuleTester()
// RuleTester lints with cwd `/`, so `/package.json` is the app's.
const main = '/app/main.ts'
const errors = [{messageId: 'noPackageJsonImport' as const}]

ruleTester.run('no-package-json-import', noPackageJsonImport, {
  valid: [
    {code: "import {app} from 'mikro/sys'", filename: main},
    {code: "import cfg from './config.json' with {type: 'json'}", filename: main},
    // A package.json other than the app's: a folder's own, or a dependency's.
    {code: "import pkg from './package.json' with {type: 'json'}", filename: main},
    {code: "import pkg from 'lib/package.json' with {type: 'json'}", filename: main},
    // A config file runs in Node, where the import works.
    {code: "import pkg from './package.json' with {type: 'json'}", filename: '/mikro.config.ts'},
  ],
  invalid: [
    {code: "import pkg from '../package.json' with {type: 'json'}", filename: main, errors},
    {code: "const pkg = import('../package.json', {with: {type: 'json'}})", filename: main, errors},
    {code: "export {default} from '../package.json' with {type: 'json'}", filename: main, errors},
    {
      code: "import pkg from './package.json' with {type: 'json'}",
      filename: '/main.ts',
      errors,
    },
  ],
})
