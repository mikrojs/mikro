import { NeoPixel } from "mikro/neopixel";

import { breathe } from "./patterns/breathe.ts";
import { colorWipe } from "./patterns/color-wipe.ts";
import { comet } from "./patterns/comet.ts";
import { rainbow } from "./patterns/rainbow.ts";
import { sparkle } from "./patterns/sparkle.ts";

const PIN = 8;
const NUM_LEDS = 24;
const BRIGHTNESS = 1;
const PATTERN_DURATION = 8000;

const pixels = NeoPixel(PIN, { count: NUM_LEDS }).orPanic("Failed to set up the LED strip");

const patterns = [rainbow, comet, breathe, sparkle, colorWipe];

while (true) {
  for (const pattern of patterns) {
    (await pattern(pixels, NUM_LEDS, BRIGHTNESS, PATTERN_DURATION)).orPanic(
      `NeoPixel pattern ${pattern.name} failed`,
    );
  }
}
