import {ESLintUtils, type TSESTree} from '@typescript-eslint/utils'

const createRule = ESLintUtils.RuleCreator(
  (name) => `https://github.com/mikrojs/mikro/blob/main/docs/rules/${name}.md`,
)

const FS_READS = new Set(['readFile', 'readStream'])
const DIRNAME = Symbol('import.meta.dirname')
const UNKNOWN = Symbol('unknown')
type Part = string | typeof DIRNAME | typeof UNKNOWN

/** Mirrors what the build traces (findFileReads in @mikrojs/analyze-imports):
 *  a read of an app file by a path it cannot work out deploys nothing. */
export const noUntracedFileRead = createRule<[], 'untraced'>({
  name: 'no-untraced-file-read',
  meta: {
    type: 'problem',
    docs: {
      description:
        'Flag mikro/fs reads of app files by a computed path, which the build does not deploy.',
    },
    messages: {
      untraced:
        "The build can't tell which file this reads, so it doesn't deploy it. Use a literal " +
        'path, or list the files in `build.include` in mikro.config.ts.',
    },
    schema: [],
  },
  defaultOptions: [],
  create(context) {
    const readers = new Set<string>()
    const namespaces = new Set<string>()

    function isRead(callee: TSESTree.Expression) {
      if (callee.type === 'Identifier') return readers.has(callee.name)
      return (
        callee.type === 'MemberExpression' &&
        !callee.computed &&
        callee.object.type === 'Identifier' &&
        namespaces.has(callee.object.name) &&
        callee.property.type === 'Identifier' &&
        FS_READS.has(callee.property.name)
      )
    }

    function constInit(node: TSESTree.Identifier) {
      let scope: ReturnType<typeof context.sourceCode.getScope> | null =
        context.sourceCode.getScope(node)
      for (; scope; scope = scope.upper) {
        const variable = scope.set.get(node.name)
        if (variable === undefined) continue
        const def = variable.defs[0]
        if (variable.defs.length !== 1 || def?.type !== 'Variable') return undefined
        return def.parent.kind === 'const' ? (def.node.init ?? undefined) : undefined
      }
      return undefined
    }

    function parts(node: TSESTree.Node, depth = 0): Part[] {
      if (depth > 8) return [UNKNOWN]
      switch (node.type) {
        case 'Literal':
          return typeof node.value === 'string' ? [node.value] : [UNKNOWN]
        case 'MemberExpression':
          return node.object.type === 'MetaProperty' &&
            node.object.meta.name === 'import' &&
            !node.computed &&
            node.property.type === 'Identifier' &&
            node.property.name === 'dirname'
            ? [DIRNAME]
            : [UNKNOWN]
        case 'BinaryExpression':
          return node.operator === '+'
            ? [...parts(node.left, depth + 1), ...parts(node.right, depth + 1)]
            : [UNKNOWN]
        case 'TemplateLiteral':
          return node.quasis.flatMap((quasi, i) => [
            quasi.value.cooked ?? '',
            ...(i < node.expressions.length ? parts(node.expressions[i]!, depth + 1) : []),
          ])
        case 'Identifier': {
          const init = constInit(node)
          return init ? parts(init, depth + 1) : [UNKNOWN]
        }
        case 'TSAsExpression':
        case 'TSSatisfiesExpression':
        case 'TSNonNullExpression':
          return parts(node.expression, depth + 1)
        default:
          return [UNKNOWN]
      }
    }

    return {
      ImportDeclaration(node) {
        if (node.source.value !== 'mikro/fs' || node.importKind === 'type') return
        for (const s of node.specifiers) {
          if (s.type === 'ImportNamespaceSpecifier') namespaces.add(s.local.name)
          if (s.type !== 'ImportSpecifier' || s.importKind === 'type') continue
          const name = s.imported.type === 'Identifier' ? s.imported.name : s.imported.value
          if (FS_READS.has(name)) readers.add(s.local.name)
        }
      },
      CallExpression(node) {
        const arg = node.arguments[0]
        if (arg === undefined || arg.type === 'SpreadElement' || !isRead(node.callee)) return
        const known = parts(arg).filter((part) => part !== '')
        if (!known.includes(UNKNOWN)) return
        // A path that starts unknown may be absolute: data, not an app file.
        const first = known[0]
        if (first === DIRNAME || (typeof first === 'string' && !first.startsWith('/'))) {
          context.report({node: arg, messageId: 'untraced'})
        }
      },
    }
  },
})
