#include "../src/sump_monitor.h"
#include "../src/packet_csv.h"

#include <assert.h>
#include <string.h>

static const uint8_t macs[SUMP_DEVICE_COUNT][MAC_LENGTH] = {
    {0x24, 0x6f, 0x28, 0x7a, 0xae, 0x7c},
    {0xaa, 0xbb, 0xcc, 0xdd, 0xee, 0x02},
    {0, 0, 0, 0, 0, 0},
    {0xaa, 0xbb, 0xcc, 0xdd, 0xee, 0x04},
};

static ParseResult parse(const char *text, SumpPacket &packet) {
  return parseSumpMessage(reinterpret_cast<const uint8_t *>(text), strlen(text), macs, packet);
}

int main() {
  {
    const char *macText = "24:6f:28:7A:ae:7C";
    uint8_t mac[MAC_LENGTH] = {};
    assert(parseMac(macText, mac) && *macText == '\0');
    assert(memcmp(mac, macs[0], MAC_LENGTH) == 0);
    const char *invalidMacs[] = {
        "", "24:6F:28:7A:AE:7", "24-6F-28-7A-AE-7C", "24:6F:28:7A:AE:7Z"};
    for (const char *invalid : invalidMacs) {
      assert(!parseMac(invalid, mac));
    }
    const char *extra = "24:6F:28:7A:AE:7C:00";
    assert(parseMac(extra, mac) && *extra != '\0');
    const char *zero = "00:00:00:00:00:00";
    assert(parseMac(zero, mac) && *zero == '\0' && !isConfiguredMac(mac));
  }
  {
    char row[128] = {};
    const char payload[] = "24:6F:28:7A:AE:7C,3,7587347,89,0.7,71.6,55.0";
    SumpPacket parsed = {};
    assert(parseSumpMessage(reinterpret_cast<const uint8_t *>(payload),
                            sizeof(payload), macs, parsed) == ParseResult::Valid);
    assert(parsed.reading.device == 0 && parsed.reading.hopNumber == 3 &&
           parsed.messageNumber == 7587347);
    assert(parsed.reading.hasEnvironment && parsed.reading.temperature == 71.6f &&
           parsed.reading.humidity == 55.0f);
    const size_t length = formatPacketCsv(row, sizeof(row), 1234, parsed.reading.device + 1,
                                          reinterpret_cast<const uint8_t *>(payload),
                                          sizeof(payload));
    const char expected[] = "1234,1,89,0.7,71.6,55.0\n";
    assert(length == sizeof(expected) - 1);
    assert(memcmp(row, expected, length) == 0);
  }
  {
    char row[128] = {};
    const char payload[] = "aa:bb:cc:dd:ee:04, 1, 42, 10.2500, -1.25e-2, \r\n-12.50 \t, 9.75e1\r\n";
    SumpPacket parsed = {};
    assert(parseSumpMessage(reinterpret_cast<const uint8_t *>(payload),
                            sizeof(payload) - 1, macs, parsed) == ParseResult::Valid);
    const size_t length = formatPacketCsv(row, sizeof(row), 1, parsed.reading.device + 1,
                                          reinterpret_cast<const uint8_t *>(payload),
                                          sizeof(payload) - 1);
    const char expected[] = "1,4,10.2500,-1.25e-2,-12.50,9.75e1\n";
    assert(length == sizeof(expected) - 1);
    assert(memcmp(row, expected, length) == 0);
    assert(formatPacketCsv(row, length, 1, parsed.reading.device + 1,
                           reinterpret_cast<const uint8_t *>(payload), sizeof(payload) - 1) == 0);
  }
  {
    char payload[251] = "aa:bb:cc:dd:ee:02,0,1,";
    const size_t prefix = strlen(payload);
    memset(payload + prefix, '0', 220);
    memcpy(payload + prefix + 220, ",0,0,0", 7);
    SumpPacket parsed = {};
    assert(parseSumpMessage(reinterpret_cast<const uint8_t *>(payload),
                            strlen(payload), macs, parsed) == ParseResult::Valid);
    char row[282] = {};
    const size_t length = formatPacketCsv(row, sizeof(row), UINT64_MAX, parsed.reading.device + 1,
                                          reinterpret_cast<const uint8_t *>(payload),
                                          strlen(payload));
    assert(length == 250);
    assert(memcmp(row, "18446744073709551615,2,", 23) == 0);
    assert(memcmp(row + length - 7, ",0,0,0\n", 7) == 0);
  }
  SumpPacket packet = {};
  assert(parse("other message", packet) == ParseResult::Ignored);
  assert(parse("24:6F:28:7A:AE:7", packet) == ParseResult::Ignored);
  assert(parse("24-6F-28-7A-AE-7C,0,1,1,2,3,4", packet) == ParseResult::Ignored);
  assert(parse("24:6F:28:7A:AE:7Z,0,1,1,2,3,4", packet) == ParseResult::Ignored);
  assert(parse("Sump 1, 89, 0.7, 71.6, 55.0", packet) == ParseResult::Ignored);
  assert(parse("00:00:00:00:00:00,0,1,1,2,3,4", packet) == ParseResult::Ignored);
  assert(parse("24:6F:28:7A:AE:7D,0,1,1,2,3,4", packet) == ParseResult::Ignored);
  assert(parse("AA:BB:CC:DD:EE:02,2,0,1,2,3,4", packet) == ParseResult::Valid);
  assert(packet.reading.device == 1 && packet.reading.hopNumber == 2 &&
         packet.messageNumber == 0);
  assert(parse("24:6f:28:7a:ae:7c,0,18446744073709551615,1,2,3,4", packet) == ParseResult::Valid);
  assert(packet.messageNumber == UINT64_MAX);
  const char unknownEmbedded[] = "AA:BB:CC:DD:EE:03,0,1,1,2,3,4\0x";
  assert(parseSumpMessage(reinterpret_cast<const uint8_t *>(unknownEmbedded),
                          sizeof(unknownEmbedded), macs, packet) == ParseResult::Ignored);
  const char embedded[] = "24:6F:28:7A:AE:7C,0,1,1,2,3,4\0x";
  assert(parseSumpMessage(reinterpret_cast<const uint8_t *>(embedded),
                          sizeof(embedded), macs, packet) == ParseResult::Invalid);
  const char *invalid[] = {
      "24:6F:28:7A:AE:7C,-1,1,1,2,3,4", "24:6F:28:7A:AE:7C,+1,1,1,2,3,4",
      "24:6F:28:7A:AE:7C,18446744073709551616,1,1,2,3,4",
      "24:6F:28:7A:AE:7C,0,-1,1,2,3,4",
      "24:6F:28:7A:AE:7C,0,18446744073709551616,1,2,3,4",
      "24:6F:28:7A:AE:7C,0,1x,1,2,3,4", "24:6F:28:7A:AE:7C,0,1,1,2,3",
      "24:6F:28:7A:AE:7C,0,1,1,2,3,4,5", "24:6F:28:7A:AE:7C,0,1,nan,2,3,4",
      "24:6F:28:7A:AE:7C,0,1,1,inf,3,4", "24:6F:28:7A:AE:7C,0,1,1,2,3,",
      "24:6F:28:7A:AE:7C,1,89,0.7,71.6,55.0",
      "24:6F:28:7A:AE:7C"};
  for (const char *text : invalid) assert(parse(text, packet) == ParseResult::Invalid);

  {
    RecentMessages recent;
    assert(!recent.isDuplicate(0, 7));
    assert(recent.isDuplicate(0, 7));
    assert(!recent.isDuplicate(1, 7));
    assert(!recent.isDuplicate(0, 6));
    assert(recent.isDuplicate(0, 6));
    for (uint64_t number = 100; number < 162; ++number) {
      assert(!recent.isDuplicate(0, number));
    }
    assert(recent.isDuplicate(0, 7));
    assert(!recent.isDuplicate(0, 162));
    assert(!recent.isDuplicate(0, 7));
    assert(recent.isDuplicate(1, 7));
  }

  {
    LevelRange range;
    assert(range.percent(5) == 50);
    assert(range.include(1000) && range.percent(1000) == 50);
    assert(!range.include(1000));
    assert(range.include(31000) && range.include(500));
    assert(!range.include(20000));
    assert(range.percent(500) == 0 && range.percent(31000) == 100);
    assert(range.percent(15750) == 50 && range.percent(0) == 0 && range.percent(40000) == 100);

    SumpMonitor rangeMonitor(300);
    rangeMonitor.setRange(1, 100, 200);
    assert(!rangeMonitor.range(0).valid && rangeMonitor.range(1).valid);
    assert(!rangeMonitor.update({1, 150, 0, 0, 0, false, 0}, 1));
    assert(rangeMonitor.update({1, 250, 0, 0, 0, false, 0}, 2));
    assert(rangeMonitor.update({0, 7, 0, 0, 0, false, 0}, 3));
    assert(rangeMonitor.range(1).minimum == 100 && rangeMonitor.range(1).maximum == 250);
    assert(rangeMonitor.range(0).minimum == 7 && rangeMonitor.range(0).maximum == 7);
  }

  {
    SumpMonitor environmentMonitor(300);
    assert(!environmentMonitor.device(0).hasEnvironment);
    environmentMonitor.update({0, 89, 0.7f, 71.6f, 55.0f, true, 3}, 100);
    environmentMonitor.update({1, 80, 0.1f, 65.5f, 45.0f, true}, 100);
    assert(environmentMonitor.device(0).hasEnvironment);
    assert(environmentMonitor.device(0).temperature == 71.6f);
    assert(environmentMonitor.device(0).humidity == 55.0f);
    assert(environmentMonitor.device(0).hopNumber == 3);
    assert(environmentMonitor.device(1).temperature == 65.5f);
    environmentMonitor.update({0, 10, 0, 10, 20, true}, 99);
    assert(environmentMonitor.device(0).temperature == 71.6f);
    environmentMonitor.update({0, 10, 0, 0, 0, false, 4}, 101);
    assert(!environmentMonitor.device(0).hasEnvironment);
    assert(environmentMonitor.device(0).hopNumber == 4);
    assert(environmentMonitor.device(1).hasEnvironment);
  }

  SumpMonitor monitor(300);
  monitor.begin(0);
  assert(monitor.counterVisible(3, 30000));
  assert(!monitor.counterVisible(3, 30500));
  assert(monitor.counterVisible(3, 31000));
  monitor.update({0, 8, 0.2f, 0, 0, false}, 0);
  monitor.update({1, 42, 0.21f, 0, 0, false}, 500);
  assert(!monitor.advance(999));
  assert(monitor.advance(1000));
  assert(monitor.sampleCount() == 1);
  assert(monitor.sample(0).valid == 3);
  assert(monitor.sample(0).motorOn == 2);
  assert(monitor.sample(0).level[0] == 8 && monitor.sample(0).level[1] == 42);
  monitor.update({2, 75, 0.3f, 0, 0, false}, 1100);
  monitor.update({2, 76, 0.1f, 0, 0, false}, 1200);
  monitor.advance(2000);
  assert(monitor.sample(1).valid == 7 && monitor.sample(1).motorOn == 6);
  monitor.advance(3000);
  assert(monitor.sample(2).motorOn == 2);
  monitor.advance(30000);
  assert(monitor.sample(29).valid == 7);
  monitor.advance(31000);
  assert(monitor.sample(30).valid == 4);
  monitor.update({0, 20, 0.3f, 0, 0, false}, 31500);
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
    shortMonitor.update({0, 10, 0.3f, 0, 0, false}, 10000);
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
    longMonitor.update({0, 10, 0.3f, 0, 0, false}, 0);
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
