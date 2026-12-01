#pragma once

#include <stdint.h>

// Submit one snapshot per second after SD has mounted. The writer owns its
// file and runs in a low-priority task, so the CAN and touch loop never waits
// for a card write. Values with unset validity bits are recorded but should
// not be interpreted as measurements by an importer.
namespace storage_log {

enum Valid : uint32_t {
  Speed = 1U << 0,
  Rpm = 1U << 1,
  FuelRate = 1U << 2,
  Odometer = 1U << 3,
  EngineFuelTotal = 1U << 4,
  Boost = 1U << 5,
  Battery = 1U << 6,
};

struct Sample {
  uint32_t uptimeMs;
  uint32_t utcSeconds; // Zero until a trustworthy clock is available.
  uint32_t validMask;
  double tripKm;
  double tripFuelLiters;
  double tripDefLiters;
  double odometerKm;
  double engineFuelTotalLiters;
  float speedKmH;
  float rpm;
  float fuelLitersPerHour;
  float boostKpa;
  float batteryVolts;
};

struct Stats {
  uint32_t written;
  uint32_t dropped;
  uint32_t writeFailures;
  uint32_t recoveredSegments;
  uint32_t queued;
  bool running;
  char activeFile[64];
};

// Call begin only after SD.begin and /logs creation have succeeded.
bool begin();
// Nonblocking; returns false if logging is stopped or its bounded queue is full.
bool submit(const Sample &sample);
// Flushes and closes the active file. Only unmount SD after this succeeds.
bool stop(uint32_t timeoutMs = 5000);
Stats stats();

} // namespace storage_log
