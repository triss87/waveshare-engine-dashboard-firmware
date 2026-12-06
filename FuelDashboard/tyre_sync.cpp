#include "tyre_sync.h"

#include "ota_update.h"
#include "storage_log.h"

#include <Arduino.h>
#include <esp_crt_bundle.h>
#include <esp_http_client.h>
#include <Preferences.h>
#include <WiFi.h>
#include <freertos/FreeRTOS.h>
#include <freertos/semphr.h>
#include <freertos/task.h>

#include <stddef.h>
#include <stdio.h>
#include <string.h>
#include <strings.h>
#include <time.h>
#include <atomic>

namespace tyre_sync {
namespace {

constexpr uint32_t kLegacyConfigMagic = 0x31595354U; // TSY1, LAN-only
constexpr uint32_t kConfigMagic = 0x32595354U; // TSY2, verified cloud HTTPS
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
std::atomic<bool> pauseRequested{false};
std::atomic<bool> updatePagePauseRequested{false};
std::atomic<bool> workerStopped{true};
std::atomic<uint32_t> workerStoppedAtMs{0};
ConfigBlob currentConfig = {};
CursorBlob currentCursor = {};
uint32_t configGeneration = 0;
char stateText[40] = "NOT CONFIGURED";
int32_t lastHttpStatus = 0;
uint32_t lastSuccessMs = 0;

bool syncPauseRequested() {
  return pauseRequested.load() || updatePagePauseRequested.load();
}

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
  return (config.magic == kConfigMagic || config.magic == kLegacyConfigMagic) &&
      config.revision != 0 &&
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

bool validOrigin(const char *url) {
  return url && (strcmp(url, "https://gmt016.com") == 0 ||
                 parsePrivateHttpOrigin(url));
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

struct ResponseHeaders {
  char device[17] = {};
  char sequence[11] = {};
  char crc[11] = {};
  bool invalid = false;
};

esp_err_t onSyncHeader(esp_http_client_event_t *event) {
  if (event->event_id != HTTP_EVENT_ON_HEADER || !event->header_key ||
      !event->header_value) return ESP_OK;
  ResponseHeaders *headers = static_cast<ResponseHeaders *>(event->user_data);
  char *target = nullptr;
  size_t capacity = 0;
  if (strcasecmp(event->header_key, "X-Tyre-Device-Id") == 0) {
    target = headers->device; capacity = sizeof(headers->device);
  } else if (strcasecmp(event->header_key, "X-Tyre-Sequence") == 0) {
    target = headers->sequence; capacity = sizeof(headers->sequence);
  } else if (strcasecmp(event->header_key, "X-Tyre-Crc32") == 0) {
    target = headers->crc; capacity = sizeof(headers->crc);
  }
  if (target) {
    if (target[0] || strlen(event->header_value) >= capacity)
      headers->invalid = true;
    else snprintf(target, capacity, "%s", event->header_value);
  }
  return ESP_OK;
}

bool request(const ConfigBlob &config, const char *deviceId,
             const char *path, uint8_t *record, ResponseHeaders &headers,
             int32_t &httpCode, size_t bodyBytes = storage_log::kTyreRecordBytes) {
  if (!validOrigin(config.url) || syncPauseRequested() || ota::busy()) return false;
  const String endpoint = String(config.url) + path;
  esp_http_client_config_t options = {};
  options.url = endpoint.c_str();
  options.crt_bundle_attach = esp_crt_bundle_attach;
  options.event_handler = onSyncHeader;
  options.user_data = &headers;
  options.timeout_ms = 10000;
  options.buffer_size = 4096;
  options.buffer_size_tx = 1024;
  options.disable_auto_redirect = true; // Never forward device credentials.
  options.user_agent = "EngineDashboard-TyreSync/2";
  esp_http_client_handle_t client = esp_http_client_init(&options);
  if (!client) return false;
  const String authorization = String("Bearer ") + config.token;
  esp_http_client_set_header(client, "Authorization", authorization.c_str());
  esp_http_client_set_header(client, "X-Tyre-Device-Id", deviceId);
  if (record) {
    esp_http_client_set_method(client, HTTP_METHOD_POST);
    esp_http_client_set_header(client, "Content-Type", "application/octet-stream");
    esp_http_client_set_post_field(client, reinterpret_cast<const char *>(record),
                                   bodyBytes);
  }
  const esp_err_t result = esp_http_client_perform(client);
  httpCode = result == ESP_OK ? esp_http_client_get_status_code(client) :
                                static_cast<int32_t>(result) * -1;
  esp_http_client_cleanup(client);
  return result == ESP_OK && !headers.invalid &&
         strcmp(headers.device, deviceId) == 0;
}

bool requestCheckpoint(const ConfigBlob &config, const char *deviceId,
                       uint32_t &remoteSequence, uint32_t &remoteCrc,
                       int32_t &httpCode) {
  ResponseHeaders headers;
  return request(config, deviceId, kCheckpointPath, nullptr, headers, httpCode) &&
      httpCode == 200 &&
      parseDecimalHeader(String(headers.sequence), remoteSequence) &&
      parseDecimalHeader(String(headers.crc), remoteCrc);
}

bool uploadRecord(const ConfigBlob &config, const char *deviceId,
                  uint8_t *record, uint32_t sequence, uint32_t recordCrc,
                  int32_t &httpCode) {
  ResponseHeaders headers;
  uint32_t acknowledgedSequence = 0, acknowledgedCrc = 0;
  return request(config, deviceId, kEventPath, record, headers, httpCode) &&
      (httpCode == 200 || httpCode == 201) &&
      parseDecimalHeader(String(headers.sequence), acknowledgedSequence) &&
      parseDecimalHeader(String(headers.crc), acknowledgedCrc) &&
      acknowledgedSequence == sequence && acknowledgedCrc == recordCrc;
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

// ODO1 records have no embedded sequence/CRC. Wrap the original 16 bytes
// with their stable 1-based file position and a CRC, without rewriting SD.
void odometerEnvelope(const uint8_t *raw, uint32_t sequence, uint8_t *out) {
  for (unsigned i = 0; i < 4; ++i) out[i] = sequence >> (8 * i);
  memcpy(out + 4, raw, storage_log::kBinaryRecordBytes);
  const uint32_t checksum = crc32(out, 20);
  for (unsigned i = 0; i < 4; ++i) out[20 + i] = checksum >> (8 * i);
}

void stepOdometer(const ConfigBlob &config, const char *deviceId,
                  uint32_t generation) {
  static uint32_t activeGeneration = 0, sequence = 0, checksum = 0;
  static uint32_t lastCheckMs = 0, retryAt = 0;
  static bool checked = false;
  static uint8_t chunk[storage_log::kDownloadChunkBytes];
  static uint8_t batch[24 * 16];
  if (activeGeneration != generation) {
    activeGeneration = generation; sequence = checksum = lastCheckMs = retryAt = 0;
    checked = false;
  }
  if (retryAt && static_cast<int32_t>(millis() - retryAt) < 0) return;
  retryAt = millis() + kRetryMs;
  const storage_log::Stats log = storage_log::stats();
  if (!log.running || !log.startupComplete || !log.fileReady ||
      log.fileBytes < storage_log::kBinaryHeaderBytes) return;
  uint32_t count = (log.fileBytes - storage_log::kBinaryHeaderBytes) /
                   storage_log::kBinaryRecordBytes;
  if(log.telemetryFirstOdometerSequence && count>=log.telemetryFirstOdometerSequence)
    count=log.telemetryFirstOdometerSequence-1;
  if (checked && sequence == count) { retryAt = 0; return; }
  if (!count && !sequence) { retryAt = 0; return; }
  if (!checked || millis() - lastCheckMs >= kCheckpointMs) {
    ResponseHeaders headers;
    int32_t code = 0;
    uint32_t remoteSequence = 0, remoteCrc = 0;
    if (!request(config, deviceId, "/api/odometer/checkpoint", nullptr, headers, code) ||
        code != 200 || !parseDecimalHeader(String(headers.sequence), remoteSequence) ||
        !parseDecimalHeader(String(headers.crc), remoteCrc)) return;
    if (!generationCurrent(generation)) return;
    if (!remoteSequence && remoteCrc) return;
    sequence = remoteSequence; checksum = remoteCrc;
    checked = true; lastCheckMs = millis();
  }
  // Never append a replaced card over different server history.
  if (sequence > count) return;
  if (sequence) {
    const auto prior = storage_log::readOdometerChunk(
        storage_log::kBinaryHeaderBytes + (sequence - 1) * 16, chunk);
    if (prior.status != storage_log::ReadStatus::Ok || prior.bytesRead < 16) return;
    odometerEnvelope(chunk, sequence, batch);
    if (readLe32(batch + 20) != checksum) return;
  }
  if (sequence == count) { retryAt = 0; return; }
  const auto read = storage_log::readOdometerChunk(
      storage_log::kBinaryHeaderBytes + sequence * 16, chunk);
  if (read.status != storage_log::ReadStatus::Ok || read.bytesRead < 16) return;
  const uint32_t available = read.bytesRead / 16;
  uint32_t records = available < 16 ? available : 16;
  if(records>count-sequence)records=count-sequence;
  for (uint32_t i = 0; i < records; ++i)
    odometerEnvelope(chunk + i * 16, sequence + i + 1, batch + i * 24);
  const uint32_t lastSequence = sequence + records;
  const uint32_t lastCrc = readLe32(batch + (records - 1) * 24 + 20);
  ResponseHeaders headers;
  int32_t code = 0;
  uint32_t ackSequence = 0, ackCrc = 0;
  const bool accepted = request(config, deviceId, "/api/odometer/events", batch,
                                headers, code, records * 24) &&
      (code == 200 || code == 201) &&
      parseDecimalHeader(String(headers.sequence), ackSequence) &&
      parseDecimalHeader(String(headers.crc), ackCrc) &&
      ackSequence == lastSequence && ackCrc == lastCrc;
  if (accepted && generationCurrent(generation)) {
    sequence = lastSequence; checksum = lastCrc; retryAt = 0;
  } else if (code == 409) checked = false;
  // The server checkpoint is the durable cursor. Reboot queries it and
  // verifies its exact SD record before resuming, avoiding NVS writes/km.
}

void stepTelemetry(const ConfigBlob &config,const char *deviceId,uint32_t generation) {
  static uint32_t activeGeneration=0,sequence=0,checksum=0,retryAt=0,lastCheck=0;
  static bool checked=false;
  static uint8_t records[512];
  if(activeGeneration!=generation){activeGeneration=generation;sequence=checksum=retryAt=lastCheck=0;checked=false;}
  if(retryAt && static_cast<int32_t>(millis()-retryAt)<0)return;
  retryAt=millis()+kRetryMs;
  const auto log=storage_log::stats();
  if(!log.running || !log.startupComplete || !log.telemetryFileReady || log.telemetryFileBytes<=24){retryAt=0;return;}
  const uint32_t count=(log.telemetryFileBytes-24)/32;
  if(checked && sequence==count){retryAt=0;return;}
  if(!checked || millis()-lastCheck>=kCheckpointMs){
    ResponseHeaders headers;int32_t code=0;uint32_t remote=0,crc=0;
    if(!request(config,deviceId,"/api/telemetry/checkpoint",nullptr,headers,code)||code!=200||
       !parseDecimalHeader(String(headers.sequence),remote)||!parseDecimalHeader(String(headers.crc),crc))return;
    if(!generationCurrent(generation)||(!remote&&crc))return;
    sequence=remote;checksum=crc;checked=true;lastCheck=millis();
  }
  if(sequence>count)return;
  if(sequence){const auto prior=storage_log::readTelemetryChunk(24+(sequence-1)*32,records);
    if(prior.status!=storage_log::ReadStatus::Ok||prior.bytesRead<32||readLe32(records+28)!=checksum)return;}
  if(sequence==count){retryAt=0;return;}
  const auto read=storage_log::readTelemetryChunk(24+sequence*32,records);
  if(read.status!=storage_log::ReadStatus::Ok||!read.bytesRead||read.bytesRead%32)return;
  const uint32_t final=sequence+read.bytesRead/32;
  const uint32_t finalCrc=readLe32(records+read.bytesRead-4);
  ResponseHeaders headers;int32_t code=0;uint32_t ack=0,ackCrc=0;
  if(request(config,deviceId,"/api/telemetry/events",records,headers,code,read.bytesRead)&&
     (code==200||code==201)&&parseDecimalHeader(String(headers.sequence),ack)&&
     parseDecimalHeader(String(headers.crc),ackCrc)&&ack==final&&ackCrc==finalCrc&&generationCurrent(generation)){
    sequence=final;checksum=finalCrc;retryAt=0;
  }else if(code==409)checked=false;
}

void stepService(const ConfigBlob &config,const char *deviceId,uint32_t generation){
 static uint32_t activeGeneration=0,syncedBytes=24,retryAt=0;
 static uint8_t record[storage_log::kServiceRecordBytes];
 if(activeGeneration!=generation){activeGeneration=generation;syncedBytes=24;retryAt=0;}
 if(retryAt&&static_cast<int32_t>(millis()-retryAt)<0)return;
 const auto log=storage_log::stats();
 if(!log.running||!log.startupComplete||!log.serviceFileReady||log.serviceFileBytes<=24||log.serviceFileBytes==syncedBytes)return;
 retryAt=millis()+kRetryMs;
 ResponseHeaders checkpoint;int32_t code=0;uint32_t sequence=0,checksum=0;
 if(!request(config,deviceId,"/api/service/checkpoint",nullptr,checkpoint,code)||code!=200||!parseDecimalHeader(String(checkpoint.sequence),sequence)||!parseDecimalHeader(String(checkpoint.crc),checksum))return;
 if(!generationCurrent(generation)||(!sequence&&checksum))return;
 uint32_t offset=24;
 if(sequence){
  uint32_t low=0,high=(log.serviceFileBytes-24)/96;bool found=false;
  while(low<high){const uint32_t mid=low+(high-low)/2;const auto read=storage_log::readServiceRecordAt(24+mid*96,record);if(read.status!=storage_log::ReadStatus::Ok)return;
   const uint32_t current=readLe32(record);if(current==sequence){if(readLe32(record+92)!=checksum)return;offset=24+(mid+1)*96;found=true;break;}if(current<sequence)low=mid+1;else high=mid;
  }
  if(!found)return;
 }
 if(offset>=log.serviceFileBytes){syncedBytes=offset;retryAt=0;return;}
 const auto read=storage_log::readServiceRecordAt(offset,record);if(read.status!=storage_log::ReadStatus::Ok)return;
 const uint32_t expected=readLe32(record),crc=readLe32(record+92);
 ResponseHeaders ack;uint32_t ackSequence=0,ackCrc=0;
 if(request(config,deviceId,"/api/service/events",record,ack,code,96)&&(code==200||code==201)&&parseDecimalHeader(String(ack.sequence),ackSequence)&&parseDecimalHeader(String(ack.crc),ackCrc)&&ackSequence==expected&&ackCrc==crc&&generationCurrent(generation)){syncedBytes=offset+96;retryAt=0;}
}

void worker(void *) {
  static uint8_t record[storage_log::kTyreRecordBytes];
  static uint8_t prior[storage_log::kTyreRecordBytes];
  uint32_t lastCheckpointMs = 0;
  uint32_t checkpointGeneration = 0;
  for (;;) {
    if (syncPauseRequested()) {
      setState("PAUSED FOR UPDATE");
      workerHandle = nullptr;
      workerStoppedAtMs.store(millis());
      workerStopped.store(true);
      vTaskDelete(nullptr);
      return;
    }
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
    // TLS certificate validity requires a clock. Wait only in this worker;
    // CAN, display and SD logging continue while time or internet is absent.
    if (strncmp(config.url, "https://", 8) == 0 && time(nullptr) < 1700000000) {
      static uint32_t lastTimeRequestMs = 0;
      if (!lastTimeRequestMs || millis() - lastTimeRequestMs > 60000) {
        configTime(0, 0, "pool.ntp.org", "time.google.com");
        lastTimeRequestMs = millis();
      }
      setState("WAITING FOR NETWORK TIME");
      vTaskDelay(pdMS_TO_TICKS(1000));
      continue;
    }
    char deviceId[17];
    deviceIdText(deviceId);
    stepService(config, deviceId, generation);
    stepOdometer(config, deviceId, generation);
    stepTelemetry(config, deviceId, generation);
    const storage_log::Stats log = storage_log::stats();
    if (!log.running || !log.startupComplete || !log.tyreFileReady) {
      setState("WAITING FOR SD LOG");
      vTaskDelay(pdMS_TO_TICKS(1000));
      continue;
    }
    if (cursor.nextOffset < log.tyreFileBytes &&
        (checkpointGeneration != generation ||
         millis() - lastCheckpointMs >= kCheckpointMs)) {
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
  if (syncPauseRequested() || ota::busy() || workerHandle) return true;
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
           (validOrigin(savedConfig.url) &&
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
    // v0.56.0 could only save LAN addresses. Carry the owner's existing
    // credential forward to the now-hosted website without pairing again.
    if (currentConfig.magic == kLegacyConfigMagic && currentConfig.url[0] &&
        parsePrivateHttpOrigin(currentConfig.url)) {
      currentConfig.magic = kConfigMagic;
      snprintf(currentConfig.url, sizeof(currentConfig.url), "%s",
               "https://gmt016.com");
      currentConfig.crc32 = crc32(
          reinterpret_cast<const uint8_t *>(&currentConfig),
          offsetof(ConfigBlob, crc32));
      Preferences migration;
      if (migration.begin(kPreferencesNamespace, false)) {
        migration.putBytes(kConfigKey, &currentConfig, sizeof(currentConfig));
        migration.end();
      }
    }
    if (!currentCursor.magic)
      currentCursor = initialCursor(currentConfig.revision);
    configGeneration = currentConfig.revision;
  }
  // Leave the network task unallocated until this LCD has been paired. This
  // preserves internal heap for the existing diagnostics and OTA service.
  if (!currentConfig.url[0]) return true;
  workerStopped.store(false);
  if (xTaskCreatePinnedToCore(worker, "tyre_sync", 16384, nullptr, 0,
                              &workerHandle, 0) != pdPASS) {
    workerHandle = nullptr;
    workerStopped.store(true);
    setState("WORKER START RETRY");
    return false;
  }
  return true;
}

void pauseForUpdatePage() {
  updatePagePauseRequested.store(true);
}

bool updatePagePauseReady() {
  if (!updatePagePauseRequested.load() || !workerStopped.load()) return false;
  // The worker marks itself stopped just before self-deleting. Give the idle
  // task time to reclaim its 16 KiB stack before the Update page becomes live.
  const uint32_t stoppedAt = workerStoppedAtMs.load();
  return !stoppedAt || millis() - stoppedAt >= 50;
}

void resumeAfterUpdatePage() {
  updatePagePauseRequested.store(false);
  // OTA has its own independent pause. If it remains active, begin() and all
  // website requests continue to be gated until the OTA worker completes.
}

bool pauseForOta(uint32_t timeoutMs) {
  pauseRequested.store(true);
  const uint32_t start = millis();
  while (!workerStopped.load() && millis() - start < timeoutMs)
    vTaskDelay(pdMS_TO_TICKS(20));
  if (!workerStopped.load()) return false;
  // FreeRTOS's idle task must reclaim the deleted worker's stack/TCB.
  vTaskDelay(pdMS_TO_TICKS(50));
  return true;
}

void resumeAfterOta() {
  pauseRequested.store(false);
  // The normal main-loop begin retry starts uploads after the OTA stack has
  // been freed. No NVS credential, cursor or SD record is changed.
}

ConfigResult configure(const char *url, const char *token) {
  if (!stateMutex) return ConfigResult::NotStarted;
  if (!url || !token) return ConfigResult::InvalidUrl;
  const bool disable = !url[0] && !token[0];
  if (!disable && !validOrigin(url)) return ConfigResult::InvalidUrl;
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
    case ConfigResult::InvalidUrl: return "use https://gmt016.com or a private-LAN HTTP origin";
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
