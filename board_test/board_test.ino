// board_test - plain ESP32-S3 SuperMini sanity test (no mics, no I2S)
// Prints chip info once, then every second: uptime, heap, PSRAM.
// Onboard RGB LED (GPIO48) cycles R -> G -> B -> off.
// Also checks the jumpers GPIO9->10 and GPIO11->12 by toggling 9/11 and reading 10/12.

#define PIN_RGB 48

static void jumperCheck(int out, int in) {
  pinMode(out, OUTPUT); pinMode(in, INPUT_PULLDOWN);
  digitalWrite(out, HIGH); delayMicroseconds(50); int h = digitalRead(in);
  digitalWrite(out, LOW);  delayMicroseconds(50); int l = digitalRead(in);
  pinMode(out, INPUT);
  Serial.printf("  jumper GPIO%d -> GPIO%d : %s (high=%d low=%d)\n", out, in,
                (h == 1 && l == 0) ? "OK" : "FAIL", h, l);
}

static void printInfo() {
  Serial.println("\n===== board_test =====");
  Serial.printf("  chip      %s rev %d, %d cores, %lu MHz\n", ESP.getChipModel(), ESP.getChipRevision(),
                ESP.getChipCores(), (unsigned long)ESP.getCpuFreqMHz());
  Serial.printf("  flash     %lu KB\n", (unsigned long)(ESP.getFlashChipSize() / 1024));
  Serial.printf("  PSRAM     %lu KB (free %lu KB)\n", (unsigned long)(ESP.getPsramSize() / 1024),
                (unsigned long)(ESP.getFreePsram() / 1024));
  Serial.printf("  heap      %lu KB (free %lu KB)\n", (unsigned long)(ESP.getHeapSize() / 1024),
                (unsigned long)(ESP.getFreeHeap() / 1024));
  uint64_t mac = ESP.getEfuseMac();
  Serial.printf("  MAC       %02X:%02X:%02X:%02X:%02X:%02X\n", (uint8_t)mac, (uint8_t)(mac >> 8),
                (uint8_t)(mac >> 16), (uint8_t)(mac >> 24), (uint8_t)(mac >> 32), (uint8_t)(mac >> 40));
  jumperCheck(9, 10);
  jumperCheck(11, 12);
  Serial.println("======================");
}

void setup() {
  Serial.begin(921600);
  delay(1500);
  printInfo();
}

void loop() {
  static int step = 0;
  const uint8_t col[4][3] = { {20, 0, 0}, {0, 20, 0}, {0, 0, 20}, {0, 0, 0} };
  rgbLedWrite(PIN_RGB, col[step][0], col[step][1], col[step][2]);
  const char *name[4] = { "R", "G", "B", "off" };
  Serial.printf("[%5lus] LED %-3s  free heap %lu  free PSRAM %lu\n", (unsigned long)(millis() / 1000),
                name[step], (unsigned long)ESP.getFreeHeap(), (unsigned long)ESP.getFreePsram());
  step = (step + 1) % 4;
  if (millis() / 1000 % 10 == 0) printInfo();   // repeat so a late serial open still sees it
  delay(1000);
}
