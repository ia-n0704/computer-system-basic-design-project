#include <cassert>
#include "../mic3_stream/result_guard.h"

int main() {
  using namespace soundcap;
  assert(resultFresh(99, 100, 0, false, 0, 37));
  assert(!resultFresh(101, 100, 0, false, 0, 37)); // response claims future audio
  assert(!resultFresh(62, 100, 0, false, 0, 37));  // stale response
  assert(!resultFresh(90, 100, 95, false, 0, 37)); // previous I2S epoch
  assert(!resultFresh(99, 100, 0, true, 99, 37));  // duplicate
  assert(!resultFresh(98, 100, 0, true, 99, 37));  // reordered
  assert(resultFresh(0, 2, UINT32_MAX - 5, true, UINT32_MAX, 37));
  assert(resultFresh(UINT32_MAX, 2, UINT32_MAX - 5, false, 0, 37));
  assert(!resultFresh(UINT32_MAX - 100, 2, UINT32_MAX - 105, false, 0, 37));
  assert(resultValueValid(0, 25) && resultValueValid(359, 100));
  assert(resultValueValid(-1, 0) && resultValueValid(-2, 0));
  assert(!resultValueValid(360, 50) && !resultValueValid(-3, 0));
  assert(!resultValueValid(100, 24) && !resultValueValid(0, 101));
}
