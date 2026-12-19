import {DigitalIn} from 'mikro/gpio'
import {rtcStorage} from 'mikro/kv/rtc'
import {number, optional} from 'mikro/schema'
import {canWakeFromExt1, deepSleep, lightSleep, sleep} from 'mikro/sleep'
import {board, getWakeupCause, resetReason, uptime} from 'mikro/sys'

// Cycle 1 checks the timer wakes, cycle 2 the GPIO wakes. Each cycle runs a
// light sleep, a second light sleep and a deep sleep, and says what to do and
// what to expect. USB drops during every sleep; `mikro dev` reconnects.

// A deep-sleep wake pin must be RTC-capable on ESP32; GPIO 0 is on every chip
// with ext1. Any GPIO works on the RP2350.
const BUTTON = board.chip === 'rp2350' ? 15 : 0
// The pin steps end on their own after this, if the GPIO never goes low.
const PIN_TIMEOUT_MS = 30_000

const cycles = rtcStorage.createValue('sleeps', {schema: optional(number())})
const sleptAt = rtcStorage.createValue('sleptAt', {schema: optional(number())})
const n = cycles.update((v) => (v ?? 0) + 1).orPanic('rtc update failed') ?? 1

if (n > 1) {
  const pinCycle = n === 3
  console.log(`\nWoke from the deep sleep in cycle ${n - 1}, step 3:`)
  console.log(`  Started after: ${resetReason} (expect deep-sleep)`)
  console.log(`  Woken by: ${getWakeupCause()} (expect ${pinCycle ? 'ext1' : 'timer'})`)
  const at = sleptAt.get()
  if (at !== undefined) {
    const {rtc, boot} = uptime()
    const expected = pinCycle ? `until you connected GPIO ${BUTTON}` : 'about 5000 ms'
    console.log(`  Slept: ${Math.round(rtc - boot - at)} ms (expect ${expected})`)
  }
}

if (n > 2) {
  cycles.delete().orPanic('rtc delete failed')
  // delete() fails on a missing key, and an interrupted run may not have set it.
  if (sleptAt.get() !== undefined) sleptAt.delete().orPanic('rtc delete failed')
  console.log(`\nDisconnect GPIO ${BUTTON} from GND. Sleep test done; run it again to repeat.`)
} else {
  const pinCycle = n === 2
  const button = DigitalIn(BUTTON, {pull: 'up'}).orPanic('button pin')
  await waitForRelease()
  if (pinCycle) {
    console.log(`\n── Cycle 2 of 2: GPIO ${BUTTON} wakes ──`)
  } else {
    console.log(`\n── Cycle 1 of 2: timer wakes ──`)
    console.log(`Keep GPIO ${BUTTON} disconnected for this whole cycle.`)
  }

  console.log(`Step 1: light sleep for 2 s. The console disconnects and reconnects.`)
  await sleep(2000)
  let before = uptime().boot
  lightSleep(2000)
  await sleep(1500) // for the console to reconnect
  let took = Math.round(uptime().boot - before - 1500)
  console.log(`  Woken by: ${getWakeupCause()} after ${took} ms (expect timer, about 2000 ms)`)

  if (pinCycle) {
    console.log(
      `Step 2: light sleep until GPIO ${BUTTON} goes low. Connect GPIO ${BUTTON} to GND now.`,
    )
    await sleep(2000)
    lightSleep({gpio: BUTTON, level: 'low', timer: PIN_TIMEOUT_MS})
    await sleep(1500)
    console.log(`  Woken by: ${getWakeupCause()} (expect gpio)`)
  } else {
    console.log(`Step 2: light sleep for 10 s.`)
    await sleep(2000)
    before = uptime().boot
    lightSleep({gpio: BUTTON, level: 'low', timer: 10_000})
    await sleep(1500)
    took = Math.round(uptime().boot - before - 1500)
    console.log(`  Woken by: ${getWakeupCause()} after ${took} ms (expect timer, about 10000 ms)`)
  }
  await waitForRelease()
  button.end()

  if (pinCycle && !canWakeFromExt1()) {
    // The ESP32-C3 has no ext1: the test ends here, without a deep sleep.
    console.log(`Step 3: skipped; ${board.chip} cannot wake from deep sleep on a GPIO.`)
    cycles.delete().orPanic('rtc delete failed')
    if (sleptAt.get() !== undefined) sleptAt.delete().orPanic('rtc delete failed')
    console.log(`\nSleep test done; run it again to repeat.`)
  } else {
    if (pinCycle) {
      console.log(`Step 3: deep sleep until GPIO ${BUTTON} goes low.`)
      console.log(
        `  When the console disconnects, connect GPIO ${BUTTON} to GND. The board restarts.`,
      )
    } else {
      console.log(`Step 3: deep sleep for 5 s. The board restarts when it wakes.`)
    }
    await sleep(2000)
    sleptAt.set(uptime().rtc).orPanic('rtc update failed')
    const wake = pinCycle
      ? {timer: PIN_TIMEOUT_MS, ext1: {gpios: [BUTTON], mode: 'any-low' as const}}
      : {timer: 5000}
    deepSleep(wake)
  }

  // A pin still on GND would end the next sleep at once.
  async function waitForRelease() {
    if (button.read() === 1) return
    console.log(`Disconnect GPIO ${BUTTON} from GND to continue.`)
    while (button.read() === 0) await sleep(100)
  }
}
