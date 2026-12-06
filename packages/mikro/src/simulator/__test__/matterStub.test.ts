import {mkdirSync, mkdtempSync, readFileSync, rmSync, writeFileSync} from 'node:fs'
import {tmpdir} from 'node:os'
import {join} from 'node:path'

import {afterAll, beforeAll, describe, expect, it} from 'vitest'

import {DEVICE_APP_DIR} from '../../cli/lib/deviceDirs.ts'
import {createDevRunner} from '../devRunner.ts'

/* The sim's mikro/matter stub accepts and rejects the values the device does. */

const script = `
import {writeFile} from 'mikro/fs'
import {AirQualitySensor, DimmableLight, Fan, matter, OnOffLight, TemperatureSensor, Thermostat, WaterValve} from 'mikro/matter'

const outcome = (r) => (r.ok ? 'ok' : r.error.name + ': ' + r.error.message)
const air = AirQualitySensor().orPanic('air')
const fan = Fan().orPanic('fan')
const light = DimmableLight().orPanic('light')
const valve = WaterValve().orPanic('valve')
const warm = Thermostat({}, {limits: {heating: [18, 25]}}).orPanic('thermostat')

const results = {
  initialAirQuality: String(air.state.airQuality),
  airUnknown: outcome(air.update({airQuality: undefined})),
  airBad: outcome(air.update({airQuality: 'awful'})),
  targetUnknown: outcome(fan.update({targetPercent: undefined})),
  percentUnknown: outcome(fan.update({percent: undefined})),
  percentHigh: outcome(fan.update({percent: 101})),
  mixed: outcome(fan.update({percent: 50, mode: 'turbo'})),
  percentAfterMixed: fan.state.percent,
  levelZero: outcome(light.update({level: 0})),
  levelNaN: outcome(light.update({level: NaN})),
  levelLow: outcome(light.update({level: 0.5})),
  unknownKey: outcome(OnOffLight({toString: true})),
  initialHigh: outcome(TemperatureSensor({temperature: 400})),
  controllerOnly: outcome(valve.update({targetOpen: true})),
  heatDefault: outcome(Thermostat({heatingSetpoint: 30.5})),
  heatLimited: outcome(warm.update({heatingSetpoint: 17})),
  coolDerived: outcome(warm.update({coolingSetpoint: 27})),
  setpointsClamped: [warm.state.heatingSetpoint, warm.state.coolingSetpoint],
  limitsDeadband: outcome(Thermostat({}, {limits: {heating: [5, 25], cooling: [6, 30]}})),
  limitsShape: outcome(Thermostat({}, {limits: {cooling: [20]}})),
}
matter.start()
results.late = outcome(OnOffLight())
writeFile('/result.json', JSON.stringify(results)).orPanic('write results')
`

describe('mikro/matter sim stub', () => {
  let fsRoot: string
  let results: Record<string, unknown>

  beforeAll(() => {
    fsRoot = mkdtempSync(join(tmpdir(), 'mikro-matter-stub-'))
    mkdirSync(join(fsRoot, DEVICE_APP_DIR), {recursive: true})
    const main = join(fsRoot, DEVICE_APP_DIR, 'main.js')
    writeFileSync(main, script)
    const runner = createDevRunner({script: main, fsRoot})
    const stop = runner.start()
    stop()
    runner.runtime.dispose()
    results = JSON.parse(readFileSync(join(fsRoot, 'result.json'), 'utf-8'))
  })

  afterAll(() => {
    rmSync(fsRoot, {recursive: true, force: true})
  })

  it('takes undefined for values that can be unknown', () => {
    expect(results).toMatchObject({
      initialAirQuality: 'undefined',
      airUnknown: 'ok',
      targetUnknown: 'ok',
      percentUnknown: 'InvalidValue: percent must be a number from 0 to 100',
    })
  })

  it('checks thermostat setpoints against the limits', () => {
    expect(results).toMatchObject({
      heatDefault: 'InvalidValue: heatingSetpoint must be from 0 to 30 °C',
      heatLimited: 'InvalidValue: heatingSetpoint must be from 18 to 25 °C',
      coolDerived: 'ok',
      setpointsClamped: [20, 27],
      limitsDeadband: 'InvalidValue: limits must keep cooling at least 2 °C above heating',
      limitsShape: 'InvalidValue: limits.cooling must be [min, max]',
    })
  })

  it('rejects values outside a key’s range', () => {
    expect(results).toMatchObject({
      airBad: expect.stringContaining('InvalidValue: airQuality must be good,'),
      percentHigh: 'InvalidValue: percent must be a number from 0 to 100',
      levelZero: 'InvalidValue: level must be a number from 1 to 100',
      levelNaN: 'InvalidValue: level must be a number from 1 to 100',
      levelLow: 'ok',
      initialHigh: 'InvalidValue: temperature must be a temperature from -273 to 327 °C',
    })
  })

  it('applies nothing from an update with an invalid key', () => {
    expect(results.mixed).toMatch(/^InvalidValue: mode /)
    expect(results.percentAfterMixed).toBe(0)
  })

  it('rejects unknown and controller-only keys, and endpoints after start', () => {
    expect(results).toMatchObject({
      unknownKey: "InvalidValue: OnOffLight has no state 'toString'",
      controllerOnly: 'InvalidValue: targetOpen is set by controllers',
      late: 'AlreadyStarted: OnOffLight() must run before matter.start()',
    })
  })
})
