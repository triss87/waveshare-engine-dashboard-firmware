#include "storage_log.h"

#include <Arduino.h>
#include <SD.h>
#include <esp_random.h>
#include <freertos/FreeRTOS.h>
#include <freertos/queue.h>
#include <freertos/semphr.h>
#include <freertos/task.h>

#include <atomic>
#include <stdio.h>
#include <string.h>
#include <time.h>

namespace storage_log {
namespace {

constexpr uint32_t kQueueDepth = 128;
constexpr uint32_t kSegmentDurationMs = 15U * 60U * 1000U;
constexpr size_t kSegmentMaxBytes = 8U * 1024U * 1024U;
constexpr uint32_t kOdometerFlushIntervalMs = 1000;
constexpr char kOdometerCsvHeader[] =
    "timestamp_utc,odometer_km,ecm_total_fuel_l,uptime_ms\n";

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

void setActiveFile(const char *path, bool odometer = false) {
  portENTER_CRITICAL(&statsLock);
  char *target = odometer ? counters.activeOdometerFile : counters.activeFile;
  const size_t capacity = odometer ? sizeof(counters.activeOdometerFile) :
                                      sizeof(counters.activeFile);
  snprintf(target, capacity, "%s", path);
  portEXIT_CRITICAL(&statsLock);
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
  // An interrupted final row can be ignored by the cloud importer. A .part
  // file from an earlier boot is otherwise complete enough to upload.
  File entry = folder.openNextFile();
  while (entry) {
    String name = entry.name();
    const bool regular = !entry.isDirectory();
    entry.close();
    const int slash = name.lastIndexOf('/');
    if (slash >= 0) name = name.substring(slash + 1);
    if (regular && (name.startsWith("drive-") ||
                    name.startsWith("odometer-")) && name.endsWith(".part")) {
      const String from = String("/logs/") + name;
      const String to = from.substring(0, from.length() - 5) + ".csv";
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
  const char *header = nullptr;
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
  finalPath.replace(".part", ".csv");
  const bool renamed = SD.rename(segment.partPath, finalPath.c_str());
  if (!renamed) countFailure();
  segment.partPath[0] = '\0';
  segment.bytes = 0;
  setActiveFile("", segment.odometer);
  return renamed;
}

bool openSegment(Segment &segment) {
  snprintf(segment.partPath, sizeof(segment.partPath),
           "/logs/%s-%08lX-%04lu.part", segment.prefix,
           static_cast<unsigned long>(segment.bootId),
           static_cast<unsigned long>(segment.index++));
  segment.file = SD.open(segment.partPath, FILE_APPEND);
  if (!segment.file) {
    countFailure();
    segment.partPath[0] = '\0';
    return false;
  }
  segment.bytes = segment.file.size();
  if (segment.bytes == 0) {
    const size_t headerBytes = strlen(segment.header);
    if (segment.file.write(reinterpret_cast<const uint8_t *>(segment.header),
                           headerBytes) != headerBytes) {
      countFailure();
      segment.file.close();
      segment.partPath[0] = '\0';
      return false;
    }
    segment.bytes = headerBytes;
  }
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
  char timestamp[24] = {};
  if (event.utcSeconds >= 1700000000UL) {
    const time_t utc = static_cast<time_t>(event.utcSeconds);
    struct tm tmUtc;
    if (gmtime_r(&utc, &tmUtc))
      strftime(timestamp, sizeof(timestamp), "%Y-%m-%dT%H:%M:%SZ", &tmUtc);
  }
  char fuel[24] = {};
  if (event.fuelValid)
    snprintf(fuel, sizeof(fuel), "%.3f", event.fuelRaw * 0.001);
  char row[128];
  const int length = snprintf(row, sizeof(row), "%s,%.3f,%s,%lu\n",
                              timestamp, event.odometerRaw * 0.005, fuel,
                              static_cast<unsigned long>(event.uptimeMs));
  if (length <= 0 || static_cast<size_t>(length) >= sizeof(row) ||
      segment.file.write(reinterpret_cast<const uint8_t *>(row),
                         static_cast<size_t>(length)) != static_cast<size_t>(length)) {
    countFailure();
    countDropped(true);
    segment.file.close();
    segment.partPath[0] = '\0';
    setActiveFile("", true);
    return;
  }
  segment.bytes += static_cast<size_t>(length);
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
  odometerSegment.prefix = "odometer";
  odometerSegment.header = kOdometerCsvHeader;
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
