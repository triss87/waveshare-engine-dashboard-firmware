#pragma once

#include <stdint.h>

// Record observed whole-kilometre crossings after SD has mounted. The writer owns
// its file and runs in a low-priority task, so CAN and touch never wait for a
// card write.
namespace storage_log {

// One row for each observed integer-kilometre advance. Values are a snapshot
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
