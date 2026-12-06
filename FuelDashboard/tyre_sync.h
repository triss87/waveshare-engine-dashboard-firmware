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
// The URL is an HTTP origin on a private IPv4 LAN, such as
// http://192.168.1.48:5173. Empty URL and token disable sync. Neither the
// destination nor the token is compiled into firmware.
ConfigResult configure(const char *url, const char *token);
const char *configResultText(ConfigResult result);
Snapshot snapshot();

} // namespace tyre_sync
