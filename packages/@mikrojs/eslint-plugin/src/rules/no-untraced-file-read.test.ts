import {RuleTester} from '@typescript-eslint/rule-tester'
import {afterAll, describe, it} from 'vitest'

import {noUntracedFileRead} from './no-untraced-file-read.ts'

RuleTester.afterAll = afterAll
RuleTester.describe = describe
RuleTester.it = it

const ruleTester = new RuleTester()
const fs = "import {readFile, readStream} from 'mikro/fs'\n"

ruleTester.run('no-untraced-file-read', noUntracedFileRead, {
  valid: [
    {code: `${fs}readFile('app/static/index.html')`},
    {code: `${fs}readFile(import.meta.dirname + '/logo.pbm')`},
    {code: `${fs}const dir = import.meta.dirname\nreadStream(\`\${dir}/font.bin\`)`},
    {code: `${fs}readFile('/data/' + name)`},
    {code: `${fs}readFile(path)`},
    {code: `${fs}let dir = '/data'\nreadFile(dir + '/a.txt')`},
    {code: `${fs}readFile(\`\${root}/\${name}\`)`},
    {code: "import {readFile} from 'node:fs'\nreadFile('app/' + name)"},
  ],
  invalid: [
    {
      code: `${fs}readFile(\`\${import.meta.dirname}/static/\${name}\`)`,
      errors: [{messageId: 'untraced'}],
    },
    {
      code: `${fs}readStream('app/static/' + name)`,
      errors: [{messageId: 'untraced'}],
    },
    {
      code: `import * as fs from 'mikro/fs'\nlet name = 'a.txt'\nfs.readFile('app/' + name)`,
      errors: [{messageId: 'untraced'}],
    },
    {
      code: `import {readFile as read} from 'mikro/fs'\nread('app/' + name)`,
      errors: [{messageId: 'untraced'}],
    },
  ],
})
