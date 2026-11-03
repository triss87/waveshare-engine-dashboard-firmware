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

struct Snapshot {
  Phase phase;
  char status[80];
  char wifi[33];
  char availableVersion[16];
  char apSsid[32];
  char apPassword[16];
  uint32_t received;
  uint32_t total;
  bool configured;
  bool apActive;
  bool connected;
};

void begin(const char *currentVersion);
void service();
void startSetup();
void stopSetup();
void check();
bool install();
bool installing();
bool busy();
Snapshot snapshot();
void markBootHealthy();
void rollbackOnStartupFailure();

}  // namespace ota
