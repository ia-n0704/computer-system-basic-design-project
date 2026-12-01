// ESP32 + 주소지정 LED (WS2812B / NeoPixel 계열) 테스트
// 배선:  LED GND  -> ESP32 GND
//        LED 3V3  -> ESP32 3V3
//        LED DATA -> ESP32 GPIO (아래 LED_PIN)
//
// 필요한 라이브러리: Arduino IDE > 라이브러리 매니저 > "Adafruit NeoPixel" 설치
// 보드: Tools > Board > ESP32 Arduino > ESP32S3 Dev Module (SuperMini)
//       USB CDC On Boot: Enabled, Flash 4MB, PSRAM: QSPI PSRAM

#include <Adafruit_NeoPixel.h>

#define LED_PIN     1       // ESP32-S3 SuperMini GPIO1 (DATA 연결한 GPIO 번호)
#define NUM_LEDS    41            // LED 개수로 바꾸세요
#define BRIGHTNESS  40    // 0~255. 3V3 전원이니 낮게 유지

Adafruit_NeoPixel strip(NUM_LEDS, LED_PIN, NEO_GRB + NEO_KHZ800);

void colorWipe(uint32_t color, int wait) {
  for (int i = 0; i < NUM_LEDS; i++) {
    strip.setPixelColor(i, color);
    strip.show();
    delay(wait);
  }
}

void fillAll(uint32_t color, int holdMs) {
  strip.fill(color);
  strip.show();
  delay(holdMs);
}

void rainbow(int wait) {
  for (long hue = 0; hue < 5 * 65536; hue += 256) {
    for (int i = 0; i < NUM_LEDS; i++) {
      int pixelHue = hue + (i * 65536L / NUM_LEDS);
      strip.setPixelColor(i, strip.gamma32(strip.ColorHSV(pixelHue)));
    }
    strip.show();
    delay(wait);
  }
}

void chase(uint32_t color, int wait) {
  for (int i = 0; i < NUM_LEDS; i++) {
    strip.clear();
    strip.setPixelColor(i, color);
    strip.show();
    delay(wait);
  }
}

void setup() {
  Serial.begin(115200);
  strip.begin();
  strip.setBrightness(BRIGHTNESS);
  strip.clear();
  strip.show();
  Serial.println("LED test start");
}

void loop() {
  Serial.println("1) RED / GREEN / BLUE / WHITE");
  fillAll(strip.Color(255, 0, 0), 1000);
  fillAll(strip.Color(0, 255, 0), 1000);
  fillAll(strip.Color(0, 0, 255), 1000);
  fillAll(strip.Color(255, 255, 255), 1000);

  Serial.println("2) Color wipe");
  colorWipe(strip.Color(255, 100, 0), 80);
  colorWipe(strip.Color(0, 150, 255), 80);

  Serial.println("3) Chase (하나씩 이동 - 개수/순서 확인용)");
  chase(strip.Color(255, 0, 255), 150);

  Serial.println("4) Rainbow");
  rainbow(10);

  strip.clear();
  strip.show();
  delay(500);
}
