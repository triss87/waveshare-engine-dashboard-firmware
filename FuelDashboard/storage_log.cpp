#include "storage_log.h"
#include "maintenance_state.h"
#include <time.h>

#include <Arduino.h>
#include <Preferences.h>
#include <SD.h>
#include <freertos/FreeRTOS.h>
#include <freertos/queue.h>
#include <freertos/semphr.h>
#include <freertos/task.h>

#include <atomic>
#include <math.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

namespace storage_log {
namespace {

constexpr uint32_t kQueueDepth = 128;
constexpr uint32_t kOdometerFlushIntervalMs = 1000;
constexpr uint32_t kMaxLookupScanBytes = 5U * 1024U * 1024U;
constexpr uint16_t kLookupChunkBytes = 1024U; // Whole 16-byte records only.
constexpr uint32_t kMaxTripHistoryScanBytes = 5U * 1024U * 1024U;
constexpr uint32_t kMaxDefHistoryScanBytes = 5U * 1024U * 1024U;
constexpr uint16_t kDefHistoryChunkBytes = 8U * kDefRecordBytes;
constexpr uint16_t kTripHistoryChunkRecords = 6U;
constexpr uint16_t kTripHistoryChunkBytes =
    kTripHistoryChunkRecords * kTripRecordBytes; // 960 bytes per SD read.
constexpr uint8_t kMaxPendingTopUps = 64;
constexpr uint32_t kMaximumEcmFuelRaw = 0xFB000000UL;
constexpr uint32_t kMinIntervalFuelMl = 100000U;
constexpr uint32_t kMaxIntervalFuelMl = 10000000U;
constexpr uint32_t kMaxSinglePumpMl = 10000000U;
constexpr uint32_t kMinHistoryFactorPpm = 900000U;
constexpr uint32_t kMaxHistoryFactorPpm = 1200000U;
constexpr char kBinaryPath[] = "/logs/odometer-v1.bin";
constexpr char kVfsBinaryPath[] = "/sdcard/logs/odometer-v1.bin";
constexpr char kTripPath[] = "/logs/tripdata.bin";
constexpr char kVfsTripPath[] = "/sdcard/logs/tripdata.bin";
constexpr char kDefPath[] = "/logs/defdata.bin";
constexpr char kVfsDefPath[] = "/sdcard/logs/defdata.bin";
constexpr char kTyrePath[] = "/logs/tyredata.bin";
constexpr char kVfsTyrePath[] = "/sdcard/logs/tyredata.bin";
constexpr uint32_t kTripRecordMagic = 0x31525054U; // Bytes "TPR1".
constexpr uint32_t kDefRecordMagic = 0x31524544U; // Bytes "DER1".
constexpr uint32_t kDefCrcOffset = kDefRecordBytes - 4U;
constexpr uint32_t kMaxDefPumpMl = 10000000U; // 10,000 L per entry.
constexpr uint64_t kMaxDefIntervalMl = 20000000ULL;
constexpr uint32_t kMinDefFactorPpm = 500000U;
constexpr uint32_t kMaxDefFactorPpm = 2000000U;
constexpr uint32_t kTyreSequenceOffset = 0U;
constexpr uint32_t kTyreActionOffset = 4U;
constexpr uint32_t kTyreAffectedMaskOffset = 8U;
constexpr uint32_t kTyreUtcOffset = 16U;
constexpr uint32_t kTyreUptimeOffset = 20U;
constexpr uint32_t kTyreVirtualKmOffset = 24U;
constexpr uint32_t kTyreActiveMaskOffset = 32U;
constexpr uint32_t kTyreBaselinesOffset = 40U;
constexpr uint32_t kTyreLifeOffset = kTyreBaselinesOffset + 8U * kTyreSlots;
constexpr uint32_t kTyreCrcOffset = kTyreLifeOffset + 4U * kTyreGroups;
static_assert(kTyreCrcOffset + 4U == kTyreRecordBytes,
              "TYR1 record offsets must total 400 bytes");
constexpr uint64_t kValidTyreMask = (uint64_t{1} << kTyreSlots) - 1U;
constexpr double kMaximumVirtualKm = 10000000.0;
constexpr char kLegacyNamespace[] = "sdlog";
constexpr char kLegacyMarker[] = "format";
constexpr uint32_t kCurrentLogFormat = 2U; // v1 was the segmented binary writer.

void putLe32(uint8_t *out, uint32_t value) {
  out[0] = static_cast<uint8_t>(value);
  out[1] = static_cast<uint8_t>(value >> 8);
  out[2] = static_cast<uint8_t>(value >> 16);
  out[3] = static_cast<uint8_t>(value >> 24);
}

uint32_t getLe32(const uint8_t *data) {
  return static_cast<uint32_t>(data[0]) |
         (static_cast<uint32_t>(data[1]) << 8) |
         (static_cast<uint32_t>(data[2]) << 16) |
         (static_cast<uint32_t>(data[3]) << 24);
}

uint64_t getLe64(const uint8_t *data) {
  return uint64_t(getLe32(data)) | (uint64_t(getLe32(data + 4)) << 32);
}

double getLeDouble(const uint8_t *data) {
  const uint64_t bits = getLe64(data);
  double value = 0;
  memcpy(&value, &bits, sizeof(value));
  return value;
}

void putLe16(uint8_t *out, uint16_t value) {
  out[0] = static_cast<uint8_t>(value);
  out[1] = static_cast<uint8_t>(value >> 8);
}

void putLe64(uint8_t *out, uint64_t value) {
  putLe32(out, static_cast<uint32_t>(value));
  putLe32(out + 4, static_cast<uint32_t>(value >> 32));
}

void putLeDouble(uint8_t *out, double value) {
  static_assert(sizeof(double) == sizeof(uint64_t), "TRP1 needs 64-bit double");
  uint64_t bits;
  memcpy(&bits, &value, sizeof(bits));
  putLe64(out, bits);
}

uint32_t recordCrc32(const uint8_t *data, size_t count) {
  uint32_t crc = UINT32_MAX;
  for (size_t i = 0; i < count; ++i) {
    crc ^= data[i];
    for (uint8_t bit = 0; bit < 8; ++bit)
      crc = (crc >> 1) ^ ((crc & 1U) ? 0xEDB88320U : 0U);
  }
  return ~crc;
}

void putTripText(uint8_t *out, const char *source) {
  // A fixed 25-byte slot, always NUL terminated and zero padded.
  for (size_t i = 0; i < 24 && source[i]; ++i) out[i] = source[i];
}

void encodeTripRecord(const TripRecord &source, uint8_t *out) {
  memset(out, 0, kTripRecordBytes);
  putLe32(out, kTripRecordMagic);              // 0
  putLe32(out + 4, source.id);                 // 4
  out[8] = source.tripIndex;
  putLe16(out + 10, source.flags);
  putLe32(out + 12, source.startUtcSeconds);
  putLe32(out + 16, source.endUtcSeconds);
  putLe32(out + 20, source.startOdometerRaw);
  putLe32(out + 24, source.endOdometerRaw);
  putLe32(out + 28, source.startFuelRaw);
  putLe32(out + 32, source.endFuelRaw);
  putLe32(out + 36, source.fuelFactorPpm);
  putLeDouble(out + 40, source.distanceKm);
  putLeDouble(out + 48, source.fuelLiters);
  putLeDouble(out + 56, source.pumpLiters);
  putTripText(out + 64, source.name);
  putTripText(out + 89, source.from);
  putTripText(out + 114, source.to);
  putLe32(out + 156, recordCrc32(out, 156));
}

bool validTripRecord(const uint8_t *record) {
  return getLe32(record) == kTripRecordMagic &&
         getLe32(record + 4) != 0 &&
         getLe32(record + 156) == recordCrc32(record, 156);
}

bool validDefInput(const DefRecord &source) {
  constexpr uint16_t kFlags = DefOdometerValid | DefPumpLitersValid |
      DefUtcValid;
  const bool pumpValid = source.flags & DefPumpLitersValid;
  return source.id != 0 &&
      (source.action == DefAction::FullRefill ||
       source.action == DefAction::TopUp) &&
      (source.flags & ~kFlags) == 0 &&
      (!(source.flags & DefUtcValid) || source.utcSeconds != 0) &&
      (!(source.flags & DefOdometerValid) ||
       source.odometerRaw != UINT32_MAX) &&
      source.rawUsedMl <= kMaxDefIntervalMl &&
      source.factorPpm >= kMinDefFactorPpm &&
      source.factorPpm <= kMaxDefFactorPpm &&
      (pumpValid ? (source.pumpMl > 0 &&
                    source.pumpMl <= kMaxDefPumpMl) :
                   source.pumpMl == 0) &&
      (source.action != DefAction::TopUp || pumpValid);
}

// 0 DER1, 4 ID, 8 action, 10 flags, 12 UTC, 16 raw odometer,
// 20 uptime, 24 raw DEF interval mL (u64), 32 pump mL, 36 factor ppm,
// 40..59 reserved zero, 60 CRC32 of bytes 0..59.
void encodeDefRecord(const DefRecord &source, uint8_t *out) {
  memset(out, 0, kDefRecordBytes);
  putLe32(out, kDefRecordMagic);
  putLe32(out + 4, source.id);
  out[8] = static_cast<uint8_t>(source.action);
  putLe16(out + 10, source.flags);
  putLe32(out + 12, source.utcSeconds);
  putLe32(out + 16, source.odometerRaw);
  putLe32(out + 20, source.uptimeMs);
  putLe64(out + 24, source.rawUsedMl);
  putLe32(out + 32, source.pumpMl);
  putLe32(out + 36, source.factorPpm);
  putLe32(out + kDefCrcOffset, recordCrc32(out, kDefCrcOffset));
}

bool validDefRecord(const uint8_t *record) {
  if (getLe32(record) != kDefRecordMagic ||
      getLe32(record + kDefCrcOffset) !=
          recordCrc32(record, kDefCrcOffset)) return false;
  for (uint32_t i = 40; i < kDefCrcOffset; ++i)
    if (record[i] != 0) return false;
  if (record[9] != 0) return false;
  DefRecord decoded = {};
  decoded.id = getLe32(record + 4);
  decoded.action = static_cast<DefAction>(record[8]);
  decoded.flags = static_cast<uint16_t>(record[10]) |
                  static_cast<uint16_t>(record[11]) << 8;
  decoded.utcSeconds = getLe32(record + 12);
  decoded.odometerRaw = getLe32(record + 16);
  decoded.uptimeMs = getLe32(record + 20);
  decoded.rawUsedMl = getLe64(record + 24);
  decoded.pumpMl = getLe32(record + 32);
  decoded.factorPpm = getLe32(record + 36);
  return validDefInput(decoded);
}

bool validTyreAction(TyreAction action) {
  return action >= TyreAction::New && action <= TyreAction::Recovery;
}

bool validTyreRecordInput(const TyreRecord &source) {
  if (!source.sequence || !validTyreAction(source.action) ||
      (source.affectedMask & ~kValidTyreMask) ||
      (source.activeMask & ~kValidTyreMask) ||
      !isfinite(source.virtualKm) || source.virtualKm < 0.0 ||
      source.virtualKm >= kMaximumVirtualKm) return false;
  switch (source.action) {
    case TyreAction::New:
    case TyreAction::Delete:
      if (!source.affectedMask || source.source || source.destination)
        return false;
      break;
    case TyreAction::Move:
    case TyreAction::Swap:
      if (source.source < 1 || source.source > kTyreSlots ||
          source.destination < 1 || source.destination > kTyreSlots ||
          source.source == source.destination ||
          source.affectedMask !=
              ((uint64_t{1} << (source.source - 1)) |
               (uint64_t{1} << (source.destination - 1)))) return false;
      break;
    case TyreAction::SetLife:
      if (source.source >= kTyreGroups || source.destination ||
          source.affectedMask) return false;
      break;
    case TyreAction::Recovery:
      if (source.source || source.destination || source.affectedMask)
        return false;
      break;
  }
  for (uint8_t i = 0; i < kTyreSlots; ++i) {
    const bool active = source.activeMask & (uint64_t{1} << i);
    if (active ? (!isfinite(source.baselineKm[i]) ||
                  source.baselineKm[i] < 0.0 ||
                  source.baselineKm[i] >= kMaximumVirtualKm) :
                 source.baselineKm[i] != 0.0) return false;
  }
  for (uint8_t i = 0; i < kTyreGroups; ++i)
    if (source.lifeKm[i] < 10 || source.lifeKm[i] > 1000000) return false;
  return true;
}

void encodeTyreRecord(const TyreRecord &source, uint8_t *out) {
  memset(out, 0, kTyreRecordBytes);
  putLe32(out + kTyreSequenceOffset, source.sequence);
  out[kTyreActionOffset] = static_cast<uint8_t>(source.action);
  out[kTyreActionOffset + 1] = source.source;
  out[kTyreActionOffset + 2] = source.destination;
  putLe64(out + kTyreAffectedMaskOffset, source.affectedMask);
  putLe32(out + kTyreUtcOffset, source.utcSeconds);
  putLe32(out + kTyreUptimeOffset, source.uptimeMs);
  putLeDouble(out + kTyreVirtualKmOffset, source.virtualKm);
  putLe64(out + kTyreActiveMaskOffset, source.activeMask);
  for (uint8_t i = 0; i < kTyreSlots; ++i)
    putLeDouble(out + kTyreBaselinesOffset + 8U * i,
                source.baselineKm[i]);
  for (uint8_t i = 0; i < kTyreGroups; ++i)
    putLe32(out + kTyreLifeOffset + 4U * i, source.lifeKm[i]);
  putLe32(out + kTyreCrcOffset, recordCrc32(out, kTyreCrcOffset));
}

bool validTyreRecord(const uint8_t *record) {
  if (getLe32(record + kTyreCrcOffset) !=
          recordCrc32(record, kTyreCrcOffset) ||
      record[kTyreActionOffset + 3] != 0) return false;
  TyreRecord decoded = {};
  decoded.sequence = getLe32(record + kTyreSequenceOffset);
  decoded.action = static_cast<TyreAction>(record[kTyreActionOffset]);
  decoded.source = record[kTyreActionOffset + 1];
  decoded.destination = record[kTyreActionOffset + 2];
  decoded.affectedMask = getLe64(record + kTyreAffectedMaskOffset);
  decoded.utcSeconds = getLe32(record + kTyreUtcOffset);
  decoded.uptimeMs = getLe32(record + kTyreUptimeOffset);
  decoded.virtualKm = getLeDouble(record + kTyreVirtualKmOffset);
  decoded.activeMask = getLe64(record + kTyreActiveMaskOffset);
  for (uint8_t i = 0; i < kTyreSlots; ++i)
    decoded.baselineKm[i] = getLeDouble(record + kTyreBaselinesOffset + 8U * i);
  for (uint8_t i = 0; i < kTyreGroups; ++i)
    decoded.lifeKm[i] = getLe32(record + kTyreLifeOffset + 4U * i);
  return validTyreRecordInput(decoded);
}

QueueHandle_t sampleQueue = nullptr;
SemaphoreHandle_t workerStopped = nullptr;
SemaphoreHandle_t cardMutex = nullptr;
TaskHandle_t workerHandle = nullptr;
File odometerFile;
uint32_t lastFlushMs = 0;
std::atomic<bool> isRunning{false};
std::atomic<bool> stopRequested{false};
portMUX_TYPE statsLock = portMUX_INITIALIZER_UNLOCKED;
Stats counters = {};
portMUX_TYPE lookupLock = portMUX_INITIALIZER_UNLOCKED;
LookupResult currentLookup = {LookupStatus::Idle, 0, 0};
uint32_t requestedLookupKm = 0;
uint32_t lookupGeneration = 0;

struct LookupScan {
  bool active;
  uint32_t wholeKm;
  uint32_t generation;
  uint32_t cursor; // One byte past the oldest record not yet inspected.
  uint32_t scannedBytes;
  uint32_t newerOdometerRaw;
  uint32_t newerFuelRaw;
  bool hasNewerOdometer;
  bool hasNewerFuel;
};
LookupScan lookupScan = {};
portMUX_TYPE tripHistoryLock = portMUX_INITIALIZER_UNLOCKED;
TripFuelHistoryResult currentTripHistory = {TripFuelHistoryStatus::Idle};
portMUX_TYPE defHistoryLock = portMUX_INITIALIZER_UNLOCKED;
DefHistoryResult currentDefHistory = {DefHistoryStatus::Idle};

struct DefHistoryScan {
  bool active;
  bool hasBaseline;
  uint32_t cursor;
  uint32_t lastId;
  uint32_t pendingTopUps;
  uint64_t pendingTopUpMl;
  DefHistoryResult result;
};
DefHistoryScan defHistoryScan = {};

struct PendingTopUp {
  uint32_t fuelRaw;
  uint32_t odometerRaw;
  uint32_t pumpMl;
};
struct TripHistoryScan {
  bool active;
  bool hasPendingRecord;
  bool hasBaseline;
  bool topUpOverflow;
  uint8_t pendingTopUpCount;
  uint32_t cursor;
  uint32_t baselineFuelRaw;
  uint32_t baselineOdometerRaw;
  uint32_t overflowMaxFuelRaw;
  uint32_t overflowMaxOdometerRaw;
  uint8_t pendingRecord[kTripRecordBytes];
  PendingTopUp pendingTopUps[kMaxPendingTopUps];
  TripFuelHistoryResult result;
};
TripHistoryScan tripHistoryScan = {};
portMUX_TYPE tripLock = portMUX_INITIALIZER_UNLOCKED;
TripRecord requestedTrip = {};
TripAppendResult currentTrip = {TripAppendStatus::Idle, 0};
portMUX_TYPE defLock = portMUX_INITIALIZER_UNLOCKED;
DefRecord requestedDef = {};
DefAppendResult currentDef = {DefAppendStatus::Idle, 0};
portMUX_TYPE tyreLock = portMUX_INITIALIZER_UNLOCKED;
TyreRecord requestedTyre = {};
TyreAppendResult currentTyre = {TyreAppendStatus::Idle, 0};

struct CardGuard {
  bool held;
  explicit CardGuard(TickType_t timeout = portMAX_DELAY)
      : held(cardMutex && xSemaphoreTake(cardMutex, timeout) == pdTRUE) {}
  ~CardGuard() { if (held) xSemaphoreGive(cardMutex); }
};

bool pendingLookup(uint32_t &wholeKm, uint32_t &generation) {
  portENTER_CRITICAL(&lookupLock);
  const bool pending = currentLookup.status == LookupStatus::Searching;
  if (pending) {
    wholeKm = requestedLookupKm;
    generation = lookupGeneration;
  }
  portEXIT_CRITICAL(&lookupLock);
  return pending;
}

void finishLookup(uint32_t generation, LookupStatus status,
                  uint32_t odometerRaw = 0,
                   uint32_t fuelRaw = 0,
                   uint32_t utcSeconds = 0) {
  lookupScan.active = false;
  portENTER_CRITICAL(&lookupLock);
  if (currentLookup.status == LookupStatus::Searching &&
      lookupGeneration == generation) {
    currentLookup.status = status;
    currentLookup.odometerRaw = odometerRaw;
    currentLookup.fuelRaw = fuelRaw;
    currentLookup.utcSeconds = utcSeconds;
  }
  portEXIT_CRITICAL(&lookupLock);
}

void countWritten(bool odometer = false) {
  portENTER_CRITICAL(&statsLock);
  ++counters.written;
  if (odometer) ++counters.odometerWritten;
  portEXIT_CRITICAL(&statsLock);
}

void countDropped(bool odometer = false) {
  portENTER_CRITICAL(&statsLock);
  ++counters.dropped;
  if (odometer) ++counters.odometerDropped;
  portEXIT_CRITICAL(&statsLock);
}

void countFailure() {
  portENTER_CRITICAL(&statsLock);
  ++counters.writeFailures;
  portEXIT_CRITICAL(&statsLock);
}

void countLegacyRemoved() {
  portENTER_CRITICAL(&statsLock);
  ++counters.removedLegacyFiles;
  portEXIT_CRITICAL(&statsLock);
}

void countLegacyFailure() {
  portENTER_CRITICAL(&statsLock);
  ++counters.legacyRemovalFailures;
  portEXIT_CRITICAL(&statsLock);
}

void setFileState(bool ready, uint32_t bytes) {
  portENTER_CRITICAL(&statsLock);
  counters.fileReady = ready;
  counters.fileBytes = bytes;
  if (!ready) counters.startupComplete = false;
  portEXIT_CRITICAL(&statsLock);
}

void setTripFileState(bool ready, uint32_t bytes) {
  portENTER_CRITICAL(&statsLock);
  counters.tripFileReady = ready;
  counters.tripFileBytes = bytes;
  portEXIT_CRITICAL(&statsLock);
}

void setDefFileState(bool ready, uint32_t bytes) {
  portENTER_CRITICAL(&statsLock);
  counters.defFileReady = ready;
  counters.defFileBytes = bytes;
  portEXIT_CRITICAL(&statsLock);
}

void setTyreFileState(bool ready, uint32_t bytes, uint32_t lastSequence) {
  portENTER_CRITICAL(&statsLock);
  counters.tyreFileReady = ready;
  counters.tyreFileBytes = bytes;
  counters.tyreLastSequence = lastSequence;
  portEXIT_CRITICAL(&statsLock);
}

void setStartupComplete(bool complete) {
  portENTER_CRITICAL(&statsLock);
  counters.startupComplete = complete && !stopRequested.load();
  portEXIT_CRITICAL(&statsLock);
}

bool hasPendingTrip() {
  portENTER_CRITICAL(&tripLock);
  const bool pending = currentTrip.status == TripAppendStatus::Pending;
  portEXIT_CRITICAL(&tripLock);
  return pending;
}

bool hasActiveTrip() {
  portENTER_CRITICAL(&tripLock);
  const bool active = currentTrip.status == TripAppendStatus::Pending ||
                      currentTrip.status == TripAppendStatus::Writing;
  portEXIT_CRITICAL(&tripLock);
  return active;
}

bool takePendingTrip(TripRecord &record) {
  portENTER_CRITICAL(&tripLock);
  const bool pending = currentTrip.status == TripAppendStatus::Pending;
  if (pending) {
    record = requestedTrip;
    currentTrip.status = TripAppendStatus::Writing;
  }
  portEXIT_CRITICAL(&tripLock);
  return pending;
}

void finishTrip(uint32_t id, TripAppendStatus status) {
  portENTER_CRITICAL(&tripLock);
  if (currentTrip.id == id && currentTrip.status == TripAppendStatus::Writing)
    currentTrip.status = status;
  portEXIT_CRITICAL(&tripLock);
}

bool hasPendingDef() {
  portENTER_CRITICAL(&defLock);
  const bool pending = currentDef.status == DefAppendStatus::Pending;
  portEXIT_CRITICAL(&defLock);
  return pending;
}

bool hasActiveDef() {
  portENTER_CRITICAL(&defLock);
  const bool active = currentDef.status == DefAppendStatus::Pending ||
                      currentDef.status == DefAppendStatus::Writing;
  portEXIT_CRITICAL(&defLock);
  return active;
}

bool takePendingDef(DefRecord &record) {
  portENTER_CRITICAL(&defLock);
  const bool pending = currentDef.status == DefAppendStatus::Pending;
  if (pending) {
    record = requestedDef;
    currentDef.status = DefAppendStatus::Writing;
  }
  portEXIT_CRITICAL(&defLock);
  return pending;
}

void finishDef(uint32_t id, DefAppendStatus status) {
  portENTER_CRITICAL(&defLock);
  if (currentDef.id == id && currentDef.status == DefAppendStatus::Writing)
    currentDef.status = status;
  portEXIT_CRITICAL(&defLock);
}

bool hasPendingTyre() {
  portENTER_CRITICAL(&tyreLock);
  const bool pending = currentTyre.status == TyreAppendStatus::Pending;
  portEXIT_CRITICAL(&tyreLock);
  return pending;
}

bool hasActiveTyre() {
  portENTER_CRITICAL(&tyreLock);
  const bool active = currentTyre.status == TyreAppendStatus::Pending ||
                      currentTyre.status == TyreAppendStatus::Writing;
  portEXIT_CRITICAL(&tyreLock);
  return active;
}

bool takePendingTyre(TyreRecord &record) {
  portENTER_CRITICAL(&tyreLock);
  const bool pending = currentTyre.status == TyreAppendStatus::Pending;
  if (pending) {
    record = requestedTyre;
    currentTyre.status = TyreAppendStatus::Writing;
  }
  portEXIT_CRITICAL(&tyreLock);
  return pending;
}

void finishTyre(uint32_t sequence, TyreAppendStatus status) {
  portENTER_CRITICAL(&tyreLock);
  if (currentTyre.sequence == sequence &&
      currentTyre.status == TyreAppendStatus::Writing)
    currentTyre.status = status;
  portEXIT_CRITICAL(&tyreLock);
}

bool isLegacyLog(const String &name) {
  if (name == "odometer-v1.bin") return false;
  const bool oldCsv =
      (name.startsWith("odometer-") || name.startsWith("drive-")) &&
      (name.endsWith(".csv") || name.endsWith(".part"));
  const bool segmentedBinary = name.startsWith("odometer-v1-") &&
      (name.endsWith(".bin") || name.endsWith(".part"));
  return oldCsv || segmentedBinary;
}

// Run once in the writer task. The persistent odometer-v1.bin file is already
// open and is excluded. Collect a bounded batch, close handles, then remove.
// Re-scan until none remain so FAT directory compaction cannot skip entries.
bool removeLegacyLogs() {
  CardGuard card;
  if (!card.held) { countLegacyFailure(); return false; }
  constexpr size_t kBatchSize = 16;
  char paths[kBatchSize][64];
  while (true) {
    size_t count = 0;
    uint32_t scanned = 0;
    File folder = SD.open("/logs");
    if (!folder || !folder.isDirectory()) {
      if (folder) folder.close();
      countLegacyFailure();
      return false;
    }
    File entry = folder.openNextFile();
    while (entry) {
      String name = entry.name();
      const bool regular = !entry.isDirectory();
      entry.close();
      if ((++scanned & 15U) == 0) vTaskDelay(1);
      const int slash = name.lastIndexOf('/');
      if (slash >= 0) name = name.substring(slash + 1);
      if (regular && isLegacyLog(name)) {
        const int length = snprintf(paths[count], sizeof(paths[count]),
                                    "/logs/%s", name.c_str());
        if (length < 0 || static_cast<size_t>(length) >= sizeof(paths[count])) {
          folder.close();
          countLegacyFailure();
          return false;
        }
        if (++count == kBatchSize) break;
      }
      entry = folder.openNextFile();
    }
    folder.close();
    if (SD.cardType() == CARD_NONE) { countLegacyFailure(); return false; }
    if (!count) return true;
    for (size_t i = 0; i < count; ++i) {
      if (!SD.remove(paths[i])) { countLegacyFailure(); return false; }
      countLegacyRemoved();
    }
    vTaskDelay(1); // Large legacy folders must not starve the idle watchdog.
  }
}

bool clearLegacyLogsOnce() {
  Preferences preferences;
  if (!preferences.begin(kLegacyNamespace, false)) {
    countLegacyFailure();
    return false;
  }
  if (preferences.getUInt(kLegacyMarker, 0) == kCurrentLogFormat) {
    preferences.end();
    return true;
  }
  if (!removeLegacyLogs()) {
    preferences.end();
    return false;
  }
  // Verify persistence before queued odometer records are appended.
  const bool marked =
      preferences.putUInt(kLegacyMarker, kCurrentLogFormat) == sizeof(uint32_t) &&
      preferences.getUInt(kLegacyMarker, 0) == kCurrentLogFormat;
  preferences.end();
  if (!marked) countLegacyFailure();
  return marked;
}

// The normal FAT VFS is mounted at /sdcard by mountSdStorage(). If power left
// a partial 16-byte tail, trim only that tail. Failure leaves the file intact
// and refuses appends; existing complete records remain readable.
bool validateOrCreateFile() {
  if (!SD.exists(kBinaryPath)) {
    File created = SD.open(kBinaryPath, FILE_WRITE);
    if (!created) { countFailure(); return false; }
    uint8_t header[kBinaryHeaderBytes] = {};
    putLe32(header, kBinaryMagic);
    putLe32(header + 4, kBinaryVersion);
    putLe32(header + 8, kBinaryRecordBytes);
    const bool wrote = created.write(header, sizeof(header)) == sizeof(header);
    created.flush();
    created.close();
    if (!wrote) { countFailure(); return false; }
  }
  File existing = SD.open(kBinaryPath, FILE_READ);
  if (!existing) { countFailure(); return false; }
  const size_t fileSize = existing.size();
  uint8_t header[kBinaryHeaderBytes];
  const bool valid = fileSize >= kBinaryHeaderBytes &&
      existing.read(header, sizeof(header)) == sizeof(header) &&
      getLe32(header) == kBinaryMagic &&
      getLe32(header + 4) == kBinaryVersion &&
      getLe32(header + 8) == kBinaryRecordBytes &&
      getLe32(header + 12) == 0;
  existing.close();
  if (!valid || fileSize > UINT32_MAX) { countFailure(); return false; }
  const uint32_t completeBytes = static_cast<uint32_t>(fileSize) -
      (static_cast<uint32_t>(fileSize) - kBinaryHeaderBytes) % kBinaryRecordBytes;
  if (completeBytes != fileSize) {
    if (::truncate(kVfsBinaryPath, completeBytes) != 0) {
      countFailure();
      return false;
    }
    File check = SD.open(kBinaryPath, FILE_READ);
    const bool aligned = check && check.size() == completeBytes;
    if (check) check.close();
    if (!aligned) { countFailure(); return false; }
  }
  return true;
}

bool openPersistentFile() {
  if (odometerFile) return true;
  if (!validateOrCreateFile()) return false;
  odometerFile = SD.open(kBinaryPath, FILE_APPEND);
  if (!odometerFile) { countFailure(); return false; }
  const size_t bytes = odometerFile.size();
  if (bytes > UINT32_MAX || bytes < kBinaryHeaderBytes ||
      (bytes - kBinaryHeaderBytes) % kBinaryRecordBytes != 0) {
    countFailure();
    odometerFile.close();
    return false;
  }
  setFileState(true, static_cast<uint32_t>(bytes));
  lastFlushMs = millis();
  return true;
}

// Only the fixed header and final record are inspected. A torn short append
// is trimmed; a complete record with a bad CRC is preserved for diagnosis and
// blocks further appends rather than silently discarding trip history.
bool validateOrCreateTripFile(uint32_t &bytes) {
  bytes = 0;
  if (!SD.exists(kTripPath)) {
    File created = SD.open(kTripPath, FILE_WRITE);
    if (!created) { countFailure(); return false; }
    uint8_t header[kTripHeaderBytes] = {};
    putLe32(header, kTripMagic);
    putLe32(header + 4, kTripVersion);
    putLe32(header + 8, kTripRecordBytes);
    const bool wrote = created.write(header, sizeof(header)) == sizeof(header);
    created.flush();
    created.close();
    if (!wrote) { countFailure(); return false; }
  }
  File reader = SD.open(kTripPath, FILE_READ);
  if (!reader) { countFailure(); return false; }
  const size_t size = reader.size();
  uint8_t header[kTripHeaderBytes];
  const bool valid = size >= kTripHeaderBytes && size <= UINT32_MAX &&
      reader.read(header, sizeof(header)) == sizeof(header) &&
      getLe32(header) == kTripMagic &&
      getLe32(header + 4) == kTripVersion &&
      getLe32(header + 8) == kTripRecordBytes &&
      getLe32(header + 12) == 0;
  reader.close();
  if (!valid) { countFailure(); return false; }

  uint32_t aligned = static_cast<uint32_t>(size);
  aligned -= (aligned - kTripHeaderBytes) % kTripRecordBytes;
  if (aligned != size) {
    if (::truncate(kVfsTripPath, aligned) != 0) {
      countFailure();
      return false;
    }
  }
  if (aligned > kTripHeaderBytes) {
    reader = SD.open(kTripPath, FILE_READ);
    uint8_t tail[kTripRecordBytes];
    const bool tailValid = reader && reader.size() == aligned &&
        reader.seek(aligned - kTripRecordBytes) &&
        reader.read(tail, sizeof(tail)) == sizeof(tail) &&
        validTripRecord(tail);
    if (reader) reader.close();
    if (!tailValid) { countFailure(); return false; }
  }
  bytes = aligned;
  return true;
}

// Inspect only DEF1's header and final record. Trim a torn short append, but
// preserve a complete bad-CRC record and block further writes for diagnosis.
bool validateOrCreateDefFile(uint32_t &bytes) {
  bytes = 0;
  if (!SD.exists(kDefPath)) {
    File created = SD.open(kDefPath, FILE_WRITE);
    if (!created) { countFailure(); return false; }
    uint8_t header[kDefHeaderBytes] = {};
    putLe32(header, kDefMagic);
    putLe32(header + 4, kDefVersion);
    putLe32(header + 8, kDefRecordBytes);
    const bool wrote = created.write(header, sizeof(header)) == sizeof(header);
    created.flush();
    created.close();
    if (!wrote) { countFailure(); return false; }
  }
  File reader = SD.open(kDefPath, FILE_READ);
  if (!reader) { countFailure(); return false; }
  const size_t size = reader.size();
  uint8_t header[kDefHeaderBytes];
  const bool valid = size >= kDefHeaderBytes && size <= UINT32_MAX &&
      reader.read(header, sizeof(header)) == sizeof(header) &&
      getLe32(header) == kDefMagic &&
      getLe32(header + 4) == kDefVersion &&
      getLe32(header + 8) == kDefRecordBytes &&
      getLe32(header + 12) == 0;
  reader.close();
  if (!valid) { countFailure(); return false; }

  uint32_t aligned = static_cast<uint32_t>(size);
  aligned -= (aligned - kDefHeaderBytes) % kDefRecordBytes;
  if (aligned != size && ::truncate(kVfsDefPath, aligned) != 0) {
    countFailure();
    return false;
  }
  reader = SD.open(kDefPath, FILE_READ);
  const bool sizeOk = reader && reader.size() == aligned;
  uint8_t tail[kDefRecordBytes];
  const bool tailOk = sizeOk &&
      (aligned == kDefHeaderBytes ||
       (reader.seek(aligned - kDefRecordBytes) &&
        reader.read(tail, sizeof(tail)) == sizeof(tail) &&
        validDefRecord(tail)));
  if (reader) reader.close();
  if (!tailOk) { countFailure(); return false; }
  bytes = aligned;
  return true;
}

// Check only the TYR1 header and final complete record. A torn partial tail
// is trimmed; a complete record with a bad CRC remains intact for recovery.
// This never scans the log or the card directory.
bool validateOrCreateTyreFile(uint32_t &bytes, uint32_t &lastSequence) {
  bytes = 0;
  lastSequence = 0;
  const uint64_t deviceId = ESP.getEfuseMac();
  if (!deviceId) { countFailure(); return false; }
  if (!SD.exists(kTyrePath)) {
    File created = SD.open(kTyrePath, FILE_WRITE);
    if (!created) { countFailure(); return false; }
    uint8_t header[kTyreHeaderBytes] = {};
    putLe32(header, kTyreMagic);
    putLe32(header + 4, kTyreVersion);
    putLe32(header + 8, kTyreRecordBytes);
    putLe64(header + 16, deviceId);
    const bool wrote = created.write(header, sizeof(header)) == sizeof(header);
    created.flush();
    created.close();
    if (!wrote) { countFailure(); return false; }
  }
  File reader = SD.open(kTyrePath, FILE_READ);
  if (!reader) { countFailure(); return false; }
  const size_t size = reader.size();
  uint8_t header[kTyreHeaderBytes];
  const bool valid = size >= kTyreHeaderBytes && size <= UINT32_MAX &&
      reader.read(header, sizeof(header)) == sizeof(header) &&
      getLe32(header) == kTyreMagic &&
      getLe32(header + 4) == kTyreVersion &&
      getLe32(header + 8) == kTyreRecordBytes &&
      getLe32(header + 12) == 0 &&
      getLe64(header + 16) == deviceId;
  reader.close();
  if (!valid) { countFailure(); return false; }

  uint32_t aligned = static_cast<uint32_t>(size);
  aligned -= (aligned - kTyreHeaderBytes) % kTyreRecordBytes;
  if (aligned != size && ::truncate(kVfsTyrePath, aligned) != 0) {
    countFailure();
    return false;
  }
  reader = SD.open(kTyrePath, FILE_READ);
  const bool sizeOk = reader && reader.size() == aligned;
  uint8_t tail[kTyreRecordBytes];
  const bool tailOk = sizeOk &&
      (aligned == kTyreHeaderBytes ||
       (reader.seek(aligned - kTyreRecordBytes) &&
        reader.read(tail, sizeof(tail)) == sizeof(tail) &&
        validTyreRecord(tail)));
  if (reader) reader.close();
  if (!tailOk) { countFailure(); return false; }
  bytes = aligned;
  if (aligned > kTyreHeaderBytes)
    lastSequence = getLe32(tail + kTyreSequenceOffset);
  return true;
}

bool isPumpRevisionOf(const uint8_t *oldRecord, const uint8_t *newRecord) {
  const uint16_t oldFlags = static_cast<uint16_t>(oldRecord[10]) |
                            (static_cast<uint16_t>(oldRecord[11]) << 8);
  const uint16_t newFlags = static_cast<uint16_t>(newRecord[10]) |
                            (static_cast<uint16_t>(newRecord[11]) << 8);
  constexpr uint16_t added = TripPumpLitersValid | TripPumpRevision;
  if ((oldFlags & added) || newFlags != (oldFlags | added)) return false;
  // Only the pump amount and its two flags may change. The archive boundary,
  // trip values, name, route and ID must still match the first flushed record.
  if (memcmp(oldRecord, newRecord, 10) != 0 ||
      memcmp(oldRecord + 12, newRecord + 12, 44) != 0 ||
      memcmp(oldRecord + 64, newRecord + 64, 92) != 0) return false;
  for (uint8_t i = 56; i < 64; ++i)
    if (oldRecord[i] != 0) return false;
  return true;
}

bool historyRequested() {
  portENTER_CRITICAL(&tripHistoryLock);
  const bool requested =
      currentTripHistory.status == TripFuelHistoryStatus::Scanning;
  portEXIT_CRITICAL(&tripHistoryLock);
  return requested;
}

void publishTripHistory() {
  portENTER_CRITICAL(&tripHistoryLock);
  if (currentTripHistory.status == TripFuelHistoryStatus::Scanning)
    currentTripHistory = tripHistoryScan.result;
  portEXIT_CRITICAL(&tripHistoryLock);
}

void finishTripHistory(TripFuelHistoryStatus status) {
  tripHistoryScan.active = false;
  tripHistoryScan.result.status = status;
  portENTER_CRITICAL(&tripHistoryLock);
  if (currentTripHistory.status == TripFuelHistoryStatus::Scanning)
    currentTripHistory = tripHistoryScan.result;
  portEXIT_CRITICAL(&tripHistoryLock);
}

bool defHistoryRequested() {
  portENTER_CRITICAL(&defHistoryLock);
  const bool requested =
      currentDefHistory.status == DefHistoryStatus::Scanning;
  portEXIT_CRITICAL(&defHistoryLock);
  return requested;
}

void publishDefHistory() {
  portENTER_CRITICAL(&defHistoryLock);
  if (currentDefHistory.status == DefHistoryStatus::Scanning)
    currentDefHistory = defHistoryScan.result;
  portEXIT_CRITICAL(&defHistoryLock);
}

void finishDefHistory(DefHistoryStatus status) {
  defHistoryScan.active = false;
  defHistoryScan.result.status = status;
  defHistoryScan.result.pendingTopUps = defHistoryScan.pendingTopUps;
  portENTER_CRITICAL(&defHistoryLock);
  if (currentDefHistory.status == DefHistoryStatus::Scanning)
    currentDefHistory = defHistoryScan.result;
  portEXIT_CRITICAL(&defHistoryLock);
}

bool consumeDefHistoryRecord(const uint8_t *record) {
  DefHistoryScan &scan = defHistoryScan;
  DefHistoryResult &result = scan.result;
  const uint32_t id = getLe32(record + 4);
  if (id <= scan.lastId) return false;
  scan.lastId = id;
  ++result.records;
  result.tailCrc32 = getLe32(record + kDefCrcOffset);
  const DefAction action = static_cast<DefAction>(record[8]);
  const uint16_t flags = static_cast<uint16_t>(record[10]) |
                         static_cast<uint16_t>(record[11]) << 8;
  const uint32_t pumpMl = getLe32(record + 32);
  if (action == DefAction::TopUp) {
    ++result.topUps;
    if (!scan.hasBaseline) {
      ++result.ignoredTopUps;
    } else {
      ++scan.pendingTopUps;
      scan.pendingTopUpMl += pumpMl;
    }
    result.pendingTopUps = scan.pendingTopUps;
    return true;
  }

  ++result.fullRefills;
  result.latestFullId = id;
  if (!scan.hasBaseline) {
    // The first full refill establishes equal tank levels; its raw tally may
    // cover a partially observed interval, so it cannot calibrate DEF.
    scan.hasBaseline = true;
  } else {
    const uint64_t rawMl = getLe64(record + 24);
    const uint64_t actualMl = scan.pendingTopUpMl + pumpMl;
    const bool pumpValid = flags & DefPumpLitersValid;
    const bool plausible = pumpValid && rawMl != 0 &&
        actualMl >= (rawMl + 1) / 2 && actualMl <= rawMl * 2 &&
        result.totalRawMl <= UINT64_MAX - rawMl &&
        result.totalPumpMl <= UINT64_MAX - actualMl &&
        result.totalTopUpMl <= UINT64_MAX - scan.pendingTopUpMl;
    if (plausible) {
      result.totalRawMl += rawMl;
      result.totalPumpMl += actualMl;
      result.totalTopUpMl += scan.pendingTopUpMl;
      result.usedTopUps += scan.pendingTopUps;
      ++result.usableIntervals;
      result.latestSampleFullId = id;
      result.suggestedPpm = static_cast<uint32_t>(
          (result.totalPumpMl * 1000000ULL + result.totalRawMl / 2) /
          result.totalRawMl);
    } else {
      ++result.rejectedIntervals;
      result.ignoredTopUps += scan.pendingTopUps;
    }
  }
  scan.pendingTopUps = 0;
  scan.pendingTopUpMl = 0;
  result.pendingTopUps = 0;
  return true;
}

bool validHistoryRecord(const uint8_t *record) {
  constexpr uint16_t knownFlags = TripStartOdometerValid |
      TripEndOdometerValid | TripStartFuelValid | TripEndFuelValid |
      TripStartTimeValid | TripEndTimeValid | TripPumpLitersValid |
      TripFuelSplitEstimated | TripPumpRevision;
  const uint8_t index = record[8];
  const uint16_t flags = uint16_t(record[10]) | (uint16_t(record[11]) << 8);
  return validTripRecord(record) && index < 4 && record[9] == 0 &&
      (flags & ~knownFlags) == 0 &&
      (!(flags & TripPumpRevision) ||
       (index == 0 && (flags & TripPumpLitersValid))) &&
      (index != 3 ||
       ((flags & (TripPumpLitersValid | TripEndFuelValid |
                  TripEndOdometerValid)) ==
        (TripPumpLitersValid | TripEndFuelValid | TripEndOdometerValid)));
}

bool validPumpMl(const uint8_t *record, uint32_t &pumpMl) {
  const double liters = getLeDouble(record + 56);
  if (!isfinite(liters) || liters <= 0.0 ||
      liters > double(kMaxSinglePumpMl) / 1000.0) return false;
  const uint64_t rounded = static_cast<uint64_t>(llround(liters * 1000.0));
  if (!rounded || rounded > kMaxSinglePumpMl) return false;
  pumpMl = static_cast<uint32_t>(rounded);
  return true;
}

bool afterBaseline(const PendingTopUp &topUp, const TripHistoryScan &scan) {
  return topUp.fuelRaw >= scan.baselineFuelRaw &&
         topUp.odometerRaw >= scan.baselineOdometerRaw;
}

void rememberOverflowTopUp(TripHistoryScan &scan, uint32_t fuelRaw,
                           uint32_t odometerRaw) {
  if (fuelRaw > scan.overflowMaxFuelRaw)
    scan.overflowMaxFuelRaw = fuelRaw;
  if (odometerRaw > scan.overflowMaxOdometerRaw)
    scan.overflowMaxOdometerRaw = odometerRaw;
}

bool consumeLogicalHistoryRecord(const uint8_t *record) {
  TripHistoryScan &scan = tripHistoryScan;
  TripFuelHistoryResult &result = scan.result;
  ++result.logicalRecords;
  const uint8_t index = record[8];
  const uint16_t flags = uint16_t(record[10]) | (uint16_t(record[11]) << 8);
  const uint32_t id = getLe32(record + 4);

  if (index == 3) {
    ++result.logicalTopUps;
    uint32_t pumpMl = 0;
    const uint32_t fuelRaw = getLe32(record + 32);
    const uint32_t odometerRaw = getLe32(record + 24);
    if (!validPumpMl(record, pumpMl) || fuelRaw >= kMaximumEcmFuelRaw ||
        odometerRaw >= kMaximumEcmFuelRaw) {
      // Its litres or position are unknown. Skipping it could make a later
      // full-to-full interval look like the ECM used too much fuel.
      return false;
    }
    if (scan.hasBaseline &&
        (fuelRaw < scan.baselineFuelRaw ||
         odometerRaw < scan.baselineOdometerRaw)) {
      // Older or disagreeing counters cannot safely place this top-up in the
      // current interval, even when the record was appended later.
      return false;
    }
    if (scan.topUpOverflow) {
      rememberOverflowTopUp(scan, fuelRaw, odometerRaw);
      ++result.ignoredTopUps;
      return true;
    }
    if (scan.pendingTopUpCount >= kMaxPendingTopUps) {
      // This interval cannot be measured without holding more top-ups in RAM.
      // Discard its amounts and resume only after a full boundary beyond all
      // discarded snapshots, including any later backdated full refill.
      for (uint8_t i = 0; i < scan.pendingTopUpCount; ++i)
        rememberOverflowTopUp(scan, scan.pendingTopUps[i].fuelRaw,
                              scan.pendingTopUps[i].odometerRaw);
      rememberOverflowTopUp(scan, fuelRaw, odometerRaw);
      result.ignoredTopUps += uint32_t(scan.pendingTopUpCount) + 1U;
      scan.pendingTopUpCount = 0;
      scan.topUpOverflow = true;
      return true;
    }
    scan.pendingTopUps[scan.pendingTopUpCount++] =
        {fuelRaw, odometerRaw, pumpMl};
    return true;
  }

  if (index != 0) return true;
  ++result.logicalRefuels;
  result.latestRefuelId = id;
  const uint32_t fuelRaw = getLe32(record + 32);
  const uint32_t odometerRaw = getLe32(record + 24);
  if (scan.topUpOverflow) {
    ++result.rejectedIntervals;
    if ((flags & (TripEndFuelValid | TripEndOdometerValid)) ==
            (TripEndFuelValid | TripEndOdometerValid) &&
        fuelRaw < kMaximumEcmFuelRaw &&
        odometerRaw < kMaximumEcmFuelRaw) {
      scan.baselineFuelRaw = fuelRaw;
      scan.baselineOdometerRaw = odometerRaw;
      scan.hasBaseline = true;
      if (fuelRaw >= scan.overflowMaxFuelRaw &&
          odometerRaw >= scan.overflowMaxOdometerRaw) {
        scan.topUpOverflow = false;
        scan.overflowMaxFuelRaw = 0;
        scan.overflowMaxOdometerRaw = 0;
      }
    } else {
      scan.hasBaseline = false;
    }
    return true;
  }
  if ((flags & (TripEndFuelValid | TripEndOdometerValid)) !=
          (TripEndFuelValid | TripEndOdometerValid) ||
      fuelRaw >= kMaximumEcmFuelRaw ||
      odometerRaw >= kMaximumEcmFuelRaw) {
    if (scan.pendingTopUpCount) return false;
    scan.hasBaseline = false;
    ++result.rejectedIntervals;
    return true;
  }

  if (scan.hasBaseline &&
      (fuelRaw < scan.baselineFuelRaw ||
       odometerRaw < scan.baselineOdometerRaw)) {
    if (scan.pendingTopUpCount) return false;
    // An ECM or odometer rebaseline starts a new calibration epoch.
    result.totalRawMl = 0;
    result.totalPumpMl = 0;
    result.totalTopUpMl = 0;
    result.usableIntervals = 0;
    result.usedTopUps = 0;
    result.latestSampleRefuelId = 0;
    result.suggestedPpm = 0;
    ++result.rejectedIntervals;
    scan.baselineFuelRaw = fuelRaw;
    scan.baselineOdometerRaw = odometerRaw;
    return true;
  }

  uint64_t intervalTopUpMl = 0;
  uint32_t intervalTopUps = 0;
  uint8_t kept = 0;
  for (uint8_t i = 0; i < scan.pendingTopUpCount; ++i) {
    const PendingTopUp topUp = scan.pendingTopUps[i];
    const bool fuelAtOrBefore = topUp.fuelRaw <= fuelRaw;
    const bool odometerAtOrBefore = topUp.odometerRaw <= odometerRaw;
    if (fuelAtOrBefore != odometerAtOrBefore) {
      // A boundary between the two snapshots cannot establish which side of
      // the full refill received this top-up.
      return false;
    }
    if (fuelAtOrBefore) {
      if (scan.hasBaseline && afterBaseline(topUp, scan)) {
        intervalTopUpMl += topUp.pumpMl;
        ++intervalTopUps;
      } else if (scan.hasBaseline) {
        // The top-up lies outside this full-to-full interval. Treat its
        // placement as ambiguous rather than undercounting actual litres.
        return false;
      } else {
        // The first full refill establishes a baseline; earlier top-ups
        // cannot contribute to a measured interval in this file.
        ++result.ignoredTopUps;
      }
    } else {
      scan.pendingTopUps[kept++] = topUp;
    }
  }
  scan.pendingTopUpCount = kept;

  if (scan.hasBaseline && (flags & TripPumpLitersValid)) {
    uint32_t finalPumpMl = 0;
    const uint64_t rawMl = uint64_t(fuelRaw - scan.baselineFuelRaw);
    const bool validAmount = validPumpMl(record, finalPumpMl);
    const uint64_t actualMl = intervalTopUpMl + finalPumpMl;
    const uint64_t individualPpm = rawMl ?
        (actualMl * 1000000ULL + rawMl / 2) / rawMl : 0;
    if (validAmount && rawMl >= kMinIntervalFuelMl &&
        rawMl <= kMaxIntervalFuelMl &&
        actualMl >= kMinIntervalFuelMl &&
        actualMl <= kMaxIntervalFuelMl &&
        individualPpm >= kMinHistoryFactorPpm &&
        individualPpm <= kMaxHistoryFactorPpm) {
      result.totalRawMl += rawMl;
      result.totalPumpMl += actualMl;
      result.totalTopUpMl += intervalTopUpMl;
      result.usedTopUps += intervalTopUps;
      ++result.usableIntervals;
      result.latestSampleRefuelId = id;
      // One part in 100000, expressed in the app's ppm convention.
      const uint64_t rounded =
          (result.totalPumpMl * 100000ULL + result.totalRawMl / 2) /
          result.totalRawMl;
      result.suggestedPpm = static_cast<uint32_t>(rounded * 10ULL);
    } else {
      ++result.rejectedIntervals;
      result.ignoredTopUps += intervalTopUps;
    }
  } else if (intervalTopUps) {
    // A skipped final-fill amount cannot close a measured interval.
    ++result.rejectedIntervals;
    result.ignoredTopUps += intervalTopUps;
  }
  scan.baselineFuelRaw = fuelRaw;
  scan.baselineOdometerRaw = odometerRaw;
  scan.hasBaseline = true;
  return true;
}

TripAppendStatus writeTrip(const TripRecord &record) {
  CardGuard card;
  if (!card.held) return TripAppendStatus::IoError;
  uint32_t size = 0;
  if (!validateOrCreateTripFile(size)) {
  setTripFileState(false, 0);
    return TripAppendStatus::IoError;
  }
  uint8_t encoded[kTripRecordBytes];
  encodeTripRecord(record, encoded);
  if (size > kTripHeaderBytes) {
    File reader = SD.open(kTripPath, FILE_READ);
    uint8_t tail[kTripRecordBytes];
    const bool read = reader && reader.seek(size - kTripRecordBytes) &&
        reader.read(tail, sizeof(tail)) == sizeof(tail);
    if (reader) reader.close();
    if (!read) { countFailure(); return TripAppendStatus::IoError; }
    if (getLe32(tail + 4) == record.id) {
      if (memcmp(tail, encoded, sizeof(tail)) == 0)
        return TripAppendStatus::AlreadyPresent;
      if (!isPumpRevisionOf(tail, encoded)) return TripAppendStatus::Conflict;
    }
  }
  if (size > UINT32_MAX - kTripRecordBytes) {
    countFailure();
    return TripAppendStatus::IoError;
  }
  File writer = SD.open(kTripPath, FILE_APPEND);
  if (!writer) { countFailure(); return TripAppendStatus::IoError; }
  const bool wrote = writer.size() == size &&
      writer.write(encoded, sizeof(encoded)) == sizeof(encoded);
  writer.flush();
  writer.close();
  if (!wrote) { countFailure(); return TripAppendStatus::IoError; }
  // Arduino File::flush has no error return. Reopen and verify the last record
  // before acknowledging a reset. This is the strongest check the API offers.
  File verify = SD.open(kTripPath, FILE_READ);
  uint8_t tail[kTripRecordBytes];
  const bool verified = verify && verify.size() == size + kTripRecordBytes &&
      verify.seek(size) && verify.read(tail, sizeof(tail)) == sizeof(tail) &&
      memcmp(tail, encoded, sizeof(tail)) == 0;
  if (verify) verify.close();
  if (!verified) { countFailure(); return TripAppendStatus::IoError; }
  setTripFileState(true, size + kTripRecordBytes);
  countWritten();
  return TripAppendStatus::Written;
}

DefAppendStatus writeDef(const DefRecord &record) {
  CardGuard card;
  if (!card.held) return DefAppendStatus::IoError;
  uint32_t size = 0;
  if (!validateOrCreateDefFile(size)) {
    setDefFileState(false, 0);
    return DefAppendStatus::IoError;
  }
  setDefFileState(true, size);
  uint8_t encoded[kDefRecordBytes];
  encodeDefRecord(record, encoded);
  if (size > kDefHeaderBytes) {
    File reader = SD.open(kDefPath, FILE_READ);
    uint8_t tail[kDefRecordBytes];
    const bool read = reader && reader.seek(size - kDefRecordBytes) &&
        reader.read(tail, sizeof(tail)) == sizeof(tail);
    if (reader) reader.close();
    if (!read) { countFailure(); return DefAppendStatus::IoError; }
    const uint32_t lastId = getLe32(tail + 4);
    if (record.id < lastId) return DefAppendStatus::Conflict;
    if (record.id == lastId)
      return memcmp(tail, encoded, sizeof(tail)) == 0 ?
          DefAppendStatus::AlreadyPresent : DefAppendStatus::Conflict;
  }
  if (size > UINT32_MAX - kDefRecordBytes) {
    countFailure();
    return DefAppendStatus::IoError;
  }
  File writer = SD.open(kDefPath, FILE_APPEND);
  if (!writer) { countFailure(); return DefAppendStatus::IoError; }
  const bool wrote = writer.size() == size &&
      writer.write(encoded, sizeof(encoded)) == sizeof(encoded);
  writer.flush();
  writer.close();
  if (!wrote) { countFailure(); return DefAppendStatus::IoError; }
  File verify = SD.open(kDefPath, FILE_READ);
  uint8_t tail[kDefRecordBytes];
  const bool verified = verify && verify.size() == size + kDefRecordBytes &&
      verify.seek(size) && verify.read(tail, sizeof(tail)) == sizeof(tail) &&
      memcmp(tail, encoded, sizeof(tail)) == 0;
  if (verify) verify.close();
  if (!verified) { countFailure(); return DefAppendStatus::IoError; }
  setDefFileState(true, size + kDefRecordBytes);
  countWritten();
  return DefAppendStatus::Written;
}

TyreAppendStatus writeTyre(const TyreRecord &record) {
  CardGuard card;
  if (!card.held) return TyreAppendStatus::IoError;
  uint32_t size = 0;
  uint32_t lastSequence = 0;
  if (!validateOrCreateTyreFile(size, lastSequence)) {
    setTyreFileState(false, 0, 0);
    return TyreAppendStatus::IoError;
  }
  setTyreFileState(true, size, lastSequence);
  uint8_t encoded[kTyreRecordBytes];
  encodeTyreRecord(record, encoded);
  if (size > kTyreHeaderBytes) {
    if (record.sequence < lastSequence) return TyreAppendStatus::Conflict;
    if (record.sequence == lastSequence) {
      File reader = SD.open(kTyrePath, FILE_READ);
      uint8_t tail[kTyreRecordBytes];
      const bool read = reader && reader.seek(size - kTyreRecordBytes) &&
          reader.read(tail, sizeof(tail)) == sizeof(tail);
      if (reader) reader.close();
      if (!read) { countFailure(); return TyreAppendStatus::IoError; }
      return memcmp(tail, encoded, sizeof(tail)) == 0 ?
          TyreAppendStatus::AlreadyPresent : TyreAppendStatus::Conflict;
    }
  }
  if (size > UINT32_MAX - kTyreRecordBytes) {
    countFailure();
    return TyreAppendStatus::IoError;
  }
  File writer = SD.open(kTyrePath, FILE_APPEND);
  if (!writer) { countFailure(); return TyreAppendStatus::IoError; }
  const bool wrote = writer.size() == size &&
      writer.write(encoded, sizeof(encoded)) == sizeof(encoded);
  writer.flush();
  writer.close();
  if (!wrote) { countFailure(); return TyreAppendStatus::IoError; }
  // A flushed append is acknowledged only after a bounded tail readback.
  File verify = SD.open(kTyrePath, FILE_READ);
  uint8_t tail[kTyreRecordBytes];
  const bool verified = verify && verify.size() == size + kTyreRecordBytes &&
      verify.seek(size) && verify.read(tail, sizeof(tail)) == sizeof(tail) &&
      memcmp(tail, encoded, sizeof(tail)) == 0;
  if (verify) verify.close();
  if (!verified) { countFailure(); return TyreAppendStatus::IoError; }
  setTyreFileState(true, size + kTyreRecordBytes, record.sequence);
  countWritten();
  return TyreAppendStatus::Written;
}

constexpr char kTelemetryPath[] = "/logs/telemetry-v1.bin";
constexpr char kVfsTelemetryPath[] = "/sdcard/logs/telemetry-v1.bin";
uint32_t capturedHoursIndex = 0;
uint32_t capturedHoursRaw = UINT32_MAX;

void publishTelemetry(bool ready, uint32_t bytes, uint32_t firstIndex) {
  portENTER_CRITICAL(&statsLock);
  counters.telemetryFileReady = ready;
  counters.telemetryFileBytes = bytes;
  counters.telemetryFirstOdometerSequence = firstIndex;
  portEXIT_CRITICAL(&statsLock);
}

// Runs only in the SD worker. Finish each combined record before taking the
// next kilometre event. A crash orphan is recovered with hours unavailable,
// never with an engine-hours value sampled later in time.
bool serviceTelemetry() {
  static uint32_t completedOdoCount = UINT32_MAX;
  uint32_t observedBytes; bool ready;
  portENTER_CRITICAL(&statsLock);observedBytes=counters.fileBytes;ready=counters.telemetryFileReady;portEXIT_CRITICAL(&statsLock);
  if(ready && observedBytes>=16 && completedOdoCount==(observedBytes-16)/16)return true;
  CardGuard card;
  if (!card.held || !odometerFile) return false;
  uint32_t odoBytes;
  portENTER_CRITICAL(&statsLock); odoBytes = counters.fileBytes; portEXIT_CRITICAL(&statsLock);
  const uint32_t odoCount = (odoBytes - kBinaryHeaderBytes) / kBinaryRecordBytes;
  uint8_t header[24] = {};
  putLe32(header, 0x314C4554U); putLe32(header + 4, 1); putLe32(header + 8, 32);
  putLe32(header + 12, odoCount); putLe64(header + 16, ESP.getEfuseMac());
  if (!SD.exists(kTelemetryPath)) {
    File created = SD.open(kTelemetryPath, FILE_WRITE);
    if (!created) return false;
    const bool written = created.write(header, 24) == 24;
    created.flush(); created.close(); if (!written) return false;
  }
  File reader = SD.open(kTelemetryPath, FILE_READ);
  if (!reader || reader.size() < 24 || reader.size() > UINT32_MAX || reader.read(header,24) != 24) { if(reader)reader.close(); return false; }
  if (getLe32(header) != 0x314C4554U || getLe32(header+4) != 1 ||
      getLe32(header+8) != 32 || getLe64(header+16) != ESP.getEfuseMac()) {reader.close();return false;}
  const uint32_t baseline = getLe32(header+12);
  uint32_t bytes = reader.size();
  const uint32_t aligned = 24 + ((bytes - 24) / 32) * 32;
  if (aligned != bytes) {
    reader.close(); if (::truncate(kVfsTelemetryPath, aligned) != 0) return false;
    reader = SD.open(kTelemetryPath, FILE_READ); if(!reader)return false; bytes=aligned;
  }
  const uint32_t records = (bytes - 24) / 32;
  uint32_t lastOdo = baseline, firstOdo = 0;
  uint8_t record[32] = {};
  if (records) {
    if (!reader.seek(24) || reader.read(record,32)!=32) {reader.close();return false;}
    firstOdo = getLe32(record+24);
    if(getLe32(record)!=1 || firstOdo!=baseline+1 || getLe32(record+28)!=recordCrc32(record,28)){reader.close();return false;}
    if (!reader.seek(bytes-32) || reader.read(record,32)!=32 ||
        getLe32(record)!=records || getLe32(record+28)!=recordCrc32(record,28)) {reader.close();return false;}
    lastOdo = getLe32(record+24);
    if(lastOdo!=baseline+records){reader.close();return false;}
  }
  reader.close();
  if (lastOdo > odoCount) return false;
  publishTelemetry(true,bytes,firstOdo);
  if (lastOdo == odoCount) {completedOdoCount=odoCount;return true;}
  const uint32_t nextOdo=lastOdo+1;
  odometerFile.flush();
  File original=SD.open(kBinaryPath,FILE_READ);
  if(!original || !original.seek(16+(nextOdo-1)*16) || original.read(record+4,16)!=16){if(original)original.close();return false;}
  original.close(); putLe32(record,records+1);
  putLe32(record+20,nextOdo==capturedHoursIndex?capturedHoursRaw:UINT32_MAX);
  putLe32(record+24,nextOdo); putLe32(record+28,recordCrc32(record,28));
  File out=SD.open(kTelemetryPath,FILE_APPEND);if(!out)return false;
  const bool wrote=out.write(record,32)==32;out.flush();out.close();if(!wrote)return false;
  File verify=SD.open(kTelemetryPath,FILE_READ);uint8_t check[32];
  const bool valid=verify && verify.size()==bytes+32 && verify.seek(bytes) && verify.read(check,32)==32 && memcmp(check,record,32)==0;
  if(verify)verify.close();if(!valid)return false;
  publishTelemetry(true,bytes+32,firstOdo?firstOdo:nextOdo);
  if(nextOdo==odoCount)completedOdoCount=odoCount;
  return nextOdo==odoCount;
}

constexpr char kServicePath[]="/logs/servicedata.bin";
constexpr char kVfsServicePath[]="/sdcard/logs/servicedata.bin";
void setServiceFileState(bool ready,uint32_t bytes,uint32_t sequence){
 portENTER_CRITICAL(&statsLock);counters.serviceFileReady=ready;counters.serviceFileBytes=bytes;counters.serviceLastSequence=sequence;portEXIT_CRITICAL(&statsLock);
}
void encodeServiceRecord(const ServiceRecord &record,uint8_t *out){
 memset(out,0,kServiceRecordBytes);putLe32(out,record.sequence);putLe32(out+4,record.utcSeconds);putLe32(out+8,record.uptimeMs);putLe32(out+12,record.kind);
 for(unsigned i=0;i<5;++i){putLe32(out+16+i*12,record.lastDateYmd[i]);putLe32(out+20+i*12,record.lastOdoKm[i]);putLe32(out+24+i*12,record.dueOdoKm[i]);}
 putLe32(out+92,recordCrc32(out,92));
}
bool validServiceRecord(const uint8_t *record){
 if(!getLe32(record)||getLe32(record+92)!=recordCrc32(record,92)||(getLe32(record+12)!=1&&getLe32(record+12)!=2))return false;
 for(unsigned i=76;i<92;++i)if(record[i])return false;
 for(unsigned i=0;i<5;++i){maintenance_state::Entry entry={getLe32(record+16+i*12),getLe32(record+20+i*12),getLe32(record+24+i*12)};if(!maintenance_state::validEntry(entry))return false;}
 return true;
}
bool validateOrCreateServiceFile(uint32_t &bytes, uint32_t &lastSequence) {
  bytes = 0;
  lastSequence = 0;
  const uint64_t deviceId = ESP.getEfuseMac();
  if (!deviceId) { countFailure(); return false; }
  if (!SD.exists(kServicePath)) {
    File created = SD.open(kServicePath, FILE_WRITE);
    if (!created) { countFailure(); return false; }
    uint8_t header[kServiceHeaderBytes] = {};
    putLe32(header, 0x31565253U);
    putLe32(header + 4, 1U);
    putLe32(header + 8, kServiceRecordBytes);
    putLe64(header + 16, deviceId);
    const bool wrote = created.write(header, sizeof(header)) == sizeof(header);
    created.flush();
    created.close();
    if (!wrote) { countFailure(); return false; }
  }
  File reader = SD.open(kServicePath, FILE_READ);
  if (!reader) { countFailure(); return false; }
  const size_t size = reader.size();
  uint8_t header[kServiceHeaderBytes];
  const bool valid = size >= kServiceHeaderBytes && size <= UINT32_MAX &&
      reader.read(header, sizeof(header)) == sizeof(header) &&
      getLe32(header) == 0x31565253U &&
      getLe32(header + 4) == 1U &&
      getLe32(header + 8) == kServiceRecordBytes &&
      getLe32(header + 12) == 0 &&
      getLe64(header + 16) == deviceId;
  reader.close();
  if (!valid) { countFailure(); return false; }

  uint32_t aligned = static_cast<uint32_t>(size);
  aligned -= (aligned - kServiceHeaderBytes) % kServiceRecordBytes;
  if (aligned != size && ::truncate(kVfsServicePath, aligned) != 0) {
    countFailure();
    return false;
  }
  reader = SD.open(kServicePath, FILE_READ);
  const bool sizeOk = reader && reader.size() == aligned;
  uint8_t tail[kServiceRecordBytes];
  const bool tailOk = sizeOk &&
      (aligned == kServiceHeaderBytes ||
       (reader.seek(aligned - kServiceRecordBytes) &&
        reader.read(tail, sizeof(tail)) == sizeof(tail) &&
        validServiceRecord(tail)));
  if (reader) reader.close();
  if (!tailOk) { countFailure(); return false; }
  bytes = aligned;
  if (aligned > kServiceHeaderBytes)
    lastSequence = getLe32(tail + kTyreSequenceOffset);
  return true;
}
bool writeService(const ServiceRecord &record) {
  CardGuard card;
  if (!card.held) return false;
  uint32_t size = 0;
  uint32_t lastSequence = 0;
  if (!validateOrCreateServiceFile(size, lastSequence)) {
    setServiceFileState(false, 0, 0);
    return false;
  }
  setServiceFileState(true, size, lastSequence);
  uint8_t encoded[kServiceRecordBytes];
  encodeServiceRecord(record, encoded);
  if (size > kServiceHeaderBytes) {
    if (record.sequence < lastSequence) return false;
    if (record.sequence == lastSequence) {
      File reader = SD.open(kServicePath, FILE_READ);
      uint8_t tail[kServiceRecordBytes];
      const bool read = reader && reader.seek(size - kServiceRecordBytes) &&
          reader.read(tail, sizeof(tail)) == sizeof(tail);
      if (reader) reader.close();
      if (!read) { countFailure(); return false; }
      return memcmp(tail, encoded, sizeof(tail)) == 0 ?
          true : false;
    }
  }
  if (size > UINT32_MAX - kServiceRecordBytes) {
    countFailure();
    return false;
  }
  File writer = SD.open(kServicePath, FILE_APPEND);
  if (!writer) { countFailure(); return false; }
  const bool wrote = writer.size() == size &&
      writer.write(encoded, sizeof(encoded)) == sizeof(encoded);
  writer.flush();
  writer.close();
  if (!wrote) { countFailure(); return false; }
  // A flushed append is acknowledged only after a bounded tail readback.
  File verify = SD.open(kServicePath, FILE_READ);
  uint8_t tail[kServiceRecordBytes];
  const bool verified = verify && verify.size() == size + kServiceRecordBytes &&
      verify.seek(size) && verify.read(tail, sizeof(tail)) == sizeof(tail) &&
      memcmp(tail, encoded, sizeof(tail)) == 0;
  if (verify) verify.close();
  if (!verified) { countFailure(); return false; }
  setServiceFileState(true, size + kServiceRecordBytes, record.sequence);
  countWritten();
  return true;
}
void processServiceLog(){
 static bool pending=false;static ServiceRecord record={};static uint32_t retryAt=0;
 if(retryAt && static_cast<int32_t>(millis()-retryAt)<0)return;
 retryAt=millis()+1000;
 if(!pending){
  maintenance_state::Snapshot state={};if(!maintenance_state::snapshot(state))return;
  uint32_t last;bool ready;portENTER_CRITICAL(&statsLock);last=counters.serviceLastSequence;ready=counters.serviceFileReady;portEXIT_CRITICAL(&statsLock);
  if(!ready){CardGuard card;uint32_t bytes=0,sequence=0;if(!card.held||!validateOrCreateServiceFile(bytes,sequence))return;setServiceFileState(true,bytes,sequence);last=sequence;}
  if(last==state.sequence){retryAt=0;return;}
  if(last>state.sequence)return;
  record={};record.sequence=state.sequence;record.kind=state.kind;record.uptimeMs=state.uptimeMs;record.utcSeconds=state.utcSeconds;
  for(unsigned i=0;i<5;++i){record.lastDateYmd[i]=state.items[i].lastDateYmd;record.lastOdoKm[i]=state.items[i].lastOdoKm;record.dueOdoKm[i]=state.items[i].dueOdoKm;}
  pending=true;
 }
 if(writeService(record)){pending=false;retryAt=0;}
}

void writeOdometer(const OdometerEvent &event) {
  CardGuard card;
  if (!card.held) { countDropped(true); return; }
  const uint32_t now = millis();
  if (!odometerFile && !openPersistentFile()) {
    countDropped(true);
    return;
  }
  // This function is called only after legacy cleanup succeeded.
  if (!stopRequested.load()) setStartupComplete(true);
  uint8_t record[kBinaryRecordBytes];
  putLe32(record, event.utcSeconds);
  putLe32(record + 4, event.odometerRaw);
  putLe32(record + 8, event.fuelValid ? event.fuelRaw : kMissingFuelRaw);
  putLe32(record + 12, event.uptimeMs);
  if (odometerFile.write(record, sizeof(record)) != sizeof(record)) {
    countFailure();
    countDropped(true);
    odometerFile.close();
    setFileState(false, 0);
    return;
  }
  portENTER_CRITICAL(&statsLock);
  counters.fileBytes += sizeof(record);
  portEXIT_CRITICAL(&statsLock);
  countWritten(true);
  capturedHoursIndex = (counters.fileBytes - kBinaryHeaderBytes) / kBinaryRecordBytes;
  capturedHoursRaw = event.engineHoursValid ? event.engineHoursRaw : UINT32_MAX;
  if (now - lastFlushMs >= kOdometerFlushIntervalMs) {
    odometerFile.flush();
    lastFlushMs = now;
  }
}

// Inspect one small block per worker iteration. The SD mutex is released
// before decoding the records and before the next block, so HTTP reads and
// other card users can make progress while a historical lookup runs.
void processLookupStep() {
  uint32_t wholeKm = 0;
  uint32_t generation = 0;
  if (!pendingLookup(wholeKm, generation)) {
    lookupScan.active = false;
    return;
  }
  if (stopRequested.load()) {
    finishLookup(generation, LookupStatus::NotReady);
    return;
  }
  if (!lookupScan.active || lookupScan.generation != generation) {
    CardGuard card(pdMS_TO_TICKS(20));
    if (!card.held) return;
    // Include records the writer has completed since its last timed flush.
    if (odometerFile) odometerFile.flush();
    File reader = SD.open(kBinaryPath, FILE_READ);
    if (!reader) {
      finishLookup(generation, LookupStatus::IoError);
      return;
    }
    const size_t size = reader.size();
    uint8_t header[kBinaryHeaderBytes] = {};
    const bool valid = size >= kBinaryHeaderBytes && size <= UINT32_MAX &&
        (size - kBinaryHeaderBytes) % kBinaryRecordBytes == 0 &&
        reader.read(header, sizeof(header)) == sizeof(header) &&
        getLe32(header) == kBinaryMagic &&
        getLe32(header + 4) == kBinaryVersion &&
        getLe32(header + 8) == kBinaryRecordBytes &&
        getLe32(header + 12) == 0;
    reader.close();
    if (!valid) {
      finishLookup(generation, LookupStatus::IoError);
      return;
    }
    lookupScan = {true, wholeKm, generation, static_cast<uint32_t>(size), 0, 0, 0,
                  false, false};
  }

  if (lookupScan.cursor <= kBinaryHeaderBytes) {
    finishLookup(generation, LookupStatus::NotFound);
    return;
  }
  const uint32_t budget = kMaxLookupScanBytes - lookupScan.scannedBytes;
  if (!budget) {
    finishLookup(generation, LookupStatus::TooOld);
    return;
  }
  const uint32_t available = lookupScan.cursor - kBinaryHeaderBytes;
  uint32_t count = available < kLookupChunkBytes ? available : kLookupChunkBytes;
  if (count > budget) count = budget;
  const uint32_t offset = lookupScan.cursor - count;
  static uint8_t records[kLookupChunkBytes];
  {
    CardGuard card(pdMS_TO_TICKS(20));
    if (!card.held) return;
    File reader = SD.open(kBinaryPath, FILE_READ);
    if (!reader) {
      finishLookup(generation, LookupStatus::IoError);
      return;
    }
    const bool valid = reader.seek(offset) &&
        reader.read(records, count) == static_cast<int>(count);
    reader.close();
    if (!valid) {
      finishLookup(generation, LookupStatus::IoError);
      return;
    }
  }
  lookupScan.cursor = offset;
  lookupScan.scannedBytes += count;
  for (uint32_t pos = count; pos >= kBinaryRecordBytes;
       pos -= kBinaryRecordBytes) {
    const uint8_t *record = records + pos - kBinaryRecordBytes;
    const uint32_t odometerRaw = getLe32(record + 4);
    const uint32_t fuelRaw = getLe32(record + 8);
    if (odometerRaw >= 0xFB000000UL ||
        (fuelRaw != kMissingFuelRaw && fuelRaw >= 0xFB000000UL)) {
      finishLookup(generation, LookupStatus::IoError);
      return;
    }
    // A decreasing ECM lifetime counter starts a new epoch. A record from
    // before that reset cannot be used as this trip's starting reference.
    if ((lookupScan.hasNewerOdometer &&
         odometerRaw > lookupScan.newerOdometerRaw) ||
        (fuelRaw != kMissingFuelRaw && lookupScan.hasNewerFuel &&
         fuelRaw > lookupScan.newerFuelRaw)) {
      finishLookup(generation, LookupStatus::NotFound);
      return;
    }
    lookupScan.newerOdometerRaw = odometerRaw;
    lookupScan.hasNewerOdometer = true;
    if (fuelRaw != kMissingFuelRaw) {
      lookupScan.newerFuelRaw = fuelRaw;
      lookupScan.hasNewerFuel = true;
    }
    const uint32_t recordKm = odometerRaw / 200U;
    if (recordKm == lookupScan.wholeKm) {
      if (fuelRaw == kMissingFuelRaw)
        finishLookup(generation, LookupStatus::MissingFuel, odometerRaw);
      else
        finishLookup(generation, LookupStatus::Found, odometerRaw, fuelRaw,
                     getLe32(record));
      return;
    }
    if (recordKm < lookupScan.wholeKm) {
      finishLookup(generation, LookupStatus::NotFound);
      return;
    }
  }
  if (lookupScan.cursor <= kBinaryHeaderBytes)
    finishLookup(generation, LookupStatus::NotFound);
  else if (lookupScan.scannedBytes >= kMaxLookupScanBytes)
    finishLookup(generation, LookupStatus::TooOld);
}

void processTripHistoryStep() {
  if (!historyRequested()) {
    tripHistoryScan.active = false;
    return;
  }
  if (stopRequested.load()) {
    finishTripHistory(TripFuelHistoryStatus::NotReady);
    return;
  }
  if (!tripHistoryScan.active) {
    tripHistoryScan = {};
    tripHistoryScan.result.status = TripFuelHistoryStatus::Scanning;
    CardGuard card(pdMS_TO_TICKS(20));
    if (!card.held) return;
    File reader = SD.open(kTripPath, FILE_READ);
    if (!reader) {
      finishTripHistory(TripFuelHistoryStatus::IoError);
      return;
    }
    const size_t size = reader.size();
    if (size <= UINT32_MAX)
      tripHistoryScan.result.fileBytes = static_cast<uint32_t>(size);
    uint8_t header[kTripHeaderBytes] = {};
    const bool valid = size >= kTripHeaderBytes && size <= UINT32_MAX &&
        (size - kTripHeaderBytes) % kTripRecordBytes == 0 &&
        reader.read(header, sizeof(header)) == sizeof(header) &&
        getLe32(header) == kTripMagic &&
        getLe32(header + 4) == kTripVersion &&
        getLe32(header + 8) == kTripRecordBytes &&
        getLe32(header + 12) == 0;
    reader.close();
    if (size > kMaxTripHistoryScanBytes) {
      finishTripHistory(TripFuelHistoryStatus::TooLarge);
      return;
    }
    if (!valid) {
      finishTripHistory(TripFuelHistoryStatus::Invalid);
      return;
    }
    tripHistoryScan.active = true;
    tripHistoryScan.cursor = kTripHeaderBytes;
    tripHistoryScan.result.status = TripFuelHistoryStatus::Scanning;
    tripHistoryScan.result.fileBytes = static_cast<uint32_t>(size);
    tripHistoryScan.result.scannedBytes = kTripHeaderBytes;
    publishTripHistory();
    if (size == kTripHeaderBytes) {
      finishTripHistory(TripFuelHistoryStatus::Insufficient);
      return;
    }
  }

  TripHistoryScan &scan = tripHistoryScan;
  const uint32_t remaining = scan.result.fileBytes - scan.cursor;
  const uint32_t count = remaining < kTripHistoryChunkBytes ?
      remaining : kTripHistoryChunkBytes;
  static uint8_t records[kTripHistoryChunkBytes];
  {
    CardGuard card(pdMS_TO_TICKS(20));
    if (!card.held) return;
    File reader = SD.open(kTripPath, FILE_READ);
    if (!reader) {
      finishTripHistory(TripFuelHistoryStatus::IoError);
      return;
    }
    if (reader.size() != scan.result.fileBytes) {
      reader.close();
      // A newly appended record changes the snapshot. Restart rather than
      // mixing old and new file lengths in one weighted result.
      scan.active = false;
      return;
    }
    const bool read = reader.seek(scan.cursor) &&
        reader.read(records, count) == static_cast<int>(count);
    reader.close();
    if (!read) {
      finishTripHistory(TripFuelHistoryStatus::IoError);
      return;
    }
  }
  for (uint32_t pos = 0; pos < count; pos += kTripRecordBytes) {
    const uint8_t *record = records + pos;
    if (!validHistoryRecord(record)) {
      finishTripHistory(TripFuelHistoryStatus::Invalid);
      return;
    }
    scan.result.tailCrc32 = getLe32(record + 156);
    if (!scan.hasPendingRecord) {
      memcpy(scan.pendingRecord, record, kTripRecordBytes);
      scan.hasPendingRecord = true;
      continue;
    }
    const uint32_t previousId = getLe32(scan.pendingRecord + 4);
    const uint32_t id = getLe32(record + 4);
    if (id == previousId) {
      if (!isPumpRevisionOf(scan.pendingRecord, record)) {
        finishTripHistory(TripFuelHistoryStatus::Invalid);
        return;
      }
      memcpy(scan.pendingRecord, record, kTripRecordBytes);
    } else {
      if (id < previousId ||
          !consumeLogicalHistoryRecord(scan.pendingRecord)) {
        finishTripHistory(TripFuelHistoryStatus::Invalid);
        return;
      }
      memcpy(scan.pendingRecord, record, kTripRecordBytes);
    }
  }
  scan.cursor += count;
  scan.result.scannedBytes = scan.cursor;
  publishTripHistory();
  if (scan.cursor == scan.result.fileBytes) {
    if (scan.hasPendingRecord &&
        !consumeLogicalHistoryRecord(scan.pendingRecord)) {
      finishTripHistory(TripFuelHistoryStatus::Invalid);
      return;
    }
    finishTripHistory(scan.result.usableIntervals ?
        TripFuelHistoryStatus::Ready : TripFuelHistoryStatus::Insufficient);
  }
}

void processDefHistoryStep() {
  if (!defHistoryRequested()) {
    defHistoryScan.active = false;
    return;
  }
  if (stopRequested.load()) {
    finishDefHistory(DefHistoryStatus::NotReady);
    return;
  }
  if (!defHistoryScan.active) {
    defHistoryScan = {};
    defHistoryScan.result.status = DefHistoryStatus::Scanning;
    CardGuard card(pdMS_TO_TICKS(20));
    if (!card.held) return;
    File reader = SD.open(kDefPath, FILE_READ);
    if (!reader) {
      finishDefHistory(DefHistoryStatus::IoError);
      return;
    }
    const size_t size = reader.size();
    if (size <= UINT32_MAX)
      defHistoryScan.result.fileBytes = static_cast<uint32_t>(size);
    uint8_t header[kDefHeaderBytes] = {};
    const bool valid = size >= kDefHeaderBytes && size <= UINT32_MAX &&
        (size - kDefHeaderBytes) % kDefRecordBytes == 0 &&
        reader.read(header, sizeof(header)) == sizeof(header) &&
        getLe32(header) == kDefMagic &&
        getLe32(header + 4) == kDefVersion &&
        getLe32(header + 8) == kDefRecordBytes &&
        getLe32(header + 12) == 0;
    reader.close();
    if (size > kMaxDefHistoryScanBytes) {
      finishDefHistory(DefHistoryStatus::TooLarge);
      return;
    }
    if (!valid) {
      finishDefHistory(DefHistoryStatus::Invalid);
      return;
    }
    defHistoryScan.active = true;
    defHistoryScan.cursor = kDefHeaderBytes;
    defHistoryScan.result.fileBytes = static_cast<uint32_t>(size);
    defHistoryScan.result.scannedBytes = kDefHeaderBytes;
    publishDefHistory();
    if (size == kDefHeaderBytes) {
      finishDefHistory(DefHistoryStatus::Insufficient);
      return;
    }
  }

  DefHistoryScan &scan = defHistoryScan;
  const uint32_t remaining = scan.result.fileBytes - scan.cursor;
  const uint32_t count = remaining < kDefHistoryChunkBytes ?
      remaining : kDefHistoryChunkBytes;
  uint8_t records[kDefHistoryChunkBytes];
  {
    CardGuard card(pdMS_TO_TICKS(20));
    if (!card.held) return;
    File reader = SD.open(kDefPath, FILE_READ);
    if (!reader) {
      finishDefHistory(DefHistoryStatus::IoError);
      return;
    }
    if (reader.size() != scan.result.fileBytes) {
      reader.close();
      // New activity invalidates this snapshot; start a fresh bounded scan.
      scan.active = false;
      return;
    }
    const bool read = reader.seek(scan.cursor) &&
        reader.read(records, count) == static_cast<int>(count);
    reader.close();
    if (!read) {
      finishDefHistory(DefHistoryStatus::IoError);
      return;
    }
  }
  for (uint32_t pos = 0; pos < count; pos += kDefRecordBytes) {
    const uint8_t *record = records + pos;
    if (!validDefRecord(record) ||
        !consumeDefHistoryRecord(record)) {
      finishDefHistory(DefHistoryStatus::Invalid);
      return;
    }
  }
  scan.cursor += count;
  scan.result.scannedBytes = scan.cursor;
  scan.result.pendingTopUps = scan.pendingTopUps;
  publishDefHistory();
  if (scan.cursor == scan.result.fileBytes)
    finishDefHistory(scan.result.usableIntervals ?
        DefHistoryStatus::Ready : DefHistoryStatus::Insufficient);
}

void writerTask(void *) {
  // Startup file creation, validation and the one-time old-log deletion run
  // here, off the CAN/UI loop. A failed card/NVS operation is retried without
  // holding up HTTP or creating any new log records.
  while (!stopRequested.load()) {
    {
      CardGuard card;
      if (card.held && openPersistentFile()) break;
    }
    vTaskDelay(pdMS_TO_TICKS(1000));
  }
  // The trip archive is independent of the kilometre logger. A damaged trip
  // file must block a trip reset, but must not stop odometer logging or lookup.
  if (!stopRequested.load()) {
    CardGuard card;
    uint32_t tripBytes = 0;
    if (card.held && validateOrCreateTripFile(tripBytes))
      setTripFileState(true, tripBytes);
  }
  if (!stopRequested.load()) {
    CardGuard card;
    uint32_t defBytes = 0;
    if (card.held && validateOrCreateDefFile(defBytes))
      setDefFileState(true, defBytes);
  }
  if (!stopRequested.load()) {
    CardGuard card;
    uint32_t tyreBytes = 0;
    uint32_t lastTyreSequence = 0;
    if (card.held &&
        validateOrCreateTyreFile(tyreBytes, lastTyreSequence))
      setTyreFileState(true, tyreBytes, lastTyreSequence);
  }
  bool cleanupComplete = false;
  while (!stopRequested.load() && !cleanupComplete) {
    cleanupComplete = clearLegacyLogsOnce();
    if (!cleanupComplete) vTaskDelay(pdMS_TO_TICKS(1000));
  }
  if (cleanupComplete && odometerFile && !stopRequested.load())
    setStartupComplete(true);
  OdometerEvent event;
  if (cleanupComplete) {
    while (!stopRequested.load() || uxQueueMessagesWaiting(sampleQueue) > 0 ||
           hasActiveTrip() || hasActiveDef() || hasActiveTyre()) {
      processServiceLog();
      if (!serviceTelemetry()) { vTaskDelay(pdMS_TO_TICKS(100)); continue; }
      TripRecord tripRecord;
      if (takePendingTrip(tripRecord))
        finishTrip(tripRecord.id, writeTrip(tripRecord));
      DefRecord defRecord;
      if (takePendingDef(defRecord))
        finishDef(defRecord.id, writeDef(defRecord));
      static TyreRecord tyreRecord;
      if (takePendingTyre(tyreRecord))
        finishTyre(tyreRecord.sequence, writeTyre(tyreRecord));
      uint32_t lookupKm = 0;
      uint32_t lookupId = 0;
      const TickType_t wait = pendingLookup(lookupKm, lookupId) ?
          pdMS_TO_TICKS(1) :
          historyRequested() ? pdMS_TO_TICKS(1) :
          defHistoryRequested() ? pdMS_TO_TICKS(1) :
          (hasPendingTrip() || hasPendingDef() || hasPendingTyre()) ?
              pdMS_TO_TICKS(1) : pdMS_TO_TICKS(100);
      if (xQueueReceive(sampleQueue, &event, wait) == pdTRUE) {
        writeOdometer(event);
        serviceTelemetry();
      }
      if (!stopRequested.load()) processLookupStep();
      if (!stopRequested.load() && !pendingLookup(lookupKm, lookupId))
        processTripHistoryStep();
      if (!stopRequested.load() && !pendingLookup(lookupKm, lookupId))
        processDefHistoryStep();
      const uint32_t now = millis();
      if (odometerFile && now - lastFlushMs >= kOdometerFlushIntervalMs) {
        CardGuard card;
        if (card.held) {
          odometerFile.flush();
          lastFlushMs = now;
        }
      }
      if (pendingLookup(lookupKm, lookupId) || historyRequested() ||
          defHistoryRequested())
        vTaskDelay(1);
    }
  } else {
    while (xQueueReceive(sampleQueue, &event, 0) == pdTRUE) countDropped(true);
  }
  uint32_t lookupKm = 0;
  uint32_t lookupId = 0;
  if (pendingLookup(lookupKm, lookupId))
    finishLookup(lookupId, LookupStatus::NotReady);
  if (historyRequested()) finishTripHistory(TripFuelHistoryStatus::NotReady);
  if (defHistoryRequested()) finishDefHistory(DefHistoryStatus::NotReady);
  {
    CardGuard card;
    if (card.held && odometerFile) {
      odometerFile.flush();
      odometerFile.close();
    }
  }
  setStartupComplete(false);
  setServiceFileState(false,0,0);
  publishTelemetry(false,0,0);
  setTripFileState(false, 0);
  setDefFileState(false, 0);
  setTyreFileState(false, 0, 0);
  xSemaphoreGive(workerStopped);
  isRunning.store(false);
  vTaskDelete(nullptr);
}

} // namespace

bool begin() {
  if (isRunning.load()) return true;
  if (!cardMutex) cardMutex = xSemaphoreCreateMutex();
  if (!cardMutex) return false;
  if (!sampleQueue) sampleQueue = xQueueCreate(kQueueDepth, sizeof(OdometerEvent));
  if (!workerStopped) workerStopped = xSemaphoreCreateBinary();
  if (!sampleQueue || !workerStopped) return false;
  xQueueReset(sampleQueue);
  xSemaphoreTake(workerStopped, 0);
  stopRequested.store(false);
  setFileState(false, 0);
  setTripFileState(false, 0);
  setDefFileState(false, 0);
  setTyreFileState(false, 0, 0);
  setStartupComplete(false);
  lookupScan.active = false;
  portENTER_CRITICAL(&lookupLock);
  ++lookupGeneration;
  currentLookup = {LookupStatus::Idle, 0, 0};
  requestedLookupKm = 0;
  portEXIT_CRITICAL(&lookupLock);
  tripHistoryScan = {};
  portENTER_CRITICAL(&tripHistoryLock);
  currentTripHistory = {TripFuelHistoryStatus::Idle};
  portEXIT_CRITICAL(&tripHistoryLock);
  defHistoryScan = {};
  portENTER_CRITICAL(&defHistoryLock);
  currentDefHistory = {DefHistoryStatus::Idle};
  portEXIT_CRITICAL(&defHistoryLock);
  portENTER_CRITICAL(&tripLock);
  currentTrip = {TripAppendStatus::Idle, 0};
  requestedTrip = {};
  portEXIT_CRITICAL(&tripLock);
  portENTER_CRITICAL(&defLock);
  currentDef = {DefAppendStatus::Idle, 0};
  requestedDef = {};
  portEXIT_CRITICAL(&defLock);
  portENTER_CRITICAL(&tyreLock);
  currentTyre = {TyreAppendStatus::Idle, 0};
  requestedTyre = {};
  portEXIT_CRITICAL(&tyreLock);
  isRunning.store(true);
  if (xTaskCreate(writerTask, "sd_log", 8192, nullptr, 0, &workerHandle) != pdPASS) {
    isRunning.store(false);
    workerHandle = nullptr;
    return false;
  }
  return true;
}

bool submitOdometer(const OdometerEvent &event) {
  if (!isRunning.load() || stopRequested.load() || !sampleQueue ||
      xQueueSend(sampleQueue, &event, 0) != pdTRUE) {
    countDropped(true);
    return false;
  }
  return true;
}

bool submitTrip(const TripRecord &record) {
  constexpr uint16_t kKnownFlags = TripStartOdometerValid |
      TripEndOdometerValid | TripStartFuelValid | TripEndFuelValid |
      TripStartTimeValid | TripEndTimeValid | TripPumpLitersValid |
      TripFuelSplitEstimated | TripPumpRevision;
  const bool topUp = record.tripIndex == 3;
  const bool valid = record.id != 0 && record.tripIndex < 4 &&
      (record.flags & ~kKnownFlags) == 0 &&
      (!(record.flags & TripPumpRevision) ||
       (record.tripIndex == 0 && (record.flags & TripPumpLitersValid))) &&
      isfinite(record.distanceKm) && record.distanceKm >= 0 &&
      isfinite(record.fuelLiters) && record.fuelLiters >= 0 &&
      (!(record.flags & TripPumpLitersValid) ||
       (isfinite(record.pumpLiters) && record.pumpLiters >= 0)) &&
      (!topUp ||
       ((record.flags & (TripPumpLitersValid | TripEndFuelValid |
                         TripEndOdometerValid)) ==
            (TripPumpLitersValid | TripEndFuelValid |
             TripEndOdometerValid) &&
        isfinite(record.pumpLiters) && record.pumpLiters > 0 &&
        record.pumpLiters <= double(kMaxSinglePumpMl) / 1000.0 &&
        record.endFuelRaw < kMaximumEcmFuelRaw &&
        record.endOdometerRaw < kMaximumEcmFuelRaw));
  bool ready = false;
  portENTER_CRITICAL(&statsLock);
  ready = counters.startupComplete && counters.tripFileReady;
  portEXIT_CRITICAL(&statsLock);
  portENTER_CRITICAL(&tripLock);
  if (currentTrip.status == TripAppendStatus::Pending ||
      currentTrip.status == TripAppendStatus::Writing) {
    portEXIT_CRITICAL(&tripLock);
    return false;
  }
  if (!valid || !ready || !isRunning.load() || stopRequested.load()) {
    currentTrip = {valid ? TripAppendStatus::NotReady :
                   TripAppendStatus::Invalid, record.id};
    portEXIT_CRITICAL(&tripLock);
    return false;
  }
  requestedTrip = record;
  currentTrip = {TripAppendStatus::Pending, record.id};
  portEXIT_CRITICAL(&tripLock);
  return true;
}

TripAppendResult tripResult() {
  portENTER_CRITICAL(&tripLock);
  const TripAppendResult result = currentTrip;
  portEXIT_CRITICAL(&tripLock);
  return result;
}

bool submitDef(const DefRecord &record) {
  const bool valid = validDefInput(record);
  bool ready = false;
  portENTER_CRITICAL(&statsLock);
  ready = counters.startupComplete && counters.defFileReady;
  portEXIT_CRITICAL(&statsLock);
  portENTER_CRITICAL(&defLock);
  if (currentDef.status == DefAppendStatus::Pending ||
      currentDef.status == DefAppendStatus::Writing) {
    portEXIT_CRITICAL(&defLock);
    return false;
  }
  if (!valid || !ready || !isRunning.load() || stopRequested.load()) {
    currentDef = {valid ? DefAppendStatus::NotReady :
                  DefAppendStatus::Invalid, record.id};
    portEXIT_CRITICAL(&defLock);
    return false;
  }
  requestedDef = record;
  currentDef = {DefAppendStatus::Pending, record.id};
  portEXIT_CRITICAL(&defLock);
  return true;
}

DefAppendResult defResult() {
  portENTER_CRITICAL(&defLock);
  const DefAppendResult result = currentDef;
  portEXIT_CRITICAL(&defLock);
  return result;
}

bool submitTyre(const TyreRecord &record) {
  const bool valid = validTyreRecordInput(record);
  bool ready = false;
  portENTER_CRITICAL(&statsLock);
  ready = counters.startupComplete;
  portEXIT_CRITICAL(&statsLock);
  portENTER_CRITICAL(&tyreLock);
  if (currentTyre.status == TyreAppendStatus::Pending ||
      currentTyre.status == TyreAppendStatus::Writing) {
    portEXIT_CRITICAL(&tyreLock);
    return false;
  }
  if (!valid || !ready || !isRunning.load() || stopRequested.load()) {
    currentTyre = {valid ? TyreAppendStatus::NotReady :
                   TyreAppendStatus::Invalid, record.sequence};
    portEXIT_CRITICAL(&tyreLock);
    return false;
  }
  requestedTyre = record;
  currentTyre = {TyreAppendStatus::Pending, record.sequence};
  portEXIT_CRITICAL(&tyreLock);
  return true;
}

TyreAppendResult tyreResult() {
  portENTER_CRITICAL(&tyreLock);
  const TyreAppendResult result = currentTyre;
  portEXIT_CRITICAL(&tyreLock);
  return result;
}

bool stop(uint32_t timeoutMs) {
  if (!isRunning.load()) {
    setStartupComplete(false);
    return true;
  }
  stopRequested.store(true);
  portENTER_CRITICAL(&lookupLock);
  if (currentLookup.status == LookupStatus::Searching) {
    ++lookupGeneration;
    currentLookup = {LookupStatus::NotReady, 0, 0};
  }
  portEXIT_CRITICAL(&lookupLock);
  portENTER_CRITICAL(&tripHistoryLock);
  if (currentTripHistory.status == TripFuelHistoryStatus::Scanning)
    currentTripHistory.status = TripFuelHistoryStatus::NotReady;
  portEXIT_CRITICAL(&tripHistoryLock);
  portENTER_CRITICAL(&defHistoryLock);
  if (currentDefHistory.status == DefHistoryStatus::Scanning)
    currentDefHistory.status = DefHistoryStatus::NotReady;
  portEXIT_CRITICAL(&defHistoryLock);
  setStartupComplete(false);
  if (!workerStopped || xSemaphoreTake(workerStopped, pdMS_TO_TICKS(timeoutMs)) != pdTRUE)
    return false;
  // The task signals after its file is closed, then clears the running flag.
  // Wait for that final store before a new begin() may reuse the queue.
  while (isRunning.load()) vTaskDelay(1);
  workerHandle = nullptr;
  xQueueReset(sampleQueue);
  return true;
}

Stats stats() {
  portENTER_CRITICAL(&statsLock);
  Stats copy = counters;
  portEXIT_CRITICAL(&statsLock);
  copy.queued = sampleQueue ? uxQueueMessagesWaiting(sampleQueue) : 0;
  copy.running = isRunning.load();
  return copy;
}

ReadResult readOdometerChunk(uint32_t offset, uint8_t *output) {
  ReadResult result = {ReadStatus::NotReady, 0, 0};
  if (!output || !isRunning.load() || stopRequested.load()) return result;
  {
    portENTER_CRITICAL(&statsLock);
    const bool ready = counters.fileReady;
    portEXIT_CRITICAL(&statsLock);
    if (!ready) return result;
  }
  // A busy writer or mount must not hold the CAN/UI loop waiting for the card.
  CardGuard card(pdMS_TO_TICKS(20));
  if (!card.held) {
    result.status = ReadStatus::Busy;
    return result;
  }
  if (stopRequested.load()) return result;
  // The writer flushes each second. Read the current on-card snapshot without
  // forcing an SD write from the HTTP/CAN loop. Callers use the first size as
  // their download limit while new records may be appended.
  File reader = SD.open(kBinaryPath, FILE_READ);
  if (!reader) {
    result.status = ReadStatus::IoError;
    return result;
  }
  const size_t size = reader.size();
  if (size < kBinaryHeaderBytes || size > UINT32_MAX) {
    result.status = ReadStatus::IoError;
  } else {
    result.fileBytes = static_cast<uint32_t>(size);
    if (offset >= result.fileBytes) {
      result.status = ReadStatus::OutOfRange;
    } else if (!reader.seek(offset)) {
      result.status = ReadStatus::IoError;
    } else {
      const uint32_t remaining = result.fileBytes - offset;
      const uint16_t count = static_cast<uint16_t>(remaining < kDownloadChunkBytes ?
                                                  remaining : kDownloadChunkBytes);
      const int read = reader.read(output, count);
      result.bytesRead = read > 0 ? static_cast<uint16_t>(read) : 0;
      result.status = result.bytesRead == count ? ReadStatus::Ok : ReadStatus::IoError;
    }
  }
  reader.close();
  return result;
}

ReadResult readTelemetryChunk(uint32_t offset, uint8_t *output) {
  ReadResult result={ReadStatus::NotReady,0,0};
  if(!output || !isRunning.load() || stopRequested.load() || offset<24 || (offset-24)%32)return result;
  CardGuard card(pdMS_TO_TICKS(20)); if(!card.held){result.status=ReadStatus::Busy;return result;}
  uint32_t bytes; bool ready;
  portENTER_CRITICAL(&statsLock);bytes=counters.telemetryFileBytes;ready=counters.telemetryFileReady;portEXIT_CRITICAL(&statsLock);
  if(!ready)return result; result.fileBytes=bytes;
  if(offset>=bytes){result.status=ReadStatus::OutOfRange;return result;}
  File file=SD.open(kTelemetryPath,FILE_READ); if(!file)return result;
  const uint32_t remaining=bytes-offset;
  result.bytesRead=remaining<512?remaining:512;
  const bool ok=file.seek(offset)&&file.read(output,result.bytesRead)==result.bytesRead;file.close();
  result.status=ok?ReadStatus::Ok:ReadStatus::IoError;return result;
}

ReadResult readServiceRecordAt(uint32_t offset,uint8_t *output){
 ReadResult result={ReadStatus::NotReady,0,0};if(!output||!isRunning.load()||stopRequested.load()||offset<24||(offset-24)%96)return result;
 CardGuard card(pdMS_TO_TICKS(20));if(!card.held){result.status=ReadStatus::Busy;return result;}
 bool ready;uint32_t bytes;portENTER_CRITICAL(&statsLock);ready=counters.serviceFileReady;bytes=counters.serviceFileBytes;portEXIT_CRITICAL(&statsLock);
 if(!ready)return result;result.fileBytes=bytes;if(offset>=bytes){result.status=ReadStatus::OutOfRange;return result;}
 File file=SD.open(kServicePath,FILE_READ);if(!file)return result;const bool ok=file.seek(offset)&&file.read(output,96)==96&&validServiceRecord(output);file.close();
 result.bytesRead=ok?96:0;result.status=ok?ReadStatus::Ok:ReadStatus::IoError;return result;
}

ReadResult readLatestTripRecord(uint8_t *output) {
  ReadResult result = {ReadStatus::NotReady, 0, 0};
  if (!output || !isRunning.load() || stopRequested.load()) return result;
  {
    portENTER_CRITICAL(&statsLock);
    const bool ready = counters.tripFileReady;
    portEXIT_CRITICAL(&statsLock);
    if (!ready) return result;
  }
  CardGuard card(pdMS_TO_TICKS(20));
  if (!card.held) {
    result.status = ReadStatus::Busy;
    return result;
  }
  if (stopRequested.load()) return result;
  File reader = SD.open(kTripPath, FILE_READ);
  if (!reader) {
    result.status = ReadStatus::IoError;
    return result;
  }
  const size_t size = reader.size();
  if (size < kTripHeaderBytes || size > UINT32_MAX ||
      (size - kTripHeaderBytes) % kTripRecordBytes != 0) {
    result.status = ReadStatus::IoError;
  } else {
    result.fileBytes = static_cast<uint32_t>(size);
    if (size == kTripHeaderBytes) {
      result.status = ReadStatus::OutOfRange;
    } else if (!reader.seek(size - kTripRecordBytes) ||
               reader.read(output, kTripRecordBytes) != kTripRecordBytes ||
               !validTripRecord(output)) {
      result.status = ReadStatus::IoError;
    } else {
      result.bytesRead = kTripRecordBytes;
      result.status = ReadStatus::Ok;
    }
  }
  reader.close();
  return result;
}

static ReadResult readTyreRecordInternal(uint32_t requestedOffset,
                                        bool latest, uint8_t *output) {
  ReadResult result = {ReadStatus::NotReady, 0, 0};
  if (!output || !isRunning.load() || stopRequested.load()) return result;
  {
    portENTER_CRITICAL(&statsLock);
    const bool ready = counters.tyreFileReady && counters.startupComplete;
    portEXIT_CRITICAL(&statsLock);
    if (!ready) return result;
  }
  // Never wait behind a slow SD write in the network/CAN/UI loop.
  CardGuard card(pdMS_TO_TICKS(20));
  if (!card.held) {
    result.status = ReadStatus::Busy;
    return result;
  }
  if (stopRequested.load()) return result;
  File reader = SD.open(kTyrePath, FILE_READ);
  if (!reader) {
    result.status = ReadStatus::IoError;
    return result;
  }
  const size_t size = reader.size();
  uint8_t header[kTyreHeaderBytes];
  const uint64_t deviceId = ESP.getEfuseMac();
  if (size < kTyreHeaderBytes || size > UINT32_MAX ||
      (size - kTyreHeaderBytes) % kTyreRecordBytes != 0 ||
      reader.read(header, sizeof(header)) != sizeof(header) ||
      getLe32(header) != kTyreMagic ||
      getLe32(header + 4) != kTyreVersion ||
      getLe32(header + 8) != kTyreRecordBytes ||
      getLe32(header + 12) != 0 ||
      !deviceId || getLe64(header + 16) != deviceId) {
    result.status = ReadStatus::IoError;
  } else {
    result.fileBytes = static_cast<uint32_t>(size);
    const uint32_t offset = latest ?
        (result.fileBytes >= kTyreHeaderBytes + kTyreRecordBytes ?
         result.fileBytes - kTyreRecordBytes : kTyreHeaderBytes) :
        requestedOffset;
    if (offset < kTyreHeaderBytes ||
        (offset - kTyreHeaderBytes) % kTyreRecordBytes != 0 ||
        offset > result.fileBytes ||
        result.fileBytes - offset < kTyreRecordBytes) {
      result.status = ReadStatus::OutOfRange;
    } else if (!reader.seek(offset) ||
               reader.read(output, kTyreRecordBytes) != kTyreRecordBytes ||
               !validTyreRecord(output)) {
      result.status = ReadStatus::IoError;
    } else {
      result.bytesRead = kTyreRecordBytes;
      result.status = ReadStatus::Ok;
    }
  }
  reader.close();
  return result;
}

ReadResult readLatestTyreRecord(uint8_t *output) {
  return readTyreRecordInternal(0, true, output);
}

ReadResult readTyreRecordAt(uint32_t fileOffset, uint8_t *output) {
  return readTyreRecordInternal(fileOffset, false, output);
}

bool requestLookup(uint32_t wholeKm) {
  bool ready = false;
  portENTER_CRITICAL(&statsLock);
  ready = counters.fileReady && counters.startupComplete;
  portEXIT_CRITICAL(&statsLock);
  if (!isRunning.load() || stopRequested.load() || !ready) {
    portENTER_CRITICAL(&lookupLock);
    if (currentLookup.status != LookupStatus::Searching)
      currentLookup = {LookupStatus::NotReady, 0, 0};
    portEXIT_CRITICAL(&lookupLock);
    return false;
  }
  portENTER_CRITICAL(&lookupLock);
  if (currentLookup.status == LookupStatus::Searching) {
    portEXIT_CRITICAL(&lookupLock);
    return false;
  }
  // stop() sets its flag before taking lookupLock. Recheck here so a request
  // cannot be accepted after the worker has begun shutting down.
  if (!isRunning.load() || stopRequested.load()) {
    currentLookup = {LookupStatus::NotReady, 0, 0};
    portEXIT_CRITICAL(&lookupLock);
    return false;
  }
  requestedLookupKm = wholeKm;
  ++lookupGeneration;
  currentLookup = {LookupStatus::Searching, 0, 0};
  portEXIT_CRITICAL(&lookupLock);
  return true;
}

LookupResult lookupResult() {
  portENTER_CRITICAL(&lookupLock);
  const LookupResult result = currentLookup;
  portEXIT_CRITICAL(&lookupLock);
  return result;
}

void cancelLookup() {
  portENTER_CRITICAL(&lookupLock);
  ++lookupGeneration;
  currentLookup = {LookupStatus::Idle, 0, 0};
  portEXIT_CRITICAL(&lookupLock);
}

bool requestTripFuelHistoryScan() {
  bool ready = false;
  portENTER_CRITICAL(&statsLock);
  ready = counters.tripFileReady && counters.startupComplete;
  portEXIT_CRITICAL(&statsLock);
  if (!isRunning.load() || stopRequested.load() || !ready) {
    portENTER_CRITICAL(&tripHistoryLock);
    if (currentTripHistory.status != TripFuelHistoryStatus::Scanning)
      currentTripHistory = {TripFuelHistoryStatus::NotReady};
    portEXIT_CRITICAL(&tripHistoryLock);
    return false;
  }
  portENTER_CRITICAL(&tripHistoryLock);
  if (currentTripHistory.status == TripFuelHistoryStatus::Scanning) {
    portEXIT_CRITICAL(&tripHistoryLock);
    return false;
  }
  if (!isRunning.load() || stopRequested.load()) {
    currentTripHistory = {TripFuelHistoryStatus::NotReady};
    portEXIT_CRITICAL(&tripHistoryLock);
    return false;
  }
  currentTripHistory = {TripFuelHistoryStatus::Scanning};
  portEXIT_CRITICAL(&tripHistoryLock);
  return true;
}

TripFuelHistoryResult tripFuelHistoryResult() {
  portENTER_CRITICAL(&tripHistoryLock);
  const TripFuelHistoryResult result = currentTripHistory;
  portEXIT_CRITICAL(&tripHistoryLock);
  return result;
}

bool requestDefHistoryScan() {
  bool ready = false;
  portENTER_CRITICAL(&statsLock);
  ready = counters.defFileReady && counters.startupComplete;
  portEXIT_CRITICAL(&statsLock);
  if (!isRunning.load() || stopRequested.load() || !ready) {
    portENTER_CRITICAL(&defHistoryLock);
    if (currentDefHistory.status != DefHistoryStatus::Scanning)
      currentDefHistory = {DefHistoryStatus::NotReady};
    portEXIT_CRITICAL(&defHistoryLock);
    return false;
  }
  portENTER_CRITICAL(&defHistoryLock);
  if (currentDefHistory.status == DefHistoryStatus::Scanning) {
    portEXIT_CRITICAL(&defHistoryLock);
    return false;
  }
  if (!isRunning.load() || stopRequested.load()) {
    currentDefHistory = {DefHistoryStatus::NotReady};
    portEXIT_CRITICAL(&defHistoryLock);
    return false;
  }
  currentDefHistory = {DefHistoryStatus::Scanning};
  portEXIT_CRITICAL(&defHistoryLock);
  return true;
}

DefHistoryResult defHistoryResult() {
  portENTER_CRITICAL(&defHistoryLock);
  const DefHistoryResult result = currentDefHistory;
  portEXIT_CRITICAL(&defHistoryLock);
  return result;
}

} // namespace storage_log
