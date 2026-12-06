import {expect, it} from 'vitest'

import analyze from '../src/analyze.ts'

it('reports every import with its kind and the range of its specifier', async () => {
  const code = [
    '#!/usr/bin/env mikro',
    "import a from 'a'",
    "export * from './b.js'",
    "export {c} from 'c'",
    "import type {T} from './types.js'",
    "const d = await import('d')",
    "const e = await import(flag ? 'e1' : 'e2')",
    "const h = await import(override || 'h')",
    "const f = await import('./f/' + 'g.js')",
    'const unknown = await import(name)',
    "const partlyKnown = await import('./lang/' + code + '.js')",
    'const template = await import(`./lang/${code}.js`)',
  ].join('\n')

  const {imports, parseError} = await analyze('/app/input.ts', code)

  expect(parseError).toBeUndefined()
  expect(imports.map(({specifier, kind}) => [specifier, kind])).toEqual([
    ['a', 'static'],
    ['./b.js', 'static'],
    ['c', 'static'],
    ['d', 'dynamic'],
    ['e1', 'dynamic'],
    ['e2', 'dynamic'],
    ['h', 'dynamic'],
    ['./f/g.js', 'dynamic'],
  ])
  const text = ({range}: (typeof imports)[number]) => range && code.slice(range[0], range[1])
  expect(imports.map(text)).toEqual([
    'a',
    './b.js',
    'c',
    'd',
    'e1',
    'e2',
    'h',
    undefined,
  ])
})

it('returns the parse error', async () => {
  const {imports, parseError} = await analyze('/app/input.js', 'import {')
  expect(imports).toEqual([])
  expect(parseError).toMatch(/^Failed to parse \/app\/input\.js as module:/)
})

it('reports the files read with mikro/fs by a path it can work out', async () => {
  const code = [
    "import {readFile, readStream as stream} from 'mikro/fs'",
    "import * as fs from 'mikro/fs'",
    "const logo = import.meta.dirname + '/logo.pbm'",
    "const dir = 'app/data'",
    "readFile('app/static/index.html')",
    'readFile(logo)',
    'stream(`${import.meta.dirname}/font.bin`)',
    "fs.readFile(dir + '/table.bin')",
    "readFile('/settings.json')",
    'readFile(`${import.meta.dirname}/static/${name}`)',
    'readFile(path)',
    "readFile('app/static/index.html')",
    "writeFile('app/out.txt', '')",
  ].join('\n')

  const {reads} = await analyze('/app/input.ts', code)

  expect(reads).toEqual([
    {path: 'app/static/index.html', from: 'root'},
    {path: 'logo.pbm', from: 'module'},
    {path: 'font.bin', from: 'module'},
    {path: 'app/data/table.bin', from: 'root'},
  ])
})

it('reports no reads for a readFile that is not from mikro/fs', async () => {
  const code = "import {readFile} from 'node:fs'\nreadFile('a.txt')\n"
  const {reads} = await analyze('/app/input.ts', code)
  expect(reads).toEqual([])
})

it('does not take a binding that shadows a const for the const', async () => {
  const code = [
    "import {readFile} from 'mikro/fs'",
    "const name = 'logo'",
    "const p = 'app/a'",
    "function show(name) { return readFile('app/static/' + name + '.pbm') }",
    "function data() { let p = '/data'; return readFile(p + '/x.txt') }",
    "for (const name of ['a']) readFile('app/' + name)",
    "function inner() { const name = 'icon'; return readFile('app/static/' + name + '.pbm') }",
    "readFile('app/static/' + name + '.pbm')",
  ].join('\n')

  const {reads} = await analyze('/app/input.ts', code)

  expect(reads).toEqual([
    {path: 'app/static/icon.pbm', from: 'root'},
    {path: 'app/static/logo.pbm', from: 'root'},
  ])
})
