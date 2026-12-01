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

// One row for each validated odometer change observed on CAN. Raw ECM totals
// keep the 5 m / 0.001 L resolution and are never trip-corrected. A missing
// clock or stale fuel total is represented by an empty CSV field.
struct OdometerEvent {
  uint32_t uptimeMs;
  uint32_t utcSeconds;
  uint32_t odometerRaw;
  uint32_t fuelRaw;
  bool fuelValid;
};

struct Stats {
  uint32_t written;
  uint32_t dropped;
  uint32_t writeFailures;
  uint32_t recoveredSegments;
  uint32_t queued;
  uint32_t odometerWritten;
  uint32_t odometerDropped;
  bool running;
  char activeFile[64];
  char activeOdometerFile[64];
};

// Call begin only after SD.begin and /logs creation have succeeded.
bool begin();
// Nonblocking; returns false if logging is stopped or its bounded queue is full.
bool submit(const Sample &sample);
bool submitOdometer(const OdometerEvent &event);
// Flushes and closes the active file. Only unmount SD after this succeeds.
bool stop(uint32_t timeoutMs = 5000);
Stats stats();

} // namespace storage_log
