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

namespace storage_log {
namespace {

constexpr uint32_t kQueueDepth = 64;
constexpr uint32_t kSegmentDurationMs = 15U * 60U * 1000U;
constexpr size_t kSegmentMaxBytes = 8U * 1024U * 1024U;
constexpr uint32_t kFlushIntervalMs = 5000;
constexpr char kCsvHeader[] =
    "uptime_ms,utc_s,valid_mask,trip_km,trip_fuel_l,trip_def_l,"
    "odometer_km,engine_fuel_total_l,speed_kmh,rpm,fuel_lph,"
    "boost_kpa,battery_v\n";

QueueHandle_t sampleQueue = nullptr;
SemaphoreHandle_t workerStopped = nullptr;
TaskHandle_t workerHandle = nullptr;
std::atomic<bool> isRunning{false};
std::atomic<bool> stopRequested{false};
portMUX_TYPE statsLock = portMUX_INITIALIZER_UNLOCKED;
Stats counters = {};

void countWritten() {
  portENTER_CRITICAL(&statsLock);
  ++counters.written;
  portEXIT_CRITICAL(&statsLock);
}

void countDropped() {
  portENTER_CRITICAL(&statsLock);
  ++counters.dropped;
  portEXIT_CRITICAL(&statsLock);
}

void countFailure() {
  portENTER_CRITICAL(&statsLock);
  ++counters.writeFailures;
  portEXIT_CRITICAL(&statsLock);
}

void setActiveFile(const char *path) {
  portENTER_CRITICAL(&statsLock);
  snprintf(counters.activeFile, sizeof(counters.activeFile), "%s", path);
  portEXIT_CRITICAL(&statsLock);
}

void recoverInterruptedSegments() {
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
    if (regular && name.startsWith("drive-") && name.endsWith(".part")) {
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
  setActiveFile("");
  return renamed;
}

bool openSegment(Segment &segment) {
  snprintf(segment.partPath, sizeof(segment.partPath),
           "/logs/drive-%08lX-%04lu.part",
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
    const size_t headerBytes = sizeof(kCsvHeader) - 1;
    if (segment.file.write(reinterpret_cast<const uint8_t *>(kCsvHeader),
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
  setActiveFile(segment.partPath);
  return true;
}

void writeSample(Segment &segment, const Sample &sample) {
  const uint32_t now = millis();
  if (segment.file &&
      (segment.bytes >= kSegmentMaxBytes ||
       now - segment.openedMs >= kSegmentDurationMs)) {
    closeSegment(segment);
  }
  if (!segment.file && !openSegment(segment)) {
    countDropped();
    return;
  }
  char row[288];
  const int length = snprintf(
      row, sizeof(row),
      "%lu,%lu,%08lX,%.3f,%.3f,%.4f,%.3f,%.3f,%.2f,%.1f,%.2f,%.1f,%.2f\n",
      static_cast<unsigned long>(sample.uptimeMs),
      static_cast<unsigned long>(sample.utcSeconds),
      static_cast<unsigned long>(sample.validMask),
      sample.tripKm, sample.tripFuelLiters, sample.tripDefLiters,
      sample.odometerKm, sample.engineFuelTotalLiters,
      static_cast<double>(sample.speedKmH), static_cast<double>(sample.rpm),
      static_cast<double>(sample.fuelLitersPerHour),
      static_cast<double>(sample.boostKpa),
      static_cast<double>(sample.batteryVolts));
  if (length <= 0 || static_cast<size_t>(length) >= sizeof(row) ||
      segment.file.write(reinterpret_cast<const uint8_t *>(row),
                         static_cast<size_t>(length)) != static_cast<size_t>(length)) {
    countFailure();
    countDropped();
    segment.file.close();
    segment.partPath[0] = '\0';
    setActiveFile("");
    return;
  }
  segment.bytes += static_cast<size_t>(length);
  countWritten();
  if (now - segment.lastFlushMs >= kFlushIntervalMs) {
    segment.file.flush();
    segment.lastFlushMs = now;
  }
}

void writerTask(void *) {
  recoverInterruptedSegments();
  Segment segment;
  segment.bootId = esp_random();
  Sample sample;
  while (true) {
    if (xQueueReceive(sampleQueue, &sample, pdMS_TO_TICKS(100)) == pdTRUE) {
      writeSample(segment, sample);
    } else if (segment.file &&
               millis() - segment.lastFlushMs >= kFlushIntervalMs) {
      segment.file.flush();
      segment.lastFlushMs = millis();
    }
    if (stopRequested.load() && uxQueueMessagesWaiting(sampleQueue) == 0) break;
  }
  closeSegment(segment);
  xSemaphoreGive(workerStopped);
  isRunning.store(false);
  vTaskDelete(nullptr);
}

} // namespace

bool begin() {
  if (isRunning.load()) return true;
  if (SD.cardType() == CARD_NONE || !SD.exists("/logs")) return false;
  if (!sampleQueue) sampleQueue = xQueueCreate(kQueueDepth, sizeof(Sample));
  if (!workerStopped) workerStopped = xSemaphoreCreateBinary();
  if (!sampleQueue || !workerStopped) return false;
  xQueueReset(sampleQueue);
  xSemaphoreTake(workerStopped, 0);
  stopRequested.store(false);
  setActiveFile("");
  isRunning.store(true);
  if (xTaskCreate(writerTask, "sd_log", 8192, nullptr, 1, &workerHandle) != pdPASS) {
    isRunning.store(false);
    workerHandle = nullptr;
    return false;
  }
  return true;
}

bool submit(const Sample &sample) {
  if (!isRunning.load() || stopRequested.load() || !sampleQueue ||
      xQueueSend(sampleQueue, &sample, 0) != pdTRUE) {
    countDropped();
    return false;
  }
  return true;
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
