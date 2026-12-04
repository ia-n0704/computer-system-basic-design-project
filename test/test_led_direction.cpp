#include <algorithm>
#include <array>
#include <cassert>
#include <cmath>
#include <iostream>
#include <limits>
#include <vector>
#include "../mic3_stream/led_direction.h"
#include "../mic3_stream/direction_hold.h"

using namespace soundcap;

// A latched strip retains bytes beyond a shorter transmitted frame. Keep those
// bytes so format-change tests detect uncleared pixels, not just buffer contents.
struct FakeStrip {
  using Pixel = std::array<uint8_t, 4>;
  std::array<Pixel, 41> pixels{};
  std::array<uint8_t, 164> latched{};
  std::vector<int> frameLengths;
  int channels = 3;
  void clear() { pixels = {}; }
  void setPixelColor(int index, uint8_t r, uint8_t g, uint8_t b, uint8_t w) {
    assert(index >= 0 && index < 41);
    pixels.at(index) = {r, g, b, w};
  }
  void updateType(int count) { assert(count == 3 || count == 4); channels = count; }
  void show() {
    frameLengths.push_back(41 * channels);
    for (int i = 0; i < 41; ++i)
      for (int c = 0; c < channels; ++c) latched.at(i * channels + c) = pixels[i][c];
  }
};

static void expectCentre(const LedFrame &f, int centre, bool red) {
  assert(f.n > 0 && f.n <= 5 && f.red == red);
  int brightest = 0;
  for (int i = 1; i < f.n; ++i) if (f.level[i] > f.level[brightest]) brightest = i;
  assert(f.lit[brightest] == centre && f.level[brightest] == 80);
}

static void geometryAndRendering() {
  float angles[3];
  assert(micAnglesFromTriangle(18, 18, 20.5f, angles));
  assert(angles[0] == 0 && std::fabs(angles[1] - 115.7f) < 0.1f &&
         std::fabs(angles[2] - 231.4f) < 0.1f);
  const float b = angles[1], c = angles[2];
  expectCentre(directionFrame(0, b, c, 1), 0, false);
  expectCentre(directionFrame(b, b, c, 1), 20, false);
  expectCentre(directionFrame(c, b, c, 1), 40, false);
  expectCentre(directionFrame(b + 180, b, c, 1), 20, true);
  expectCentre(directionFrame(295.7f, b, c, 1), 20, true);
  expectCentre(directionFrame(235, b, c, 1), 30, true);
  expectCentre(directionFrame(355, b, c, 1), 10, true);
  assert(directionFrame(0, b, c, 1).n == 3);
  assert(directionFrame(c, b, c, 1).n == 3);
  assert(!directionFrame(std::nextafter(c, 0.0f), b, c, 1).red);
  assert(directionFrame(std::nextafter(c, 360.0f), b, c, 1).red);
  assert(directionFrame(std::nextafter(360.0f, 0.0f), b, c, 1).red);
  const float midpoint = (c + 360) / 2;
  assert(directionFrame(std::nextafter(midpoint, 0.0f), b, c, 0).lit[0] == 40);
  assert(directionFrame(midpoint, b, c, 0).lit[0] == 0);

  FakeStrip strip;
  int frames = 0;
  for (int mode = 0; mode <= 2; ++mode) {
    int previousRearCentre = 41;
    for (int hundredths = 0; hundredths < 36000; ++hundredths) {
      const float angle = hundredths / 100.0f;
      const auto f = directionFrame(angle, b, c, mode);
      assert(f.n >= 1 && f.n <= 5 && f.red == (angle > c));
      if (f.red && mode == 1) {
        assert(f.n == 5 && f.mirror >= 0 && f.mirror <= c);
        assert(f.lit[2] <= previousRearCentre); // mirrored rear path moves C side -> A side
        previousRearCentre = f.lit[2];
      }
      if (f.red && mode == 2) assert(f.n == 1 && f.lit[0] == 20 && f.level[0] == 60);
      if (f.red && mode == 0) assert(f.n == 1 && (f.lit[0] == 0 || f.lit[0] == 40));
      for (auto &pixel : strip.pixels) pixel = {8, 8, 8, 8};
      renderDirection(strip, f);
      int lit = 0;
      for (const auto &pixel : strip.pixels) {
        assert(pixel[2] == 0 && pixel[3] == 0); // never leftover blue/white
        assert(pixel[f.red ? 1 : 0] == 0);     // never mixed red/green
        if (pixel[0] || pixel[1]) ++lit;
      }
      assert(lit == f.n);
      for (int i = 0; i < f.n; ++i) {
        assert(f.lit[i] >= 0 && f.lit[i] < 41);
        assert(f.level[i] == 4 || f.level[i] == 20 || f.level[i] == 60 || f.level[i] == 80);
        if (i) assert(f.lit[i] == f.lit[i - 1] + 1);
      }
      ++frames;
    }
  }
  for (float invalid : {-2.0f, -1.0f, -0.01f, 360.0f, 720.0f, NAN, INFINITY, -INFINITY}) {
    const auto f = directionFrame(invalid, b, c, 1);
    assert(f.n == 0);
    renderDirection(strip, f);
    for (const auto &pixel : strip.pixels) assert(pixel == FakeStrip::Pixel{});
  }
  assert(directionFrame(295, 0, c, 1).n == 0);
  assert(directionFrame(295, b, b, 1).n == 0);
  assert(directionFrame(295, c, b, 1).n == 0);
  assert(directionFrame(295, NAN, c, 1).n == 0);
  assert(directionFrame(295, b, INFINITY, 1).n == 0);
  assert(directionFrame(295, b, 360, 1).n == 0);
  assert(directionFrame(295, b, c, -1).n == 0);
  assert(directionFrame(295, b, c, 3).n == 0);
  assert(directionFrame(350, 10, 20, 1).n == 0); // reflected direction outside populated arc
  assert(!micAnglesFromTriangle(0, 18, 20.5f, angles));
  assert(!micAnglesFromTriangle(1, 1, 2, angles));
  assert(!micAnglesFromTriangle(1, 2, 4, angles));
  assert(!micAnglesFromTriangle(NAN, 18, 20.5f, angles));
  assert(!micAnglesFromTriangle(INFINITY, 18, 20.5f, angles));
  assert(!micAnglesFromTriangle(1e30f, 1e30f, 1e30f, angles));
  assert(micAnglesFromTriangle(18, 18, 18, angles));
  assert(std::fabs(angles[1] - 120) < 0.001f && std::fabs(angles[2] - 240) < 0.001f);
  std::cout << frames << " angle/mode frames passed, plus boundaries and invalid inputs\n";
}

static void formatTransitions() {
  for (int before : {3, 4}) for (int after : {3, 4}) {
    FakeStrip strip;
    strip.channels = before;
    strip.latched.fill(8);
    for (auto &pixel : strip.pixels) pixel = {8, 8, 8, 8};
    resetPixelFormat(strip, after);
    assert(strip.channels == after && strip.frameLengths == (std::vector<int>{41 * before, 41 * after}));
    // In RGB->RGB, only 123 bytes belong to actual pixels. All other transitions
    // clear the full 164 bytes, whichever format was used for the test.
    const int count = 41 * std::max(before, after);
    for (int i = 0; i < count; ++i) assert(strip.latched[i] == 0);
    renderDirection(strip, directionFrame(295.7f, 115.7f, 231.4f, 1));
    assert(strip.pixels[20] == (FakeStrip::Pixel{80, 0, 0, 0}));
  }
}

static ResultState reply(int angle, uint32_t seq, uint32_t ms, uint32_t count) {
  ResultState r;
  r.angle = angle; r.conf = 80; r.seq = seq; r.ms = ms; r.count = count;
  return r;
}

static void holdAndRecovery() {
  DirectionHold hold;
  auto update = [&](const ResultState &r, uint32_t now, bool fault = false, uint32_t minimum = 0) {
    hold.update(r, now, fault, minimum, 1500, 300);
  };
  auto r = reply(295, 10, 1000, 1);
  update(r, 1100);
  assert(hold.angle == 295 && hold.lastHit == 1000);
  update(r, 2499); // repeated frame never extends the hold
  assert(hold.angle == 295);
  update(r, 2500);
  assert(hold.angle == -1);
  update(r, 2501);
  assert(hold.angle == -1); // no resurrection without a new detection

  r = reply(235, 11, 3000, 2); update(r, 3000);
  update(reply(-1, 12, 4000, 3), 4000); // silence preserves only the original expiry
  assert(hold.angle == 235 && hold.lastHit == 3000);
  update(reply(-1, 13, 4500, 4), 4500);
  assert(hold.angle == -1);
  update(reply(355, 14, 5000, 5), 5301); // delayed loop must reject >300ms old direction
  assert(hold.angle == -1);
  update(reply(355, 15, 5500, 6), 5800);
  assert(hold.angle == 355);
  update(reply(-2, 16, 5801, 7), 5801);
  assert(hold.angle == -1);

  r = reply(295, 17, 6000, 8); update(r, 6000);
  update(r, 6001, true);
  assert(hold.angle == -1);
  update(r, 6002);
  assert(hold.angle == -1); // fault recovery cannot reuse the same old result
  r = reply(235, 18, 6100, 9); update(r, 6100);
  update(r, 6101, false, 19); // I2S restarted and recovered between loop ticks
  assert(hold.angle == -1);
  update(reply(235, 18, 6102, 10), 6102, false, 19);
  assert(hold.angle == -1);
  update(reply(235, 19, 6103, 11), 6103, false, 19);
  assert(hold.angle == 235);

  // During a manual test, valid detections and expiry continue advancing; the
  // completion handler renders this state instead of blanking or reviving old red.
  update(reply(115, 20, 6200, 12), 6200);
  assert(hold.angle == 115);
  update(reply(-1, 21, 7000, 13), 7699);
  assert(hold.angle == 115);
  update(reply(-1, 21, 7000, 13), 7700);
  assert(hold.angle == -1);

  hold = {};
  uint32_t count = 1;
  for (int invalid : {-3, 360, 32767}) {
    r = reply(invalid, 1, 100, count++);
    update(r, 100);
    assert(hold.angle == -1);
  }
  r = reply(295, 2, 200, hold.seenCount + 1); r.conf = 24;
  update(r, 200); assert(hold.angle == -1);
  r.count++; r.conf = 101;
  update(r, 200); assert(hold.angle == -1);

  hold = {};
  r = reply(295, UINT32_MAX, UINT32_MAX - 100, UINT32_MAX);
  update(r, UINT32_MAX - 50, false, UINT32_MAX - 1);
  assert(hold.angle == 295);
  r = reply(115, 0, 50, 0); // sequence, millis and published-result count wrap
  update(r, 100, false, 0);
  assert(hold.angle == 115);
  update(r, 1550, false, 0);
  assert(hold.angle == -1);
  std::cout << "format changes, hold expiry, fault recovery and counter wrap passed\n";
}

int main() {
  geometryAndRendering();
  formatTransitions();
  holdAndRecovery();
}
