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
// Bound each HTTP read so CAN service is not held up by a whole-file transfer.
constexpr uint16_t kDownloadChunkBytes = 512U;

enum class ReadStatus : uint8_t { Ok, NotReady, Busy, OutOfRange, IoError };
struct ReadResult {
  ReadStatus status;
  uint32_t fileBytes;
  uint16_t bytesRead;
};

// A manual trip start can use the ECM odometer and total fuel captured at a
// whole-kilometre crossing. The lookup runs in the SD worker, not the UI loop.
enum class LookupStatus : uint8_t {
  Idle, Searching, Found, NotFound, MissingFuel, NotReady, IoError, TooOld
};
struct LookupResult {
  LookupStatus status;
  uint32_t odometerRaw;
  uint32_t fuelRaw;
};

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
  uint32_t removedLegacyFiles;
  uint32_t legacyRemovalFailures;
  uint32_t queued;
  uint32_t odometerWritten;
  uint32_t odometerDropped;
  bool running;
  bool fileReady; // Valid /logs/odometer-v1.bin exists on the mounted card.
  bool startupComplete; // File ready and one-time legacy cleanup verified.
  uint32_t fileBytes; // Cached byte length; no SD read is needed for the UI.
};

// Call begin only after SD.begin and /logs creation have succeeded.
bool begin();
// Nonblocking; returns false if logging is stopped or its bounded queue is full.
bool submitOdometer(const OdometerEvent &event);
// Flushes and closes the active file. Only unmount SD after this succeeds.
bool stop(uint32_t timeoutMs = 5000);
Stats stats();
// Reads at most one fixed-size chunk under the same SD mutex as the writer.
// The caller sends the returned bytes only after this function releases SD.
ReadResult readOdometerChunk(uint32_t offset, uint8_t *output);
// Search newest records first, reading no more than 5 MiB. Returns false if a
// lookup is already running or the SD logger is not ready.
bool requestLookup(uint32_t wholeKm);
LookupResult lookupResult();
// Discard any pending/result lookup. A later request may start immediately.
void cancelLookup();

} // namespace storage_log
