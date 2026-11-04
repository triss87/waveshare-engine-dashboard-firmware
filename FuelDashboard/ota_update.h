#pragma once

#include <stdint.h>

namespace ota {

enum class Phase : uint8_t {
  Idle,
  Setup,
  Connecting,
  Checking,
  UpToDate,
  Available,
  Downloading,
  Failed,
  Rebooting,
};

struct WifiNetwork {
  char ssid[33];
  int8_t rssi;
  bool secured;
};

struct Snapshot {
  Phase phase;
  char status[80];
  char wifi[33];
  char availableVersion[16];
  uint32_t received;
  uint32_t total;
  bool configured;
  bool connected;
  bool scanBusy;
  uint8_t networkCount;
  WifiNetwork networks[10];
};

void begin(const char *currentVersion);
void service();
bool startWifiScan();
void cancelWifiScan();
void resumeSavedWifi();
bool saveWifiCredentials(const char *ssid, const char *password);
void check();
bool install();
bool installing();
bool busy();
Snapshot snapshot();
void markBootHealthy();
void rollbackOnStartupFailure();

}  // namespace ota
