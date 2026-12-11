#pragma once

#include <ctype.h>
#include <errno.h>
#include <math.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

struct SumpReading {
  uint8_t device;
  float level;
  float current;
  float temperature;
  float humidity;
  bool hasEnvironment;
  uint64_t hopNumber;
};

enum class ParseResult { Ignored, Invalid, Valid };

constexpr size_t SUMP_DEVICE_COUNT = 4;
constexpr size_t MAC_LENGTH = 6;

struct LevelRange {
  bool valid = false;
  float minimum = 0;
  float maximum = 0;

  bool include(float level) {
    if (!valid) {
      valid = true;
      minimum = maximum = level;
      return true;
    }
    bool changed = false;
    if (level < minimum) { minimum = level; changed = true; }
    if (level > maximum) { maximum = level; changed = true; }
    return changed;
  }

  // Position within the range, from 0 to 100; a flat range is centered.
  float percent(float level) const {
    if (!valid || maximum <= minimum) return 50;
    const float value = (level - minimum) * 100.0f / (maximum - minimum);
    return value < 0 ? 0 : (value > 100 ? 100 : value);
  }
};

struct SumpPacket {
  SumpReading reading;
  uint64_t messageNumber;
};

inline bool isConfiguredMac(const uint8_t *mac) {
  for (size_t i = 0; i < MAC_LENGTH; ++i) {
    if (mac[i] != 0) return true;
  }
  return false;
}

inline bool parseMac(const char *&cursor, uint8_t *mac) {
  for (size_t i = 0; i < MAC_LENGTH; ++i) {
    if (!isxdigit(static_cast<unsigned char>(cursor[0])) ||
        !isxdigit(static_cast<unsigned char>(cursor[1]))) return false;
    mac[i] = 0;
    for (size_t j = 0; j < 2; ++j) {
      const unsigned char c = static_cast<unsigned char>(*cursor++);
      mac[i] = static_cast<uint8_t>(mac[i] * 16 +
          (isdigit(c) ? c - '0' : tolower(c) - 'a' + 10));
    }
    if (i + 1 < MAC_LENGTH && *cursor++ != ':') return false;
  }
  return true;
}

inline ParseResult parseSumpMessage(const uint8_t *data, size_t length,
                                    const uint8_t macs[SUMP_DEVICE_COUNT][MAC_LENGTH],
                                    SumpPacket &packet) {
  if (length > 250 || data == nullptr) return ParseResult::Invalid;
  if (length > 0 && data[length - 1] == 0) --length;

  char text[251];
  memcpy(text, data, length);
  text[length] = '\0';
  const char *cursor = text;
  while (isspace(static_cast<unsigned char>(*cursor))) ++cursor;
  uint8_t mac[MAC_LENGTH] = {};
  if (!parseMac(cursor, mac)) return ParseResult::Ignored;
  size_t device = 0;
  while (device < SUMP_DEVICE_COUNT &&
         (!isConfiguredMac(macs[device]) || memcmp(mac, macs[device], MAC_LENGTH) != 0)) {
    ++device;
  }
  if (device == SUMP_DEVICE_COUNT) return ParseResult::Ignored;
  if (memchr(data, 0, length) != nullptr) return ParseResult::Invalid;

  char *end;
  while (isspace(static_cast<unsigned char>(*cursor))) ++cursor;
  if (*cursor++ != ',') return ParseResult::Invalid;
  while (isspace(static_cast<unsigned char>(*cursor))) ++cursor;
  if (!isdigit(static_cast<unsigned char>(*cursor))) return ParseResult::Invalid;
  errno = 0;
  const unsigned long long hop = strtoull(cursor, &end, 10);
  if (end == cursor || errno == ERANGE) return ParseResult::Invalid;
  cursor = end;
  while (isspace(static_cast<unsigned char>(*cursor))) ++cursor;
  if (*cursor++ != ',') return ParseResult::Invalid;
  while (isspace(static_cast<unsigned char>(*cursor))) ++cursor;
  if (!isdigit(static_cast<unsigned char>(*cursor))) return ParseResult::Invalid;
  errno = 0;
  const unsigned long long number = strtoull(cursor, &end, 10);
  if (end == cursor || errno == ERANGE) return ParseResult::Invalid;
  cursor = end;
  while (isspace(static_cast<unsigned char>(*cursor))) ++cursor;
  if (*cursor++ != ',') return ParseResult::Invalid;
  const float level = strtof(cursor, &end);
  if (end == cursor || !isfinite(level)) return ParseResult::Invalid;
  cursor = end;
  while (isspace(static_cast<unsigned char>(*cursor))) ++cursor;
  if (*cursor++ != ',') return ParseResult::Invalid;
  const float current = strtof(cursor, &end);
  if (end == cursor || !isfinite(current)) return ParseResult::Invalid;
  cursor = end;
  while (isspace(static_cast<unsigned char>(*cursor))) ++cursor;
  if (*cursor++ != ',') return ParseResult::Invalid;
  const float temperature = strtof(cursor, &end);
  if (end == cursor || !isfinite(temperature)) return ParseResult::Invalid;
  cursor = end;
  while (isspace(static_cast<unsigned char>(*cursor))) ++cursor;
  if (*cursor++ != ',') return ParseResult::Invalid;
  const float humidity = strtof(cursor, &end);
  if (end == cursor || !isfinite(humidity)) return ParseResult::Invalid;
  cursor = end;
  while (isspace(static_cast<unsigned char>(*cursor))) ++cursor;
  if (*cursor != '\0') return ParseResult::Invalid;

  packet.reading = {static_cast<uint8_t>(device), level, current, temperature, humidity,
                    true, static_cast<uint64_t>(hop)};
  packet.messageNumber = static_cast<uint64_t>(number);
  return ParseResult::Valid;
}

class RecentMessages {
 public:
  static constexpr size_t CAPACITY = 64;

  bool isDuplicate(uint8_t device, uint64_t number) {
    Cache &cache = caches_[device];
    for (size_t i = 0; i < cache.count; ++i) {
      if (cache.numbers[i] == number) return true;
    }
    cache.numbers[cache.next] = number;
    cache.next = (cache.next + 1) % CAPACITY;
    if (cache.count < CAPACITY) ++cache.count;
    return false;
  }

 private:
  struct Cache {
    uint64_t numbers[CAPACITY] = {};
    size_t count = 0;
    size_t next = 0;
  };
  Cache caches_[SUMP_DEVICE_COUNT];
};

class SumpMonitor {
 public:
  static constexpr size_t DEVICE_COUNT = SUMP_DEVICE_COUNT;
  static constexpr size_t HISTORY_SIZE = 300;
  static constexpr uint64_t STALE_MS = 30000;
  explicit SumpMonitor(uint32_t durationSeconds)
      : durationMs_(static_cast<uint64_t>(durationSeconds) * 1000) {}

  struct Device {
    bool seen = false;
    uint64_t receivedAt = 0;
    float level = 0;
    float current = 0;
    float temperature = 0;
    float humidity = 0;
    bool hasEnvironment = false;
    uint64_t hopNumber = 0;
  };
  struct Sample {
    float level[DEVICE_COUNT] = {};
    uint8_t valid = 0;
    uint8_t motorOn = 0;
  };

  void begin(uint64_t now) {
    startedAt_ = now;
    sampleIndex_ = 0;
  }

  // Returns true if the reading expanded the device's level range.
  bool update(const SumpReading &reading, uint64_t receivedAt) {
    Device &state = devices_[reading.device];
    const bool rangeChanged = ranges_[reading.device].include(reading.level);
    if (state.seen && receivedAt < state.receivedAt) return rangeChanged;
    state.seen = true;
    state.receivedAt = receivedAt;
    state.level = reading.level;
    state.current = reading.current;
    state.temperature = reading.temperature;
    state.humidity = reading.humidity;
    state.hasEnvironment = reading.hasEnvironment;
    state.hopNumber = reading.hopNumber;
    if (reading.current > 0.2f) pendingMotorOn_ |= 1U << reading.device;
    return rangeChanged;
  }

  const LevelRange &range(size_t index) const { return ranges_[index]; }
  void setRange(size_t index, float minimum, float maximum) {
    ranges_[index].valid = true;
    ranges_[index].minimum = minimum;
    ranges_[index].maximum = maximum;
  }

  bool advance(uint64_t now) {
    if (now < startedAt_) return false;
    const uint64_t elapsed = now - startedAt_;
    const uint64_t targetSample = (elapsed / durationMs_) * HISTORY_SIZE +
        (elapsed % durationMs_) * HISTORY_SIZE / durationMs_;
    if (targetSample <= sampleIndex_) return false;
    uint64_t steps = targetSample - sampleIndex_;
    if (steps > HISTORY_SIZE) {
      sampleIndex_ += steps - HISTORY_SIZE;
      steps = HISTORY_SIZE;
    }
    while (steps-- > 0) {
      ++sampleIndex_;
      const uint64_t sampleAt = startedAt_ + (sampleIndex_ / HISTORY_SIZE) * durationMs_ +
          ((sampleIndex_ % HISTORY_SIZE) * durationMs_ + HISTORY_SIZE - 1) / HISTORY_SIZE;
      Sample &sample = samples_[next_];
      sample = Sample{};
      for (size_t device = 0; device < DEVICE_COUNT; ++device) {
        const Device &state = devices_[device];
        if (!state.seen || state.receivedAt > sampleAt ||
            sampleAt - state.receivedAt > STALE_MS) continue;
        const uint8_t mask = 1U << device;
        sample.valid |= mask;
        sample.level[device] = state.level;
        if (state.current > 0.2f || (pendingMotorOn_ & mask)) sample.motorOn |= mask;
      }
      pendingMotorOn_ = 0;
      next_ = (next_ + 1) % HISTORY_SIZE;
      if (count_ < HISTORY_SIZE) ++count_;
    }
    return true;
  }

  size_t sampleCount() const { return count_; }
  const Sample &sample(size_t index) const {
    return samples_[(next_ + HISTORY_SIZE - count_ + index) % HISTORY_SIZE];
  }
  const Device &device(size_t index) const { return devices_[index]; }
  bool counterVisible(size_t index, uint64_t now) const {
    const uint64_t since = devices_[index].seen ? devices_[index].receivedAt : startedAt_;
    return now < since || now - since <= STALE_MS || (now / 500) % 2 == 0;
  }

 private:
  Device devices_[DEVICE_COUNT];
  LevelRange ranges_[DEVICE_COUNT];
  Sample samples_[HISTORY_SIZE];
  const uint64_t durationMs_;
  uint64_t startedAt_ = 0;
  uint64_t sampleIndex_ = 0;
  size_t next_ = 0;
  size_t count_ = 0;
  uint8_t pendingMotorOn_ = 0;
};
