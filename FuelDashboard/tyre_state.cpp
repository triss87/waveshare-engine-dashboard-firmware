#include "tyre_state.h"

#include <Preferences.h>

#include <math.h>
#include <stddef.h>
#include <string.h>

namespace tyre_state {
namespace {

static constexpr uint32_t kVersion = 1;
static constexpr uint32_t kMinLifeKm = 10;
static constexpr uint32_t kMaxLifeKm = 1000000;
static constexpr double kMaxVirtualKm = 10000000.0;
static constexpr uint64_t kValidSlotMask = (uint64_t{1} << kSlots) - 1;

struct Snapshot {
  uint32_t version;
  uint32_t sequence;
  uint64_t activeMask;
  double baselineKm[kSlots];
  uint32_t lifeKm[kGroups];
  uint32_t crc32;
};
static_assert(sizeof(Snapshot) <= 512, "Tyre snapshot exceeds compact NVS budget");

static Preferences preferences;
static Snapshot state = {};
static bool initAttempted = false;
static Result storageStatus = Result::StorageUnavailable;

static bool validSlot(uint8_t slot) {
  return slot >= 1 && slot <= kSlots;
}

static uint64_t slotBit(uint8_t slot) {
  return uint64_t{1} << (slot - 1);
}

static bool validMask(uint64_t mask) {
  return mask != 0 && (mask & ~kValidSlotMask) == 0;
}

static bool validVirtualKm(double km) {
  return isfinite(km) && km >= 0.0 && km < kMaxVirtualKm;
}

static uint32_t checksum(const Snapshot &snapshot) {
  const uint8_t *bytes = reinterpret_cast<const uint8_t *>(&snapshot);
  uint32_t crc = 0xFFFFFFFFUL;
  for (size_t i = 0; i < offsetof(Snapshot, crc32); ++i) {
    crc ^= bytes[i];
    for (uint8_t bit = 0; bit < 8; ++bit)
      crc = (crc >> 1) ^ ((crc & 1) ? 0xEDB88320UL : 0);
  }
  return ~crc;
}

static bool validSnapshot(const Snapshot &snapshot) {
  if (snapshot.version != kVersion || snapshot.sequence == 0 ||
      (snapshot.activeMask & ~kValidSlotMask) ||
      snapshot.crc32 != checksum(snapshot)) return false;
  for (uint8_t i = 0; i < kGroups; ++i)
    if (snapshot.lifeKm[i] < kMinLifeKm ||
        snapshot.lifeKm[i] > kMaxLifeKm) return false;
  for (uint8_t i = 0; i < kSlots; ++i) {
    const bool occupied = snapshot.activeMask & (uint64_t{1} << i);
    if (occupied ? !validVirtualKm(snapshot.baselineKm[i]) :
                   snapshot.baselineKm[i] != 0.0) return false;
  }
  return true;
}

static Result persist(Snapshot &candidate) {
  if (storageStatus != Result::Ok) return storageStatus;
  candidate.version = kVersion;
  candidate.sequence = state.sequence + 1;
  if (candidate.sequence == 0) candidate.sequence = 1;
  candidate.crc32 = checksum(candidate);
  if (preferences.putBytes("state", &candidate, sizeof(candidate)) !=
      sizeof(candidate)) {
    // The stored value may be unknown after a failed write. Require reboot
    // before another mutation rather than overwriting from stale RAM.
    storageStatus = Result::SaveFailed;
    return storageStatus;
  }
  Snapshot readback = {};
  if (preferences.getBytesLength("state") != sizeof(readback) ||
      preferences.getBytes("state", &readback, sizeof(readback)) !=
          sizeof(readback) ||
      memcmp(&candidate, &readback, sizeof(candidate)) != 0 ||
      !validSnapshot(readback)) {
    storageStatus = Result::SaveFailed;
    return storageStatus;
  }
  state = candidate;
  return Result::Ok;
}

}  // namespace

bool begin() {
  if (initAttempted) return ready();
  initAttempted = true;
  if (!preferences.begin("tyredata", false)) return false;
  if (!preferences.isKey("state")) {
    state = {};
    state.version = kVersion;
    for (uint8_t i = 0; i < kGroups; ++i)
      state.lifeKm[i] = kDefaultLifeKm;
    storageStatus = Result::Ok;
    return true;
  }
  Snapshot loaded = {};
  if (preferences.getBytesLength("state") != sizeof(loaded) ||
      preferences.getBytes("state", &loaded, sizeof(loaded)) !=
          sizeof(loaded) ||
      !validSnapshot(loaded)) {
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

bool snapshot(SnapshotView &out) {
  if (!ready()) return false;
  out.sequence = state.sequence;
  out.activeMask = state.activeMask;
  memcpy(out.baselineKm, state.baselineKm, sizeof(out.baselineKm));
  memcpy(out.lifeKm, state.lifeKm, sizeof(out.lifeKm));
  return true;
}

bool active(uint8_t slot) {
  return ready() && validSlot(slot) && (state.activeMask & slotBit(slot));
}

double travelledKm(uint8_t slot, double currentVirtualKm) {
  if (!active(slot) || !validVirtualKm(currentVirtualKm)) return 0.0;
  const double travelled = currentVirtualKm - state.baselineKm[slot - 1];
  return travelled > 0.0 ? travelled : 0.0;
}

bool distanceContinuity(double currentVirtualKm) {
  if (!ready() || !validVirtualKm(currentVirtualKm)) return false;
  for (uint8_t i = 0; i < kSlots; ++i)
    if ((state.activeMask & (uint64_t{1} << i)) &&
        currentVirtualKm + 0.000001 < state.baselineKm[i]) return false;
  return true;
}

uint32_t lifeKm(uint8_t group) {
  return ready() && group < kGroups ? state.lifeKm[group] : kDefaultLifeKm;
}

Result setLifeKm(uint8_t group, uint32_t km) {
  if (!ready()) return storageStatus;
  if (group >= kGroups || km < kMinLifeKm || km > kMaxLifeKm)
    return Result::InvalidValue;
  if (state.lifeKm[group] == km) return Result::Ok;
  Snapshot candidate = state;
  candidate.lifeKm[group] = km;
  return persist(candidate);
}

Result newTyres(uint64_t slotMask, double currentVirtualKm) {
  if (!ready()) return storageStatus;
  if (!validMask(slotMask)) return Result::InvalidSelection;
  if (!validVirtualKm(currentVirtualKm)) return Result::InvalidValue;
  Snapshot candidate = state;
  candidate.activeMask |= slotMask;
  for (uint8_t i = 0; i < kSlots; ++i)
    if (slotMask & (uint64_t{1} << i))
      candidate.baselineKm[i] = currentVirtualKm;
  return persist(candidate);
}

Result move(uint8_t source, uint8_t destination) {
  if (!ready()) return storageStatus;
  if (!validSlot(source) || !validSlot(destination) || source == destination)
    return Result::InvalidSlot;
  if (!(state.activeMask & slotBit(source))) return Result::MissingSource;
  if (state.activeMask & slotBit(destination))
    return Result::DestinationOccupied;
  Snapshot candidate = state;
  candidate.baselineKm[destination - 1] = candidate.baselineKm[source - 1];
  candidate.baselineKm[source - 1] = 0.0;
  candidate.activeMask &= ~slotBit(source);
  candidate.activeMask |= slotBit(destination);
  return persist(candidate);
}

Result swap(uint8_t first, uint8_t second) {
  if (!ready()) return storageStatus;
  if (!validSlot(first) || !validSlot(second) || first == second)
    return Result::InvalidSlot;
  if (!(state.activeMask & slotBit(first)) ||
      !(state.activeMask & slotBit(second))) return Result::MissingSource;
  Snapshot candidate = state;
  const double prior = candidate.baselineKm[first - 1];
  candidate.baselineKm[first - 1] = candidate.baselineKm[second - 1];
  candidate.baselineKm[second - 1] = prior;
  return persist(candidate);
}

Result clear(uint64_t slotMask) {
  if (!ready()) return storageStatus;
  if (!validMask(slotMask)) return Result::InvalidSelection;
  if (!(state.activeMask & slotMask)) return Result::Ok;
  Snapshot candidate = state;
  candidate.activeMask &= ~slotMask;
  for (uint8_t i = 0; i < kSlots; ++i)
    if (slotMask & (uint64_t{1} << i)) candidate.baselineKm[i] = 0.0;
  return persist(candidate);
}

}  // namespace tyre_state
