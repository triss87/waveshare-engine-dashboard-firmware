#pragma once

#include <stdint.h>

namespace tyre_state {

static constexpr uint8_t kSlots = 42;
static constexpr uint8_t kGroups = 5;
static constexpr uint32_t kDefaultLifeKm = 150000;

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
// that the saved virtual-distance baseline is current.
bool begin();
bool ready();
bool active(uint8_t slot);
double travelledKm(uint8_t slot, double currentVirtualKm);
// False if a saved tyre baseline is ahead of the current virtual odometer.
bool distanceContinuity(double currentVirtualKm);
uint32_t lifeKm(uint8_t group);

Result setLifeKm(uint8_t group, uint32_t km);
Result newTyres(uint64_t slotMask, double currentVirtualKm);
Result move(uint8_t source, uint8_t destination);
Result swap(uint8_t first, uint8_t second);
Result clear(uint64_t slotMask);

}  // namespace tyre_state
