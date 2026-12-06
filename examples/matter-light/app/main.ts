import {DimmableLight, matter} from 'mikro/matter'
import {Pwm} from 'mikro/pwm'
import {wifi} from 'mikro/wifi'

// GPIO driving the light. Change to match your board.
const PIN = 15

// Built-in LEDs on many dev boards are active-low (lit when the pin is
// LOW). Flip this if your light is wired the other way.
const ACTIVE_LOW = true

// How long a change of brightness takes, so the light glides instead of jumping.
const FADE_MS = 250

// Duty cycle for a brightness of 0 (off) to 1 (full). The eye is more sensitive
// to changes in dim light, so squaring makes equal steps look equal.
function duty(brightness: number) {
  const linear = brightness * brightness
  return ACTIVE_LOW ? 1 - linear : linear
}

const led = Pwm(PIN, {freq: 1000, duty: duty(0)}).orPanic('Failed to configure light pin')

// Set while the light is blinking to identify itself, which owns the LED until
// the controller stops it.
let blink: number | undefined

function setBrightness(value: number) {
  const result = led.duty(duty(value))
  if (!result.ok) console.error('Failed to set brightness:', result.error)
}

// The brightness the light is heading for, and whether a fade is running.
let target = 0
let fading = false

// One fade at a time: a second one would block until the first ends. Dragging a
// slider in a controller sends a stream of levels, so fade until the latest.
async function fadeTo(value: number) {
  target = value
  if (fading) return
  fading = true
  let reached: number
  do {
    reached = target
    const result = await led.fade(duty(reached), FADE_MS)
    if (!result.ok) console.error('Failed to fade:', result.error)
  } while (reached !== target && blink === undefined)
  fading = false
}

function apply(on: boolean, level: number) {
  // Matter keeps brightness and on/off apart: level holds its value while the
  // light is off, so a controller can switch it back on at the same brightness.
  if (blink === undefined) void fadeTo(on ? level / 100 : 0)
}

// No initial state: the stack brings back what the light was before the last
// restart and reports it through onChange once matter.start() finishes. Pass
// e.g. DimmableLight({on: false}) for a light that always starts off.
const light = DimmableLight().orPanic('Failed to add Matter light')
light.onChange.subscribe(({on, level}) => {
  // Matter's level is 1–254, so the percent it maps to is usually fractional.
  console.log('light set to', on ? `${Math.round(level)}%` : 'off')
  apply(on, level)
})

function startBlink() {
  let lit = false
  blink = setInterval(() => {
    lit = !lit
    setBrightness(lit ? 1 : 0)
  }, 400)
}

function stopBlink() {
  if (blink === undefined) return
  clearInterval(blink)
  blink = undefined
  apply(light.state.on, light.state.level)
}

// A controller sends Identify to tell this accessory apart from the others in
// the room. A plain identify runs until it stops; an effect is one-shot, so
// give it a short show and end it here.
light.onIdentify.subscribe(({on, effect}) => {
  console.log('identify', on ? (effect ?? 'on') : 'off')
  stopBlink()
  if (!on) return
  startBlink()
  if (effect) setTimeout(stopBlink, 2000)
})

apply(light.state.on, light.state.level)

// Log stack lifecycle (commissioning progress, connectivity, BLE state).
// On a factory-fresh device the sequence shows the BLE flow end to end:
// ble-connected → session-established → connectivity-established (the
// controller just delivered WiFi credentials) → commissioning-complete.
matter.onEvent.subscribe((event) => {
  console.log('matter:', event.type)
  if (event.type === 'connectivity-established') {
    console.log('wifi %s, ip %s', wifi.status(), wifi.ip() ?? '(no ip)')
  }
})

// The controller delivers WiFi credentials during BLE pairing. With WIFI_SSID in
// .env the app joins WiFi first instead, and the device pairs over the network
// with BLE switched off.
const {WIFI_SSID, WIFI_PASSPHRASE} = import.meta.env
if (WIFI_SSID) {
  const joined = await wifi.connect({ssid: WIFI_SSID, passphrase: WIFI_PASSPHRASE ?? ''})
  joined.orPanic('WiFi connect failed')
}
const started = await matter.start()
if (!started.ok) {
  console.error('Matter start failed:', started.error)
} else if (!started.value.commissioned) {
  console.log('Pair with code %s', started.value.manualCode)
}
