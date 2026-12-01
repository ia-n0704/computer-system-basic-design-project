// load_test - is the WS (or SCK) line loaded to GND? measured powered, no I2S.
// Drives GPIO9 (SCK) / GPIO11 (WS) HIGH for 1 ms at each drive strength and reads
// the voltage on the jumpered pin (GPIO10 / GPIO12) with the ADC.
// Also: output off + internal pull-up only (~45k) -> any load below ~100k pulls it down.
// Healthy line: ~3300 mV in every row.
#include "driver/gpio.h"

static void testPair(int out, int in, const char *name) {
  Serial.printf("%s  (GPIO%d -> read GPIO%d)\n", name, out, in);
  for (int cap = 0; cap <= 3; cap++) {
    pinMode(out, OUTPUT);
    gpio_set_drive_capability((gpio_num_t)out, (gpio_drive_cap_t)cap);
    digitalWrite(out, HIGH);
    delayMicroseconds(300);
    uint32_t mv = analogReadMilliVolts(in);
    digitalWrite(out, LOW);
    Serial.printf("  drive CAP%d HIGH : %4lu mV\n", cap, (unsigned long)mv);
    delay(20);
  }
  pinMode(out, INPUT_PULLUP);
  delay(5);
  uint32_t mv = analogReadMilliVolts(in);
  pinMode(out, INPUT);
  Serial.printf("  pull-up only    : %4lu mV\n", (unsigned long)mv);
}

void setup() {
  Serial.begin(921600);
  delay(1500);
  analogReadResolution(12);
}

void loop() {
  Serial.println("\n===== load_test =====");
  testPair(9, 10, "SCK");
  testPair(11, 12, "WS ");
  delay(3000);
}
