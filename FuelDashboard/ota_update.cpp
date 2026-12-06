#include "ota_update.h"
#include "tyre_sync.h"

#include <Arduino.h>
#include <Preferences.h>
#include <Update.h>
#include <WiFi.h>

#include <cJSON.h>
#include <esp_crt_bundle.h>
#include <esp_http_client.h>
#include <esp_ota_ops.h>
#include <esp_partition.h>
#include <esp_wifi.h>
#include <mbedtls/sha256.h>

#include <ctype.h>
#include <stdio.h>
#include <string.h>
#include <strings.h>
#include <time.h>

// The high-performance Arduino core otherwise marks a new OTA image valid
// before setup() has tested the display and CAN hardware.
extern "C" bool verifyRollbackLater(void) { return true; }

namespace ota {
namespace {

constexpr char kManifestUrl[] =
    "https://github.com/triss87/waveshare-engine-dashboard-firmware/releases/latest/download/manifest.json";
constexpr char kFirmwarePrefix[] =
    "https://github.com/triss87/waveshare-engine-dashboard-firmware/releases/download/v";
constexpr char kBoard[] = "waveshare-esp32-s3-touch-lcd-7";
constexpr uint32_t kAppSlotSize = 0x330000;
constexpr size_t kMaxManifest = 4096;
constexpr uint32_t kConnectTimeoutMs = 20000;
constexpr uint32_t kScanRetryDelayMs = 600;
constexpr uint32_t kScanTimeoutMs = 15000;
constexpr uint8_t kMaxScanAttempts = 3;
constexpr uint32_t kWifiSettingsMagic = 0x31494657;
constexpr uint32_t kTimeTimeoutMs = 20000;
constexpr int kHttpTimeoutMs = 15000;

struct Manifest {
  char version[16];
  char firmware[256];
  char sha256[65];
  uint32_t size;
};

struct StoredWifi {
  uint32_t magic;
  char ssid[33];
  char password[65];
};

struct HttpResponse {
  esp_http_client_handle_t client = nullptr;
  int64_t contentLength = 0;
  char location[2048] = {};
};

portMUX_TYPE g_mux = portMUX_INITIALIZER_UNLOCKED;
Snapshot g_state = {};
Manifest g_available = {};
char g_currentVersion[16] = {};
char g_ssid[33] = {};
char g_password[65] = {};
char g_candidateSsid[33] = {};
char g_candidatePassword[65] = {};
bool g_started = false;
bool g_workerActive = false;
bool g_installWorkerActive = false;
bool g_hasAvailable = false;
bool g_wifiConnecting = false;
bool g_testingCandidate = false;
uint32_t g_wifiConnectStartMs = 0;
bool g_scanStartPending = false;
uint8_t g_scanAttempts = 0;
uint32_t g_scanNextAttemptMs = 0;
uint32_t g_scanStartedMs = 0;

template <size_t N>
void copyText(char (&target)[N], const char *source) {
  if (!source) source = "";
  strncpy(target, source, N - 1);
  target[N - 1] = '\0';
}

void setPhase(Phase phase, const char *message) {
  portENTER_CRITICAL(&g_mux);
  g_state.phase = phase;
  copyText(g_state.status, message);
  portEXIT_CRITICAL(&g_mux);
}

void setFailed(const char *message) {
  Serial.printf("OTA: %s\n", message);
  setPhase(Phase::Failed, message);
}

bool persistWifiCredentials(const char *ssid, const char *password) {
  Preferences prefs;
  if (!prefs.begin("dash_ota", false)) return false;
  StoredWifi record = {};
  record.magic = kWifiSettingsMagic;
  copyText(record.ssid, ssid);
  copyText(record.password, password);
  bool saved = prefs.putBytes("wifi", &record, sizeof(record)) == sizeof(record);
  StoredWifi check = {};
  saved = saved && prefs.getBytes("wifi", &check, sizeof(check)) == sizeof(check) &&
          memcmp(&record, &check, sizeof(record)) == 0;
  if (saved) {
    prefs.remove("ssid");
    prefs.remove("password");
  }
  prefs.end();
  return saved;
}

bool validHost(const String &url) {
  if (!url.startsWith("https://") || url.length() > 2048) return false;
  int end = url.indexOf('/', 8);
  if (end < 0) return false;
  String host = url.substring(8, end);
  host.toLowerCase();
  // GitHub's release assets redirect from github.com to its HTTPS CDN.
  return host == "github.com" || host == "release-assets.githubusercontent.com" ||
         host == "objects.githubusercontent.com" ||
         host == "github-releases.githubusercontent.com";
}

esp_err_t onHttpEvent(esp_http_client_event_t *event) {
  if (event->event_id == HTTP_EVENT_ON_HEADER && event->header_key &&
      event->header_value && strcasecmp(event->header_key, "Location") == 0) {
    HttpResponse *response = static_cast<HttpResponse *>(event->user_data);
    if (response) copyText(response->location, event->header_value);
  }
  return ESP_OK;
}

void closeHttp(HttpResponse &response) {
  if (response.client) {
    esp_http_client_close(response.client);
    esp_http_client_cleanup(response.client);
    response.client = nullptr;
  }
}

int readHttp(esp_http_client_handle_t client, char *buffer, int capacity) {
  for (unsigned retry = 0; retry < 4; ++retry) {
    int count = esp_http_client_read(client, buffer, capacity);
    if (count > 0 || (count == 0 && esp_http_client_is_complete_data_received(client)))
      return count;
    if (count != 0 && count != -ESP_ERR_HTTP_EAGAIN) return count;
    vTaskDelay(pdMS_TO_TICKS(100));
  }
  return -1;
}

bool openHttp(const char *initialUrl, HttpResponse &response) {
  String url(initialUrl);
  for (unsigned redirect = 0; redirect < 6; ++redirect) {
    if (!validHost(url)) {
      setFailed("Update URL or redirect is not trusted HTTPS");
      return false;
    }
    response.location[0] = '\0';
    esp_http_client_config_t config = {};
    config.url = url.c_str();
    config.event_handler = onHttpEvent;
    config.user_data = &response;
    config.crt_bundle_attach = esp_crt_bundle_attach;
    config.timeout_ms = kHttpTimeoutMs;
    // GitHub sends long security headers, and its release CDN uses a signed
    // redirect URL. The default 512-byte RX/TX buffers cannot hold either.
    config.buffer_size = 8192;
    config.buffer_size_tx = 4096;
    config.disable_auto_redirect = true;
    config.user_agent = "EngineDashboard-OTA/1";
    String host = url.substring(8, url.indexOf('/', 8));
    Serial.printf("OTA: HTTPS hop %u to %s\n", redirect, host.c_str());
    response.client = esp_http_client_init(&config);
    if (!response.client) {
      setFailed("HTTPS client could not start");
      return false;
    }
    esp_err_t err = esp_http_client_open(response.client, 0);
    if (err != ESP_OK) {
      Serial.printf("OTA: HTTPS open error %s\n", esp_err_to_name(err));
      closeHttp(response);
      setFailed("HTTPS connection failed");
      return false;
    }
    response.contentLength = esp_http_client_fetch_headers(response.client);
    if (response.contentLength < 0) {
      closeHttp(response);
      setFailed("HTTPS headers could not be read");
      return false;
    }
    int status = esp_http_client_get_status_code(response.client);
    if (status == 200) return true;
    if (status == 301 || status == 302 || status == 303 || status == 307 || status == 308) {
      String next(response.location);
      closeHttp(response);
      if (next.startsWith("/") && url.startsWith("https://github.com/")) {
        next = String("https://github.com") + next;
      }
      if (!validHost(next)) {
        setFailed("HTTPS redirect left trusted GitHub hosts");
        return false;
      }
      url = next;
      continue;
    }
    closeHttp(response);
    char message[80];
    snprintf(message, sizeof(message), "Update server returned HTTP %d", status);
    setFailed(message);
    return false;
  }
  setFailed("Too many update-server redirects");
  return false;
}

bool readManifest(char *buffer, size_t capacity, size_t &length) {
  HttpResponse response;
  if (!openHttp(kManifestUrl, response)) return false;
  if (response.contentLength > static_cast<int64_t>(capacity - 1)) {
    closeHttp(response);
    setFailed("Update manifest is too large");
    return false;
  }
  length = 0;
  bool complete = false;
  while (length < capacity - 1) {
    int count = readHttp(response.client, buffer + length,
                         static_cast<int>(capacity - 1 - length));
    if (count < 0) break;
    if (count == 0) {
      complete = esp_http_client_is_complete_data_received(response.client);
      break;
    }
    length += static_cast<size_t>(count);
  }
  if (length == capacity - 1) {
    char extra;
    int extraCount = readHttp(response.client, &extra, 1);
    complete = extraCount == 0 && esp_http_client_is_complete_data_received(response.client);
  }
  bool good = complete && length > 0 &&
              (response.contentLength == 0 || response.contentLength == static_cast<int64_t>(length));
  closeHttp(response);
  if (!good) {
    setFailed("Update manifest download was incomplete");
    return false;
  }
  buffer[length] = '\0';
  return true;
}

bool parseVersion(const char *version, uint32_t parts[3]) {
  if (!version || !*version || strlen(version) > 15) return false;
  const char *cursor = version;
  for (int i = 0; i < 3; ++i) {
    if (!isdigit(static_cast<unsigned char>(*cursor))) return false;
    uint32_t value = 0;
    do {
      uint32_t digit = static_cast<uint32_t>(*cursor - '0');
      if (value > (UINT32_MAX - digit) / 10) return false;
      value = value * 10 + digit;
      ++cursor;
    } while (isdigit(static_cast<unsigned char>(*cursor)));
    parts[i] = value;
    if (i < 2) {
      if (*cursor++ != '.') return false;
    }
  }
  return *cursor == '\0';
}

int compareVersion(const char *left, const char *right) {
  uint32_t a[3], b[3];
  if (!parseVersion(left, a) || !parseVersion(right, b)) return -2;
  for (int i = 0; i < 3; ++i) {
    if (a[i] < b[i]) return -1;
    if (a[i] > b[i]) return 1;
  }
  return 0;
}

bool parseManifest(const char *body, size_t length, Manifest &result) {
  cJSON *root = cJSON_ParseWithLength(body, length);
  if (!root) return false;
  cJSON *schema = cJSON_GetObjectItemCaseSensitive(root, "schema");
  cJSON *board = cJSON_GetObjectItemCaseSensitive(root, "board");
  cJSON *channel = cJSON_GetObjectItemCaseSensitive(root, "channel");
  cJSON *version = cJSON_GetObjectItemCaseSensitive(root, "version");
  cJSON *size = cJSON_GetObjectItemCaseSensitive(root, "size");
  cJSON *hash = cJSON_GetObjectItemCaseSensitive(root, "sha256");
  cJSON *firmware = cJSON_GetObjectItemCaseSensitive(root, "firmware");
  uint32_t versionParts[3];
  bool good = cJSON_IsNumber(schema) && schema->valuedouble == 1 &&
              cJSON_IsString(board) && strcmp(board->valuestring, kBoard) == 0 &&
              cJSON_IsString(channel) && strcmp(channel->valuestring, "stable") == 0 &&
              cJSON_IsString(version) && parseVersion(version->valuestring, versionParts) &&
         cJSON_IsNumber(size) && size->valuedouble >= 256 &&
         size->valuedouble <= kAppSlotSize &&
         size->valuedouble == static_cast<uint32_t>(size->valuedouble) &&
         cJSON_IsString(hash) && strlen(hash->valuestring) == 64 &&
         cJSON_IsString(firmware) && strlen(firmware->valuestring) < sizeof(result.firmware);
  if (good) {
    for (unsigned i = 0; i < 64; ++i) {
      if (!isxdigit(static_cast<unsigned char>(hash->valuestring[i])) ||
          (hash->valuestring[i] >= 'A' && hash->valuestring[i] <= 'F')) {
        good = false;
        break;
      }
    }
  }
  if (good) {
    char expected[sizeof(result.firmware)];
    snprintf(expected, sizeof(expected), "%s%s/FuelDashboard.ino.bin",
             kFirmwarePrefix, version->valuestring);
    good = strcmp(firmware->valuestring, expected) == 0;
  }
  if (good) {
    copyText(result.version, version->valuestring);
    copyText(result.sha256, hash->valuestring);
    copyText(result.firmware, firmware->valuestring);
    result.size = static_cast<uint32_t>(size->valuedouble);
  }
  cJSON_Delete(root);
  return good;
}

bool ensureWifi() {
  char ssid[33], password[65];
  portENTER_CRITICAL(&g_mux);
  copyText(ssid, g_ssid);
  copyText(password, g_password);
  portEXIT_CRITICAL(&g_mux);
  if (!ssid[0]) {
    setFailed("Set up Wi-Fi first");
    return false;
  }
  if (WiFi.status() != WL_CONNECTED || WiFi.SSID() != ssid) {
    WiFi.mode(WIFI_STA);
    WiFi.begin(ssid, password);
    uint32_t start = millis();
    while (WiFi.status() != WL_CONNECTED && millis() - start < kConnectTimeoutMs) {
      vTaskDelay(pdMS_TO_TICKS(250));
    }
  }
  if (WiFi.status() != WL_CONNECTED) {
    setFailed("Could not connect to saved Wi-Fi");
    return false;
  }
  portENTER_CRITICAL(&g_mux);
  g_state.connected = true;
  copyText(g_state.wifi, ssid);
  portEXIT_CRITICAL(&g_mux);
  if (time(nullptr) < 1700000000) {
    configTime(0, 0, "pool.ntp.org", "time.google.com");
    uint32_t start = millis();
    while (time(nullptr) < 1700000000 && millis() - start < kTimeTimeoutMs) {
      vTaskDelay(pdMS_TO_TICKS(250));
    }
  }
  if (time(nullptr) < 1700000000) {
    setFailed("Internet clock unavailable for HTTPS");
    return false;
  }
  return true;
}

bool checkLatest() {
  setPhase(Phase::Connecting, "Connecting to Wi-Fi");
  if (!ensureWifi()) return false;
  setPhase(Phase::Checking, "Checking latest release");
  char body[kMaxManifest + 1];
  size_t length = 0;
  if (!readManifest(body, sizeof(body), length)) return false;
  Manifest latest = {};
  if (!parseManifest(body, length, latest)) {
    setFailed("Update manifest failed validation");
    return false;
  }
  int comparison = compareVersion(latest.version, g_currentVersion);
  if (comparison == -2) {
    setFailed("Firmware version could not be compared");
    return false;
  }
  portENTER_CRITICAL(&g_mux);
  copyText(g_state.availableVersion, latest.version);
  g_state.received = 0;
  g_state.total = latest.size;
  g_hasAvailable = comparison > 0;
  if (g_hasAvailable) g_available = latest;
  portEXIT_CRITICAL(&g_mux);
  setPhase(comparison > 0 ? Phase::Available : Phase::UpToDate,
           comparison > 0 ? "New firmware ready to install" : "Firmware is up to date");
  return true;
}

bool downloadAndInstall(const Manifest &release) {
  setPhase(Phase::Connecting, "Connecting to firmware server");
  if (!ensureWifi()) return false;
  HttpResponse response;
  if (!openHttp(release.firmware, response)) return false;
  if (response.contentLength != 0 && response.contentLength != release.size) {
    closeHttp(response);
    setFailed("Firmware length differs from manifest");
    return false;
  }
  const esp_partition_t *partition = esp_ota_get_next_update_partition(nullptr);
  if (!partition || release.size > partition->size || !Update.begin(release.size, U_FLASH)) {
    closeHttp(response);
    setFailed("Inactive firmware slot is unavailable");
    return false;
  }
  setPhase(Phase::Downloading, "Downloading verified firmware");
  mbedtls_sha256_context sha;
  mbedtls_sha256_init(&sha);
  bool good = mbedtls_sha256_starts(&sha, 0) == 0;
  uint8_t chunk[2048];
  uint32_t received = 0;
  while (good) {
    int count = readHttp(response.client, reinterpret_cast<char *>(chunk), sizeof(chunk));
    if (count < 0) {
      good = false;
      break;
    }
    if (count == 0) {
      good = esp_http_client_is_complete_data_received(response.client);
      break;
    }
    if (static_cast<uint32_t>(count) > release.size - received ||
        mbedtls_sha256_update(&sha, chunk, count) != 0 ||
        Update.write(chunk, count) != static_cast<size_t>(count)) {
      good = false;
      break;
    }
    received += static_cast<uint32_t>(count);
    portENTER_CRITICAL(&g_mux);
    g_state.received = received;
    portEXIT_CRITICAL(&g_mux);
  }
  uint8_t digest[32];
  if (good && received == release.size && mbedtls_sha256_finish(&sha, digest) == 0) {
    char hex[65];
    for (unsigned i = 0; i < 32; ++i) snprintf(hex + 2 * i, 3, "%02x", digest[i]);
    good = strcmp(hex, release.sha256) == 0;
  } else {
    good = false;
  }
  mbedtls_sha256_free(&sha);
  closeHttp(response);
  if (!good) {
    Update.abort();
    setFailed("Firmware download or SHA-256 check failed");
    return false;
  }
  if (!Update.end()) {
    Update.abort();
    setFailed("Firmware image could not be activated");
    return false;
  }
  setPhase(Phase::Rebooting, "Verified update installed; restarting");
  Serial.printf("OTA: installed v%s; restarting\n", release.version);
  vTaskDelay(pdMS_TO_TICKS(1000));
  ESP.restart();
  return true;
}

void worker(void *argument) {
  bool doInstall = reinterpret_cast<uintptr_t>(argument) == 2;
  if (!tyre_sync::pauseForOta()) {
    setFailed("Upload worker busy; retry update");
  } else if (doInstall) {
    Manifest selected;
    portENTER_CRITICAL(&g_mux);
    selected = g_available;
    portEXIT_CRITICAL(&g_mux);
    downloadAndInstall(selected);
  } else {
    checkLatest();
  }
  portENTER_CRITICAL(&g_mux);
  g_workerActive = false;
  g_installWorkerActive = false;
  portEXIT_CRITICAL(&g_mux);
  tyre_sync::resumeAfterOta();
  vTaskDelete(nullptr);
}

bool startWorker(bool doInstall) {
  portENTER_CRITICAL(&g_mux);
  bool canStart = !g_workerActive;
  if (canStart) {
    g_workerActive = true;
    g_installWorkerActive = doInstall;
  }
  portEXIT_CRITICAL(&g_mux);
  if (!canStart) return false;
  if (xTaskCreatePinnedToCore(worker, "dashboard_ota", 24576,
                              reinterpret_cast<void *>(doInstall ? 2 : 1),
                              1, nullptr, 0) != pdPASS) {
    portENTER_CRITICAL(&g_mux);
    g_workerActive = false;
    g_installWorkerActive = false;
    portEXIT_CRITICAL(&g_mux);
    setFailed("Could not start update task");
    return false;
  }
  return true;
}

void collectScanResults(int16_t found) {
  WifiNetwork networks[10] = {};
  uint8_t count = 0;
  for (int16_t i = 0; i < found; ++i) {
    String name = WiFi.SSID(i);
    if (name.isEmpty() || name.length() > 32) continue;
    int32_t rawRssi = WiFi.RSSI(i);
    int8_t rssi = static_cast<int8_t>(constrain(rawRssi, -127, 0));
    bool secured = WiFi.encryptionType(i) != WIFI_AUTH_OPEN;
    int existing = -1;
    for (uint8_t n = 0; n < count; ++n) {
      if (name == networks[n].ssid) {
        existing = n;
        break;
      }
    }
    if (existing >= 0) {
      if (rssi > networks[existing].rssi) {
        networks[existing].rssi = rssi;
        networks[existing].secured = secured;
      }
      continue;
    }
    if (count < 10) {
      copyText(networks[count].ssid, name.c_str());
      networks[count].rssi = rssi;
      networks[count].secured = secured;
      ++count;
    } else {
      uint8_t weakest = 0;
      for (uint8_t n = 1; n < count; ++n)
        if (networks[n].rssi < networks[weakest].rssi) weakest = n;
      if (rssi > networks[weakest].rssi) {
        copyText(networks[weakest].ssid, name.c_str());
        networks[weakest].rssi = rssi;
        networks[weakest].secured = secured;
      }
    }
  }
  for (uint8_t i = 0; i < count; ++i) {
    for (uint8_t j = i + 1; j < count; ++j) {
      if (networks[j].rssi > networks[i].rssi) {
        WifiNetwork swap = networks[i];
        networks[i] = networks[j];
        networks[j] = swap;
      }
    }
  }
  WiFi.scanDelete();
  portENTER_CRITICAL(&g_mux);
  memcpy(g_state.networks, networks, sizeof(networks));
  g_state.networkCount = count;
  g_state.scanBusy = false;
  g_state.phase = Phase::Setup;
  copyText(g_state.status, count ? "Select a Wi-Fi network" : "No networks found; tap Rescan");
  portEXIT_CRITICAL(&g_mux);
}

}  // namespace

void begin(const char *currentVersion) {
  if (g_started) return;
  g_started = true;
  copyText(g_currentVersion, currentVersion);
  g_state.phase = Phase::Idle;
  copyText(g_state.status, "Set up Wi-Fi to check for updates");
  Preferences prefs;
  if (prefs.begin("dash_ota", true)) {
    StoredWifi record = {};
    bool newer = prefs.getBytesLength("wifi") == sizeof(record) &&
                 prefs.getBytes("wifi", &record, sizeof(record)) == sizeof(record) &&
                 record.magic == kWifiSettingsMagic &&
                 memchr(record.ssid, 0, sizeof(record.ssid)) &&
                 memchr(record.password, 0, sizeof(record.password)) &&
                 record.ssid[0] && strlen(record.password) <= 63;
    String ssid = newer ? String(record.ssid) : prefs.getString("ssid", "");
    String password = newer ? String(record.password) : prefs.getString("password", "");
    prefs.end();
    if (!ssid.isEmpty() && ssid.length() <= 32 && password.length() <= 63) {
      copyText(g_ssid, ssid.c_str());
      copyText(g_password, password.c_str());
      copyText(g_state.wifi, ssid.c_str());
      g_state.configured = true;
      copyText(g_state.status, "Wi-Fi saved. Tap Check for updates");
    }
  }
  Serial.printf("OTA: initialized for v%s\n", g_currentVersion);
  WiFi.persistent(false); // The checked dash_ota record owns saved credentials.
  if (g_state.configured) {
    WiFi.mode(WIFI_STA);
    WiFi.setAutoReconnect(true);
    WiFi.begin(g_ssid, g_password);
    g_wifiConnecting = true;
    g_wifiConnectStartMs = millis();
    setPhase(Phase::Connecting, "Connecting to saved Wi-Fi");
  }
}

void service() {
  if (!g_started) return;
  bool scanning;
  portENTER_CRITICAL(&g_mux);
  scanning = g_state.scanBusy;
  portEXIT_CRITICAL(&g_mux);
  if (scanning) {
    uint32_t now = millis();
    int16_t result = WIFI_SCAN_RUNNING;
    bool failed = false;
    if (g_scanStartPending && now - g_scanNextAttemptMs < 0x80000000UL) {
      WiFi.mode(WIFI_STA);
      WiFi.scanDelete();
      ++g_scanAttempts;
      result = WiFi.scanNetworks(true);
      if (result == WIFI_SCAN_FAILED) failed = true;
      else {
        g_scanStartPending = false;
        g_scanStartedMs = now;
        if (result == WIFI_SCAN_RUNNING)
          setPhase(Phase::Setup, "Scanning nearby Wi-Fi networks");
      }
    } else if (!g_scanStartPending) {
      result = WiFi.scanComplete();
      failed = result == WIFI_SCAN_FAILED || now - g_scanStartedMs > kScanTimeoutMs;
    }
    if (failed) {
      esp_wifi_scan_stop();
      WiFi.scanDelete();
      if (g_scanAttempts < kMaxScanAttempts) {
        WiFi.mode(WIFI_OFF);
        g_scanStartPending = true;
        g_scanNextAttemptMs = millis() + kScanRetryDelayMs;
        setPhase(Phase::Setup, "Wi-Fi radio busy; retrying scan");
      } else {
        g_scanStartPending = false;
        portENTER_CRITICAL(&g_mux);
        g_state.scanBusy = false;
        portEXIT_CRITICAL(&g_mux);
        setFailed("Scan failed. Rescan or enter network name");
      }
    } else if (result >= 0) {
      collectScanResults(result);
    }
  }
  bool connected = WiFi.status() == WL_CONNECTED;
  bool connecting;
  bool testingCandidate;
  bool wasConnected;
  bool savedUnavailable;
  uint32_t connectStart;
  char expectedSsid[33];
  portENTER_CRITICAL(&g_mux);
  connecting = g_wifiConnecting;
  testingCandidate = g_testingCandidate;
  wasConnected = g_state.connected;
  savedUnavailable = strcmp(g_state.status, "Saved Wi-Fi unavailable. Change Wi-Fi") == 0;
  connectStart = g_wifiConnectStartMs;
  copyText(expectedSsid, testingCandidate ? g_candidateSsid : g_ssid);
  portEXIT_CRITICAL(&g_mux);
  bool connectedToExpected = connected && expectedSsid[0] && WiFi.SSID() == expectedSsid;
  portENTER_CRITICAL(&g_mux);
  g_state.connected = connectedToExpected;
  portEXIT_CRITICAL(&g_mux);
  if (connecting && connectedToExpected) {
    if (testingCandidate && !persistWifiCredentials(g_candidateSsid, g_candidatePassword)) {
      WiFi.mode(WIFI_OFF);
      portENTER_CRITICAL(&g_mux);
      g_wifiConnecting = false;
      g_testingCandidate = false;
      g_state.connected = false;
      copyText(g_state.wifi, g_ssid);
      memset(g_candidatePassword, 0, sizeof(g_candidatePassword));
      portEXIT_CRITICAL(&g_mux);
      setFailed("Connected, but Wi-Fi could not be saved");
      return;
    }
    portENTER_CRITICAL(&g_mux);
    if (testingCandidate) {
      copyText(g_ssid, g_candidateSsid);
      copyText(g_password, g_candidatePassword);
      g_state.configured = true;
      copyText(g_state.wifi, g_ssid);
      memset(g_candidatePassword, 0, sizeof(g_candidatePassword));
      g_testingCandidate = false;
    }
    g_wifiConnecting = false;
    portEXIT_CRITICAL(&g_mux);
    WiFi.setAutoReconnect(true);
    setPhase(Phase::Idle, "Wi-Fi connected. Tap Check for updates");
    Serial.printf("OTA: Wi-Fi connected to %s\n", expectedSsid);
  } else if (connecting && millis() - connectStart >= kConnectTimeoutMs) {
    if (testingCandidate) WiFi.mode(WIFI_OFF);
    portENTER_CRITICAL(&g_mux);
    g_wifiConnecting = false;
    if (testingCandidate) {
      g_testingCandidate = false;
      copyText(g_state.wifi, g_ssid);
      memset(g_candidatePassword, 0, sizeof(g_candidatePassword));
    }
    g_state.connected = false;
    portEXIT_CRITICAL(&g_mux);
    setFailed(testingCandidate ? "New Wi-Fi failed. Check password or signal" :
                                 "Saved Wi-Fi unavailable. Change Wi-Fi");
  } else if (!connecting && connectedToExpected && !wasConnected && savedUnavailable && !busy()) {
    setPhase(Phase::Idle, "Wi-Fi connected. Tap Check for updates");
  }
}

bool startWifiScan() {
  if (!g_started || busy()) return false;
  portENTER_CRITICAL(&g_mux);
  bool scanning = g_state.scanBusy;
  portEXIT_CRITICAL(&g_mux);
  if (scanning) return false;
  portENTER_CRITICAL(&g_mux);
  g_wifiConnecting = false;
  g_testingCandidate = false;
  memset(g_candidatePassword, 0, sizeof(g_candidatePassword));
  g_state.connected = false;
  g_state.scanBusy = true;
  g_state.networkCount = 0;
  memset(g_state.networks, 0, sizeof(g_state.networks));
  portEXIT_CRITICAL(&g_mux);
  // Stop the old association attempt before scanning for a replacement network.
  WiFi.setAutoReconnect(false);
  esp_wifi_scan_stop();
  WiFi.scanDelete();
  WiFi.mode(WIFI_OFF);
  g_scanStartPending = true;
  g_scanAttempts = 0;
  g_scanNextAttemptMs = millis() + 300;
  setPhase(Phase::Setup, "Preparing nearby Wi-Fi scan");
  return true;
}

void cancelWifiScan() {
  bool scanning;
  portENTER_CRITICAL(&g_mux);
  scanning = g_state.scanBusy;
  g_state.scanBusy = false;
  g_state.networkCount = 0;
  memset(g_state.networks, 0, sizeof(g_state.networks));
  portEXIT_CRITICAL(&g_mux);
  g_scanStartPending = false;
  if (scanning) esp_wifi_scan_stop();
  WiFi.scanDelete();
  if (!busy()) setPhase(Phase::Idle, "Wi-Fi scan canceled");
}

void resumeSavedWifi() {
  if (!g_started || busy()) return;
  cancelWifiScan();
  if (!g_ssid[0]) {
    setPhase(Phase::Idle, "Set up Wi-Fi to check for updates");
    return;
  }
  WiFi.mode(WIFI_STA);
  WiFi.setAutoReconnect(true);
  WiFi.begin(g_ssid, g_password);
  portENTER_CRITICAL(&g_mux);
  g_wifiConnecting = true;
  g_testingCandidate = false;
  g_wifiConnectStartMs = millis();
  copyText(g_state.wifi, g_ssid);
  g_state.connected = false;
  portEXIT_CRITICAL(&g_mux);
  setPhase(Phase::Connecting, "Connecting to saved Wi-Fi");
}

bool saveWifiCredentials(const char *ssid, const char *password) {
  if (!g_started || busy() || !ssid || !password) return false;
  size_t ssidLength = strlen(ssid);
  size_t passwordLength = strlen(password);
  if (ssidLength == 0 || ssidLength > 32 || passwordLength > 63 ||
      (passwordLength > 0 && passwordLength < 8)) {
    setFailed("Invalid Wi-Fi name or password length");
    return false;
  }
  if (snapshot().scanBusy) cancelWifiScan();
  portENTER_CRITICAL(&g_mux);
  copyText(g_candidateSsid, ssid);
  copyText(g_candidatePassword, password);
  copyText(g_state.wifi, ssid);
  g_state.connected = false;
  g_wifiConnecting = true;
  g_testingCandidate = true;
  g_wifiConnectStartMs = millis();
  portEXIT_CRITICAL(&g_mux);
  WiFi.mode(WIFI_STA);
  WiFi.setAutoReconnect(false);
  WiFi.begin(ssid, password);
  setPhase(Phase::Connecting, "Connecting to selected Wi-Fi");
  return true;
}

void check() {
  if (!g_started || busy()) return;
  portENTER_CRITICAL(&g_mux);
  bool connecting = g_wifiConnecting;
  portEXIT_CRITICAL(&g_mux);
  if (connecting) return;
  Snapshot state = snapshot();
  if (!state.configured) {
    setFailed("Set up Wi-Fi first");
    return;
  }
  startWorker(false);
}

bool install() {
  if (!g_started || busy()) return false;
  bool available;
  portENTER_CRITICAL(&g_mux);
  available = g_hasAvailable && g_state.phase == Phase::Available;
  if (available) {
    g_state.received = 0;
    g_state.total = g_available.size;
  }
  portEXIT_CRITICAL(&g_mux);
  if (!available) {
    setFailed("Check for a newer version first");
    return false;
  }
  return startWorker(true);
}

bool installing() {
  portENTER_CRITICAL(&g_mux);
  bool result = g_installWorkerActive || g_state.phase == Phase::Rebooting;
  portEXIT_CRITICAL(&g_mux);
  return result;
}

bool busy() {
  portENTER_CRITICAL(&g_mux);
  bool result = g_workerActive || g_state.phase == Phase::Rebooting;
  portEXIT_CRITICAL(&g_mux);
  return result;
}

Snapshot snapshot() {
  portENTER_CRITICAL(&g_mux);
  Snapshot result = g_state;
  portEXIT_CRITICAL(&g_mux);
  return result;
}

void markBootHealthy() {
  const esp_partition_t *running = esp_ota_get_running_partition();
  esp_ota_img_states_t state;
  if (running && esp_ota_get_state_partition(running, &state) == ESP_OK &&
      state == ESP_OTA_IMG_PENDING_VERIFY) {
    esp_err_t err = esp_ota_mark_app_valid_cancel_rollback();
    Serial.printf("OTA: boot health confirmation: %s\n", esp_err_to_name(err));
  }
}

void rollbackOnStartupFailure() {
  const esp_partition_t *running = esp_ota_get_running_partition();
  esp_ota_img_states_t state;
  if (running && esp_ota_get_state_partition(running, &state) == ESP_OK &&
      state == ESP_OTA_IMG_PENDING_VERIFY) {
    Serial.println("OTA: startup failed; requesting rollback");
    esp_ota_mark_app_invalid_rollback_and_reboot();
  }
}

}  // namespace ota
