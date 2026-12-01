// ESP32-S3 SuperMini 보드 테스트
//  1) 시리얼 출력 + 칩/플래시/PSRAM 정보
//  2) 온보드 RGB LED (WS2812, GPIO48) 색 순환
//  3) BOOT 버튼 (GPIO0) 입력 확인
//  4) Wi-Fi 스캔 (주변 AP 목록)
//  5) (선택) 외부 LED 스트립 테스트 - USE_EXT_STRIP 를 1로
//
// 필요한 라이브러리: "Adafruit NeoPixel" (led_test 에서 이미 설치한 것)
//
// Arduino IDE 설정 (Tools 메뉴):
//   Board            : ESP32 Arduino > ESP32S3 Dev Module
//   USB CDC On Boot  : Enabled   <- 이걸 안 켜면 시리얼 모니터에 아무것도 안 나옴
//   Flash Size       : 4MB (32Mb)
//   PSRAM            : QSPI PSRAM  (2MB PSRAM 버전 기준, 없는 보드면 Disabled)
//   Upload Speed     : 921600
// 업로드가 안 되면: BOOT 버튼 누른 채로 RST(또는 USB 재연결) -> BOOT 떼고 업로드

#include <Adafruit_NeoPixel.h>
#include <WiFi.h>

// ---- 온보드 ----
#define ONBOARD_LED_PIN  48     // SuperMini 온보드 WS2812
#define BOOT_BTN_PIN     0      // BOOT 버튼 (누르면 LOW)
#define ONBOARD_BRIGHT   30

// ---- 외부 스트립 (선택) ----
#define USE_EXT_STRIP    0      // 외부 LED 스트립도 테스트하려면 1
#define EXT_LED_PIN      4      // SuperMini 에서 쓸 GPIO (1~13 중 선택 권장)
#define EXT_NUM_LEDS     41
#define EXT_BRIGHT       40

Adafruit_NeoPixel onboard(1, ONBOARD_LED_PIN, NEO_GRB + NEO_KHZ800);
#if USE_EXT_STRIP
Adafruit_NeoPixel strip(EXT_NUM_LEDS, EXT_LED_PIN, NEO_GRB + NEO_KHZ800);
#endif

void printChipInfo() {
  Serial.println("===== ESP32-S3 SuperMini Test =====");
  Serial.printf("Chip model    : %s (rev %d)\n", ESP.getChipModel(), ESP.getChipRevision());
  Serial.printf("CPU cores     : %d @ %lu MHz\n", ESP.getChipCores(), (unsigned long)ESP.getCpuFreqMHz());
  Serial.printf("Flash size    : %lu bytes\n", (unsigned long)ESP.getFlashChipSize());
  Serial.printf("Free heap     : %lu bytes\n", (unsigned long)ESP.getFreeHeap());
  Serial.printf("PSRAM size    : %lu bytes\n", (unsigned long)ESP.getPsramSize());
  Serial.printf("Free PSRAM    : %lu bytes\n", (unsigned long)ESP.getFreePsram());
  Serial.printf("SDK version   : %s\n", ESP.getSdkVersion());
  uint64_t mac = ESP.getEfuseMac();
  Serial.printf("MAC (efuse)   : %02X:%02X:%02X:%02X:%02X:%02X\n",
                (uint8_t)(mac), (uint8_t)(mac >> 8), (uint8_t)(mac >> 16),
                (uint8_t)(mac >> 24), (uint8_t)(mac >> 32), (uint8_t)(mac >> 40));
  Serial.println("===================================");
}

void onboardColor(uint8_t r, uint8_t g, uint8_t b) {
  onboard.setPixelColor(0, onboard.Color(r, g, b));
  onboard.show();
}

void onboardLedTest() {
  Serial.println("[LED] 온보드 RGB: RED -> GREEN -> BLUE -> WHITE");
  onboardColor(255, 0, 0);     delay(500);
  onboardColor(0, 255, 0);     delay(500);
  onboardColor(0, 0, 255);     delay(500);
  onboardColor(255, 255, 255); delay(500);
  onboardColor(0, 0, 0);
}

void wifiScanTest() {
  Serial.println("[WiFi] 스캔 중...");
  onboardColor(0, 0, 80);   // 스캔 중 파란색
  WiFi.mode(WIFI_STA);
  WiFi.disconnect();
  delay(100);
  int n = WiFi.scanNetworks();
  if (n <= 0) {
    Serial.println("[WiFi] AP 없음 (안테나/전원 확인)");
    onboardColor(80, 0, 0);
  } else {
    Serial.printf("[WiFi] %d 개 발견\n", n);
    for (int i = 0; i < n && i < 10; i++) {
      Serial.printf("  %2d) %-32s  RSSI %4d  CH %2d\n",
                    i + 1, WiFi.SSID(i).c_str(), WiFi.RSSI(i), WiFi.channel(i));
    }
    onboardColor(0, 80, 0);
  }
  WiFi.scanDelete();
  delay(500);
  onboardColor(0, 0, 0);
}

#if USE_EXT_STRIP
void extStripTest() {
  Serial.printf("[STRIP] GPIO%d, %d개: R/G/B 채우기 + chase\n", EXT_LED_PIN, EXT_NUM_LEDS);
  uint32_t cols[] = { strip.Color(255, 0, 0), strip.Color(0, 255, 0), strip.Color(0, 0, 255) };
  for (uint32_t c : cols) { strip.fill(c); strip.show(); delay(700); }
  for (int i = 0; i < EXT_NUM_LEDS; i++) {
    strip.clear();
    strip.setPixelColor(i, strip.Color(255, 0, 255));
    strip.show();
    delay(60);
  }
  strip.clear();
  strip.show();
}
#endif

void setup() {
  Serial.begin(115200);
  // USB CDC 는 PC가 포트를 열 때까지 기다려야 첫 출력이 안 잘림 (최대 3초)
  unsigned long t0 = millis();
  while (!Serial && millis() - t0 < 3000) delay(10);

  pinMode(BOOT_BTN_PIN, INPUT_PULLUP);

  onboard.begin();
  onboard.setBrightness(ONBOARD_BRIGHT);
  onboard.clear();
  onboard.show();

#if USE_EXT_STRIP
  strip.begin();
  strip.setBrightness(EXT_BRIGHT);
  strip.clear();
  strip.show();
#endif

  printChipInfo();
  onboardLedTest();
  wifiScanTest();
#if USE_EXT_STRIP
  extStripTest();
#endif

  Serial.println("\n[READY] BOOT 버튼을 눌러보세요 (누르면 LED 노란색 + 시리얼 출력)");
  Serial.println("        5초마다 heartbeat 출력, 버튼 2초 길게 누르면 전체 테스트 재실행");
}

void loop() {
  static bool lastPressed = false;
  static unsigned long pressStart = 0;
  static unsigned long lastBeat = 0;
  static uint16_t hue = 0;

  bool pressed = (digitalRead(BOOT_BTN_PIN) == LOW);

  if (pressed && !lastPressed) {
    pressStart = millis();
    Serial.println("[BTN] BOOT pressed");
  }
  if (!pressed && lastPressed) {
    unsigned long held = millis() - pressStart;
    Serial.printf("[BTN] BOOT released (%lu ms)\n", held);
    if (held >= 2000) {
      Serial.println("[BTN] 길게 누름 -> 테스트 재실행");
      printChipInfo();
      onboardLedTest();
      wifiScanTest();
#if USE_EXT_STRIP
      extStripTest();
#endif
    }
  }
  lastPressed = pressed;

  if (pressed) {
    onboardColor(255, 180, 0);           // 누르는 동안 노란색
  } else {
    // 평소엔 무지개로 천천히 순환 -> 보드가 살아있다는 표시
    onboard.setPixelColor(0, onboard.gamma32(onboard.ColorHSV(hue)));
    onboard.show();
    hue += 128;
  }

  if (millis() - lastBeat >= 5000) {
    lastBeat = millis();
    Serial.printf("[ALIVE] uptime %lu s, free heap %lu\n",
                  millis() / 1000, (unsigned long)ESP.getFreeHeap());
  }

  delay(10);
}
