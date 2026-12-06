import {readFileSync} from 'node:fs'
import * as pathlib from 'node:path'

import {FULL_IMAGE} from '@mikrojs/firmware/boards'
import {describe, expect, it} from 'vitest'
import {parse} from 'yaml'

import {loadBoardsConfig} from '../boardsConfig.ts'

const packageDir = pathlib.join(import.meta.dirname, '..', '..', '..', '..')
const workflowFile = pathlib.join(packageDir, '..', '..', '.github', 'workflows', 'firmware.yml')

type Workflow = {on: {workflow_dispatch: {inputs: Record<string, {options?: string[]}>}}}

// GitHub reads the run form from the YAML, so firmware.yml lists the chips and
// images itself
describe('the Build Firmware run form', () => {
  it("offers the chips and images of mikro's boards.config.ts", async () => {
    const loaded = await loadBoardsConfig(packageDir)
    const boards = loaded?.boards ?? []
    expect(boards.length).toBeGreaterThan(0)
    const chips = new Set(boards.map((b) => b.chip))
    const images = new Set(boards.flatMap((b) => [FULL_IMAGE, ...b.images.map((i) => i.name)]))

    const {inputs} = (parse(readFileSync(workflowFile, 'utf8')) as Workflow).on.workflow_dispatch
    expect(inputs.target?.options?.toSorted()).toEqual(['all', ...chips].toSorted())
    expect(inputs.image?.options?.toSorted()).toEqual(['all', ...images].toSorted())
  })
})
