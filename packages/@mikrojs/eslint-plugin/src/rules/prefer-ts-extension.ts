import {existsSync} from 'node:fs'
import * as pathlib from 'node:path'

import {ESLintUtils, type TSESTree} from '@typescript-eslint/utils'

const createRule = ESLintUtils.RuleCreator(
  (name) => `https://github.com/mikrojs/mikro/blob/main/docs/rules/${name}.md`,
)

export const preferTsExtension = createRule<[], 'preferTs'>({
  name: 'prefer-ts-extension',
  meta: {
    type: 'suggestion',
    fixable: 'code',
    docs: {
      description:
        'Require relative imports to name the .ts source file instead of the .js file it compiles to.',
    },
    messages: {
      preferTs: 'Import "{{fixed}}": the source file is TypeScript.',
    },
    schema: [],
  },
  defaultOptions: [],
  create(context) {
    const dir = pathlib.dirname(context.filename)

    function check(source: TSESTree.Node | null | undefined) {
      if (source?.type !== 'Literal' || typeof source.value !== 'string') return
      const spec = source.value
      if (!spec.startsWith('.') || !spec.endsWith('.js')) return
      // A real .js file wins: only rewrite when no .js file is there.
      if (existsSync(pathlib.resolve(dir, spec))) return
      const ext = ['.ts', '.tsx'].find((e) =>
        existsSync(pathlib.resolve(dir, spec.slice(0, -3) + e)),
      )
      if (!ext) return
      const fixed = spec.slice(0, -3) + ext
      context.report({
        node: source,
        messageId: 'preferTs',
        data: {fixed},
        fix: (fixer) => fixer.replaceText(source, `${source.raw[0]}${fixed}${source.raw[0]}`),
      })
    }

    return {
      ImportDeclaration: (node) => check(node.source),
      ExportNamedDeclaration: (node) => check(node.source),
      ExportAllDeclaration: (node) => check(node.source),
      ImportExpression: (node) => check(node.source),
      TSImportType: (node) =>
        check(node.argument.type === 'TSLiteralType' ? node.argument.literal : undefined),
    }
  },
})
