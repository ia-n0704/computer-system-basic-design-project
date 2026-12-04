#pragma once
// User-confirmed wiring, 2026-12-03. Output -> slave clock feedback jumpers.
#define PIN_BCLK     15
#define PIN_BCLK_IN  16
#define PIN_WS       5
#define PIN_WS_IN    6
#define PIN_SD0      2  // A left (L/R=GND), B right (L/R=3V3)
#define PIN_SD1      1  // C left (L/R=GND)
#define PIN_LED      4
#define USE_LED      1
#define NUM_LED      41 // A=0, B=20, C=40; C->A arc has no LEDs
#define LED_PIXEL_TYPE (NEO_GRB + NEO_KHZ800)   // user confirmed WS2812B, 2026-12-03
#define LED_SOLID_WHITE_TEST 0 // direction display resumed after solder repair; 1 holds all pixels white
#define LED_WHITE_LEVEL 8     // modest current while checking the complete strip
// Directions in the C->A gap (no LEDs there, i.e. behind the wearer):
//   0 = nearer end LED (0 or 40) red, as before
//   1 = flip front/back across the left-right axis (mirror = 2*B + 180 - angle) and show it in red
//       with the same mapping and 5-pixel spread as the green front display (default)
//   2 = LED 20 (Mic B) red only
#define REAR_MODE 1
