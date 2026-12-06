#pragma once

#include <stddef.h>
#include <stdint.h>

namespace tyre_sync {

enum class ConfigResult : uint8_t {
  Saved, Unchanged, Disabled, InvalidUrl, InvalidToken, StorageError,
  NotStarted
};

struct Snapshot {
  bool started;
  bool configured;
  bool wifiConnected;
  char url[128]; // No token is ever returned.
  char state[40];
  uint32_t acknowledgedSequence;
  uint32_t pendingRecords;
  uint32_t lastSuccessMs;
  int32_t lastHttpStatus;
};

// Start a low-priority network worker after Wi-Fi and NVS have initialized.
bool begin();
// Request a nonblocking stop before opening the Update page. Poll
// updatePagePauseReady() from the normal display/CAN loop; only open the page
// after it returns true, so no website request remains in flight there.
void pauseForUpdatePage();
bool updatePagePauseReady();
void resumeAfterUpdatePage();
// Called only by the OTA worker, never from the CAN/display loop.
bool pauseForOta(uint32_t timeoutMs = 20000);
void resumeAfterOta();
// The destination accepts https://gmt016.com with verified TLS, or a
// private IPv4 HTTP origin for local tests. Empty URL and token disable sync.
// The device credential is saved once in NVS, never compiled into firmware.
ConfigResult configure(const char *url, const char *token);
const char *configResultText(ConfigResult result);
Snapshot snapshot();

} // namespace tyre_sync
