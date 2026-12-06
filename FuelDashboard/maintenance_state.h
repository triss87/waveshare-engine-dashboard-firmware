#pragma once

#include <stdint.h>

namespace maintenance_state {

// A, B, C, transmission and differential service records, in that order.
static constexpr uint8_t kItems = 5;
static constexpr uint32_t kMaxOdoKm = 21000000;

struct Entry {
  uint32_t lastDateYmd;  // YYYYMMDD; zero means not entered.
  uint32_t lastOdoKm;    // Whole kilometres; zero means not entered.
  uint32_t dueOdoKm;     // Whole kilometres; zero means not entered.
};

enum class Result : uint8_t {
  Ok,
  StorageUnavailable,
  Corrupt,
  InvalidItem,
  InvalidValue,
  SaveFailed,
  LogPending,
  LogUnavailable,
};

struct Snapshot { uint32_t sequence,utcSeconds,uptimeMs,kind; Entry items[kItems]; };
bool snapshot(Snapshot &out);
bool validEntry(const Entry &entry);
bool begin();
bool ready();
bool get(uint8_t item, Entry &entry);
Result setDate(uint8_t item, uint32_t ymd);
Result setLastOdo(uint8_t item, uint32_t km);
Result setDueOdo(uint8_t item, uint32_t km);

}  // namespace maintenance_state
