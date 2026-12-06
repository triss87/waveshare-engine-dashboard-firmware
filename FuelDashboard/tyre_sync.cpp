#include "tyre_sync.h"

#include "ota_update.h"
#include "storage_log.h"

#include <Arduino.h>
#include <HTTPClient.h>
#include <Preferences.h>
#include <WiFi.h>
#include <freertos/FreeRTOS.h>
#include <freertos/semphr.h>
#include <freertos/task.h>

#include <stddef.h>
#include <stdio.h>
#include <string.h>

namespace tyre_sync {
namespace {

constexpr uint32_t kConfigMagic = 0x31595354U; // TSY1
constexpr uint32_t kCursorMagic = 0x31524354U; // TCR1
constexpr uint32_t kFirstRecordOffset = storage_log::kTyreHeaderBytes;
constexpr uint32_t kRetryMs = 5000;
constexpr uint32_t kCheckpointMs = 60000;
constexpr char kPreferencesNamespace[] = "tyresync";
constexpr char kConfigKey[] = "config";
constexpr char kCursorKey[] = "cursor";
constexpr char kEventPath[] = "/api/tyres/events";
constexpr char kCheckpointPath[] = "/api/tyres/checkpoint";

struct ConfigBlob {
  uint32_t magic;
  uint32_t revision;
  char url[128];
  char token[96];
  uint32_t crc32;
};

struct CursorBlob {
  uint32_t magic;
  uint32_t configRevision;
  uint32_t nextOffset;
  uint32_t sequence;
  uint32_t crc32;
  uint32_t checksum;
};

static_assert(sizeof(ConfigBlob) == 236, "Unexpected tyre sync config layout");
static_assert(sizeof(CursorBlob) == 24, "Unexpected tyre sync cursor layout");

SemaphoreHandle_t stateMutex = nullptr;
TaskHandle_t workerHandle = nullptr;
ConfigBlob currentConfig = {};
CursorBlob currentCursor = {};
uint32_t configGeneration = 0;
char stateText[40] = "NOT CONFIGURED";
int32_t lastHttpStatus = 0;
uint32_t lastSuccessMs = 0;

uint32_t crc32(const uint8_t *bytes, size_t length) {
  uint32_t crc = UINT32_MAX;
  for (size_t index = 0; index < length; ++index) {
    crc ^= bytes[index];
    for (uint8_t bit = 0; bit < 8; ++bit)
      crc = (crc >> 1) ^ ((crc & 1U) ? 0xEDB88320U : 0U);
  }
  return ~crc;
}

uint32_t readLe32(const uint8_t *bytes) {
  return static_cast<uint32_t>(bytes[0]) |
      (static_cast<uint32_t>(bytes[1]) << 8) |
      (static_cast<uint32_t>(bytes[2]) << 16) |
      (static_cast<uint32_t>(bytes[3]) << 24);
}

bool validConfig(const ConfigBlob &config) {
  return config.magic == kConfigMagic && config.revision != 0 &&
      memchr(config.url, '\0', sizeof(config.url)) &&
      memchr(config.token, '\0', sizeof(config.token)) &&
      config.crc32 == crc32(reinterpret_cast<const uint8_t *>(&config),
                            offsetof(ConfigBlob, crc32));
}

bool validCursor(const CursorBlob &cursor, uint32_t revision) {
  return cursor.magic == kCursorMagic &&
      cursor.configRevision == revision &&
      cursor.nextOffset >= kFirstRecordOffset &&
      (cursor.nextOffset - kFirstRecordOffset) % storage_log::kTyreRecordBytes == 0 &&
      (cursor.nextOffset == kFirstRecordOffset || cursor.sequence != 0) &&
      cursor.checksum == crc32(reinterpret_cast<const uint8_t *>(&cursor),
                               offsetof(CursorBlob, checksum));
}

CursorBlob initialCursor(uint32_t revision) {
  CursorBlob cursor = {};
  cursor.magic = kCursorMagic;
  cursor.configRevision = revision;
  cursor.nextOffset = kFirstRecordOffset;
  cursor.checksum = crc32(reinterpret_cast<const uint8_t *>(&cursor),
                          offsetof(CursorBlob, checksum));
  return cursor;
}

bool saveCursor(const CursorBlob &cursor) {
  Preferences prefs;
  if (!prefs.begin(kPreferencesNamespace, false)) return false;
  const bool saved = prefs.putBytes(kCursorKey, &cursor, sizeof(cursor)) ==
                     sizeof(cursor);
  prefs.end();
  return saved;
}

void setState(const char *text, int32_t httpStatus = 0) {
  if (!stateMutex || xSemaphoreTake(stateMutex, pdMS_TO_TICKS(50)) != pdTRUE)
    return;
  snprintf(stateText, sizeof(stateText), "%s", text);
  lastHttpStatus = httpStatus;
  xSemaphoreGive(stateMutex);
}

bool parsePrivateHttpOrigin(const char *url) {
  if (!url || strncmp(url, "http://", 7) != 0 ||
      strlen(url) >= sizeof(ConfigBlob::url)) return false;
  const char *host = url + 7;
  const char *separator = strchr(host, ':');
  const size_t hostLength = separator ? static_cast<size_t>(separator - host) :
      strlen(host);
  if (hostLength < 7 || hostLength > 15) return false;
  char address[16] = {};
  memcpy(address, host, hostLength);
  uint8_t dots = 0;
  for (size_t index = 0; index < hostLength; ++index) {
    const char c = address[index];
    if (c == '.') ++dots;
    else if (c < '0' || c > '9') return false;
  }
  if (dots != 3) return false;
  IPAddress ip;
  if (!ip.fromString(address)) return false;
  const bool privateAddress = ip[0] == 10 ||
      (ip[0] == 172 && ip[1] >= 16 && ip[1] <= 31) ||
      (ip[0] == 192 && ip[1] == 168);
  if (!privateAddress) return false;
  if (separator) {
    const char *port = separator + 1;
    if (!*port) return false;
    uint32_t value = 0;
    for (; *port; ++port) {
      if (*port < '0' || *port > '9') return false;
      value = value * 10U + static_cast<uint32_t>(*port - '0');
      if (value > 65535U) return false;
    }
    if (!value) return false;
  }
  return true;
}

bool validBearerToken(const char *token) {
  if (!token) return false;
  const size_t length = strlen(token);
  if (length < 32 || length >= sizeof(ConfigBlob::token)) return false;
  for (size_t index = 0; index < length; ++index) {
    const char c = token[index];
    if (!((c >= 'a' && c <= 'z') ||
          (c >= 'A' && c <= 'Z') ||
          (c >= '0' && c <= '9') || c == '_' || c == '-' ||
          c == '.' || c == '~')) return false;
  }
  return true;
}

bool parseDecimalHeader(const String &value, uint32_t &number) {
  if (!value.length()) return false;
  uint64_t parsed = 0;
  for (size_t index = 0; index < value.length(); ++index) {
    const char c = value[index];
    if (c < '0' || c > '9') return false;
    parsed = parsed * 10U + static_cast<uint32_t>(c - '0');
    if (parsed > UINT32_MAX) return false;
  }
  number = static_cast<uint32_t>(parsed);
  return true;
}

void deviceIdText(char *out) {
  snprintf(out, 17, "%016llX",
           static_cast<unsigned long long>(ESP.getEfuseMac()));
}

bool collectExactAck(HTTPClient &http, const char *deviceId,
                     uint32_t expectedSequence, uint32_t expectedCrc) {
  uint32_t sequence = 0;
  uint32_t recordCrc = 0;
  return http.header("X-Tyre-Device-Id") == deviceId &&
      parseDecimalHeader(http.header("X-Tyre-Sequence"), sequence) &&
      parseDecimalHeader(http.header("X-Tyre-Crc32"), recordCrc) &&
      sequence == expectedSequence && recordCrc == expectedCrc;
}

bool requestCheckpoint(const ConfigBlob &config, const char *deviceId,
                       uint32_t &remoteSequence, uint32_t &remoteCrc,
                       int32_t &httpCode) {
  WiFiClient client;
  HTTPClient http;
  const String endpoint = String(config.url) + kCheckpointPath;
  if (!http.begin(client, endpoint)) return false;
  http.setConnectTimeout(1200);
  http.setTimeout(2500);
  http.setReuse(false);
  http.addHeader("Authorization", String("Bearer ") + config.token);
  http.addHeader("X-Tyre-Device-Id", deviceId);
  static const char *keys[] = {
      "X-Tyre-Device-Id", "X-Tyre-Sequence", "X-Tyre-Crc32"};
  http.collectHeaders(keys, 3);
  httpCode = http.GET();
  const bool accepted = httpCode == 200 &&
      http.header("X-Tyre-Device-Id") == deviceId &&
      parseDecimalHeader(http.header("X-Tyre-Sequence"), remoteSequence) &&
      parseDecimalHeader(http.header("X-Tyre-Crc32"), remoteCrc);
  http.end();
  return accepted;
}

bool uploadRecord(const ConfigBlob &config, const char *deviceId,
                  uint8_t *record, uint32_t sequence, uint32_t recordCrc,
                  int32_t &httpCode) {
  WiFiClient client;
  HTTPClient http;
  const String endpoint = String(config.url) + kEventPath;
  if (!http.begin(client, endpoint)) return false;
  http.setConnectTimeout(1200);
  http.setTimeout(2500);
  http.setReuse(false);
  http.addHeader("Authorization", String("Bearer ") + config.token);
  http.addHeader("X-Tyre-Device-Id", deviceId);
  http.addHeader("Content-Type", "application/octet-stream");
  static const char *keys[] = {
      "X-Tyre-Device-Id", "X-Tyre-Sequence", "X-Tyre-Crc32"};
  http.collectHeaders(keys, 3);
  httpCode = http.POST(record, storage_log::kTyreRecordBytes);
  const bool accepted = (httpCode == 200 || httpCode == 201) &&
      collectExactAck(http, deviceId, sequence, recordCrc);
  http.end();
  return accepted;
}

bool snapshotState(ConfigBlob &config, CursorBlob &cursor,
                   uint32_t &generation) {
  if (xSemaphoreTake(stateMutex, pdMS_TO_TICKS(50)) != pdTRUE) return false;
  config = currentConfig;
  cursor = currentCursor;
  generation = configGeneration;
  xSemaphoreGive(stateMutex);
  return true;
}

bool commitCursor(CursorBlob &candidate, uint32_t generation,
                  bool acknowledged = false) {
  if (xSemaphoreTake(stateMutex, pdMS_TO_TICKS(200)) != pdTRUE) return false;
  const bool current = generation == configGeneration &&
      candidate.configRevision == currentConfig.revision;
  const bool saved = current && saveCursor(candidate);
  if (saved) {
    currentCursor = candidate;
    if (acknowledged) {
      lastSuccessMs = millis();
      snprintf(stateText, sizeof(stateText), "SYNCED THROUGH %lu",
               static_cast<unsigned long>(candidate.sequence));
    }
  }
  xSemaphoreGive(stateMutex);
  return saved;
}

enum class MatchResult : uint8_t { Match, Conflict, Retry };

// TYR1 sequences increase but may skip when a recovery snapshot catches a
// missed append. Binary search verifies the server's checkpoint without a
// full-card scan or a long-held SD mutex.
MatchResult verifyRemoteCheckpoint(uint32_t sequence, uint32_t recordCrc,
                                   uint32_t fileBytes) {
  if (!sequence) return recordCrc == 0 ? MatchResult::Match :
                           MatchResult::Conflict;
  if (fileBytes < kFirstRecordOffset + storage_log::kTyreRecordBytes)
    return MatchResult::Conflict;
  const uint32_t count =
      (fileBytes - kFirstRecordOffset) / storage_log::kTyreRecordBytes;
  uint32_t low = 0;
  uint32_t high = count;
  uint8_t candidate[storage_log::kTyreRecordBytes];
  while (low < high) {
    const uint32_t mid = low + (high - low) / 2;
    const uint32_t offset = kFirstRecordOffset +
        mid * storage_log::kTyreRecordBytes;
    const storage_log::ReadResult read =
        storage_log::readTyreRecordAt(offset, candidate);
    if (read.status != storage_log::ReadStatus::Ok)
      return MatchResult::Retry;
    const uint32_t found = readLe32(candidate);
    if (found == sequence)
      return readLe32(candidate + 396) == recordCrc ?
          MatchResult::Match : MatchResult::Conflict;
    if (found < sequence) low = mid + 1;
    else high = mid;
  }
  return MatchResult::Conflict;
}

bool generationCurrent(uint32_t generation) {
  if (xSemaphoreTake(stateMutex, pdMS_TO_TICKS(50)) != pdTRUE) return false;
  const bool current = generation == configGeneration;
  xSemaphoreGive(stateMutex);
  return current;
}

void worker(void *) {
  static uint8_t record[storage_log::kTyreRecordBytes];
  static uint8_t prior[storage_log::kTyreRecordBytes];
  uint32_t lastCheckpointMs = 0;
  uint32_t checkpointGeneration = 0;
  for (;;) {
    ConfigBlob config = {};
    CursorBlob cursor = {};
    uint32_t generation = 0;
    if (!snapshotState(config, cursor, generation)) {
      vTaskDelay(pdMS_TO_TICKS(500));
      continue;
    }
    if (!config.url[0]) {
      setState("NOT CONFIGURED");
      vTaskDelay(pdMS_TO_TICKS(1000));
      continue;
    }
    if (WiFi.status() != WL_CONNECTED || ota::busy()) {
      setState(WiFi.status() == WL_CONNECTED ? "WAITING FOR OTA" :
               "WAITING FOR WI-FI");
      vTaskDelay(pdMS_TO_TICKS(1000));
      continue;
    }
    const storage_log::Stats log = storage_log::stats();
    if (!log.running || !log.startupComplete || !log.tyreFileReady) {
      setState("WAITING FOR SD LOG");
      vTaskDelay(pdMS_TO_TICKS(1000));
      continue;
    }
    char deviceId[17];
    deviceIdText(deviceId);
    if (checkpointGeneration != generation ||
        millis() - lastCheckpointMs >= kCheckpointMs) {
      uint32_t remoteSequence = 0;
      uint32_t remoteCrc = 0;
      int32_t httpCode = 0;
      if (!requestCheckpoint(config, deviceId, remoteSequence, remoteCrc,
                             httpCode)) {
        setState(httpCode == 401 || httpCode == 403 ?
                 "SERVER AUTH FAILED" :
                 httpCode == 404 ? "SERVER API MISSING" :
                 "SERVER CHECK RETRY", httpCode);
        vTaskDelay(pdMS_TO_TICKS(kRetryMs));
        continue;
      }
      if (!generationCurrent(generation)) continue;
      if (remoteSequence < cursor.sequence) {
        CursorBlob rewind = initialCursor(config.revision);
        if (!commitCursor(rewind, generation)) {
          setState("CHECKPOINT SAVE RETRY");
          vTaskDelay(pdMS_TO_TICKS(kRetryMs));
          continue;
        }
        cursor = rewind;
      } else if (remoteSequence == cursor.sequence &&
                 remoteCrc != cursor.crc32) {
        setState("SERVER HISTORY CONFLICT", 409);
        vTaskDelay(pdMS_TO_TICKS(kRetryMs));
        continue;
      } else if (remoteSequence > cursor.sequence) {
        const MatchResult match = verifyRemoteCheckpoint(
            remoteSequence, remoteCrc, log.tyreFileBytes);
        if (match != MatchResult::Match) {
          setState(match == MatchResult::Conflict ?
                   "SERVER HISTORY CONFLICT" : "SD CHECK RETRY",
                   match == MatchResult::Conflict ? 409 : 0);
          vTaskDelay(pdMS_TO_TICKS(kRetryMs));
          continue;
        }
      }
      lastCheckpointMs = millis();
      checkpointGeneration = generation;
    }
    // A replacement or truncated card cannot reuse the old byte cursor.
    // Replaying old records is safe because the website is idempotent.
    if (cursor.nextOffset > log.tyreFileBytes) {
      CursorBlob rewind = initialCursor(config.revision);
      if (!commitCursor(rewind, generation)) {
        setState("CHECKPOINT SAVE RETRY");
        vTaskDelay(pdMS_TO_TICKS(kRetryMs));
      }
      continue;
    }
    if (cursor.nextOffset > kFirstRecordOffset) {
      const storage_log::ReadResult previous =
          storage_log::readTyreRecordAt(cursor.nextOffset -
              storage_log::kTyreRecordBytes, prior);
      if (previous.status == storage_log::ReadStatus::Ok &&
          (readLe32(prior) != cursor.sequence ||
           readLe32(prior + 396) != cursor.crc32)) {
        CursorBlob rewind = initialCursor(config.revision);
        if (!commitCursor(rewind, generation)) setState("CHECKPOINT SAVE RETRY");
        continue;
      }
      if (previous.status != storage_log::ReadStatus::Ok) {
        setState("SD CHECK RETRY");
        vTaskDelay(pdMS_TO_TICKS(1000));
        continue;
      }
    }
    if (cursor.nextOffset >= log.tyreFileBytes) {
      setState("ALL CHANGES ACKED", 200);
      vTaskDelay(pdMS_TO_TICKS(500));
      continue;
    }
    const storage_log::ReadResult read =
        storage_log::readTyreRecordAt(cursor.nextOffset, record);
    if (read.status != storage_log::ReadStatus::Ok) {
      setState("SD READ RETRY");
      vTaskDelay(pdMS_TO_TICKS(1000));
      continue;
    }
    const uint32_t sequence = readLe32(record);
    const uint32_t recordCrc = readLe32(record + 396);
    if (sequence <= cursor.sequence) {
      setState("LOCAL HISTORY CONFLICT", 409);
      vTaskDelay(pdMS_TO_TICKS(kRetryMs));
      continue;
    }
    setState("SENDING TYRE CHANGE");
    int32_t httpCode = 0;
    if (!uploadRecord(config, deviceId, record, sequence, recordCrc,
                      httpCode)) {
      setState(httpCode == 409 ? "SERVER HISTORY CONFLICT" :
               httpCode == 401 || httpCode == 403 ?
                   "SERVER AUTH FAILED" :
               httpCode == 404 ? "SERVER API MISSING" :
               "UPLOAD RETRY", httpCode);
      vTaskDelay(pdMS_TO_TICKS(kRetryMs));
      continue;
    }
    CursorBlob next = {};
    next.magic = kCursorMagic;
    next.configRevision = config.revision;
    next.nextOffset = cursor.nextOffset + storage_log::kTyreRecordBytes;
    next.sequence = sequence;
    next.crc32 = recordCrc;
    next.checksum = crc32(reinterpret_cast<const uint8_t *>(&next),
                          offsetof(CursorBlob, checksum));
    if (!commitCursor(next, generation, true)) {
      setState("ACK SAVE RETRY", httpCode);
      vTaskDelay(pdMS_TO_TICKS(kRetryMs));
      continue;
    }
  }
}

} // namespace

bool begin() {
  if (workerHandle) return true;
  if (!stateMutex) {
    stateMutex = xSemaphoreCreateMutex();
    if (!stateMutex) return false;
    Preferences prefs;
    if (prefs.begin(kPreferencesNamespace, true)) {
      ConfigBlob savedConfig = {};
      if (prefs.getBytesLength(kConfigKey) == sizeof(savedConfig) &&
          prefs.getBytes(kConfigKey, &savedConfig, sizeof(savedConfig)) ==
              sizeof(savedConfig) && validConfig(savedConfig) &&
          (!savedConfig.url[0] ||
           (parsePrivateHttpOrigin(savedConfig.url) &&
            validBearerToken(savedConfig.token))))
        currentConfig = savedConfig;
      CursorBlob savedCursor = {};
      if (prefs.getBytesLength(kCursorKey) == sizeof(savedCursor) &&
          prefs.getBytes(kCursorKey, &savedCursor, sizeof(savedCursor)) ==
              sizeof(savedCursor) &&
          validCursor(savedCursor, currentConfig.revision))
        currentCursor = savedCursor;
      prefs.end();
    }
    if (!currentCursor.magic)
      currentCursor = initialCursor(currentConfig.revision);
    configGeneration = currentConfig.revision;
  }
  // Leave the network task unallocated until this LCD has been paired. This
  // preserves internal heap for the existing diagnostics and OTA service.
  if (!currentConfig.url[0]) return true;
  if (xTaskCreatePinnedToCore(worker, "tyre_sync", 8192, nullptr, 0,
                              &workerHandle, 0) != pdPASS) {
    workerHandle = nullptr;
    setState("WORKER START RETRY");
    return false;
  }
  return true;
}

ConfigResult configure(const char *url, const char *token) {
  if (!stateMutex) return ConfigResult::NotStarted;
  if (!url || !token) return ConfigResult::InvalidUrl;
  const bool disable = !url[0] && !token[0];
  if (!disable && !parsePrivateHttpOrigin(url)) return ConfigResult::InvalidUrl;
  if (!disable && !validBearerToken(token)) return ConfigResult::InvalidToken;
  if (xSemaphoreTake(stateMutex, pdMS_TO_TICKS(500)) != pdTRUE)
    return ConfigResult::StorageError;
  if (strcmp(url, currentConfig.url) == 0 &&
      strcmp(token, currentConfig.token) == 0) {
    xSemaphoreGive(stateMutex);
    // A prior task allocation may have failed after NVS accepted this
    // destination. Re-entering the same details should retry the worker.
    return !disable && !begin() ? ConfigResult::NotStarted :
                                  ConfigResult::Unchanged;
  }
  ConfigBlob next = {};
  next.magic = kConfigMagic;
  next.revision = currentConfig.revision + 1;
  if (!next.revision) next.revision = 1;
  snprintf(next.url, sizeof(next.url), "%s", url);
  snprintf(next.token, sizeof(next.token), "%s", token);
  next.crc32 = crc32(reinterpret_cast<const uint8_t *>(&next),
                     offsetof(ConfigBlob, crc32));
  Preferences prefs;
  const bool opened = prefs.begin(kPreferencesNamespace, false);
  const bool saved = opened &&
      prefs.putBytes(kConfigKey, &next, sizeof(next)) == sizeof(next);
  if (opened) prefs.end();
  if (!saved) {
    xSemaphoreGive(stateMutex);
    return ConfigResult::StorageError;
  }
  currentConfig = next;
  currentCursor = initialCursor(next.revision);
  ++configGeneration;
  snprintf(stateText, sizeof(stateText), "%s",
           disable ? "NOT CONFIGURED" : "CHECKING SERVER");
  lastHttpStatus = 0;
  xSemaphoreGive(stateMutex);
  if (!disable && !begin()) return ConfigResult::NotStarted;
  return disable ? ConfigResult::Disabled : ConfigResult::Saved;
}

const char *configResultText(ConfigResult result) {
  switch (result) {
    case ConfigResult::Saved: return "saved";
    case ConfigResult::Unchanged: return "unchanged";
    case ConfigResult::Disabled: return "disabled";
    case ConfigResult::InvalidUrl: return "use a private-LAN HTTP IPv4 origin";
    case ConfigResult::InvalidToken: return "token must be 32-95 URL-safe characters";
    case ConfigResult::StorageError: return "NVS save failed";
    case ConfigResult::NotStarted: return "sync worker unavailable";
  }
  return "unknown error";
}

Snapshot snapshot() {
  Snapshot result = {};
  result.wifiConnected = WiFi.status() == WL_CONNECTED;
  const storage_log::Stats log = storage_log::stats();
  if (!stateMutex ||
      xSemaphoreTake(stateMutex, pdMS_TO_TICKS(20)) != pdTRUE) {
    snprintf(result.state, sizeof(result.state), "BUSY");
    return result;
  }
  result.started = workerHandle != nullptr;
  result.configured = currentConfig.url[0] != '\0';
  snprintf(result.url, sizeof(result.url), "%s", currentConfig.url);
  snprintf(result.state, sizeof(result.state), "%s", stateText);
  result.acknowledgedSequence = currentCursor.sequence;
  result.lastSuccessMs = lastSuccessMs;
  result.lastHttpStatus = lastHttpStatus;
  if (log.tyreFileBytes >= currentCursor.nextOffset)
    result.pendingRecords = (log.tyreFileBytes - currentCursor.nextOffset) /
        storage_log::kTyreRecordBytes;
  xSemaphoreGive(stateMutex);
  return result;
}

} // namespace tyre_sync
