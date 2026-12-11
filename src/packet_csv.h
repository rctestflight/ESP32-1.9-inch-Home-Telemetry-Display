#pragma once

#include <ctype.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

inline size_t formatPacketCsv(char *out, size_t capacity, uint64_t receivedAt,
                              uint8_t device, const uint8_t *data, size_t length) {
  if (length > 0 && data[length - 1] == 0) --length;
  size_t firstComma = 0;
  while (firstComma < length && data[firstComma] != ',') ++firstComma;
  if (firstComma == length) return 0;
  size_t secondComma = firstComma + 1;
  while (secondComma < length && data[secondComma] != ',') ++secondComma;
  if (secondComma == length) return 0;
  size_t thirdComma = secondComma + 1;
  while (thirdComma < length && data[thirdComma] != ',') ++thirdComma;
  if (thirdComma == length) return 0;
  size_t starts[4] = {};
  size_t lengths[4] = {};
  size_t position = thirdComma + 1;
  size_t end = position;
  size_t fields = 0;
  while (fields < 4) {
    end = position;
    while (end < length && data[end] != ',') ++end;
    size_t start = position;
    size_t trimmedEnd = end;
    while (start < trimmedEnd && isspace(data[start])) ++start;
    while (trimmedEnd > start && isspace(data[trimmedEnd - 1])) --trimmedEnd;
    if (start == trimmedEnd) return 0;
    starts[fields] = start;
    lengths[fields] = trimmedEnd - start;
    ++fields;
    if (end == length) break;
    position = end + 1;
  }
  if (fields != 4 || end != length) return 0;

  const int written = snprintf(out, capacity, "%llu,%u,%.*s,%.*s,%.*s,%.*s\n",
                               static_cast<unsigned long long>(receivedAt),
                               static_cast<unsigned>(device),
                               static_cast<int>(lengths[0]),
                               reinterpret_cast<const char *>(data + starts[0]),
                               static_cast<int>(lengths[1]),
                               reinterpret_cast<const char *>(data + starts[1]),
                               static_cast<int>(lengths[2]),
                               reinterpret_cast<const char *>(data + starts[2]),
                               static_cast<int>(lengths[3]),
                               reinterpret_cast<const char *>(data + starts[3]));
  return written < 0 || static_cast<size_t>(written) >= capacity ? 0 : written;
}
