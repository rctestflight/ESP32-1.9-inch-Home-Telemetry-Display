#include "../src/sump_monitor.h"

#include <assert.h>
#include <string.h>

static ParseResult parse(const char *text, SumpReading &reading) {
  return parseSumpMessage(reinterpret_cast<const uint8_t *>(text), strlen(text), reading);
}

int main() {
  SumpReading reading = {};
  assert(parse("other message", reading) == ParseResult::Ignored);
  assert(parse("Sump 1, 8, 0.1", reading) == ParseResult::Valid);
  assert(reading.device == 0 && reading.level == 8 && reading.current == 0.1f);
  assert(parse("Sump 4 , 100.5 , 0.2\r\n", reading) == ParseResult::Valid);
  assert(reading.device == 3 && reading.level == 100.5f);
  const char terminated[] = "Sump 2, 1, 0.3";
  assert(parseSumpMessage(reinterpret_cast<const uint8_t *>(terminated),
                          sizeof(terminated), reading) == ParseResult::Valid);
  assert(reading.device == 1);
  const uint8_t embedded[] = {'S','u','m','p',' ', '1', ',', '1', ',', '0', 0, 'x'};
  assert(parseSumpMessage(embedded, sizeof(embedded), reading) == ParseResult::Invalid);
  const char *invalid[] = {"Sump", "Sump1, 8, 0.1", "Sump 0, 8, 0.1",
                           "Sump 5, 8, 0.1", "Sump 1, nan, 0.1",
                           "Sump 1, 8, inf", "Sump 1, 8", "Sump 1, 8, 0.1 extra"};
  for (const char *text : invalid) assert(parse(text, reading) == ParseResult::Invalid);

  SumpMonitor monitor(300);
  monitor.begin(0);
  assert(monitor.counterVisible(3, 30000));
  assert(!monitor.counterVisible(3, 30500));
  assert(monitor.counterVisible(3, 31000));
  monitor.update({0, 8, 0.2f}, 0);
  monitor.update({1, 42, 0.21f}, 500);
  assert(!monitor.advance(999));
  assert(monitor.advance(1000));
  assert(monitor.sampleCount() == 1);
  assert(monitor.sample(0).valid == 3);
  assert(monitor.sample(0).motorOn == 2);
  assert(monitor.sample(0).level[0] == 8 && monitor.sample(0).level[1] == 42);
  monitor.update({2, 75, 0.3f}, 1100);
  monitor.update({2, 76, 0.1f}, 1200);
  monitor.advance(2000);
  assert(monitor.sample(1).valid == 7 && monitor.sample(1).motorOn == 6);
  monitor.advance(3000);
  assert(monitor.sample(2).motorOn == 2);
  monitor.advance(30000);
  assert(monitor.sample(29).valid == 7);
  monitor.advance(31000);
  assert(monitor.sample(30).valid == 4);
  monitor.update({0, 20, 0.3f}, 31500);
  monitor.advance(32000);
  assert(monitor.sample(31).valid == 1 && monitor.sample(31).motorOn == 1);
  monitor.advance(301000);
  assert(monitor.sampleCount() == 300);
  assert(monitor.sample(0).valid == 7);
  assert(monitor.sample(29).valid == 4);
  assert(monitor.sample(30).valid == 1);
  assert(monitor.sample(299).valid == 0);
  monitor.advance(1000000);
  assert(monitor.sampleCount() == 300 && monitor.sample(0).valid == 0);
  assert(monitor.sample(299).valid == 0);
  {
    SumpMonitor shortMonitor(60);
    shortMonitor.begin(10000);
    shortMonitor.update({0, 10, 0.3f}, 10000);
    assert(!shortMonitor.advance(10199));
    assert(shortMonitor.advance(10200));
    assert(shortMonitor.sample(0).valid == 1 && shortMonitor.sample(0).motorOn == 1);
    shortMonitor.advance(70000);
    assert(shortMonitor.sampleCount() == 300);
    assert(shortMonitor.sample(149).valid == 1);
    assert(shortMonitor.sample(150).valid == 0);
  }
  {
    SumpMonitor unevenMonitor(301);
    unevenMonitor.begin(0);
    assert(!unevenMonitor.advance(1003));
    assert(unevenMonitor.advance(1004));
    assert(unevenMonitor.sampleCount() == 1);
    assert(unevenMonitor.advance(301000));
    assert(unevenMonitor.sampleCount() == 300);
    assert(!unevenMonitor.advance(301000));
    assert(unevenMonitor.advance(302004));
    assert(unevenMonitor.sampleCount() == 300);
  }
  {
    SumpMonitor longMonitor(600);
    longMonitor.begin(0);
    longMonitor.update({0, 10, 0.3f}, 0);
    assert(!longMonitor.advance(1999));
    assert(longMonitor.advance(2000));
    longMonitor.advance(30000);
    assert(longMonitor.sample(14).valid == 1);
    longMonitor.advance(32000);
    assert(longMonitor.sample(15).valid == 0);
    longMonitor.advance(600000);
    assert(longMonitor.sampleCount() == 300);
  }
  return 0;
}
