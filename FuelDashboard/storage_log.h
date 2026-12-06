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

// TRP1 trip archive. The 16-byte header is followed by fixed 160-byte
// records. Integers and IEEE-754 doubles are written little-endian, with a
// CRC32 over each record's first 156 bytes. A trip reset must not commit until
// the worker reports Written or AlreadyPresent for its stable transaction ID.
constexpr uint32_t kTripMagic = 0x31505254U; // Bytes "TRP1".
constexpr uint32_t kTripVersion = 1U;
constexpr uint32_t kTripHeaderBytes = 16U;
constexpr uint32_t kTripRecordBytes = 160U;

// DEF1 event journal. A 16-byte header precedes fixed 64-byte, CRC-protected
// events. A full refill closes one DEF interval; a top-up leaves it running.
// The first logged full refill is a calibration baseline. IDs must increase
// between events and stay unchanged when retrying an interrupted append.
constexpr uint32_t kDefMagic = 0x31464544U; // Bytes "DEF1".
constexpr uint32_t kDefVersion = 1U;
constexpr uint32_t kDefHeaderBytes = 16U;
constexpr uint32_t kDefRecordBytes = 64U;

enum class DefAction : uint8_t { FullRefill = 1, TopUp = 2 };
enum DefRecordFlags : uint16_t {
  DefOdometerValid = 1U << 0,
  DefPumpLitersValid = 1U << 1,
  DefUtcValid = 1U << 2,
};
struct DefRecord {
  uint32_t id; // Stable nonzero transaction ID.
  DefAction action;
  uint16_t flags;
  uint32_t utcSeconds; // Zero if unavailable.
  uint32_t odometerRaw; // Raw SPN 917; valid only with DefOdometerValid.
  uint32_t uptimeMs;
  uint64_t rawUsedMl; // Uncorrected UDA-derived interval tally.
  uint32_t pumpMl; // Actual added; zero when skipped at a full refill.
  uint32_t factorPpm; // Factor in force when this event was recorded.
};
enum class DefAppendStatus : uint8_t {
  Idle, Pending, Writing, Written, AlreadyPresent, NotReady, IoError,
  Conflict, Invalid
};
struct DefAppendResult {
  DefAppendStatus status;
  uint32_t id;
};

enum class DefHistoryStatus : uint8_t {
  Idle, Scanning, Ready, Insufficient, Invalid, TooLarge, NotReady, IoError
};
struct DefHistoryResult {
  DefHistoryStatus status;
  uint32_t fileBytes; // Snapshot size including DEF1 header.
  uint32_t scannedBytes;
  uint32_t records;
  uint32_t fullRefills;
  uint32_t topUps;
  uint32_t usableIntervals;
  uint32_t rejectedIntervals;
  uint32_t usedTopUps;
  uint32_t ignoredTopUps;
  uint32_t pendingTopUps; // Open interval not yet closed by a full refill.
  uint32_t latestFullId;
  uint32_t latestSampleFullId;
  uint32_t tailCrc32;
  uint64_t totalRawMl;
  uint64_t totalPumpMl; // Includes totalTopUpMl.
  uint64_t totalTopUpMl;
  uint32_t suggestedPpm; // Weighted actual/raw ratio, rounded to 1 ppm.
};

// TYR1 activity journal. The file has a 24-byte header: 16 bytes of format
// metadata plus this LCD's 64-bit eFuse MAC at offset 16. Fixed 400-byte
// post-change snapshots follow, each with a CRC32. Positions never change ID;
// movement changes the data stored at those positions. Sequence comes from
// the already-verified tyre NVS snapshot and is the upload idempotency key.
constexpr uint32_t kTyreMagic = 0x31525954U; // Bytes "TYR1".
constexpr uint32_t kTyreVersion = 1U;
constexpr uint32_t kTyreHeaderBytes = 24U;
constexpr uint32_t kTyreRecordBytes = 400U;
constexpr uint8_t kTyreSlots = 42U;
constexpr uint8_t kTyreGroups = 5U;

enum class TyreAction : uint8_t {
  New = 1, Move = 2, Swap = 3, Delete = 4, SetLife = 5,
  Recovery = 6 // One post-change snapshot after a missed SD append.
};

struct TyreRecord {
  uint32_t sequence;
  TyreAction action;
  uint8_t source; // Move/Swap: slot 1..42; SetLife: group 0..4; else zero.
  uint8_t destination; // Move/Swap: slot 1..42; else zero.
  uint64_t affectedMask; // New/Delete: selected slots; Move/Swap: both; else zero.
  uint32_t utcSeconds; // Zero if wall time is unavailable.
  uint32_t uptimeMs;
  double virtualKm; // Same monotonic trip distance used by tyre_state.
  uint64_t activeMask;
  double baselineKm[kTyreSlots];
  uint32_t lifeKm[kTyreGroups];
};

enum class TyreAppendStatus : uint8_t {
  Idle, Pending, Writing, Written, AlreadyPresent, NotReady, IoError,
  Conflict, Invalid
};
struct TyreAppendResult {
  TyreAppendStatus status;
  uint32_t sequence;
};

enum TripRecordFlags : uint16_t {
  TripStartOdometerValid = 1U << 0,
  TripEndOdometerValid = 1U << 1,
  TripStartFuelValid = 1U << 2,
  TripEndFuelValid = 1U << 3,
  TripStartTimeValid = 1U << 4,
  TripEndTimeValid = 1U << 5,
  TripPumpLitersValid = 1U << 6,
  TripFuelSplitEstimated = 1U << 7, // Earlier cut uses the current factor.
  TripPumpRevision = 1U << 8, // Same ID supersedes a pending no-pump record.
};

struct TripRecord {
  uint32_t id; // Stable nonzero ID, retained unchanged across reset retries.
  uint8_t tripIndex; // 0: Refuel Trip; 1/2: Point to Point; 3: TOP UP.
  uint16_t flags;
  uint32_t startUtcSeconds;
  uint32_t endUtcSeconds;
  uint32_t startOdometerRaw;
  uint32_t endOdometerRaw;
  uint32_t startFuelRaw;
  uint32_t endFuelRaw;
  uint32_t fuelFactorPpm;
  double distanceKm;
  double fuelLiters;
  double pumpLiters;
  char name[25];
  char from[25];
  char to[25];
};

enum class TripAppendStatus : uint8_t {
  Idle, Pending, Writing, Written, AlreadyPresent, NotReady, IoError,
  Conflict, Invalid
};
struct TripAppendResult {
  TripAppendStatus status;
  uint32_t id;
};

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
  uint32_t utcSeconds; // Time stored with the matched kilometre, or zero.
};

// Rebuild fuel calibration from the TRP1 archive without reading the card in
// the CAN/UI loop. Each Refuel Trip reset is a full-refill boundary, including
// a reset whose pump amount was skipped. Revisions of the same trip ID count
// once. TOP UP litres between full refills join the final fill's pump amount.
// A bad CRC/header fails the scan; an implausible numeric sample is counted
// as rejected and the next full-refill boundary can still be used.
enum class TripFuelHistoryStatus : uint8_t {
  Idle, Scanning, Ready, Insufficient, Invalid, TooLarge, NotReady, IoError
};
struct TripFuelHistoryResult {
  TripFuelHistoryStatus status;
  uint32_t fileBytes; // Snapshot size, including the 16-byte TRP1 header.
  uint32_t scannedBytes;
  uint32_t logicalRecords;
  uint32_t logicalRefuels;
  uint32_t logicalTopUps;
  uint32_t usableIntervals;
  uint32_t rejectedIntervals;
  uint32_t usedTopUps;
  uint32_t ignoredTopUps;
  uint32_t latestRefuelId;
  uint32_t latestSampleRefuelId;
  uint32_t tailCrc32; // Last physical record's CRC, or zero for an empty log.
  uint64_t totalRawMl;
  uint64_t totalPumpMl;
  uint64_t totalTopUpMl; // Included in totalPumpMl, not an additional amount.
  uint32_t suggestedPpm; // Weighted pump/raw ratio, rounded to 0.00001.
};

// One record for each observed integer-kilometre advance. Values are a snapshot
// of the same raw ECM counters shown in Lifespan at that instant.
struct OdometerEvent {
  uint32_t uptimeMs;
  uint32_t utcSeconds;
  uint32_t odometerRaw;
  uint32_t fuelRaw;
  bool fuelValid;
  uint32_t engineHoursRaw;
  bool engineHoursValid;
};

constexpr uint32_t kServiceHeaderBytes=24;
constexpr uint32_t kServiceRecordBytes=96;
struct ServiceRecord {
  uint32_t sequence,utcSeconds,uptimeMs,kind;
  uint32_t lastDateYmd[5],lastOdoKm[5],dueOdoKm[5];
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
  bool tripFileReady; // Valid /logs/tripdata.bin exists on the mounted card.
  uint32_t tripFileBytes; // Cached size, including the 16-byte header.
  bool defFileReady; // Valid /logs/defdata.bin header and tail.
  uint32_t defFileBytes; // Cached size, including the 16-byte header.
  bool tyreFileReady; // Valid /logs/tyredata.bin header and tail.
  uint32_t tyreFileBytes; // Cached size, including the 16-byte header.
  bool serviceFileReady;
  uint32_t serviceFileBytes,serviceLastSequence;
  bool telemetryFileReady;
  uint32_t telemetryFileBytes;
  uint32_t telemetryFirstOdometerSequence;
  uint32_t tyreLastSequence; // Last verified TYR1 record, zero if empty.
};

// Call begin only after SD.begin and /logs creation have succeeded.
bool begin();
// Nonblocking; returns false if logging is stopped or its bounded queue is full.
bool submitOdometer(const OdometerEvent &event);
// One pending archive at a time. Copies the snapshot and returns immediately.
// Do not clear/reset a trip until tripResult() reports Written or
// AlreadyPresent for the same ID. Reuse an identical snapshot on retry.
bool submitTrip(const TripRecord &record);
TripAppendResult tripResult();
// One pending DEF event at a time. A full refill's interval must be cleared
// only after defResult reports Written/AlreadyPresent for the same ID.
bool submitDef(const DefRecord &record);
DefAppendResult defResult();
// One pending tyre snapshot at a time. Never write directly from touch/CAN.
// A retry with an identical sequence and bytes is acknowledged once.
bool submitTyre(const TyreRecord &record);
TyreAppendResult tyreResult();
// Flushes and closes the active file. Only unmount SD after this succeeds.
bool stop(uint32_t timeoutMs = 5000);
Stats stats();
// Reads at most one fixed-size chunk under the same SD mutex as the writer.
// The caller sends the returned bytes only after this function releases SD.
ReadResult readOdometerChunk(uint32_t offset, uint8_t *output);
// TEL1: 24-byte device-bound header, 32-byte CRC records carrying
// sequence, UTC, odometer, fuel, uptime, raw engine hours, ODO1 index, CRC.
ReadResult readTelemetryChunk(uint32_t offset, uint8_t *output);
ReadResult readServiceRecordAt(uint32_t offset,uint8_t *output);
// Reads only the final fixed-size trip entry. No directory or file scan;
// caller sends bytes after the SD mutex has been released.
ReadResult readLatestTripRecord(uint8_t *output);
// Read the newest fixed-size TYR1 record under the card mutex. The result
// reports the file size observed while holding that same mutex.
ReadResult readLatestTyreRecord(uint8_t *output);
// Read one aligned TYR1 record at its file offset. This is used by the
// network sync worker to send the oldest unacknowledged change first.
ReadResult readTyreRecordAt(uint32_t fileOffset, uint8_t *output);
// Search newest records first, reading no more than 5 MiB. Returns false if a
// lookup is already running or the SD logger is not ready.
bool requestLookup(uint32_t wholeKm);
LookupResult lookupResult();
// Discard any pending/result lookup. A later request may start immediately.
void cancelLookup();
// Scan at most 5 MiB of tripdata.bin, in small worker-task reads. A second
// request is rejected while a scan is active; completed results may be read
// repeatedly. Ready requires at least one usable full-to-full interval.
bool requestTripFuelHistoryScan();
TripFuelHistoryResult tripFuelHistoryResult();
// Bounded 5 MiB worker-task scan. Ready needs at least one complete interval
// between full refills with a valid pump amount and plausible 0.5–2.0 ratio.
bool requestDefHistoryScan();
DefHistoryResult defHistoryResult();

} // namespace storage_log
