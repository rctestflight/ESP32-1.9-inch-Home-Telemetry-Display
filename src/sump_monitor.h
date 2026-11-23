#pragma once

#include <ctype.h>
#include <math.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

struct SumpReading {
  uint8_t device;
  float level;
  float current;
};

enum class ParseResult { Ignored, Invalid, Valid };

inline ParseResult parseSumpMessage(const uint8_t *data, size_t length, SumpReading &reading) {
  if (length < 4 || memcmp(data, "Sump", 4) != 0) return ParseResult::Ignored;
  if (length > 250) return ParseResult::Invalid;
  if (length > 0 && data[length - 1] == 0) --length;
  if (memchr(data, 0, length) != nullptr) return ParseResult::Invalid;

  char text[251];
  memcpy(text, data, length);
  text[length] = '\0';
  char *cursor = text + 4;
  if (!isspace(static_cast<unsigned char>(*cursor))) return ParseResult::Invalid;

  char *end;
  const long id = strtol(cursor, &end, 10);
  if (end == cursor || id < 1 || id > 4) return ParseResult::Invalid;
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
  if (*cursor != '\0') return ParseResult::Invalid;

  reading = {static_cast<uint8_t>(id - 1), level, current};
  return ParseResult::Valid;
}

class SumpMonitor {
 public:
  static constexpr size_t DEVICE_COUNT = 4;
  static constexpr size_t HISTORY_SIZE = 300;
  static constexpr uint64_t STALE_MS = 30000;
  explicit SumpMonitor(uint32_t durationSeconds)
      : durationMs_(static_cast<uint64_t>(durationSeconds) * 1000) {}

  struct Device {
    bool seen = false;
    uint64_t receivedAt = 0;
    float level = 0;
    float current = 0;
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

  void update(const SumpReading &reading, uint64_t receivedAt) {
    Device &state = devices_[reading.device];
    if (state.seen && receivedAt < state.receivedAt) return;
    state.seen = true;
    state.receivedAt = receivedAt;
    state.level = reading.level;
    state.current = reading.current;
    if (reading.current > 0.2f) pendingMotorOn_ |= 1U << reading.device;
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
  Sample samples_[HISTORY_SIZE];
  const uint64_t durationMs_;
  uint64_t startedAt_ = 0;
  uint64_t sampleIndex_ = 0;
  size_t next_ = 0;
  size_t count_ = 0;
  uint8_t pendingMotorOn_ = 0;
};
