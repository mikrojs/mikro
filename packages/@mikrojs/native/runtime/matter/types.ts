/* mikro/matter, implemented in C (mik_matter.cpp). Each device type has a
 * factory of the same name that adds an endpoint to the device's Matter node.
 * Create every endpoint before matter.start(). A factory's `initial` state wins
 * over what the device had before its last restart; leave it out to keep that
 * state, which arrives through onChange once matter.start() finishes. */

import type {Observable} from '../observable/types.ts'
import type {Result} from '../result/types.ts'

export type MatterError =
  /** A factory or start() ran after the stack started, possibly in an earlier
   *  runtime of the same boot (`mikro test` runs each file in a fresh runtime). */
  | {name: 'AlreadyStarted'; message: string}
  /** A switch press or decommission() before matter.start() has finished. */
  | {name: 'NotStarted'; message: string}
  | {name: 'TooManyEndpoints'; message: string}
  /** The endpoint could not be added, e.g. out of memory. */
  | {name: 'CreateFailed'; message: string}
  | {name: 'InvalidValue'; message: string}
  /** The stack did not start, or an unpaired device has no readable pairing code.
   *  Call decommission() to generate a new code, or run `mikro matter provision`
   *  to rewrite a provisioned code. */
  | {name: 'StartFailed'; message: string}
  | {name: 'UpdateFailed'; message: string}
  | {name: 'DecommissionFailed'; message: string}

export type MatterEventType =
  | 'commissioning-complete'
  | 'session-established'
  | 'connectivity-established'
  | 'connectivity-lost'
  | 'ip-address-changed'
  | 'dnssd-initialized'
  | 'server-ready'
  | 'fail-safe-expired'
  | 'fabric-removed'
  | 'ble-connected'
  | 'ble-disconnected'
  | 'ble-advertising-changed'
  | 'ble-deinitialized'

export interface MatterEvent {
  type: MatterEventType
}

export interface MatterInfo {
  /** Whether the device belongs to at least one home. */
  commissioned: boolean
  /** Whether a controller can pair over BLE with this code. When false, the device pairs
   *  only over the network, once it is on WiFi. */
  ble: boolean
  /** 11-digit pairing code to type into a controller app. Unique to this device. */
  manualCode: string
  /** Pairing QR payload ("MT:..."). Encode it as a QR image to show it on a display. */
  qrCode: string
}

export interface Matter {
  /**
   * Starts the Matter stack with the endpoints created so far. An uncommissioned
   * device becomes pairable with the code in the result. The stack runs until the
   * device restarts.
   */
  start(): Promise<Result<MatterInfo, MatterError>>
  /**
   * Removes the device from every home, forgets the WiFi credentials a controller
   * delivered, creates a new pairing code (or keeps the code from
   * `mikro matter provision`) and restarts the device, so the promise resolves
   * only with an error. The app keeps running until the restart. The Matter
   * specification calls this a factory reset; app files, env and kv data are kept.
   */
  decommission(): Promise<Result<never, MatterError>>
  /** Whether the device belongs to at least one home. */
  readonly commissioned: boolean
  /** Stack lifecycle events: commissioning progress, connectivity, BLE state. */
  readonly onEvent: Observable<MatterEvent>
}

export declare const matter: Matter

/* ── Endpoints ─────────────────────────────────────────────────────── */

/** A canned indication a controller can ask for by name. */
export type IdentifyEffect = 'blink' | 'breathe' | 'okay' | 'channel-change'

export interface IdentifyRequest {
  /** true when the device should make itself noticeable (blink a light, beep),
   *  false when it should stop. */
  on: boolean
  /** The effect a controller asked for, if it asked for one. An effect is
   *  one-shot: it arrives with `on` true and no stop follows, so the device
   *  shows it briefly and returns to its normal state on its own. */
  effect?: IdentifyEffect
}

/**
 * @public
 */
export interface MatterEndpoint {
  /** Endpoint number, assigned in creation order from 1. Controllers identify
   *  endpoints by number, so keep the creation order stable on a paired device. */
  readonly id: number
  /** Requests to point the user at this endpoint, so they can tell it apart
   *  from the other accessories in the room. */
  readonly onIdentify: Observable<IdentifyRequest>
}

/**
 * An endpoint with attributes the device reports.
 * @public
 */
export interface MatterStateEndpoint<State> extends MatterEndpoint {
  /** Current attribute values. */
  readonly state: Readonly<State>
  /** Changes attributes from the device side and reports them to controllers.
   *  Omitted keys keep their value; a measured value set to undefined reads as unknown.
   *  Before start() has finished, the values are kept and sent after it, and the
   *  console reports one the stack then rejects. */
  update(state: Partial<State>): Result<void, MatterError>
}

/**
 * An endpoint whose attributes controllers can change.
 * @public
 */
export interface MatterControlledEndpoint<State> extends MatterStateEndpoint<State> {
  /** Changes made by a controller, or by the stack itself (each step of a fade).
   *  Changes within one event loop pass arrive as one value. update() calls do
   *  not emit here. */
  readonly onChange: Observable<Readonly<State>>
}

/* ── Lights and plugs ──────────────────────────────────────────────── */

export interface OnOffState {
  on: boolean
}

export interface DimmableState extends OnOffState {
  /** Percent, 1 to 100: brightness on a light, output on a plug. May be fractional. */
  level: number
}

export interface ColorTemperatureState extends DimmableState {
  /** White color temperature in kelvin, e.g. 2700 (warm) to 6500 (cool). */
  colorTemperature: number
}

export interface ExtendedColorState extends ColorTemperatureState {
  /** Hue in degrees, 0 to 360. */
  hue: number
  /** Saturation in percent, 0 to 100. */
  saturation: number
  /** What the controller last set: a white temperature or a color. A color a
   *  controller sends as CIE xy arrives converted to hue and saturation. */
  colorMode: 'temperature' | 'color'
}

/**
 * @public
 */
export interface OnOffLight extends MatterControlledEndpoint<OnOffState> {}

/**
 * @public
 */
export interface DimmableLight extends MatterControlledEndpoint<DimmableState> {}

/**
 * @public
 */
export interface ColorTemperatureLight extends MatterControlledEndpoint<ColorTemperatureState> {}

/**
 * @public
 */
export interface ExtendedColorLight extends MatterControlledEndpoint<ExtendedColorState> {}

/**
 * A switchable outlet. Same attributes as a light; controllers show it as a plug.
 * @public
 */
export interface OnOffPlug extends MatterControlledEndpoint<OnOffState> {}

/**
 * @public
 */
export interface DimmablePlug extends MatterControlledEndpoint<DimmableState> {}

/**
 * Adds a light that switches on and off.
 * @public
 */
export declare function OnOffLight(initial?: Partial<OnOffState>): Result<OnOffLight, MatterError>

/**
 * Adds a light with adjustable brightness.
 * @public
 */
export declare function DimmableLight(
  initial?: Partial<DimmableState>,
): Result<DimmableLight, MatterError>

/**
 * Adds a tunable white light.
 * @public
 */
export declare function ColorTemperatureLight(
  initial?: Partial<ColorTemperatureState>,
): Result<ColorTemperatureLight, MatterError>

/**
 * Adds a full color light that can also show tunable white.
 * @public
 */
export declare function ExtendedColorLight(
  initial?: Partial<ExtendedColorState>,
): Result<ExtendedColorLight, MatterError>

/**
 * Adds a switchable outlet.
 * @public
 */
export declare function OnOffPlug(initial?: Partial<OnOffState>): Result<OnOffPlug, MatterError>

/**
 * Adds a dimmable outlet.
 * @public
 */
export declare function DimmablePlug(
  initial?: Partial<DimmableState>,
): Result<DimmablePlug, MatterError>

/* ── Switch ────────────────────────────────────────────────────────── */

/**
 * A stateless button. The app detects the gesture and reports it.
 * @public
 */
export interface GenericSwitch extends MatterEndpoint {
  /** Reports a single short press. */
  press(): Result<void, MatterError>
  /** Reports two presses in quick succession. */
  doublePress(): Result<void, MatterError>
  /** Reports a press held past the long-press time, then released. */
  longPress(): Result<void, MatterError>
}

/**
 * Adds a button that controllers can use to trigger automations.
 * @public
 */
export declare function GenericSwitch(): Result<GenericSwitch, MatterError>

/* ── Sensors ───────────────────────────────────────────────────────── */

export interface TemperatureSensorState {
  /** Degrees Celsius. */
  temperature: number | undefined
}

export interface HumiditySensorState {
  /** Relative humidity in percent. */
  humidity: number | undefined
}

export interface PressureSensorState {
  /** Hectopascals. */
  pressure: number | undefined
}

export interface LightSensorState {
  /** Lux. */
  illuminance: number | undefined
}

export interface FlowSensorState {
  /** Cubic meters per hour. */
  flow: number | undefined
}

export interface ContactSensorState {
  /** true when closed (in contact), e.g. a door reed switch with the door shut. */
  contact: boolean
}

export interface OccupancySensorState {
  occupied: boolean
}

export type AirQuality = 'good' | 'fair' | 'moderate' | 'poor' | 'very-poor' | 'extremely-poor'

export interface AirQualitySensorState {
  airQuality: AirQuality | undefined
}

/**
 * @public
 */
export interface TemperatureSensor extends MatterStateEndpoint<TemperatureSensorState> {}

/**
 * @public
 */
export interface HumiditySensor extends MatterStateEndpoint<HumiditySensorState> {}

/**
 * @public
 */
export interface PressureSensor extends MatterStateEndpoint<PressureSensorState> {}

/**
 * @public
 */
export interface LightSensor extends MatterStateEndpoint<LightSensorState> {}

/**
 * @public
 */
export interface FlowSensor extends MatterStateEndpoint<FlowSensorState> {}

/**
 * @public
 */
export interface ContactSensor extends MatterStateEndpoint<ContactSensorState> {}

/**
 * @public
 */
export interface OccupancySensor extends MatterStateEndpoint<OccupancySensorState> {}

/**
 * @public
 */
export interface AirQualitySensor extends MatterStateEndpoint<AirQualitySensorState> {}

/**
 * @public
 */
export declare function TemperatureSensor(
  initial?: Partial<TemperatureSensorState>,
): Result<TemperatureSensor, MatterError>

/**
 * @public
 */
export declare function HumiditySensor(
  initial?: Partial<HumiditySensorState>,
): Result<HumiditySensor, MatterError>

/**
 * @public
 */
export declare function PressureSensor(
  initial?: Partial<PressureSensorState>,
): Result<PressureSensor, MatterError>

/**
 * @public
 */
export declare function LightSensor(
  initial?: Partial<LightSensorState>,
): Result<LightSensor, MatterError>

/**
 * @public
 */
export declare function FlowSensor(
  initial?: Partial<FlowSensorState>,
): Result<FlowSensor, MatterError>

/**
 * @public
 */
export declare function ContactSensor(
  initial?: Partial<ContactSensorState>,
): Result<ContactSensor, MatterError>

/**
 * @public
 */
export declare function OccupancySensor(
  initial?: Partial<OccupancySensorState>,
): Result<OccupancySensor, MatterError>

/**
 * @public
 */
export declare function AirQualitySensor(
  initial?: Partial<AirQualitySensorState>,
): Result<AirQualitySensor, MatterError>

/* ── Fan, window covering, valve ───────────────────────────────────── */

export type FanMode = 'off' | 'low' | 'medium' | 'high' | 'auto'

export interface FanState {
  mode: FanMode
  /** Current speed in percent, 0 to 100. The device reports it with update({percent}). */
  percent: number
  /** Speed a controller asked for, in percent; undefined in auto mode, where the
   *  device picks the speed. Drive the fan toward it and report progress with
   *  update({percent}). */
  targetPercent: number | undefined
}

export interface WindowCoveringState {
  /** Current position in percent open: 0 is closed, 100 fully open. */
  position: number | undefined
  /** Position a controller asked for, in percent open. Drive the motor toward
   *  it and report progress with update({position}). */
  target: number | undefined
}

export interface WaterValveState {
  /** Whether the valve is open now. */
  open: boolean
  /** Whether a controller wants it open. Drive the valve and report the result
   *  with update({open}). A timed open closes by itself: targetOpen turns false.
   *  Only controllers set it; update() rejects it. */
  targetOpen: boolean
}

/**
 * @public
 */
export interface Fan extends MatterControlledEndpoint<FanState> {}

/**
 * @public
 */
export interface WindowCovering extends MatterControlledEndpoint<WindowCoveringState> {}

/**
 * @public
 */
export interface WaterValve extends MatterControlledEndpoint<WaterValveState> {}

/**
 * @public
 */
export declare function Fan(initial?: Partial<FanState>): Result<Fan, MatterError>

/**
 * Adds a motorized blind, shade or curtain.
 * @public
 */
export declare function WindowCovering(
  initial?: Partial<WindowCoveringState>,
): Result<WindowCovering, MatterError>

/**
 * @public
 */
export declare function WaterValve(
  initial?: Partial<WaterValveState>,
): Result<WaterValve, MatterError>

/* ── Thermostat ────────────────────────────────────────────────────── */

export type ThermostatMode = 'off' | 'heat' | 'cool' | 'auto'

export interface ThermostatState {
  /** Measured room temperature in degrees Celsius. Only the device sets it. */
  temperature: number | undefined
  /** Degrees Celsius, within `limits.heating` (default 0 to 30). */
  heatingSetpoint: number
  /** Degrees Celsius, within `limits.cooling` (default 2 to 32). */
  coolingSetpoint: number
  mode: ThermostatMode
}

/**
 * Setpoint ranges in degrees Celsius. Cooling must stay at least 2 °C above
 * heating at both ends. A range left out sits 2 °C from the other.
 * @public
 */
export interface ThermostatLimits {
  /** Default 0 to 30. */
  heating?: [min: number, max: number]
  /** Default 2 to 32. */
  cooling?: [min: number, max: number]
}

/**
 * @public
 */
export interface ThermostatOptions {
  /** Controllers cannot set a setpoint outside these, and `update()` rejects one. */
  limits?: ThermostatLimits
}

/**
 * @public
 */
export interface Thermostat extends MatterControlledEndpoint<ThermostatState> {}

/**
 * @public
 */
export declare function Thermostat(
  initial?: Partial<ThermostatState>,
  options?: ThermostatOptions,
): Result<Thermostat, MatterError>
