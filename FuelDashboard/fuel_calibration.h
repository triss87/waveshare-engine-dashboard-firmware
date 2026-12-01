#pragma once

#include <stdint.h>

namespace fuel_calibration {

// FD09 / SPN 5054 counts one millilitre per raw count. The caller must supply
// fresh, accepted ECM raw values and invalidate an interval on ECM rebaseline.
static constexpr uint32_t kMinimumFillMl = 100000;
static constexpr uint32_t kMaximumFillMl = 2500000;

enum class Result : uint8_t {
  Ok,
  StorageUnavailable,
  Corrupt,
  SaveFailed,
  InvalidRaw,
  InvalidActual,
  NoInterval,
  NoNewFuel,
  CounterRolledBack,
  RawAmountOutOfRange,
  FactorOutOfRange,
  HistoryFull,
  StaleProposal,
};

struct Snapshot {
  bool intervalActive;
  uint32_t baselineRaw;
  uint32_t sampleCount;
  uint64_t totalRawMl;
  uint64_t totalActualMl;
  // The last weighted proposal stays available until the owner applies it to
  // the separate main trip factor, even if that factor's NVS write fails.
  uint32_t suggestedPpm;
};

struct Proposal {
  uint32_t baseSequence;
  uint32_t baselineRaw;
  uint32_t endRaw;
  uint32_t suggestedPpm;
  uint64_t rawMl;
  uint64_t actualMl;
  uint64_t totalRawMl;
  uint64_t totalActualMl;
  uint32_t sampleCount;
};

bool begin();
bool ready();
Result health();
Snapshot snapshot();
// Start or restart a full-to-full interval without deleting prior samples.
Result startAt(uint32_t acceptedRaw);
// Skip a partial/unreliable refill. Advance the baseline without adding a
// sample or changing the suggested factor.
Result skipAt(uint32_t acceptedRaw);
// Clear an invalid interval after an ECM rebaseline; keep valid sample sums.
Result invalidateInterval();
// Explicitly discard sample history and start a fresh first interval.
Result resetHistoryAt(uint32_t acceptedRaw);
// Preview does not write NVS. The UI should show this proposal for confirmation.
Result preview(uint32_t acceptedEndRaw, double actualLitres, Proposal &out);
// Commit exactly the reviewed proposal and advance the interval baseline.
Result commit(const Proposal &reviewed);

}  // namespace fuel_calibration
