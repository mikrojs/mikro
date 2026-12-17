import type {BuiltinDefinition} from './types.ts'

export const matterBuiltin: BuiltinDefinition = {
  source: `/* eslint-disable no-console */
// Simulator stub for matter
// Runs inside the mikrojs runtime (QuickJS), not Node.js. Node built-ins are not available.
// There is no Matter stack here: start() succeeds with the SDK's published test
// code and no controller ever connects.
import {Observable} from 'mikro/observable'
import {err, ok} from 'mikro/result'
import type {SimMatter} from 'mikro/sim'
import type {IdentifyRequest} from 'mikro/matter'

type State = Record<string, unknown>
type Kind = 'state' | 'controlled' | 'switch'
// What a key accepts: returns undefined, or what it must be.
type Rule = (value: unknown) => string | undefined
type Keys = Record<string, [initial: unknown, rule: Rule]>

// The device's limit: esp-matter allows 16 endpoints including the root.
const MAX_ENDPOINTS = 15
let started = false
let count = 0
const events = Observable.withEmitters<{type: string}>()

const flag: Rule = (v) => (typeof v === 'boolean' ? undefined : 'must be true or false')

function range(min: number, max: number, why: string): Rule {
  return (v) => (typeof v === 'number' && v >= min && v <= max ? undefined : why)
}

function oneOf(names: string[]): Rule {
  const why = 'must be ' + names.slice(0, -1).join(', ') + ' or ' + names[names.length - 1]
  return (v) => (typeof v === 'string' && names.includes(v) ? undefined : why)
}

// A measured or requested value that can be unknown.
function optional(rule: Rule): Rule {
  return (v) => (v === undefined ? undefined : rule(v))
}

const percent = range(0, 100, 'must be a number from 0 to 100')
const celsius = range(-273.15, 327.67, 'must be a temperature from -273 to 327 °C')

function check(name: string, keys: Keys, changes: State) {
  for (const key of Object.keys(changes)) {
    if (!Object.keys(keys).includes(key)) {
      return err({name: 'InvalidValue' as const, message: name + " has no state '" + key + "'"})
    }
    if (key === 'targetOpen') {
      return err({name: 'InvalidValue' as const, message: 'targetOpen is set by controllers'})
    }
    const why = keys[key]![1](changes[key])
    if (why) return err({name: 'InvalidValue' as const, message: key + ' ' + why})
  }
  return undefined
}

function endpoint(name: string, kind: Kind, keys: Keys) {
  return (initial: State = {}) => {
    if (started) {
      return err({name: 'AlreadyStarted' as const, message: name + '() must run before matter.start()'})
    }
    if (count >= MAX_ENDPOINTS) {
      return err({
        name: 'TooManyEndpoints' as const,
        message: 'a Matter device has at most ' + MAX_ENDPOINTS + ' endpoints',
      })
    }
    const invalid = check(name, keys, initial)
    if (invalid) return invalid
    const id = ++count
    const state: State = {}
    for (const key of Object.keys(keys)) state[key] = keys[key]![0]
    Object.assign(state, initial)
    const identify = Observable.withEmitters<IdentifyRequest>()
    const handle: Record<string, unknown> = {id, onIdentify: identify.observable}
    if (kind === 'switch') {
      const gesture = (label: string) => () => {
        if (!started) {
          return err({
            name: 'NotStarted' as const,
            message: 'a switch press needs matter.start() to have finished',
          })
        }
        console.log('matter: endpoint ' + id + ' ' + label)
        return ok()
      }
      handle.press = gesture('press')
      handle.doublePress = gesture('double press')
      handle.longPress = gesture('long press')
    } else {
      Object.defineProperty(handle, 'state', {get: () => ({...state}), enumerable: true})
      handle.update = (changes: State) => {
        const bad = check(name, keys, changes)
        if (bad) return bad
        Object.assign(state, changes)
        return ok()
      }
      // No controller ever connects, so this never emits.
      if (kind === 'controlled') handle.onChange = Observable.withEmitters<State>().observable
    }
    return ok(handle)
  }
}

const light: Keys = {on: [false, flag]}
const dimmable: Keys = {
  ...light,
  level: [
    100,
    (v) => (typeof v === 'number' && v > 0 && v <= 100 ? undefined : 'must be a number from 1 to 100'),
  ],
}
const colorTemperature: Keys = {
  ...dimmable,
  colorTemperature: [4000, range(16, 1e6, 'must be a color temperature in kelvin')],
}

export const OnOffLight = endpoint('OnOffLight', 'controlled', light) as SimMatter['OnOffLight']
export const DimmableLight = endpoint('DimmableLight', 'controlled', dimmable) as SimMatter['DimmableLight']
export const ColorTemperatureLight = endpoint('ColorTemperatureLight', 'controlled', colorTemperature) as SimMatter['ColorTemperatureLight']
export const ExtendedColorLight = endpoint('ExtendedColorLight', 'controlled', {
  ...colorTemperature,
  hue: [0, range(-1e9, 1e9, 'must be a number of degrees')],
  saturation: [0, percent],
  colorMode: ['temperature', oneOf(['color', 'temperature'])],
}) as SimMatter['ExtendedColorLight']
export const OnOffPlug = endpoint('OnOffPlug', 'controlled', light) as SimMatter['OnOffPlug']
export const DimmablePlug = endpoint('DimmablePlug', 'controlled', dimmable) as SimMatter['DimmablePlug']
export const GenericSwitch = endpoint('GenericSwitch', 'switch', {}) as SimMatter['GenericSwitch']
export const ContactSensor = endpoint('ContactSensor', 'state', {contact: [false, flag]}) as SimMatter['ContactSensor']
export const OccupancySensor = endpoint('OccupancySensor', 'state', {occupied: [false, flag]}) as SimMatter['OccupancySensor']
export const TemperatureSensor = endpoint('TemperatureSensor', 'state', {temperature: [undefined, optional(celsius)]}) as SimMatter['TemperatureSensor']
export const HumiditySensor = endpoint('HumiditySensor', 'state', {humidity: [undefined, optional(percent)]}) as SimMatter['HumiditySensor']
export const PressureSensor = endpoint('PressureSensor', 'state', {
  pressure: [undefined, optional(range(-32767, 32767, 'must be a pressure in hPa'))],
}) as SimMatter['PressureSensor']
export const LightSensor = endpoint('LightSensor', 'state', {
  illuminance: [undefined, optional(range(0, 3.5e6, 'must be a number of lux from 0'))],
}) as SimMatter['LightSensor']
export const FlowSensor = endpoint('FlowSensor', 'state', {
  flow: [undefined, optional(range(0, 6553.4, 'must be a flow in m³/h from 0 to 6553'))],
}) as SimMatter['FlowSensor']
export const AirQualitySensor = endpoint('AirQualitySensor', 'state', {
  airQuality: [
    undefined,
    optional(oneOf(['good', 'fair', 'moderate', 'poor', 'very-poor', 'extremely-poor'])),
  ],
}) as SimMatter['AirQualitySensor']
export const Fan = endpoint('Fan', 'controlled', {
  mode: ['off', oneOf(['off', 'low', 'medium', 'high', 'auto'])],
  percent: [0, percent],
  targetPercent: [0, optional(percent)],
}) as SimMatter['Fan']
export const WindowCovering = endpoint('WindowCovering', 'controlled', {
  position: [undefined, optional(percent)],
  target: [undefined, optional(percent)],
}) as SimMatter['WindowCovering']
export const WaterValve = endpoint('WaterValve', 'controlled', {open: [false, flag], targetOpen: [false, flag]}) as SimMatter['WaterValve']

// Setpoint limits in hundredths of a degree, checked as the device does.
function setpointLimits(limits: unknown) {
  const invalid = (message: string) => err({name: 'InvalidValue' as const, message})
  if (limits !== undefined && (typeof limits !== 'object' || limits === null)) {
    return invalid('limits must be an object')
  }
  const {heating, cooling} = (limits ?? {}) as {heating?: unknown; cooling?: unknown}
  const isRange = (v: unknown): v is number[] =>
    Array.isArray(v) && v.length === 2 && v.every((n) => typeof n === 'number')
  if (heating !== undefined && !isRange(heating)) return invalid('limits.heating must be [min, max]')
  if (cooling !== undefined && !isRange(cooling)) return invalid('limits.cooling must be [min, max]')
  const h = heating ?? cooling?.map((c) => c - 2) ?? [0, 30]
  const c = cooling ?? heating?.map((v) => v + 2) ?? [2, 32]
  const raw = [...h, ...c].map((v) => Math.round(v * 100))
  if (!raw.every((v) => v >= -27315 && v <= 32767)) {
    return invalid('limits must be temperatures from -273 to 327 °C')
  }
  const [hMin, hMax, cMin, cMax] = raw as [number, number, number, number]
  if (hMin > hMax || cMin > cMax) {
    return invalid('limits must each be [min, max] with min no higher than max')
  }
  if (cMin < hMin + 200 || cMax < hMax + 200) {
    return invalid('limits must keep cooling at least 2 °C above heating')
  }
  return ok([hMin, hMax, cMin, cMax] as const)
}

function setpoint(lo: number, hi: number, initial: number): [number, Rule] {
  const why = 'must be from ' + lo / 100 + ' to ' + hi / 100 + ' °C'
  const rule: Rule = (v) => {
    const raw = Math.round((v as number) * 100)
    return celsius(v) ?? (raw < lo || raw > hi ? why : undefined)
  }
  return [Math.min(Math.max(initial * 100, lo), hi) / 100, rule]
}

export const Thermostat = ((initial?: State, options?: {limits?: unknown}) => {
  const limits = setpointLimits(options?.limits)
  if (!limits.ok) return limits
  const [hMin, hMax, cMin, cMax] = limits.value
  return endpoint('Thermostat', 'controlled', {
    temperature: [undefined, optional(celsius)],
    heatingSetpoint: setpoint(hMin, hMax, 20),
    coolingSetpoint: setpoint(cMin, cMax, 26),
    mode: ['off', oneOf(['off', 'heat', 'cool', 'auto'])],
  })(initial)
}) as SimMatter['Thermostat']

export const matter: SimMatter['matter'] = {
  start() {
    if (started) {
      return Promise.resolve(
        err({name: 'AlreadyStarted' as const, message: 'matter.start() was already called'}),
      )
    }
    started = true
    events.next({type: 'server-ready'})
    return Promise.resolve(
      ok({commissioned: false, ble: true, manualCode: '34970112332', qrCode: 'MT:Y.K9042C00KA0648G00'}),
    )
  },
  decommission() {
    if (!started) {
      return Promise.resolve(
        err({name: 'NotStarted' as const, message: 'matter.start() has not finished'}),
      )
    }
    return Promise.resolve(
      err({
        name: 'DecommissionFailed' as const,
        message: 'the simulator has no Matter stack to reset',
      }),
    )
  },
  get commissioned() {
    return false
  },
  onEvent: events.observable,
} as SimMatter['matter']
`,
}
