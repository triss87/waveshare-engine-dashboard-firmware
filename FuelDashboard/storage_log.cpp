#include "storage_log.h"

#include <Arduino.h>
#include <Preferences.h>
#include <SD.h>
#include <esp_random.h>
#include <freertos/FreeRTOS.h>
#include <freertos/queue.h>
#include <freertos/semphr.h>
#include <freertos/task.h>

#include <atomic>
#include <stdio.h>
#include <string.h>

namespace storage_log {
namespace {

constexpr uint32_t kQueueDepth = 128;
constexpr uint32_t kSegmentDurationMs = 15U * 60U * 1000U;
constexpr size_t kSegmentMaxBytes = 8U * 1024U * 1024U;
constexpr uint32_t kOdometerFlushIntervalMs = 1000;
constexpr char kBinaryPrefix[] = "odometer-v1-";
constexpr char kLegacyNamespace[] = "sdlog";
constexpr char kLegacyMarker[] = "format";

void putLe32(uint8_t *out, uint32_t value) {
  out[0] = static_cast<uint8_t>(value);
  out[1] = static_cast<uint8_t>(value >> 8);
  out[2] = static_cast<uint8_t>(value >> 16);
  out[3] = static_cast<uint8_t>(value >> 24);
}

QueueHandle_t sampleQueue = nullptr;
SemaphoreHandle_t workerStopped = nullptr;
SemaphoreHandle_t cardMutex = nullptr;
TaskHandle_t workerHandle = nullptr;
std::atomic<bool> isRunning{false};
std::atomic<bool> stopRequested{false};
portMUX_TYPE statsLock = portMUX_INITIALIZER_UNLOCKED;
Stats counters = {};

struct CardGuard {
  bool held;
  CardGuard() : held(cardMutex && xSemaphoreTake(cardMutex, portMAX_DELAY) == pdTRUE) {}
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

void setActiveFile(const char *path, bool odometer = false) {
  portENTER_CRITICAL(&statsLock);
  char *target = odometer ? counters.activeOdometerFile : counters.activeFile;
  const size_t capacity = odometer ? sizeof(counters.activeOdometerFile) :
                                      sizeof(counters.activeFile);
  snprintf(target, capacity, "%s", path);
  portEXIT_CRITICAL(&statsLock);
}

bool isLegacyLog(const String &name) {
  if (name.startsWith(kBinaryPrefix)) return false;
  if (!name.startsWith("odometer-") && !name.startsWith("drive-"))
    return false;
  return name.endsWith(".csv") || name.endsWith(".part");
}

// Run once, before the new writer can create an ODO1 .part file. Collect a
// bounded batch, close every directory/file handle, then remove the batch.
// Re-scan until none remain so FAT directory compaction cannot skip entries.
bool removeLegacyLogs() {
  CardGuard card;
  if (!card.held) { countLegacyFailure(); return false; }
  constexpr size_t kBatchSize = 16;
  char paths[kBatchSize][64];
  while (true) {
    size_t count = 0;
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
  if (preferences.getUInt(kLegacyMarker, 0) == kBinaryVersion) {
    preferences.end();
    return true;
  }
  if (!removeLegacyLogs()) {
    preferences.end();
    return false;
  }
  // Verify persistence before the writer starts. A failed marker write must
  // never allow a new .part file that the next boot could mistake for legacy.
  const bool marked =
      preferences.putUInt(kLegacyMarker, kBinaryVersion) == sizeof(uint32_t) &&
      preferences.getUInt(kLegacyMarker, 0) == kBinaryVersion;
  preferences.end();
  if (!marked) countLegacyFailure();
  return marked;
}

void recoverInterruptedSegments() {
  CardGuard card;
  if (!card.held) { countFailure(); return; }
  File folder = SD.open("/logs");
  if (!folder || !folder.isDirectory()) {
    if (folder) folder.close();
    countFailure();
    return;
  }
  // A short final record after power loss is ignored by the viewer/importer.
  File entry = folder.openNextFile();
  while (entry) {
    String name = entry.name();
    const bool regular = !entry.isDirectory();
    entry.close();
    const int slash = name.lastIndexOf('/');
    if (slash >= 0) name = name.substring(slash + 1);
    if (regular && name.startsWith(kBinaryPrefix) && name.endsWith(".part")) {
      const String from = String("/logs/") + name;
      const String to = from.substring(0, from.length() - 5) + ".bin";
      if (!SD.exists(to.c_str()) && SD.rename(from.c_str(), to.c_str())) {
        portENTER_CRITICAL(&statsLock);
        ++counters.recoveredSegments;
        portEXIT_CRITICAL(&statsLock);
      } else {
        countFailure();
      }
    }
    entry = folder.openNextFile();
  }
  folder.close();
}

struct Segment {
  File file;
  char partPath[64] = {};
  const char *prefix = nullptr;
  bool odometer = false;
  uint32_t bootId = 0;
  uint32_t index = 0;
  uint32_t openedMs = 0;
  uint32_t lastFlushMs = 0;
  size_t bytes = 0;
};

bool closeSegment(Segment &segment) {
  if (!segment.file) return true;
  segment.file.flush();
  segment.file.close();
  String finalPath(segment.partPath);
  finalPath.replace(".part", ".bin");
  const bool renamed = SD.rename(segment.partPath, finalPath.c_str());
  if (!renamed) countFailure();
  segment.partPath[0] = '\0';
  segment.bytes = 0;
  setActiveFile("", segment.odometer);
  return renamed;
}

bool openSegment(Segment &segment) {
  bool freshPath = false;
  for (uint8_t attempt = 0; attempt < 16; ++attempt) {
    snprintf(segment.partPath, sizeof(segment.partPath),
             "/logs/%s-%08lX-%04lu.part", segment.prefix,
             static_cast<unsigned long>(segment.bootId),
             static_cast<unsigned long>(segment.index++));
    String finalPath(segment.partPath);
    finalPath.replace(".part", ".bin");
    if (!SD.exists(segment.partPath) && !SD.exists(finalPath.c_str())) {
      freshPath = true;
      break;
    }
  }
  if (!freshPath) {
    countFailure();
    segment.partPath[0] = '\0';
    return false;
  }
  segment.file = SD.open(segment.partPath, FILE_APPEND);
  if (!segment.file) {
    countFailure();
    segment.partPath[0] = '\0';
    return false;
  }
  if (segment.file.size() != 0) {
    countFailure();
    segment.file.close();
    segment.partPath[0] = '\0';
    return false;
  }
  uint8_t header[kBinaryHeaderBytes] = {};
  putLe32(header, kBinaryMagic);
  putLe32(header + 4, kBinaryVersion);
  putLe32(header + 8, kBinaryRecordBytes);
  if (segment.file.write(header, sizeof(header)) != sizeof(header)) {
    countFailure();
    segment.file.close();
    SD.remove(segment.partPath);
    segment.partPath[0] = '\0';
    return false;
  }
  segment.bytes = sizeof(header);
  segment.openedMs = millis();
  segment.lastFlushMs = segment.openedMs;
  setActiveFile(segment.partPath, segment.odometer);
  return true;
}

void writeOdometer(Segment &segment, const OdometerEvent &event) {
  CardGuard card;
  if (!card.held) { countDropped(true); return; }
  const uint32_t now = millis();
  if (segment.file &&
      (segment.bytes >= kSegmentMaxBytes ||
       now - segment.openedMs >= kSegmentDurationMs)) {
    closeSegment(segment);
  }
  if (!segment.file && !openSegment(segment)) {
    countDropped(true);
    return;
  }
  uint8_t record[kBinaryRecordBytes];
  putLe32(record, event.utcSeconds);
  putLe32(record + 4, event.odometerRaw);
  putLe32(record + 8, event.fuelValid ? event.fuelRaw : kMissingFuelRaw);
  putLe32(record + 12, event.uptimeMs);
  if (segment.file.write(record, sizeof(record)) != sizeof(record)) {
    countFailure();
    countDropped(true);
    segment.file.close();
    segment.partPath[0] = '\0';
    setActiveFile("", true);
    return;
  }
  segment.bytes += sizeof(record);
  countWritten(true);
  if (now - segment.lastFlushMs >= kOdometerFlushIntervalMs) {
    segment.file.flush();
    segment.lastFlushMs = now;
  }
}

void writerTask(void *) {
  recoverInterruptedSegments();
  const uint32_t bootId = esp_random();
  Segment odometerSegment;
  odometerSegment.bootId = bootId;
  odometerSegment.prefix = "odometer-v1";
  odometerSegment.odometer = true;
  OdometerEvent event;
  while (true) {
    if (xQueueReceive(sampleQueue, &event, pdMS_TO_TICKS(100)) == pdTRUE)
      writeOdometer(odometerSegment, event);
    const uint32_t now = millis();
    if (odometerSegment.file &&
        now - odometerSegment.lastFlushMs >= kOdometerFlushIntervalMs) {
      CardGuard card;
      if (card.held) {
        odometerSegment.file.flush();
        odometerSegment.lastFlushMs = now;
      }
    }
    if (odometerSegment.file &&
        now - odometerSegment.openedMs >= kSegmentDurationMs) {
      CardGuard card;
      if (card.held) closeSegment(odometerSegment);
    }
    if (stopRequested.load() && uxQueueMessagesWaiting(sampleQueue) == 0) break;
  }
  {
    CardGuard card;
    if (card.held) closeSegment(odometerSegment);
  }
  xSemaphoreGive(workerStopped);
  isRunning.store(false);
  vTaskDelete(nullptr);
}

} // namespace

bool begin() {
  if (isRunning.load()) return true;
  if (!cardMutex) cardMutex = xSemaphoreCreateMutex();
  if (!cardMutex) return false;
  {
    CardGuard card;
    if (!card.held || SD.cardType() == CARD_NONE || !SD.exists("/logs"))
      return false;
  }
  if (!clearLegacyLogsOnce()) return false;
  if (!sampleQueue) sampleQueue = xQueueCreate(kQueueDepth, sizeof(OdometerEvent));
  if (!workerStopped) workerStopped = xSemaphoreCreateBinary();
  if (!sampleQueue || !workerStopped) return false;
  xQueueReset(sampleQueue);
  xSemaphoreTake(workerStopped, 0);
  stopRequested.store(false);
  setActiveFile("");
  setActiveFile("", true);
  isRunning.store(true);
  if (xTaskCreate(writerTask, "sd_log", 8192, nullptr, 1, &workerHandle) != pdPASS) {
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

bool tryLockCard() {
  if (!cardMutex) cardMutex = xSemaphoreCreateMutex();
  return cardMutex && xSemaphoreTake(cardMutex, 0) == pdTRUE;
}

void unlockCard() {
  if (cardMutex) xSemaphoreGive(cardMutex);
}

bool stop(uint32_t timeoutMs) {
  if (!isRunning.load()) return true;
  stopRequested.store(true);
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

} // namespace storage_log
