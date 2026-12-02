#pragma once

#include <stdint.h>

// Record observed whole-kilometre crossings after SD has mounted. The writer owns
// its file and runs in a low-priority task, so CAN and touch never wait for a
// card write.
namespace storage_log {

// ODO1 file format, all uint32_t values encoded explicitly little-endian.
// Header: magic, version, record length, reserved. Each following record:
// UTC seconds (0 if unavailable), raw SPN 917 odometer (0.005 km/count),
// raw ECM total fuel (0.001 L/count, sentinel if unavailable), uptime ms.
constexpr uint32_t kBinaryMagic = 0x314F444FU; // Bytes "ODO1".
constexpr uint32_t kBinaryVersion = 1U;
constexpr uint32_t kBinaryHeaderBytes = 16U;
constexpr uint32_t kBinaryRecordBytes = 16U;
constexpr uint32_t kMissingFuelRaw = UINT32_MAX;

// One record for each observed integer-kilometre advance. Values are a snapshot
// of the same raw ECM counters shown in Lifespan at that instant.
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
  uint32_t removedLegacyFiles;
  uint32_t legacyRemovalFailures;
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
bool submitOdometer(const OdometerEvent &event);
// Nonblocking card lock for a bounded on-screen file read. Open, read and
// close each File while holding it; never retain an open .part file afterward.
bool tryLockCard();
void unlockCard();
// Flushes and closes the active file. Only unmount SD after this succeeds.
bool stop(uint32_t timeoutMs = 5000);
Stats stats();

} // namespace storage_log
