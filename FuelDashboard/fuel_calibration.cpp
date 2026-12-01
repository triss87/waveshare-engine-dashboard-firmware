#include "fuel_calibration.h"

#include <Preferences.h>

#include <math.h>
#include <stddef.h>
#include <string.h>

namespace fuel_calibration {
namespace {

static constexpr uint32_t kVersion = 1;
static constexpr uint32_t kMaxRaw = 0xFB000000UL;
static constexpr uint32_t kMaxSamples = 100000;
static constexpr uint32_t kMinFactorPpm = 900000;
static constexpr uint32_t kMaxFactorPpm = 1200000;

struct Record {
  uint32_t version;
  uint32_t sequence;
  uint32_t intervalActive;
  uint32_t baselineRaw;
  uint64_t totalRawMl;
  uint64_t totalActualMl;
  uint32_t sampleCount;
  uint32_t suggestedPpm;
  uint32_t lastEndRaw;
  uint32_t crc32;
};
static_assert(sizeof(Record) <= 64, "Fuel calibration NVS record is too large");

static Preferences preferences;
static Record state = {};
static bool initAttempted = false;
static Result storageStatus = Result::StorageUnavailable;

static bool validRaw(uint32_t raw) { return raw < kMaxRaw; }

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

static bool factorFor(uint64_t actualMl, uint64_t rawMl, uint32_t &ppm) {
  if (!rawMl || actualMl > UINT64_MAX / 100000ULL) return false;
  // One unit is 0.00001. Multiplying by 10 converts to the app's ppm format.
  const uint64_t fiveDecimal =
      (actualMl * 100000ULL + rawMl / 2) / rawMl;
  if (fiveDecimal > UINT32_MAX / 10) return false;
  ppm = static_cast<uint32_t>(fiveDecimal * 10);
  return ppm >= kMinFactorPpm && ppm <= kMaxFactorPpm;
}

static bool validRecord(const Record &record) {
  if (record.version != kVersion || !record.sequence ||
      record.intervalActive > 1 || record.sampleCount > kMaxSamples ||
      record.crc32 != checksum(record)) return false;
  if (record.intervalActive ? !validRaw(record.baselineRaw) :
                              record.baselineRaw != 0) return false;
  if (record.lastEndRaw && !validRaw(record.lastEndRaw)) return false;
  if (!record.sampleCount)
    return record.totalRawMl == 0 && record.totalActualMl == 0 &&
           record.suggestedPpm == 0;
  if (record.totalRawMl < uint64_t(record.sampleCount) * kMinimumFillMl ||
      record.totalRawMl > uint64_t(record.sampleCount) * kMaximumFillMl ||
      record.totalActualMl < uint64_t(record.sampleCount) * kMinimumFillMl ||
      record.totalActualMl > uint64_t(record.sampleCount) * kMaximumFillMl)
    return false;
  uint32_t expectedPpm = 0;
  return factorFor(record.totalActualMl, record.totalRawMl, expectedPpm) &&
         record.suggestedPpm == expectedPpm;
}

static Result persist(Record &candidate) {
  if (storageStatus != Result::Ok) return storageStatus;
  candidate.version = kVersion;
  candidate.sequence = state.sequence + 1;
  if (!candidate.sequence) candidate.sequence = 1;
  candidate.crc32 = checksum(candidate);
  if (preferences.putBytes("state", &candidate, sizeof(candidate)) !=
      sizeof(candidate)) {
    // A failed write can leave NVS in an unknown state. Stop all mutations
    // until startup validates the stored record again.
    storageStatus = Result::SaveFailed;
    return storageStatus;
  }
  Record readback = {};
  if (preferences.getBytesLength("state") != sizeof(readback) ||
      preferences.getBytes("state", &readback, sizeof(readback)) !=
          sizeof(readback) ||
      memcmp(&candidate, &readback, sizeof(candidate)) != 0 ||
      !validRecord(readback)) {
    storageStatus = Result::SaveFailed;
    return storageStatus;
  }
  state = candidate;
  return Result::Ok;
}

static bool validActual(double actualLitres, uint64_t &actualMl) {
  if (!isfinite(actualLitres) || actualLitres < 100.0 ||
      actualLitres > 2500.0) return false;
  actualMl = static_cast<uint64_t>(llround(actualLitres * 1000.0));
  return actualMl >= kMinimumFillMl && actualMl <= kMaximumFillMl;
}

}  // namespace

bool begin() {
  if (initAttempted) return ready();
  initAttempted = true;
  if (!preferences.begin("fuelcal", false)) return false;
  if (!preferences.isKey("state")) {
    state = {};
    storageStatus = Result::Ok;
    return true;
  }
  Record loaded = {};
  if (preferences.getBytesLength("state") != sizeof(loaded) ||
      preferences.getBytes("state", &loaded, sizeof(loaded)) !=
          sizeof(loaded) ||
      !validRecord(loaded)) {
    storageStatus = Result::Corrupt;
    return false;
  }
  state = loaded;
  storageStatus = Result::Ok;
  return true;
}

bool ready() { return storageStatus == Result::Ok; }

Result health() { return storageStatus; }

Snapshot snapshot() {
  if (!ready()) return {};
  return {state.intervalActive != 0, state.baselineRaw, state.sampleCount,
          state.totalRawMl, state.totalActualMl, state.suggestedPpm};
}

Result startAt(uint32_t acceptedRaw) {
  if (!ready()) return storageStatus;
  if (!validRaw(acceptedRaw)) return Result::InvalidRaw;
  if (state.lastEndRaw && acceptedRaw < state.lastEndRaw)
    return Result::CounterRolledBack;
  if (state.intervalActive && state.baselineRaw == acceptedRaw)
    return Result::Ok;
  Record next = state;
  next.intervalActive = 1;
  next.baselineRaw = acceptedRaw;
  return persist(next);
}

Result skipAt(uint32_t acceptedRaw) {
  if (!ready()) return storageStatus;
  if (!state.intervalActive) return Result::NoInterval;
  if (!validRaw(acceptedRaw)) return Result::InvalidRaw;
  if (acceptedRaw < state.baselineRaw) return Result::CounterRolledBack;
  if (acceptedRaw == state.baselineRaw) return Result::NoNewFuel;
  Record next = state;
  next.baselineRaw = acceptedRaw;
  next.lastEndRaw = acceptedRaw;
  return persist(next);
}

Result invalidateInterval() {
  if (!ready()) return storageStatus;
  if (!state.intervalActive && !state.lastEndRaw) return Result::Ok;
  Record next = state;
  next.intervalActive = 0;
  next.baselineRaw = 0;
  next.lastEndRaw = 0;  // A replacement ECM may start a new raw epoch.
  return persist(next);
}

Result resetHistoryAt(uint32_t acceptedRaw) {
  if (!ready()) return storageStatus;
  if (!validRaw(acceptedRaw)) return Result::InvalidRaw;
  Record next = {};
  next.intervalActive = 1;
  next.baselineRaw = acceptedRaw;
  return persist(next);
}

Result preview(uint32_t acceptedEndRaw, double actualLitres, Proposal &out) {
  out = {};
  if (!ready()) return storageStatus;
  if (!state.intervalActive) return Result::NoInterval;
  if (!validRaw(acceptedEndRaw)) return Result::InvalidRaw;
  if (acceptedEndRaw < state.baselineRaw) return Result::CounterRolledBack;
  if (acceptedEndRaw == state.baselineRaw) return Result::NoNewFuel;
  if (state.sampleCount >= kMaxSamples) return Result::HistoryFull;
  uint64_t actualMl = 0;
  if (!validActual(actualLitres, actualMl)) return Result::InvalidActual;
  const uint64_t rawMl = uint64_t(acceptedEndRaw - state.baselineRaw);
  if (rawMl < kMinimumFillMl || rawMl > kMaximumFillMl)
    return Result::RawAmountOutOfRange;
  uint32_t individualPpm = 0, aggregatePpm = 0;
  if (!factorFor(actualMl, rawMl, individualPpm) ||
      !factorFor(state.totalActualMl + actualMl,
                 state.totalRawMl + rawMl, aggregatePpm))
    return Result::FactorOutOfRange;
  out = {state.sequence, state.baselineRaw, acceptedEndRaw, aggregatePpm,
         rawMl, actualMl, state.totalRawMl + rawMl,
         state.totalActualMl + actualMl, state.sampleCount + 1};
  return Result::Ok;
}

Result commit(const Proposal &reviewed) {
  if (!ready()) return storageStatus;
  if (reviewed.baseSequence != state.sequence || !state.intervalActive ||
      reviewed.baselineRaw != state.baselineRaw)
    return Result::StaleProposal;
  Proposal current = {};
  const Result check = preview(reviewed.endRaw,
                               double(reviewed.actualMl) / 1000.0, current);
  if (check != Result::Ok) return check;
  if (current.endRaw != reviewed.endRaw || current.rawMl != reviewed.rawMl ||
      current.actualMl != reviewed.actualMl ||
      current.totalRawMl != reviewed.totalRawMl ||
      current.totalActualMl != reviewed.totalActualMl ||
      current.sampleCount != reviewed.sampleCount ||
      current.suggestedPpm != reviewed.suggestedPpm)
    return Result::StaleProposal;
  Record next = state;
  next.totalRawMl = current.totalRawMl;
  next.totalActualMl = current.totalActualMl;
  next.sampleCount = current.sampleCount;
  next.suggestedPpm = current.suggestedPpm;
  next.baselineRaw = current.endRaw;
  next.lastEndRaw = current.endRaw;
  return persist(next);
}

}  // namespace fuel_calibration
