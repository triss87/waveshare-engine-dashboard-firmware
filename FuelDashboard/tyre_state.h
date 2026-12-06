#pragma once

#include <stdint.h>

namespace tyre_state {

static constexpr uint8_t kSlots = 42;
static constexpr uint8_t kGroups = 5;
static constexpr uint32_t kDefaultLifeKm = 150000;
static constexpr uint32_t kUnknownFittedOdometerRaw = 0xFFFFFFFFUL;

// Read-only copy of the verified NVS state. The sequence is the stable ID for
// a matching SD journal entry; slots 1..42 map to indexes 0..41.
struct SnapshotView {
  uint32_t sequence;
  uint64_t activeMask;
  double baselineKm[kSlots];
  uint32_t lifeKm[kGroups];
};

enum class Result : uint8_t {
  Ok,
  StorageUnavailable,
  Corrupt,
  InvalidSelection,
  InvalidSlot,
  InvalidValue,
  MissingSource,
  DestinationOccupied,
  SaveFailed,
};

// Slots 1..42 are permanent wheel-position IDs. The caller supplies the
// monotonic virtual distance tripExtras.longTerm.km, derived from confirmed
// ECM FEC1 odometer changes. Before NEW, save the trip snapshot and verify
// that the saved virtual-distance baseline is current. The raw ECM odometer
// is stored separately from that virtual baseline and follows the tyre when
// its record is moved or swapped. Older tyre records have an unknown fitted
// odometer until replaced with NEW.
bool begin();
bool ready();
bool snapshot(SnapshotView &out);
bool active(uint8_t slot);
double travelledKm(uint8_t slot, double currentVirtualKm);
// False for an empty position or a tyre fitted before odometer storage began.
bool fittedOdometerRaw(uint8_t slot, uint32_t &raw);
// False if a saved tyre baseline is ahead of the current virtual odometer.
bool distanceContinuity(double currentVirtualKm);
uint32_t lifeKm(uint8_t group);

Result setLifeKm(uint8_t group, uint32_t km);
Result newTyres(uint64_t slotMask, double currentVirtualKm,
                uint32_t ecmOdometerRaw);
Result move(uint8_t source, uint8_t destination);
Result swap(uint8_t first, uint8_t second);
Result clear(uint64_t slotMask);

}  // namespace tyre_state
