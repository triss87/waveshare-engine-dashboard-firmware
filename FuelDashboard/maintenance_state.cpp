#include "maintenance_state.h"

#include <Preferences.h>

#include <stddef.h>
#include <string.h>

namespace maintenance_state {
namespace {

static constexpr uint32_t kVersion = 1;

struct Record {
  uint32_t version;
  uint32_t sequence;
  Entry items[kItems];
  uint32_t crc32;
};
static_assert(sizeof(Entry) == 12, "Maintenance entry layout changed");
static_assert(sizeof(Record) == 72, "Maintenance record layout changed");

static Preferences preferences;
static Record state = {};
static bool initAttempted = false;
static Result storageStatus = Result::StorageUnavailable;

static bool validDate(uint32_t ymd) {
  if (ymd == 0) return true;
  const uint32_t year = ymd / 10000;
  const uint32_t month = (ymd / 100) % 100;
  const uint32_t day = ymd % 100;
  if (year < 1970 || year > 2099 || month < 1 || month > 12 || day < 1)
    return false;
  static constexpr uint8_t daysInMonth[12] =
      {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
  const bool leap = year % 4 == 0 && (year % 100 != 0 || year % 400 == 0);
  const uint32_t maximum = daysInMonth[month - 1] + (month == 2 && leap);
  return day <= maximum;
}

static bool validOdometer(uint32_t km) {
  return km <= kMaxOdoKm;
}

static uint32_t checksum(const Record &record) {
  const uint8_t *bytes = reinterpret_cast<const uint8_t *>(&record);
  uint32_t crc = 0xFFFFFFFFUL;
  for (size_t i = 0; i < offsetof(Record, crc32); ++i) {
    crc ^= bytes[i];
    for (uint8_t bit = 0; bit < 8; ++bit)
      crc = (crc >> 1) ^ ((crc & 1) ? 0xEDB88320UL : 0);
  }
  return ~crc;
}

static bool validRecord(const Record &record) {
  if (record.version != kVersion || record.sequence == 0 ||
      record.crc32 != checksum(record)) return false;
  for (const Entry &entry : record.items)
    if (!validDate(entry.lastDateYmd) || !validOdometer(entry.lastOdoKm) ||
        !validOdometer(entry.dueOdoKm)) return false;
  return true;
}

// The NVS write and readback must both succeed before this record becomes
// active in RAM. A failed write blocks further edits until the next boot.
static Result writeVerified(const Record &candidate) {
  if (!validRecord(candidate)) return Result::Corrupt;
  if (preferences.putBytes("record", &candidate, sizeof(candidate)) !=
      sizeof(candidate)) {
    storageStatus = Result::SaveFailed;
    return storageStatus;
  }
  Record readback = {};
  if (preferences.getBytesLength("record") != sizeof(readback) ||
      preferences.getBytes("record", &readback, sizeof(readback)) !=
          sizeof(readback) ||
      memcmp(&candidate, &readback, sizeof(candidate)) != 0 ||
      !validRecord(readback)) {
    storageStatus = Result::SaveFailed;
    return storageStatus;
  }
  state = candidate;
  return Result::Ok;
}

static Result setValue(uint8_t item, uint32_t value,
                       uint32_t Entry::*field) {
  if (storageStatus != Result::Ok) return storageStatus;
  if (state.items[item].*field == value) return Result::Ok;
  Record candidate = state;
  candidate.items[item].*field = value;
  candidate.version = kVersion;
  candidate.sequence = state.sequence + 1;
  if (candidate.sequence == 0) candidate.sequence = 1;
  candidate.crc32 = checksum(candidate);
  return writeVerified(candidate);
}

}  // namespace

bool begin() {
  if (initAttempted) return ready();
  initAttempted = true;
  if (!preferences.begin("maint", false)) return false;
  if (!preferences.isKey("record")) {
    Record blank = {};
    blank.version = kVersion;
    blank.sequence = 1;
    blank.crc32 = checksum(blank);
    storageStatus = Result::Ok;
    return writeVerified(blank) == Result::Ok;
  }
  if (preferences.getBytesLength("record") != sizeof(Record)) {
    storageStatus = Result::Corrupt;
    return false;
  }
  Record loaded = {};
  if (preferences.getBytes("record", &loaded, sizeof(loaded)) !=
          sizeof(loaded) || !validRecord(loaded)) {
    storageStatus = Result::Corrupt;
    return false;
  }
  state = loaded;
  storageStatus = Result::Ok;
  return true;
}

bool ready() {
  return storageStatus == Result::Ok;
}

bool get(uint8_t item, Entry &entry) {
  if (!ready() || item >= kItems) return false;
  entry = state.items[item];
  return true;
}

Result setDate(uint8_t item, uint32_t ymd) {
  if (item >= kItems) return Result::InvalidItem;
  if (!validDate(ymd)) return Result::InvalidValue;
  return setValue(item, ymd, &Entry::lastDateYmd);
}

Result setLastOdo(uint8_t item, uint32_t km) {
  if (item >= kItems) return Result::InvalidItem;
  if (!validOdometer(km)) return Result::InvalidValue;
  return setValue(item, km, &Entry::lastOdoKm);
}

Result setDueOdo(uint8_t item, uint32_t km) {
  if (item >= kItems) return Result::InvalidItem;
  if (!validOdometer(km)) return Result::InvalidValue;
  return setValue(item, km, &Entry::dueOdoKm);
}

}  // namespace maintenance_state
