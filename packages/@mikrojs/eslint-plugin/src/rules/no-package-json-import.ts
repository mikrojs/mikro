import {ESLintUtils, type TSESTree} from '@typescript-eslint/utils'

const createRule = ESLintUtils.RuleCreator(
  (name) => `https://github.com/mikrojs/mikro/blob/main/docs/rules/${name}.md`,
)

// `dir` is absolute. The plugin has no Node types, and paths are POSIX.
function resolveFrom(dir: string, specifier: string) {
  const parts = dir.split('/').filter(Boolean)
  for (const segment of specifier.split('/')) {
    if (segment === '..') parts.pop()
    else if (segment !== '.' && segment !== '') parts.push(segment)
  }
  return '/' + parts.join('/')
}

export const noPackageJsonImport = createRule({
  name: 'no-package-json-import',
  meta: {
    type: 'problem',
    docs: {
      description:
        "Disallow importing the app's package.json. The build refuses it; `app` from mikro/sys has the name and version.",
    },
    messages: {
      noPackageJsonImport:
        "Cannot import the app's package.json. Import {app} from 'mikro/sys' to read its name and version.",
    },
    schema: [],
  },
  defaultOptions: [],
  create(context) {
    // Config files (mikro.config.ts, vitest.config.ts) run in Node, not on the device.
    if (/\.config\.[cm]?[jt]s$/.test(context.filename)) return {}
    // The app is the project ESLint runs in, as it is for `mikro build`.
    const own = resolveFrom(context.cwd, 'package.json')
    const fromDir = context.filename.slice(0, context.filename.lastIndexOf('/'))

    function check(source: TSESTree.Node | null | undefined, node: TSESTree.Node) {
      if (source?.type !== 'Literal' || typeof source.value !== 'string') return
      if (!source.value.startsWith('.')) return
      if (resolveFrom(fromDir, source.value) === own) {
        context.report({node, messageId: 'noPackageJsonImport'})
      }
    }

    return {
      ImportDeclaration: (node) => check(node.source, node),
      ImportExpression: (node) => check(node.source, node),
      ExportNamedDeclaration: (node) => check(node.source, node),
      ExportAllDeclaration: (node) => check(node.source, node),
    }
  },
})
