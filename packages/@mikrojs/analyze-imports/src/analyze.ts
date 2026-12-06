import {tsPlugin} from '@sveltejs/acorn-typescript'
import {Parser as AcornParser} from 'acorn'
import {type AsyncHandler, asyncWalk} from 'estree-walker'

import {evaluate} from './utils/static-eval.ts'
import type {Ast, EvaluatedValue, Node, StaticValue} from './utils/types.ts'

const Parser = AcornParser.extend(tsPlugin())

const globalBindings: Record<string, unknown> = {
  URL: URL,
  Object: {
    assign: Object.assign,
  },
}

globalBindings['globalThis'] = globalBindings

/** One import of one specifier. A specifier imported twice in a file is two refs. */
export interface ImportRef {
  specifier: string
  /** `static`: an import or export-from declaration. `dynamic`: an import() expression. */
  kind: 'static' | 'dynamic'
  /** Where the specifier is in the source, between its quotes. Absent when the
   *  specifier was computed from an expression. */
  range?: [start: number, end: number]
}

/** A file read with `readFile` or `readStream` from `mikro/fs`, by a path the
 *  build can work out. */
export interface FileRead {
  path: string
  /** `module`: `path` is relative to the module's folder, as in
   *  `import.meta.dirname + '/logo.pbm'`. `root`: a relative path, which the
   *  device resolves from the app's root. */
  from: 'module' | 'root'
}

export interface AnalyzeResult {
  imports: ImportRef[]
  reads: FileRead[]
  /** Set when the file did not parse; `imports` is then empty. */
  parseError?: string
}

const FS_READS = new Set(['readFile', 'readStream'])
const DIRNAME = Symbol('import.meta.dirname')
type PathPart = string | typeof DIRNAME

/** The names declared in one block or function. A const maps to its initializer
 *  and the scope it was declared in; any other binding maps to null. */
interface Scope {
  upper?: Scope
  bindings: Map<string, {init: Node; scope: Scope} | null>
  isFunction: boolean
}

const BLOCK_SCOPES = new Set([
  'BlockStatement',
  'ForStatement',
  'ForInStatement',
  'ForOfStatement',
  'SwitchStatement',
  'CatchClause',
  'StaticBlock',
])
const FUNCTIONS = new Set(['FunctionDeclaration', 'FunctionExpression', 'ArrowFunctionExpression'])

function patternNames(node: Node | null | undefined): string[] {
  switch (node?.type as string | undefined) {
    case 'Identifier':
      return [node!.name]
    case 'ObjectPattern':
      return (node!.properties as Node[]).flatMap((p) =>
        patternNames(p.type === 'RestElement' ? p.argument : p.value),
      )
    case 'ArrayPattern':
      return (node!.elements as (Node | null)[]).flatMap(patternNames)
    case 'AssignmentPattern':
      return patternNames(node!.left)
    case 'RestElement':
      return patternNames(node!.argument)
    case 'TSParameterProperty':
      return patternNames(node!.parameter)
    default:
      return []
  }
}

export default async function analyze(id: string, code: string): Promise<AnalyzeResult> {
  const imports: ImportRef[] = []
  // Local names of readFile/readStream, and of `mikro/fs` namespace imports.
  const readers = new Set<string>()
  const namespaces = new Set<string>()
  const moduleScope: Scope = {bindings: new Map(), isFunction: true}
  let scope = moduleScope
  const readCalls: {call: Node; scope: Scope}[] = []

  function bind(target: Scope, name: string, init: Node | null) {
    // Declared twice (var, or a function and a var): not a known value.
    target.bindings.set(name, target.bindings.has(name) || !init ? null : {init, scope: target})
  }

  let ast: Node

  try {
    ast = Parser.parse(code, {
      ecmaVersion: 2026,
      sourceType: 'module',
      allowAwaitOutsideFunction: true,
      // Keeps the offsets of `range` valid for a file with a shebang.
      allowHashBang: true,
    }) as unknown as Node
  } catch (e: unknown) {
    const parseError = `Failed to parse ${id} as module:\n${e instanceof Error ? e.message : String(e)}`
    return {imports, reads: [], parseError}
  }

  // Process top-level ESM declarations
  if (isAst(ast)) {
    for (const decl of ast.body as Node[]) {
      // `import type` / `export type ... from` is erased by every TypeScript
      // transform, so nothing is imported. Inline `type` specifiers do not
      // qualify: verbatimModuleSyntax keeps those as a side-effect import.
      if (decl.importKind === 'type' || decl.exportKind === 'type') continue
      if (
        decl.type === 'ImportDeclaration' ||
        decl.type === 'ExportNamedDeclaration' ||
        decl.type === 'ExportAllDeclaration'
      ) {
        if (!decl.source) continue
        if (decl.type === 'ImportDeclaration' && decl.source.value === 'mikro/fs') {
          for (const s of decl.specifiers as Node[]) {
            if (s.type === 'ImportNamespaceSpecifier') namespaces.add(s.local.name)
            if (s.type !== 'ImportSpecifier' || s.importKind === 'type') continue
            const name = s.imported.type === 'Identifier' ? s.imported.name : s.imported.value
            if (FS_READS.has(name)) readers.add(s.local.name)
          }
        }
        imports.push({
          specifier: String(decl.source.value),
          kind: 'static',
          range: [decl.source.start + 1, decl.source.end - 1],
        })
      }
    }
  }

  function addComputed(specifier: unknown) {
    if (typeof specifier !== 'string') return
    const known = imports.some(
      (ref) => ref.kind === 'dynamic' && ref.range === undefined && ref.specifier === specifier,
    )
    if (!known) imports.push({specifier, kind: 'dynamic'})
  }

  async function computePureStaticValue(expr: Node, computeBranches = true) {
    const vars: Record<string, EvaluatedValue> = Object.create(null)
    Object.keys(globalBindings).forEach((name) => {
      vars[name] = {value: globalBindings[name]} as StaticValue
    })
    return evaluate(expr, vars, computeBranches)
  }

  async function processImportArg(expression: Node) {
    if (expression.type === 'ConditionalExpression') {
      await processImportArg(expression.consequent)
      await processImportArg(expression.alternate)
      return
    }
    if (expression.type === 'LogicalExpression') {
      await processImportArg(expression.left)
      await processImportArg(expression.right)
      return
    }

    if (expression.type === 'Literal' && typeof expression.value === 'string') {
      imports.push({
        specifier: expression.value,
        kind: 'dynamic',
        range: [expression.start + 1, expression.end - 1],
      })
      return
    }

    const computed = await computePureStaticValue(expression, true)
    if (!computed) return

    if ('value' in computed) {
      // A value with an unknown part, as in `'./lang/' + code + '.js'`, names no
      // file. Like `import(name)`, it is left to the device.
      if (computed.wildcards !== undefined && computed.wildcards.length > 0) return
      addComputed(computed.value)
    } else if ('ifTrue' in computed) {
      addComputed(computed.ifTrue)
      addComputed(computed.else)
    }
  }

  await asyncWalk(ast as Parameters<typeof asyncWalk>[0], {
    async enter(this: ThisParameterType<AsyncHandler>, _node: unknown, _parent: unknown) {
      const node: Node = _node as Node
      const parent: Node = _parent as Node

      if (!parent) return

      if (node.type === 'ImportExpression') {
        await processImportArg(node.source)
      }
      // Declarations, by scope, so a parameter or inner variable that shadows
      // a const is not taken for it.
      if (node.type === 'ImportDeclaration') {
        for (const s of node.specifiers as Node[]) bind(moduleScope, s.local.name, null)
      }
      if (node.type === 'ClassDeclaration' && node.id) bind(scope, node.id.name, null)
      if (node.type === 'FunctionDeclaration' && node.id) bind(scope, node.id.name, null)
      if (FUNCTIONS.has(node.type) || BLOCK_SCOPES.has(node.type)) {
        scope = {upper: scope, bindings: new Map(), isFunction: FUNCTIONS.has(node.type)}
        if (node.type === 'FunctionExpression' && node.id) bind(scope, node.id.name, null)
        for (const param of node.params ?? []) {
          for (const name of patternNames(param)) bind(scope, name, null)
        }
        for (const name of patternNames(node.param)) bind(scope, name, null)
      }
      if (node.type === 'VariableDeclarator') {
        let target = scope
        if (parent.kind === 'var') while (!target.isFunction) target = target.upper!
        const init = parent.kind === 'const' && node.id.type === 'Identifier' ? node.init : null
        for (const name of patternNames(node.id)) bind(target, name, init ?? null)
      }
      if (node.type === 'CallExpression' && node.arguments.length > 0 && isRead(node.callee)) {
        readCalls.push({call: node, scope})
      }
    },
    async leave(this: ThisParameterType<AsyncHandler>, _node: unknown) {
      const node = _node as Node
      if (FUNCTIONS.has(node.type) || BLOCK_SCOPES.has(node.type)) scope = scope.upper!
    },
  })

  function lookup(from: Scope, name: string) {
    for (let s: Scope | undefined = from; s; s = s.upper) {
      if (s.bindings.has(name)) return s.bindings.get(name)
    }
    return undefined
  }

  function isRead(callee: Node) {
    if (callee.type === 'Identifier') return readers.has(callee.name)
    return (
      callee.type === 'MemberExpression' &&
      !callee.computed &&
      callee.object.type === 'Identifier' &&
      namespaces.has(callee.object.name) &&
      FS_READS.has(callee.property.name)
    )
  }

  // The parts a path is joined from, or undefined when one is not known.
  function pathParts(node: Node, at: Scope, depth = 0): PathPart[] | undefined {
    if (depth > 8) return undefined
    switch (node.type as string) {
      case 'Literal':
        return typeof node.value === 'string' ? [node.value] : undefined
      case 'MemberExpression':
        return isDirname(node) ? [DIRNAME] : undefined
      case 'BinaryExpression': {
        if (node.operator !== '+') return undefined
        const left = pathParts(node.left, at, depth + 1)
        const right = left && pathParts(node.right, at, depth + 1)
        return right && [...left!, ...right]
      }
      case 'TemplateLiteral': {
        const parts: PathPart[] = []
        for (const [i, quasi] of (node.quasis as Node[]).entries()) {
          parts.push(quasi.value.cooked)
          if (i === node.expressions.length) break
          const inner = pathParts(node.expressions[i], at, depth + 1)
          if (inner === undefined) return undefined
          parts.push(...inner)
        }
        return parts
      }
      case 'Identifier': {
        const binding = lookup(at, node.name)
        return binding ? pathParts(binding.init, binding.scope, depth + 1) : undefined
      }
      case 'TSAsExpression':
      case 'TSSatisfiesExpression':
      case 'TSNonNullExpression':
        return pathParts(node.expression, at, depth + 1)
      default:
        return undefined
    }
  }

  const reads: FileRead[] = []
  for (const {call, scope: at} of readCalls) {
    const parts = pathParts(call.arguments[0], at)?.filter((part) => part !== '')
    const read = parts && toRead(parts)
    if (read && !reads.some((r) => r.path === read.path && r.from === read.from)) reads.push(read)
  }

  return {imports, reads}
}

// An absolute path is data on the device, not a file of the app.
function toRead(parts: PathPart[]): FileRead | undefined {
  const [first, ...rest] = parts
  if (rest.includes(DIRNAME)) return undefined
  if (first === DIRNAME) {
    const path = rest.join('')
    return path.length > 1 && path.startsWith('/')
      ? {path: path.slice(1), from: 'module'}
      : undefined
  }
  const path = parts.join('')
  return path === '' || path.startsWith('/') ? undefined : {path, from: 'root'}
}

function isDirname(node: Node) {
  return (
    !node.computed &&
    node.object.type === 'MetaProperty' &&
    node.object.meta.name === 'import' &&
    node.property.type === 'Identifier' &&
    node.property.name === 'dirname'
  )
}

/** The files `code` reads with `mikro/fs` by a path the build can work out.
 *  A file that does not parse reads nothing. */
export async function findFileReads(id: string, code: string): Promise<FileRead[]> {
  return (await analyze(id, code)).reads
}

function isAst(ast: unknown): ast is Ast {
  return typeof ast === 'object' && ast !== null && 'body' in ast
}
