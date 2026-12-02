#include "storage_log.h"

#include <Arduino.h>
#include <Preferences.h>
#include <SD.h>
#include <freertos/FreeRTOS.h>
#include <freertos/queue.h>
#include <freertos/semphr.h>
#include <freertos/task.h>

#include <atomic>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

namespace storage_log {
namespace {

constexpr uint32_t kQueueDepth = 128;
constexpr uint32_t kOdometerFlushIntervalMs = 1000;
constexpr char kBinaryPath[] = "/logs/odometer-v1.bin";
constexpr char kVfsBinaryPath[] = "/sdcard/logs/odometer-v1.bin";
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

struct CardGuard {
  bool held;
  explicit CardGuard(TickType_t timeout = portMAX_DELAY)
      : held(cardMutex && xSemaphoreTake(cardMutex, timeout) == pdTRUE) {}
  ~CardGuard() { if (held) xSemaphoreGive(cardMutex); }
};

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

void setStartupComplete(bool complete) {
  portENTER_CRITICAL(&statsLock);
  counters.startupComplete = complete && !stopRequested.load();
  portEXIT_CRITICAL(&statsLock);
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
  if (now - lastFlushMs >= kOdometerFlushIntervalMs) {
    odometerFile.flush();
    lastFlushMs = now;
  }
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
  bool cleanupComplete = false;
  while (!stopRequested.load() && !cleanupComplete) {
    cleanupComplete = clearLegacyLogsOnce();
    if (!cleanupComplete) vTaskDelay(pdMS_TO_TICKS(1000));
  }
  if (cleanupComplete && odometerFile && !stopRequested.load())
    setStartupComplete(true);
  OdometerEvent event;
  if (cleanupComplete) {
    while (!stopRequested.load() || uxQueueMessagesWaiting(sampleQueue) > 0) {
      if (xQueueReceive(sampleQueue, &event, pdMS_TO_TICKS(100)) == pdTRUE)
        writeOdometer(event);
      const uint32_t now = millis();
      if (odometerFile && now - lastFlushMs >= kOdometerFlushIntervalMs) {
        CardGuard card;
        if (card.held) {
          odometerFile.flush();
          lastFlushMs = now;
        }
      }
    }
  } else {
    while (xQueueReceive(sampleQueue, &event, 0) == pdTRUE) countDropped(true);
  }
  {
    CardGuard card;
    if (card.held && odometerFile) {
      odometerFile.flush();
      odometerFile.close();
    }
  }
  setStartupComplete(false);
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
  setStartupComplete(false);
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

bool stop(uint32_t timeoutMs) {
  if (!isRunning.load()) {
    setStartupComplete(false);
    return true;
  }
  stopRequested.store(true);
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

} // namespace storage_log
