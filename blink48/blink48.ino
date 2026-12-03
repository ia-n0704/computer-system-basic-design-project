// SuperMini(GPIO48 RGB)용 보드 단독 점검·칩 온도 확인 스케치, 2026-12-03 맨 보드 47~48°C 기준값
// 보드 단독 점검: 온보드 RGB(GPIO48) 깜빡임 + 칩 온도 출력
#include <Adafruit_NeoPixel.h>

#define RGB_PIN 48
Adafruit_NeoPixel px(1, RGB_PIN, NEO_GRB + NEO_KHZ800);

const uint32_t colors[] = { 0x200000, 0x002000, 0x000020 };  // 어둡게 R, G, B
const char* names[] = { "R", "G", "B" };

void setup() {
  Serial.begin(115200);
  delay(1500);
  Serial.println("[blink48] start");
  px.begin();
  px.clear();
  px.show();
}

void loop() {
  static uint8_t i = 0;
  px.setPixelColor(0, colors[i]);
  px.show();
  Serial.printf("[blink48] color %s | chip temp %.1f C | uptime %lu s\n",
                names[i], temperatureRead(), millis() / 1000);
  i = (i + 1) % 3;
  delay(1000);
}
