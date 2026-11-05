#include <Arduino.h>
#include <esp_display_panel.hpp>
#include <driver/gpio.h>
#include <driver/twai.h>
#include <esp_heap_caps.h>
#include <Preferences.h>
#include <ctype.h>
#include "font5x7.h"
#include "ota_update.h"

// Waveshare ESP32-S3-Touch-LCD-7. CAN is connected to the truck's 250 kbps
// engine backbone. This firmware transmits PGN EA00 read requests for
// FEF2/FEF1, selected Engine parameters, and public diagnostic reads.
// Public J1939 fault clear commands require an explicit confirmation hold.
// No actuator or calibration commands are transmitted.
using namespace esp_panel::board;
using namespace esp_panel::drivers;

static constexpr int W = 800;
static constexpr int H = 480;
static constexpr char APP_VERSION[] = "0.12.2";
enum class Page : uint8_t {
  Home, TripEconomy, Engine, EnginePicker, Aftertreatment, Update,
  WifiScan, WifiKeyboard,
  Diagnostics, DiagnosticsHistoryDetail, DiagnosticsClear, DiagnosticsConfirm
};
static Page currentPage = Page::Home;
static bool pageNeedsRedraw = true;
static constexpr uint8_t ECM_SA = 0x00;
static constexpr uint8_t OUR_SA = 0xF8; // COM4 fuel monitor uses F9.
static constexpr uint32_t FEF2 = 0xFEF2;
static constexpr uint32_t FEF1 = 0xFEF1;
static constexpr uint32_t F004 = 0xF004;
static constexpr uint32_t FEF5 = 0xFEF5;
static constexpr uint32_t FEF6 = 0xFEF6;
static constexpr uint32_t FEF7 = 0xFEF7;
static constexpr uint32_t FEEE = 0xFEEE;
static constexpr uint32_t FEEF = 0xFEEF;
static constexpr uint32_t FEDB = 0xFEDB;
static constexpr uint32_t FCFD = 0xFCFD;
static constexpr uint32_t F00F = 0xF00F; // Aftertreatment 1 outlet NOx.
static constexpr uint32_t FFC4 = 0xFFC4; // ECM requested DEF dosing rate.
static constexpr uint32_t FFC3 = 0xFFC3; // UDA estimated DEF dosing rate.
static constexpr uint8_t UDA_SA = 0x3D;
static constexpr uint32_t MAX_DEF_RATE_RAW = 1800000UL; // 5 mL/s engineering range.
static constexpr uint32_t NOX_FRESH_MS = 2000;
static constexpr uint32_t DOSE_FRESH_MS = 1000;
static constexpr uint32_t DM1 = 0xFECA;
static constexpr uint32_t DM2 = 0xFECB;
static constexpr uint32_t DM6 = 0xFECF;
static constexpr uint32_t DM23 = 0xFDB5;
static constexpr uint32_t DM28 = 0xFD80;
static constexpr uint32_t DM3 = 0xFECC;
static constexpr uint32_t DM11 = 0xFED3;
static constexpr uint32_t DM22 = 0xC300;
static constexpr uint32_t REQUEST_MS = 200;
static constexpr uint32_t SPEED_REQUEST_MS = 500;
static constexpr uint32_t CAN_STATUS_MS = 250;
static constexpr uint32_t ENGINE_FAST_REQUEST_MS = 200;
static constexpr uint32_t ENGINE_SLOW_REQUEST_MS = 1000;
static constexpr uint32_t STALE_MS = 1600;
static constexpr uint8_t MAX_ENGINE_WINDOWS = 6;
static constexpr uint8_t MAX_DIAG_NODES = 12;
static constexpr uint8_t MAX_DIAG_DTC = 32;
static constexpr uint8_t MAX_DIAG_TP = 4;
static constexpr uint16_t MAX_TP_BYTES = 1785;
static constexpr uint8_t DIAG_ROWS_PER_PAGE = 4;
static constexpr uint8_t NETWORK_DIAG_VIEWS = 5;
static constexpr uint8_t MAX_SAVED_SCANS = 8;
static constexpr uint8_t MAX_SAVED_CODES = 24;
static constexpr uint8_t TP_CTS_WINDOW = 8;
static constexpr uint32_t DIAG_SWEEP_GAP_MS = 150;

enum class DiagView : uint8_t {
  Active, Previous, Pending, EmissionsHistory, Permanent, SavedHistory, Count
};
struct SavedDtc { uint32_t spn; uint8_t fmi, view, conversion, reserved; };
struct SavedScan {
  uint32_t sequence, signature;
  float tripKm;
  uint8_t sa, counts[NETWORK_DIAG_VIEWS], codeCount, truncated;
  SavedDtc codes[MAX_SAVED_CODES];
};
struct SavedHistory {
  uint32_t version, nextSequence, lastSignature;
  uint8_t count, nextSlot, lastSa, reserved;
  SavedScan scans[MAX_SAVED_SCANS];
};
struct DiagDtc { uint32_t spn; uint8_t fmi, occurrence, conversion, raw[4]; };
struct DiagBucket {
  DiagDtc codes[MAX_DIAG_DTC];
  uint32_t lastMs;
  uint8_t count;
  bool known, truncated, waiting, timeout;
};
struct DiagNode {
  DiagBucket buckets[static_cast<uint8_t>(DiagView::Count)];
  uint32_t lastSeenMs;
  uint8_t sa;
};
struct DiagQuery { uint32_t pgn, sentMs; uint8_t sa; bool active; };
struct DiagPending { uint32_t pgn; uint8_t sa; bool queued; };
struct DiagTpSession {
  uint8_t data[MAX_TP_BYTES];
  uint32_t lastMs, targetPgn;
  uint16_t size;
  uint8_t sa, destination, packetCount, nextPacket, windowEnd;
  bool active, connectionMode;
};
static DiagNode diagNodes[MAX_DIAG_NODES] = {};
static DiagTpSession diagTp[MAX_DIAG_TP] = {};
static DiagQuery diagQuery = {};
static DiagPending diagPending = {};
static uint8_t diagNodeCount = 1, selectedDiagNode = 0, diagPage = 0;
static DiagView diagView = DiagView::Active;
static uint32_t lastDiagDrawMs = 0;
static uint32_t lastDiagSweepStepMs = 0;
static uint8_t diagSweepNext = 0, diagSweepSa = ECM_SA;
static bool diagSweepActive = false;
static bool diagDirty = true;
static SavedHistory savedHistory = {1, 1, 0, 0, 0, 0xFF, 0, {}};
static Preferences historyPrefs;
static bool historyPrefsReady = false;
static uint8_t selectedHistoryOrdinal = 0, historyCodePage = 0;

enum class ClearKind : uint8_t {
  None, OneActive, OnePrevious, ActiveCategory, HistoryCategory, AllCategories
};
enum class ClearPhase : uint8_t {
  Idle, Confirm, ReadyToSend, WaitingAck, Complete, Partial, Rejected, TimedOut, SendFailed
};
struct ClearSelection {
  uint32_t spn;
  uint8_t sa, fmi;
  DiagView view;
  bool valid;
};
struct ClearJob {
  uint32_t spn, phaseMs;
  uint8_t sa, fmi, step, ackCode;
  ClearKind kind;
  ClearPhase phase;
};
static ClearSelection clearSelection = {};
static ClearJob clearJob = {};
static uint32_t clearHoldMs = 0;
static bool clearHoldLatched = false;
static float engineRpm = 0;
static uint32_t lastEngineRpmMs = 0;
static uint32_t lastClearRpmRequestMs = 0;

enum class EngineParam : uint8_t {
  None, Rpm, CoolantTemp, OilTemp, OilPressure,
  RailActual, RailCommanded, FuelRate, VehicleSpeed,
  BoostPressure, BatteryVoltage, IntakeAirTemp, ChargeAirTemp
};
static constexpr uint8_t ENGINE_PARAM_COUNT = 12;
struct ParamSpec { const char *label; const char *unit; uint8_t decimals; };
static const ParamSpec PARAMS[ENGINE_PARAM_COUNT + 1] = {
  {"TAP TO SELECT", "", 0},
  {"ENGINE SPEED", "RPM", 0},
  {"COOLANT TEMP", "C", 1},
  {"OIL TEMP", "C", 1},
  {"OIL PRESSURE", "KPA", 0},
  {"RAIL ACTUAL", "BAR", 1},
  {"RAIL COMMANDED", "BAR", 1},
  {"FUEL RATE", "L/H", 2},
  {"VEHICLE SPEED", "KM/H", 1},
  {"BOOST PRESSURE", "KPA", 0},
  {"BATTERY VOLTAGE", "V", 2},
  {"INTAKE AIR TEMP", "C", 0},
  {"CHARGE AIR TEMP", "C", 0},
};
struct EngineLayout { uint32_t version; uint8_t count; uint8_t params[MAX_ENGINE_WINDOWS]; };
struct EngineReading { float value; uint32_t lastMs; };
struct WindowRect { int x, y, w, h; };
static EngineLayout engineLayout = {1, 2, {1, 4, 0, 0, 0, 0}};
static EngineReading engineReadings[ENGINE_PARAM_COUNT + 1] = {};
static EngineReading driverTorqueCommand = {};
static EngineReading actualTorque = {};
static uint8_t editingWindow = 0;

static Board *board = nullptr;
static LCD *lcd = nullptr;
static Touch *touch = nullptr;
static Backlight *backlight = nullptr;
static uint16_t *pixels = nullptr;
static Preferences prefs;
static Preferences enginePrefs;
static bool enginePrefsReady = false;
struct LegacyTripData { uint32_t version; double km; double liters; };
struct TripData { uint32_t version; double km; double liters; double defEstimatedLiters; };
static TripData trip = {2, 0, 0, 0};
static bool tripDirty = false;
static bool canReady = false;
static bool activeRequests = false;
static twai_state_t canState = TWAI_STATE_STOPPED;
static uint32_t lastCanStatusMs = 0;
static uint32_t canRecoveryCount = 0;
static bool sourceConflict = false;
static bool ecmSeen = false;
static uint32_t firstCanMs = 0;
static uint32_t lastFuelMs = 0;
static uint32_t lastSpeedMs = 0;
static uint32_t lastEcmMs = 0;
static uint32_t lastFuelRequestMs = 0;
static uint32_t lastSpeedRequestMs = 0;
static uint32_t lastEngineTempRequestMs = 0;
static uint32_t lastOilPressureRequestMs = 0;
static uint32_t lastRailActualRequestMs = 0;
static uint32_t lastRailCommandedRequestMs = 0;
static uint32_t lastAmbientRequestMs = 0;
static uint32_t lastIntakeConditionsRequestMs = 0;
static uint32_t lastElectricalRequestMs = 0;
static uint32_t lastAmbientRxMs = 0;
static uint32_t lastIntakeConditionsRxMs = 0;
static uint32_t lastElectricalRxMs = 0;
static uint32_t intakeConditionsRequestCount = 0;
static uint32_t intakeConditionsRxCount = 0;
static uint32_t engineRequestCount = 0;
static uint32_t lastIntegrationMs = 0;
static uint32_t lastSaveMs = 0;
static uint32_t lastTouchPollMs = 0;
static uint32_t resetHoldMs = 0;
static uint32_t lastTouchHitMs = 0;
static uint32_t resetFeedbackMs = 0;
static bool resetLatched = false;
static uint32_t defResetHoldMs = 0;
static uint32_t lastDefResetTouchMs = 0;
static uint32_t defResetFeedbackMs = 0;
static bool defResetLatched = false;
static bool backlightOff = false;
static bool wakeArmed = false;
static bool ignoreTouchUntilRelease = false;
static uint32_t lastAnyTouchMs = 0;
static uint32_t otaInstallHoldMs = 0;
static uint8_t wifiScanPage = 0;
static uint8_t wifiKeyboardMode = 0; // Letters, numbers/symbols, extra symbols.
static bool wifiCaps = false;
static bool wifiShowPassword = false;
static bool wifiEnteringSsid = false;
static bool wifiSelectedSecured = true;
static bool wifiKeyHeld = false;
static char wifiSelectedSsid[33] = {};
static char wifiPassword[64] = {};
static char wifiInputError[48] = {};
static uint32_t lastDrawMs = 0;
static uint32_t lastFooterDrawMs = 0;
static uint32_t lastSerialMs = 0;
static float fuelLph = 0;
static float speedKmH = 0;
static float instantKmL = 0;
static float averageKmL = 0;
static bool instantValid = false;
static bool averageValid = false;
struct AftertreatmentReading { float value; uint32_t lastMs; bool valid; };
static AftertreatmentReading outletNox = {};
static AftertreatmentReading defRequested = {};
static AftertreatmentReading defEstimated = {};
static uint32_t lastDefEstimateCountMs = 0;
static uint8_t outletNoxSa = 0xFF;

static uint16_t rgb565(uint8_t r, uint8_t g, uint8_t b) {
  return ((r & 0xF8) << 8) | ((g & 0xFC) << 3) | (b >> 3);
}
static const uint16_t BG = rgb565(10, 17, 31);
static const uint16_t CARD = rgb565(24, 35, 55);
static const uint16_t WHITE = rgb565(242, 247, 253);
static const uint16_t MUTED = rgb565(158, 176, 199);
static const uint16_t CYAN = rgb565(51, 209, 223);
static const uint16_t GREEN = rgb565(99, 221, 153);
static const uint16_t AMBER = rgb565(255, 188, 72);

static void fillRect(int x, int y, int w, int h, uint16_t color) {
  if (!pixels) return;
  int x0 = max(0, x), y0 = max(0, y);
  int x1 = min(W, x + w), y1 = min(H, y + h);
  for (int yy = y0; yy < y1; ++yy) {
    uint16_t *row = pixels + yy * W;
    for (int xx = x0; xx < x1; ++xx) row[xx] = color;
  }
}

static void drawChar(int x, int y, char ch, int scale, uint16_t color) {
  uint8_t c = static_cast<uint8_t>(ch);
  if (c < 32 || c > 126) c = '?';
  for (int col = 0; col < 5; ++col) {
    uint8_t bits = pgm_read_byte(&font[c * 5 + col]);
    for (int row = 0; row < 7; ++row) {
      if (bits & (1 << row)) fillRect(x + col * scale, y + row * scale, scale, scale, color);
    }
  }
}

static void drawText(int x, int y, const char *str, int scale, uint16_t color) {
  while (*str) {
    drawChar(x, y, *str++, scale, color);
    x += 6 * scale;
  }
}

static void drawHomeIcon() {
  // Small pixel house centered in the existing touch target.
  fillRect(545, 34, 8, 4, WHITE);
  fillRect(541, 38, 16, 4, WHITE);
  fillRect(537, 42, 24, 4, WHITE);
  fillRect(533, 46, 32, 4, WHITE);
  fillRect(537, 50, 24, 18, WHITE);
  fillRect(541, 53, 16, 15, CARD);
  fillRect(546, 59, 6, 9, WHITE);
}

static void drawBackIcon() {
  fillRect(532, 45, 8, 8, WHITE);
  fillRect(540, 37, 8, 8, WHITE);
  fillRect(540, 53, 8, 8, WHITE);
  fillRect(548, 45, 26, 8, WHITE);
}

static void drawDimIcon() {
  drawText(680, 34, "Z", 3, WHITE);
  drawText(702, 43, "z", 2, WHITE);
  drawText(718, 49, "z", 1, WHITE);
}

static const char *pageTitle(Page page) {
  switch (page) {
    case Page::Home: return "ENGINE DASHBOARD";
    case Page::TripEconomy: return "TRIP & ECONOMY";
    case Page::Engine: return "ENGINE";
    case Page::EnginePicker: return "SELECT PARAMETER";
    case Page::Aftertreatment: return "AFTERTREATMENT";
    case Page::Update: return "WIRELESS UPDATE";
    case Page::WifiScan: return "SELECT WI-FI";
    case Page::WifiKeyboard: return wifiEnteringSsid ? "ENTER NETWORK NAME" : "ENTER WI-FI PASSWORD";
    case Page::Diagnostics: return "DIAGNOSTICS";
    case Page::DiagnosticsHistoryDetail: return "SAVED SCAN DETAIL";
    case Page::DiagnosticsClear: return "CLEAR FAULTS";
    case Page::DiagnosticsConfirm: return "CONFIRM CLEAR";
  }
  return "DASHBOARD";
}

static void drawHeader() {
  drawText(24, 19, pageTitle(currentPage), 3, WHITE);
  const char *subtitle = currentPage == Page::TripEconomy ?
                         "LIVE FUEL / DISTANCE / ECONOMY" :
                         currentPage == Page::Engine ? "TAP WINDOW TO CHOOSE PARAMETER" :
                         currentPage == Page::Aftertreatment ? "LIVE NOx AND DEF DOSING" :
                         currentPage == Page::EnginePicker ? "TAP A PARAMETER FOR THIS WINDOW" :
                          currentPage == Page::Update ? "CHECK AND INSTALL RELEASES OVER WI-FI" :
                          currentPage == Page::WifiScan ? "CHOOSE A NETWORK OR ENTER ITS NAME" :
                          currentPage == Page::WifiKeyboard ? "TYPE ON THE LCD / THEN TAP NEXT OR CONNECT" :
                         currentPage == Page::Diagnostics ?
                           (diagView == DiagView::SavedHistory ?
                            "TAP SAVED SCAN FOR FAULT DETAILS" :
                            "TAP A FAULT ROW TO CLEAR ONE") :
                         currentPage == Page::DiagnosticsHistoryDetail ? "SAVED DTC SNAPSHOT / NO CLEAR ACTION" :
                         currentPage == Page::DiagnosticsClear ? "SELECT A CLEAR ACTION FOR ONE MODULE" :
                         currentPage == Page::DiagnosticsConfirm ? "REVIEW TARGET AND HOLD TO CONFIRM" :
                         "SELECT AN AREA";
  drawText(24, 57, subtitle, 2, MUTED);
  if (currentPage != Page::Home) {
    fillRect(490, 15, 118, 70, GREEN);
    fillRect(493, 18, 112, 64, CARD);
    bool back = currentPage == Page::EnginePicker ||
                currentPage == Page::WifiScan || currentPage == Page::WifiKeyboard ||
                currentPage == Page::DiagnosticsHistoryDetail ||
                currentPage == Page::DiagnosticsClear ||
                currentPage == Page::DiagnosticsConfirm;
    if (back) drawBackIcon();
    else drawHomeIcon();
  }
  // DIM is part of the shared header, so it appears on every page.
  fillRect(620, 15, 160, 70, CYAN);
  fillRect(623, 18, 154, 64, CARD);
  drawDimIcon();
  drawText(735, 90, "V", 1, MUTED);
  drawText(741, 90, APP_VERSION, 1, MUTED);
}

static void drawFolderCard(int x, int y, int width, const char *title, const char *description,
                           uint16_t accent) {
  fillRect(x + 18, y, 102, 8, accent);
  fillRect(x, y + 8, width, 74, CARD);
  drawText(x + 20, y + 19, title, 3, accent);
  drawText(x + 20, y + 52, description, 2, MUTED);
  drawText(x + width - 38, y + 42, ">", 3, accent);
}

static void drawHomeStatic() {
  drawFolderCard(20, 102, 370, "TRIP & ECONOMY", "FUEL / DIST / KM/L", CYAN);
  drawFolderCard(410, 102, 370, "ENGINE", "LIVE ENGINE DATA", GREEN);
  drawFolderCard(20, 194, 370, "AFTERTREATMENT", "DEF / NOx DATA", AMBER);
  drawFolderCard(410, 194, 370, "DIAGNOSTICS", "FAULTS / SERVICE", WHITE);
  drawFolderCard(20, 286, 760, "UPDATE", "WI-FI FIRMWARE", CYAN);
}

static void drawTripStatic() {
  const int xs[3] = {20, 280, 540};
  for (int x : xs) {
    fillRect(x, 101, 240, 128, CARD);
    fillRect(x, 237, 240, 134, CARD);
  }
  drawText(36, 112, "FUEL RATE", 2, CYAN);
  drawText(296, 112, "INSTANT", 2, GREEN);
  drawText(556, 112, "TRIP ECONOMY", 2, AMBER);
  drawText(36, 199, "L/H", 2, MUTED);
  drawText(296, 199, "KM/L", 2, MUTED);
  drawText(556, 199, "KM/L", 2, MUTED);
  drawText(36, 248, "DRIVER COMMAND", 2, CYAN);
  drawText(296, 248, "ACTUAL TORQUE", 2, GREEN);
  drawText(556, 248, "TRIP RESET", 2, AMBER);
  drawText(36, 338, "%", 2, MUTED);
  drawText(296, 338, "%", 2, MUTED);
  drawText(556, 280, "FUEL + DISTANCE", 2, MUTED);
}

static void drawAftertreatmentStatic() {
  const int xs[3] = {20, 280, 540};
  for (int x : xs) fillRect(x, 103, 240, 268, CARD);
  drawText(38, 127, "NOx", 2, AMBER);
  drawText(298, 127, "DEF REQUESTED", 2, CYAN);
  drawText(558, 127, "UDA ESTIMATED", 2, GREEN);
  drawText(38, 272, "PPM", 3, MUTED);
  drawText(298, 272, "ML/MIN", 3, MUTED);
  drawText(558, 272, "ML/MIN", 3, MUTED);
  drawText(20, 373, "UDA RATE IS AN ESTIMATE, NOT MEASURED FLOW", 2, MUTED);
}

static WindowRect engineWindowRect(uint8_t index) {
  if (engineLayout.count == 1) return {20, 160, 760, 210};
  if (engineLayout.count == 2) return {20 + index * 390, 160, 370, 210};
  if (engineLayout.count <= 4) return {20 + (index % 2) * 390, 160 + (index / 2) * 108, 370, 100};
  return {20 + (index % 3) * 260, 160 + (index / 3) * 108, 240, 100};
}

static void drawEngineStatic() {
  char buf[24];
  fillRect(20, 103, 430, 48, CARD);
  snprintf(buf, sizeof(buf), "WINDOWS %u / %u", engineLayout.count, MAX_ENGINE_WINDOWS);
  drawText(36, 118, buf, 2, MUTED);
  fillRect(460, 103, 145, 48, engineLayout.count < MAX_ENGINE_WINDOWS ? GREEN : MUTED);
  drawText(501, 118, "+ ADD", 2, BG);
  fillRect(615, 103, 165, 48, engineLayout.count > 0 ? AMBER : MUTED);
  drawText(649, 118, "- REMOVE", 2, BG);
  if (engineLayout.count == 0) drawText(42, 240, "TAP + ADD TO CREATE A WINDOW", 2, MUTED);
  for (uint8_t index = 0; index < engineLayout.count; ++index) {
    WindowRect r = engineWindowRect(index);
    uint8_t paramIndex = engineLayout.params[index] <= ENGINE_PARAM_COUNT ? engineLayout.params[index] : 0;
    const ParamSpec &spec = PARAMS[paramIndex];
    fillRect(r.x, r.y, r.w, r.h, CARD);
    drawText(r.x + 16, r.y + 13, spec.label, 2, index % 2 ? GREEN : CYAN);
    if (paramIndex == 0) {
      drawText(r.x + 16, r.y + (r.h > 100 ? 87 : 54), "CHOOSE", r.h > 100 ? 5 : 3, MUTED);
    } else if (r.h > 100) {
      drawText(r.x + 18, r.y + 160, spec.unit, 3, MUTED);
    } else {
      drawText(r.x + r.w - 79, r.y + 61, spec.unit, 2, MUTED);
    }
  }
}

static void drawEnginePickerStatic() {
  for (uint8_t index = 0; index < ENGINE_PARAM_COUNT; ++index) {
    uint8_t param = index + 1;
    int x = 20 + (index % 3) * 260;
    int y = 104 + (index / 3) * 66;
    fillRect(x, y, 240, 58, CARD);
    fillRect(x, y, 5, 58, index % 2 ? GREEN : CYAN);
    drawText(x + 16, y + 9, PARAMS[param].label, 2, WHITE);
    drawText(x + 16, y + 36, PARAMS[param].unit, 2, MUTED);
  }
}

static uint8_t diagViewIndex(DiagView view) { return static_cast<uint8_t>(view); }
static const DiagView DIAG_TABS[5] = {
  DiagView::Active, DiagView::Previous, DiagView::EmissionsHistory,
  DiagView::Permanent, DiagView::SavedHistory
};

static uint32_t diagViewPgn(DiagView view) {
  switch (view) {
    case DiagView::Active: return DM1;
    case DiagView::Previous: return DM2;
    case DiagView::Pending: return DM6;
    case DiagView::EmissionsHistory: return DM23;
    case DiagView::Permanent: return DM28;
    default: return DM1;
  }
}

static DiagView diagViewForPgn(uint32_t pgn) {
  if (pgn == DM2) return DiagView::Previous;
  if (pgn == DM6) return DiagView::Pending;
  if (pgn == DM23) return DiagView::EmissionsHistory;
  if (pgn == DM28) return DiagView::Permanent;
  return DiagView::Active;
}

static const char *diagLabel(uint32_t spn) {
  switch (spn) {
    case 3597: return "ECU POWER OUTPUT";
    case 3361: return "DEF DOSER COMMUNICATION";
    case 1761: return "DEF TANK LEVEL";
    case 3489: return "AIR ENABLE ACTUATOR";
    case 4334: return "DEF DOSING PRESSURE";
    case 3362: return "DEF DOSER INPUT LINES";
    case 5392: return "DEF DOSER LOSS OF PRIME";
    case 563: return "ABS COMMUNICATION";
    default: return "SPN / FMI - LOOK UP CODE";
  }
}

static void drawDiagStatic() {
  static const char *titles[] = {"ACTIVE", "INACTIVE", "EMIS", "PERMANENT", "HISTORY"};
  for (uint8_t i = 0; i < 5; ++i) {
    int x = 20 + i * 153;
    bool selected = DIAG_TABS[i] == diagView;
    fillRect(x, 104, 148, 48, selected ? CYAN : CARD);
    fillRect(x + 3, 107, 142, 42, CARD);
    drawText(x + 12, 121, titles[i], 2, selected ? CYAN : MUTED);
  }
}

static uint8_t savedScanCountForSelected() {
  uint8_t count = 0;
  uint8_t selectedSa = diagNodes[selectedDiagNode].sa;
  for (uint8_t i = 0; i < savedHistory.count; ++i) {
    uint8_t slot = (savedHistory.nextSlot + MAX_SAVED_SCANS - 1 - i) % MAX_SAVED_SCANS;
    if (savedHistory.scans[slot].sa == selectedSa) ++count;
  }
  return count;
}

static const SavedScan *savedScanAt(uint8_t ordinal) {
  uint8_t seen = 0;
  uint8_t selectedSa = diagNodes[selectedDiagNode].sa;
  for (uint8_t i = 0; i < savedHistory.count; ++i) {
    uint8_t slot = (savedHistory.nextSlot + MAX_SAVED_SCANS - 1 - i) % MAX_SAVED_SCANS;
    const SavedScan &scan = savedHistory.scans[slot];
    if (scan.sa == selectedSa && seen++ == ordinal) return &scan;
  }
  return nullptr;
}

static const char *savedCodeViewLabel(uint8_t view) {
  switch (static_cast<DiagView>(view)) {
    case DiagView::Active: return "ACTIVE";
    case DiagView::Previous: return "INACTIVE";
    case DiagView::Pending: return "PENDING";
    case DiagView::EmissionsHistory: return "EMIS";
    case DiagView::Permanent: return "PERMANENT";
    default: return "UNKNOWN";
  }
}

static bool drawDiagLive(uint32_t now, bool force) {
  if (!force && !diagDirty && now - lastDiagDrawMs < 1000) return false;
  lastDiagDrawMs = now;
  diagDirty = false;
  fillRect(20, 157, 760, 228, BG);
  DiagNode &node = diagNodes[selectedDiagNode];
  DiagBucket &bucket = node.buckets[diagViewIndex(diagView)];
  char buf[44];
  bool historyView = diagView == DiagView::SavedHistory;
  uint8_t historyCount = historyView ? savedScanCountForSelected() : 0;

  fillRect(20, 158, 130, 44, CARD);
  if (node.sa == ECM_SA) snprintf(buf, sizeof(buf), "ECM %02X >", node.sa);
  else snprintf(buf, sizeof(buf), "SA %02X >", node.sa);
  drawText(28, 171, buf, 2, CYAN);
  if (historyView) {
    uint8_t pages = max(1, (historyCount + DIAG_ROWS_PER_PAGE - 1) / DIAG_ROWS_PER_PAGE);
    if (diagPage >= pages) diagPage = pages - 1;
    snprintf(buf, sizeof(buf), "%u S %u/%u", historyCount, diagPage + 1, pages);
  } else if (bucket.waiting) snprintf(buf, sizeof(buf), "READING...");
  else if (bucket.timeout) snprintf(buf, sizeof(buf), "NO REPLY");
  else if (bucket.known) {
    uint8_t pages = max(1, (bucket.count + DIAG_ROWS_PER_PAGE - 1) / DIAG_ROWS_PER_PAGE);
    if (diagPage >= pages) diagPage = pages - 1;
    if (diagView == DiagView::Active && diagSweepActive)
      snprintf(buf, sizeof(buf), "%u%s S%u/5", bucket.count,
               bucket.truncated ? "+" : "", min(int(diagSweepNext), 5));
    else
      snprintf(buf, sizeof(buf), "%u%s  %u/%u", bucket.count,
               bucket.truncated ? "+" : "", diagPage + 1, pages);
  } else snprintf(buf, sizeof(buf), "NOT READ");
  drawText(160, 171, buf, 2, !historyView && bucket.timeout ? AMBER : MUTED);
  fillRect(290, 158, 43, 44, CARD);
  drawText(307, 171, "<", 2, WHITE);
  fillRect(340, 158, 43, 44, CARD);
  drawText(357, 171, ">", 2, WHITE);
  fillRect(390, 158, 255, 44, GREEN);
  bool scanAll = diagView == DiagView::Active || historyView;
  drawText(scanAll ? 469 : 475, 171, scanAll ? "SCAN ALL" : "REFRESH", 2, BG);
  fillRect(653, 158, 127, 44, AMBER);
  drawText(685, 171, "CLEAR", 2, BG);

  if (historyView) {
    if (!historyCount) {
      drawText(55, 267, "NO SAVED SCANS FOR THIS MODULE", 2, MUTED);
      return true;
    }
    for (uint8_t row = 0; row < DIAG_ROWS_PER_PAGE; ++row) {
      const SavedScan *scan = savedScanAt(diagPage * DIAG_ROWS_PER_PAGE + row);
      if (!scan) break;
      int y = 211 + row * 42;
      fillRect(20, y, 760, 39, CARD);
      fillRect(20, y, 5, 39, row % 2 ? GREEN : CYAN);
      snprintf(buf, sizeof(buf), "SCAN #%lu  SA %02X  %.1f KM", (unsigned long)scan->sequence,
               scan->sa, scan->tripKm);
      drawText(36, y + 3, buf, 2, WHITE);
      snprintf(buf, sizeof(buf), "A%u I%u P%u E%u R%u  TAP FOR CODES",
               scan->counts[0], scan->counts[1], scan->counts[2],
               scan->counts[3], scan->counts[4]);
      drawText(36, y + 22, buf, 2, MUTED);
    }
    return true;
  }
  if (!bucket.known || bucket.count == 0) {
    const char *message = bucket.waiting ? "READING FAULTS..." :
                          bucket.timeout ? (scanAll ? "NO RESPONSE - TAP SCAN ALL" :
                                                      "NO RESPONSE - TAP REFRESH") :
                          bucket.known ? "NO DTC ENTRIES REPORTED" :
                          scanAll ? "TAP SCAN ALL TO READ FAULTS" :
                                    "TAP REFRESH TO READ FAULTS";
    drawText(55, 267, message, 2, bucket.timeout ? AMBER : MUTED);
    return true;
  }
  for (uint8_t row = 0; row < DIAG_ROWS_PER_PAGE; ++row) {
    uint8_t index = diagPage * DIAG_ROWS_PER_PAGE + row;
    if (index >= bucket.count) break;
    const DiagDtc &dtc = bucket.codes[index];
    int y = 211 + row * 42;
    fillRect(20, y, 760, 39, CARD);
    fillRect(20, y, 5, 39, row % 2 ? GREEN : CYAN);
    if (dtc.conversion == 0)
      snprintf(buf, sizeof(buf), "SPN %lu  FMI %u  X%u", (unsigned long)dtc.spn,
               dtc.fmi, dtc.occurrence);
    else
      snprintf(buf, sizeof(buf), "LEGACY DTC %02X%02X%02X%02X", dtc.raw[0],
               dtc.raw[1], dtc.raw[2], dtc.raw[3]);
    drawText(36, y + 3, buf, 2, WHITE);
    drawText(36, y + 22, dtc.conversion == 0 ? diagLabel(dtc.spn) :
             "CONVERSION METHOD 1 - RAW", 2, MUTED);
  }
  return true;
}

static void drawSavedScanDetailStatic() {
  const SavedScan *scan = savedScanAt(selectedHistoryOrdinal);
  if (!scan) {
    drawText(40, 140, "SAVED SCAN NOT FOUND", 2, AMBER);
    return;
  }
  char buf[60];
  snprintf(buf, sizeof(buf), "SCAN #%lu / SA %02X / %.1f KM",
           (unsigned long)scan->sequence, scan->sa, scan->tripKm);
  drawText(24, 112, buf, 2, CYAN);
  snprintf(buf, sizeof(buf), "ACTIVE %u  INACTIVE %u  PENDING %u  EMIS %u  PERM %u",
           scan->counts[0], scan->counts[1], scan->counts[2],
           scan->counts[3], scan->counts[4]);
  drawText(24, 140, buf, 1, MUTED);
  fillRect(620, 160, 70, 40, CARD);
  drawText(647, 170, "<", 2, WHITE);
  fillRect(710, 160, 70, 40, CARD);
  drawText(737, 170, ">", 2, WHITE);
  if (!scan->codeCount) {
    drawText(45, 257, "NO DTC IN THIS SNAPSHOT", 2, MUTED);
    return;
  }
  for (uint8_t row = 0; row < DIAG_ROWS_PER_PAGE; ++row) {
    uint8_t index = historyCodePage * DIAG_ROWS_PER_PAGE + row;
    if (index >= scan->codeCount) break;
    const SavedDtc &code = scan->codes[index];
    int y = 211 + row * 42;
    fillRect(20, y, 760, 39, CARD);
    fillRect(20, y, 5, 39, row % 2 ? GREEN : CYAN);
    if (code.conversion == 0)
      snprintf(buf, sizeof(buf), "%s / SPN %lu / FMI %u", savedCodeViewLabel(code.view),
               (unsigned long)code.spn, code.fmi);
    else snprintf(buf, sizeof(buf), "%s / LEGACY DTC", savedCodeViewLabel(code.view));
    drawText(36, y + 3, buf, 2, WHITE);
    drawText(36, y + 22, code.conversion == 0 ? diagLabel(code.spn) :
             "RAW CODE NOT STORED", 2, MUTED);
  }
  if (scan->truncated) drawText(30, 376, "MORE CODES IN ORIGINAL SCAN", 1, AMBER);
}

static const char *clearKindLabel(ClearKind kind) {
  switch (kind) {
    case ClearKind::OneActive: return "ONE ACTIVE DTC";
    case ClearKind::OnePrevious: return "ONE INACTIVE DTC";
    case ClearKind::ActiveCategory: return "ACTIVE CATEGORY";
    case ClearKind::HistoryCategory: return "INACTIVE CATEGORY";
    case ClearKind::AllCategories: return "ACTIVE + INACTIVE";
    default: return "NO CLEAR SELECTED";
  }
}

static void drawClearCard(int x, int y, const char *title, const char *detail,
                          uint16_t accent, bool enabled) {
  fillRect(x, y, 370, 96, CARD);
  fillRect(x, y, 370, 6, enabled ? accent : MUTED);
  drawText(x + 20, y + 20, title, 2, enabled ? accent : MUTED);
  drawText(x + 20, y + 61, detail, 2, MUTED);
}

static void drawClearMenuStatic() {
  char buf[44];
  snprintf(buf, sizeof(buf), "TARGET MODULE: SA %02X", diagNodes[selectedDiagNode].sa);
  drawText(24, 108, buf, 2, CYAN);
  drawText(24, 135, "KEY ON / ENGINE OFF / STATIONARY", 2, MUTED);
  if (clearSelection.valid)
    snprintf(buf, sizeof(buf), "SPN %lu FMI %u", (unsigned long)clearSelection.spn,
             clearSelection.fmi);
  else snprintf(buf, sizeof(buf), "TAP A FAULT ROW FIRST");
  drawClearCard(20, 165, "CLEAR ONE DTC", buf, CYAN, clearSelection.valid);
  drawClearCard(410, 165, "CLEAR ACTIVE", "DM11 / ALL ACTIVE", GREEN, true);
  drawClearCard(20, 273, "CLEAR INACTIVE", "DM3 / ALL PREVIOUS", AMBER, true);
  drawClearCard(410, 273, "CLEAR ALL", "ACTIVE + INACTIVE ONLY", WHITE, true);
  drawText(24, 376, "NO DIRECT PENDING / PERMANENT CLEAR; SAVED LOG KEPT", 1, MUTED);
}

static void drawClearConfirmStatic() {
  char buf[60];
  fillRect(20, 110, 760, 180, CARD);
  drawText(42, 128, clearKindLabel(clearJob.kind), 3, AMBER);
  snprintf(buf, sizeof(buf), "TARGET SA %02X", clearJob.sa);
  drawText(42, 177, buf, 2, WHITE);
  if (clearJob.kind == ClearKind::OneActive || clearJob.kind == ClearKind::OnePrevious) {
    snprintf(buf, sizeof(buf), "SPN %lu / FMI %u / DM22", (unsigned long)clearJob.spn,
             clearJob.fmi);
  } else if (clearJob.kind == ClearKind::AllCategories) {
    snprintf(buf, sizeof(buf), "DM11 THEN DM3 / PERMANENT NOT INCLUDED");
  } else {
    snprintf(buf, sizeof(buf), "%s / PERMANENT NOT INCLUDED",
             clearJob.kind == ClearKind::ActiveCategory ? "DM11" : "DM3");
  }
  drawText(42, 210, buf, 2, MUTED);
  drawText(42, 252, "CLEARING MAY RESET READINESS DATA", 2, AMBER);

  if (clearJob.phase == ClearPhase::Confirm) {
    fillRect(20, 311, 370, 63, CARD);
    drawText(152, 332, "CANCEL", 2, WHITE);
    fillRect(410, 311, 370, 63, AMBER);
    drawText(470, 332, "HOLD 1.5S TO SEND", 2, BG);
  } else {
    fillRect(20, 311, 760, 63, CARD);
    const char *message = "NO RESULT";
    if (clearJob.phase == ClearPhase::ReadyToSend) message = "WAITING FOR ENGINE MODULE";
    else if (clearJob.phase == ClearPhase::WaitingAck)
      message = clearJob.kind == ClearKind::AllCategories && clearJob.step == 1 ?
                "SENT DM3 / WAITING FOR ACK" : "SENT / WAITING FOR ACK";
    else if (clearJob.phase == ClearPhase::Complete) message = "MODULE ACK / VERIFY DTC LIST";
    else if (clearJob.phase == ClearPhase::Partial) message = "PARTIAL / DM11 ACK / DM3 UNKNOWN";
    else if (clearJob.phase == ClearPhase::Rejected) {
      snprintf(buf, sizeof(buf), "MODULE REJECTED / CODE %u", clearJob.ackCode);
      message = buf;
    } else if (clearJob.phase == ClearPhase::TimedOut) message = "NO ACK / RESULT UNKNOWN";
    else if (clearJob.phase == ClearPhase::SendFailed) message = "NOT SENT / CHECK LINK AND SPEED";
    drawText(42, 332, message, 2,
             clearJob.phase == ClearPhase::Complete ? GREEN : AMBER);
  }
}

static void drawEmptyFolderStatic() {
  fillRect(20, 110, 760, 260, CARD);
  drawText(48, 165, pageTitle(currentPage), 3, WHITE);
  drawText(48, 236, "NO GAUGES IN THIS FOLDER YET", 2, MUTED);
}

static void drawUpdateLive(uint32_t now) {
  ota::Snapshot state = ota::snapshot();
  char buf[96];
  fillRect(20, 110, 760, 265, CARD);
  snprintf(buf, sizeof(buf), "INSTALLED V%s", APP_VERSION);
  drawText(42, 124, buf, 3, CYAN);
  snprintf(buf, sizeof(buf), "WI-FI: %.32s / %s", state.wifi[0] ? state.wifi : "NOT SET",
           state.connected ? "CONNECTED" : state.phase == ota::Phase::Connecting ?
           "CONNECTING" : "OFFLINE");
  drawText(42, 170, buf, 2, state.connected ? GREEN : MUTED);
  snprintf(buf, sizeof(buf), "LATEST: %s",
           state.availableVersion[0] ? state.availableVersion : "NOT CHECKED");
  drawText(42, 208, buf, 2, WHITE);
  snprintf(buf, sizeof(buf), "STATUS: %.50s", state.status);
  drawText(42, 247, buf, 2, state.phase == ota::Phase::Failed ? AMBER : MUTED);
  if (state.phase == ota::Phase::Downloading && state.total) {
    fillRect(42, 284, 716, 12, rgb565(67, 81, 106));
    fillRect(42, 284, 716 * state.received / state.total, 12, GREEN);
  } else {
    drawText(42, 284, "DISPLAY RESTARTS AFTER INSTALL", 1, MUTED);
  }
  fillRect(40, 318, 225, 50, ota::busy() ? MUTED : CYAN);
  drawText(state.configured ? 72 : 86, 333,
           state.configured ? "CHANGE WI-FI" : "SET WI-FI", 2, BG);
  fillRect(285, 318, 225, 50,
           state.configured && !ota::busy() && state.phase != ota::Phase::Connecting ? GREEN : MUTED);
  drawText(359, 333, "CHECK", 2, BG);
  fillRect(530, 318, 230, 50,
           state.phase == ota::Phase::Available ? AMBER : MUTED);
  drawText(554, 333, otaInstallHoldMs ? "HOLD 2S" : "INSTALL", 2, BG);
}

static void drawWifiButton(int x, int y, int w, int h, const char *label,
                           uint16_t color) {
  fillRect(x, y, w, h, color);
  int textWidth = static_cast<int>(strlen(label)) * 12;
  drawText(x + (w - textWidth) / 2, y + (h - 14) / 2, label, 2, BG);
}

static const char *wifiKeyRow(uint8_t mode, uint8_t row) {
  static const char *letters[] = {"qwertyuiop", "asdfghjkl", "zxcvbnm"};
  static const char *numbers[] = {"1234567890", "-_@./:\\?!", "#$%&*+="};
  static const char *symbols[] = {"`~^|[]{}()", ";,'\"<>", ""};
  return mode == 0 ? letters[row] : mode == 1 ? numbers[row] : symbols[row];
}

static void drawWifiScanLive() {
  ota::Snapshot state = ota::snapshot();
  fillRect(20, 110, 760, 265, CARD);
  char buf[80];
  snprintf(buf, sizeof(buf), "%s / %u NETWORKS",
           state.scanBusy ? "SCANNING" : "NEARBY WI-FI", state.networkCount);
  drawText(42, 122, buf, 2, CYAN);
  if (state.networkCount == 0) {
    drawText(62, 211, state.scanBusy ? "SEARCHING 2.4 GHZ NETWORKS" :
             state.phase == ota::Phase::Failed ? "SCAN FAILED - RESCAN OR ENTER NAME" :
             "NO NETWORKS FOUND - TAP RESCAN", 2, AMBER);
    drawText(62, 251, state.scanBusy ? "WAIT A MOMENT OR TAP RESCAN" :
             "ENTER NETWORK WORKS WITHOUT A SCAN", 1, MUTED);
  }
  for (uint8_t row = 0; row < 4; ++row) {
    uint8_t index = wifiScanPage * 4 + row;
    if (index >= state.networkCount) break;
    int y = 150 + row * 46;
    fillRect(42, y, 716, 40, rgb565(39, 57, 82));
    snprintf(buf, sizeof(buf), "%.32s", state.networks[index].ssid);
    drawText(57, y + 10, buf, 2, WHITE);
    snprintf(buf, sizeof(buf), "%s %d", state.networks[index].secured ? "LOCK" : "OPEN",
             static_cast<int>(state.networks[index].rssi));
    drawText(613, y + 10, buf, 1, MUTED);
  }
  drawWifiButton(42, 338, 178, 38, "RESCAN", CYAN);
  drawWifiButton(230, 338, 126, 38, "< PREV", wifiScanPage ? GREEN : MUTED);
  drawWifiButton(366, 338, 126, 38, "NEXT >",
                 (wifiScanPage + 1) * 4 < state.networkCount ? GREEN : MUTED);
  drawWifiButton(502, 338, 256, 38, "ENTER NETWORK", AMBER);
}

static void drawWifiKeyboardLive() {
  fillRect(20, 110, 760, 265, CARD);
  char buf[96];
  snprintf(buf, sizeof(buf), wifiEnteringSsid ? "NETWORK NAME" : "PASSWORD FOR %.30s",
           wifiSelectedSsid);
  drawText(42, 120, buf, 2, CYAN);
  if (wifiInputError[0]) drawText(42, 143, wifiInputError, 1, AMBER);
  else drawText(42, 143, wifiEnteringSsid ? "ENTER THE EXACT 2.4 GHZ NETWORK NAME" :
                wifiSelectedSecured ? "ENTER THE NETWORK PASSWORD" :
                "LEAVE PASSWORD BLANK FOR AN OPEN NETWORK", 1, MUTED);
  fillRect(42, 160, 716, 43, rgb565(39, 57, 82));
  const char *input = wifiEnteringSsid ? wifiSelectedSsid : wifiPassword;
  size_t length = strlen(input);
  size_t start = length > 54 ? length - 54 : 0;
  char shown[55] = {};
  size_t shownLength = length - start;
  for (size_t i = 0; i < shownLength; ++i)
    shown[i] = (!wifiEnteringSsid && !wifiShowPassword) ? '*' : input[start + i];
  drawText(53, 172, shown, 2, WHITE);
  for (uint8_t row = 0; row < 3; ++row) {
    const char *keys = wifiKeyRow(wifiKeyboardMode, row);
    int x0 = row == 0 ? 42 : row == 1 ? 78 : 114;
    for (size_t index = 0; keys[index]; ++index) {
      int x = x0 + static_cast<int>(index) * 72;
      char label[2] = {keys[index], 0};
      if (wifiKeyboardMode == 0 && wifiCaps)
        label[0] = static_cast<char>(toupper(static_cast<unsigned char>(label[0])));
      drawWifiButton(x, 211 + row * 42, 68, 38, label, rgb565(67, 81, 106));
    }
  }
  drawWifiButton(42, 295, 68, 38, wifiCaps ? "CAP" : "SHIFT", GREEN);
  drawWifiButton(618, 295, 68, 38, "DEL", AMBER);
  drawWifiButton(690, 295, 68, 38, wifiShowPassword ? "HIDE" : "SHOW", CYAN);
  drawWifiButton(42, 338, 125, 38, "ABC", wifiKeyboardMode == 0 ? GREEN : MUTED);
  drawWifiButton(174, 338, 125, 38, "123", wifiKeyboardMode == 1 ? GREEN : MUTED);
  drawWifiButton(306, 338, 125, 38, "SYMS", wifiKeyboardMode == 2 ? GREEN : MUTED);
  drawWifiButton(438, 338, 144, 38, "SPACE", rgb565(67, 81, 106));
  drawWifiButton(590, 338, 168, 38, wifiEnteringSsid ? "NEXT" : "CONNECT", CYAN);
}

static void drawPageStatic() {
  fillRect(0, 0, W, H, BG);
  drawHeader();
  if (currentPage == Page::Home) drawHomeStatic();
  else if (currentPage == Page::TripEconomy) drawTripStatic();
  else if (currentPage == Page::Aftertreatment) drawAftertreatmentStatic();
  else if (currentPage == Page::Engine) drawEngineStatic();
  else if (currentPage == Page::EnginePicker) drawEnginePickerStatic();
  else if (currentPage == Page::Diagnostics) drawDiagStatic();
  else if (currentPage == Page::DiagnosticsHistoryDetail) drawSavedScanDetailStatic();
  else if (currentPage == Page::DiagnosticsClear) drawClearMenuStatic();
  else if (currentPage == Page::DiagnosticsConfirm) drawClearConfirmStatic();
  else if (currentPage == Page::Update) { /* Dynamic card below. */ }
  else if (currentPage == Page::WifiScan || currentPage == Page::WifiKeyboard) { /* Dynamic card below. */ }
  else drawEmptyFolderStatic();
  fillRect(20, 388, 760, 2, rgb565(50, 66, 87));
}

static void drawTripLive(uint32_t now) {
  char buf[32];
  bool fresh = lastFuelMs && (now - lastFuelMs <= STALE_MS);
  fillRect(36, 150, 212, 38, CARD);
  fillRect(296, 150, 212, 38, CARD);
  fillRect(556, 150, 212, 38, CARD);
  if (fresh) {
    snprintf(buf, sizeof(buf), "%.2f", fuelLph);
    drawText(36, 154, buf, 4, WHITE);
    if (instantValid) {
      snprintf(buf, sizeof(buf), "%.2f", instantKmL);
      drawText(296, 154, buf, 4, WHITE);
    } else drawText(296, 154, "--.--", 4, MUTED);
  } else {
    drawText(36, 154, "--.--", 4, MUTED);
    drawText(296, 154, "--.--", 4, MUTED);
  }
  if (trip.liters > 0.00001) {
    snprintf(buf, sizeof(buf), "%.2f", trip.km / trip.liters);
    drawText(556, 154, buf, 4, WHITE);
  } else drawText(556, 154, "--.--", 4, MUTED);
  // The trip value is independent of the instant fuel-economy SPN.
  fillRect(36, 286, 212, 38, CARD);
  fillRect(296, 286, 212, 38, CARD);
  if (driverTorqueCommand.lastMs && now - driverTorqueCommand.lastMs <= STALE_MS) {
    snprintf(buf, sizeof(buf), "%.0f", driverTorqueCommand.value);
    drawText(36, 290, buf, 4, WHITE);
  } else drawText(36, 290, "--", 4, MUTED);
  if (actualTorque.lastMs && now - actualTorque.lastMs <= STALE_MS) {
    snprintf(buf, sizeof(buf), "%.0f", actualTorque.value);
    drawText(296, 290, buf, 4, WHITE);
  } else drawText(296, 290, "--", 4, MUTED);
  fillRect(554, 318, 212, 45, resetHoldMs ? AMBER : rgb565(67, 81, 106));
  if (resetFeedbackMs && now - resetFeedbackMs < 2500) {
    drawText(582, 329, "TRIP RESET", 2, BG);
  } else {
    drawText(572, 329, "HOLD TO RESET", 2, BG);
  }
}

static void drawAftertreatmentLive(uint32_t now) {
  const AftertreatmentReading *readings[3] = {&outletNox, &defRequested, &defEstimated};
  const int xs[3] = {38, 298, 558};
  char buf[24];
  for (uint8_t i = 0; i < 3; ++i) {
    const AftertreatmentReading &reading = *readings[i];
    bool fresh = reading.lastMs && now - reading.lastMs <= (i == 0 ? NOX_FRESH_MS : DOSE_FRESH_MS);
    fillRect(xs[i], 195, 210, 55, CARD);
    fillRect(xs[i], 299, 210, 24, CARD);
    if (fresh && reading.valid) {
      if (i == 0) snprintf(buf, sizeof(buf), "%.1f", reading.value);
      else snprintf(buf, sizeof(buf), "%.2f", reading.value);
      drawText(xs[i], 202, buf, 4, WHITE);
      drawText(xs[i], 304, "LIVE", 2, GREEN);
    } else {
      drawText(xs[i], 202, "--", 4, MUTED);
      drawText(xs[i], 304, !reading.lastMs ? "WAITING" : fresh ? "UNAVAILABLE" : "STALE",
               2, AMBER);
    }
  }
  fillRect(558, 330, 204, 34, defResetHoldMs ? AMBER : rgb565(67, 81, 106));
  drawText(defResetFeedbackMs && now - defResetFeedbackMs < 2500 ? 606 : 576,
           340, defResetFeedbackMs && now - defResetFeedbackMs < 2500 ?
           "DEF RESET" : "HOLD DEF RESET", 2, BG);
}

static bool currentEngineValue(EngineParam param, uint32_t now, float &value) {
  if (param == EngineParam::FuelRate) {
    if (!lastFuelMs || now - lastFuelMs > STALE_MS) return false;
    value = fuelLph;
    return true;
  }
  if (param == EngineParam::VehicleSpeed) {
    if (!lastSpeedMs || now - lastSpeedMs > STALE_MS) return false;
    value = speedKmH;
    return true;
  }
  uint8_t index = static_cast<uint8_t>(param);
  if (index == 0 || index > ENGINE_PARAM_COUNT) return false;
  const EngineReading &reading = engineReadings[index];
  uint32_t maxAge = (param == EngineParam::CoolantTemp || param == EngineParam::OilTemp ||
                     param == EngineParam::OilPressure || param == EngineParam::BoostPressure ||
                     param == EngineParam::BatteryVoltage || param == EngineParam::IntakeAirTemp ||
                     param == EngineParam::ChargeAirTemp) ? 3000 : STALE_MS;
  if (!reading.lastMs || now - reading.lastMs > maxAge) return false;
  value = reading.value;
  return true;
}

static void drawEngineLive(uint32_t now) {
  char buf[24];
  for (uint8_t index = 0; index < engineLayout.count; ++index) {
    WindowRect r = engineWindowRect(index);
    uint8_t paramIndex = engineLayout.params[index] <= ENGINE_PARAM_COUNT ? engineLayout.params[index] : 0;
    const ParamSpec &spec = PARAMS[paramIndex];
    if (paramIndex == 0) continue;
    float value = 0;
    bool fresh = currentEngineValue(static_cast<EngineParam>(paramIndex), now, value);
    if (!fresh) snprintf(buf, sizeof(buf), "--");
    else if (spec.decimals == 0) snprintf(buf, sizeof(buf), "%.0f", value);
    else if (spec.decimals == 1) snprintf(buf, sizeof(buf), "%.1f", value);
    else snprintf(buf, sizeof(buf), "%.2f", value);
    if (r.h > 100) {
      fillRect(r.x + 18, r.y + 85, r.w - 36, 40, CARD);
      drawText(r.x + 18, r.y + 85, buf, 5, fresh ? WHITE : MUTED);
    } else {
      fillRect(r.x + 16, r.y + 51, r.w - 110, 30, CARD);
      drawText(r.x + 16, r.y + 51, buf, r.w == 240 ? 3 : 4, fresh ? WHITE : MUTED);
    }
  }
}

static void drawFooter(uint32_t now) {
  char buf[32];
  bool fresh = lastFuelMs && (now - lastFuelMs <= STALE_MS);
  bool speedFresh = lastSpeedMs && (now - lastSpeedMs <= STALE_MS);
  fillRect(20, 399, 760, 74, BG);
  if (sourceConflict) drawText(24, 403, "SOURCE F8 IN USE - PASSIVE ONLY", 2, AMBER);
  else if (!canReady) drawText(24, 403, "DATA LINK FAILED", 2, AMBER);
  else if (canState == TWAI_STATE_BUS_OFF || canState == TWAI_STATE_RECOVERING)
    drawText(24, 403, "DATA LINK RECOVERING", 2, AMBER);
  else if (canState == TWAI_STATE_STOPPED) drawText(24, 403, "DATA LINK RESTARTING", 2, AMBER);
  else if (!ecmSeen || now - lastEcmMs > 3000) drawText(24, 403, "WAITING FOR ENGINE DATA", 2, AMBER);
  else if (!fresh && activeRequests) drawText(24, 403, "WAITING FOR FUEL DATA", 2, AMBER);
  else if (!fresh) drawText(24, 403, "WAITING FOR FUEL DATA", 2, AMBER);
  else if (!speedFresh) drawText(24, 403, "WAITING FOR VEHICLE SPEED", 2, AMBER);
  else drawText(24, 403, "LIVE DATA", 2, GREEN);
  snprintf(buf, sizeof(buf), "TRIP %.2f KM", trip.km);
  drawText(24, 442, buf, 2, MUTED);
  snprintf(buf, sizeof(buf), "FUEL %.2f L", trip.liters);
  drawText(270, 442, buf, 2, MUTED);
  snprintf(buf, sizeof(buf), "DEF %.3f L", trip.defEstimatedLiters);
  drawText(520, 442, buf, 2, MUTED);
}

static bool flushRows(int y, int height) {
  // Full-width rows are contiguous in the application buffer. The RGB driver
  // copies only this band into its own PSRAM frame buffer.
  return lcd->drawBitmap(0, y, W, height,
                         reinterpret_cast<const uint8_t *>(pixels + y * W), 1000);
}

static void drawLive() {
  bool fullRedraw = pageNeedsRedraw;
  if (fullRedraw) {
    drawPageStatic();
  }
  uint32_t now = millis();
  if (currentPage == Page::TripEconomy) drawTripLive(now);
  else if (currentPage == Page::Aftertreatment) drawAftertreatmentLive(now);
  else if (currentPage == Page::Engine) drawEngineLive(now);
  else if (currentPage == Page::Update) drawUpdateLive(now);
  else if (currentPage == Page::WifiScan) drawWifiScanLive();
  else if (currentPage == Page::WifiKeyboard) drawWifiKeyboardLive();
  bool diagPainted = currentPage == Page::Diagnostics && drawDiagLive(now, fullRedraw);
  bool footerDue = fullRedraw || now - lastFooterDrawMs >= 1000;
  if (footerDue) {
    drawFooter(now);
    lastFooterDrawMs = now;
  }
  if (fullRedraw) {
    if (flushRows(0, H)) pageNeedsRedraw = false;
    else Serial.println("LCD full redraw failed");
    return;
  }
  if (currentPage == Page::TripEconomy) {
    flushRows(150, 38);    // Fuel, economy, and trip economy.
    flushRows(286, 38);    // Driver command and actual torque.
    flushRows(324, 39);    // Trip reset button.
  } else if (currentPage == Page::Aftertreatment) {
    flushRows(195, 55);    // Three gauge values.
    flushRows(299, 71);    // Freshness and DEF-only reset button.
  } else if (currentPage == Page::Engine && engineLayout.count > 0) {
    if (engineLayout.count <= 2) {
      flushRows(245, 40);  // Large-card values.
    } else {
      flushRows(211, 30);  // First row of small-card values.
      flushRows(319, 30);  // Second row of small-card values.
    }
  } else if (diagPainted) {
    flushRows(157, 228);
  } else if (currentPage == Page::Update || currentPage == Page::WifiScan ||
             currentPage == Page::WifiKeyboard) {
    flushRows(110, 265);
  }
  if (footerDue) flushRows(399, 74);
}

static bool startCan(twai_mode_t mode) {
  twai_general_config_t general = TWAI_GENERAL_CONFIG_DEFAULT(GPIO_NUM_20, GPIO_NUM_19, mode);
  general.rx_queue_len = 48; // Leave room for a full diagnostic TP burst.
  twai_timing_config_t timing = TWAI_TIMING_CONFIG_250KBITS();
  twai_filter_config_t filter = TWAI_FILTER_CONFIG_ACCEPT_ALL();
  if (twai_driver_install(&general, &timing, &filter) != ESP_OK) return false;
  if (twai_start() != ESP_OK) {
    twai_driver_uninstall();
    return false;
  }
  return true;
}

static void serviceCan(uint32_t now) {
  if (now - lastCanStatusMs < CAN_STATUS_MS) return;
  lastCanStatusMs = now;
  if (!canReady) {
    // Also retry a failed initial installation or a failed mode switch.
    if (now - firstCanMs < 2000) return;
    firstCanMs = now;
    canReady = startCan(TWAI_MODE_LISTEN_ONLY);
    if (canReady) {
      activeRequests = false;
      canState = TWAI_STATE_RUNNING;
      Serial.println("CAN listen-only restarted");
    }
    return;
  }

  twai_status_info_t status = {};
  if (twai_get_status_info(&status) != ESP_OK) {
    Serial.println("CAN status unavailable; reinstalling");
    twai_stop();
    twai_driver_uninstall();
    canReady = false;
    canState = TWAI_STATE_STOPPED;
    activeRequests = false;
    firstCanMs = now;
    return;
  }
  canState = status.state;
  if (status.state == TWAI_STATE_BUS_OFF) {
    if (twai_initiate_recovery() == ESP_OK) {
      ++canRecoveryCount;
      canState = TWAI_STATE_RECOVERING;
      Serial.printf("CAN bus-off recovery started count=%lu tx_failed=%lu bus_errors=%lu\n",
                    (unsigned long)canRecoveryCount,
                    (unsigned long)status.tx_failed_count,
                    (unsigned long)status.bus_error_count);
    }
  } else if (status.state == TWAI_STATE_STOPPED) {
    if (twai_start() == ESP_OK) {
      canState = TWAI_STATE_RUNNING;
      Serial.println("CAN recovery complete; controller restarted");
    }
  }
}

static bool switchToRequests() {
  twai_stop();
  twai_driver_uninstall();
  canReady = startCan(TWAI_MODE_NORMAL);
  canState = canReady ? TWAI_STATE_RUNNING : TWAI_STATE_STOPPED;
  activeRequests = canReady;
  lastFuelRequestMs = millis() - REQUEST_MS;
  lastSpeedRequestMs = millis() - SPEED_REQUEST_MS;
  Serial.println(activeRequests ? "CAN request mode" : "CAN restart failed");
  return activeRequests;
}

static bool engineParamSelected(EngineParam param) {
  if (currentPage != Page::Engine) return false;
  uint8_t wanted = static_cast<uint8_t>(param);
  for (uint8_t index = 0; index < engineLayout.count; ++index) {
    if (engineLayout.params[index] == wanted) return true;
  }
  return false;
}

static void setEngineReading(EngineParam param, float value) {
  EngineReading &reading = engineReadings[static_cast<uint8_t>(param)];
  reading.value = value;
  reading.lastMs = millis();
}

static void decodeSelectedEngineFrame(uint32_t pgn, const twai_message_t &msg) {
  if (currentPage != Page::Engine) return;
  const uint8_t *data = msg.data;
  uint8_t length = msg.data_length_code;
  if (pgn == F004 && engineParamSelected(EngineParam::Rpm) && length >= 5) {
    uint16_t raw = data[3] | (data[4] << 8);
    if (raw < 0xFA00) setEngineReading(EngineParam::Rpm, raw * 0.125f);
  } else if (pgn == FEEE && length >= 4) {
    if (engineParamSelected(EngineParam::CoolantTemp) && data[0] <= 250)
      setEngineReading(EngineParam::CoolantTemp, static_cast<float>(data[0]) - 40.0f);
    if (engineParamSelected(EngineParam::OilTemp)) {
      uint16_t raw = data[2] | (data[3] << 8);
      float tempC = raw / 32.0f - 273.0f;
      if (raw < 0xFA00 && tempC >= -50 && tempC <= 250)
        setEngineReading(EngineParam::OilTemp, tempC);
    }
  } else if (pgn == FEEF && engineParamSelected(EngineParam::OilPressure) && length >= 4) {
    if (data[3] <= 250) setEngineReading(EngineParam::OilPressure, data[3] * 4.0f);
  } else if (pgn == FEDB && engineParamSelected(EngineParam::RailActual) && length >= 4) {
    uint16_t raw = data[2] | (data[3] << 8);
    if (raw <= 0xFB00) setEngineReading(EngineParam::RailActual, raw * (10.0f / 256.0f));
  } else if (pgn == FCFD && engineParamSelected(EngineParam::RailCommanded) && length >= 6) {
    uint16_t raw = data[4] | (data[5] << 8);
    if (raw <= 0xFB00) setEngineReading(EngineParam::RailCommanded, raw * (10.0f / 256.0f));
  } else if (pgn == FEF6 && length >= 3) {
    // IC1: byte 2 is manifold/boost pressure; byte 3 is charge-air temperature.
    if (engineParamSelected(EngineParam::BoostPressure) && data[1] <= 250)
      setEngineReading(EngineParam::BoostPressure, data[1] * 2.0f);
    if (engineParamSelected(EngineParam::ChargeAirTemp) && data[2] <= 250)
      setEngineReading(EngineParam::ChargeAirTemp, static_cast<float>(data[2]) - 40.0f);
  } else if (pgn == FEF7 && engineParamSelected(EngineParam::BatteryVoltage) && length >= 6) {
    // VEP1: SPN 168 is a little-endian 16-bit value in bytes 5-6.
    uint16_t raw = uint16_t(data[4]) | (uint16_t(data[5]) << 8);
    if (raw < 0xFB00) setEngineReading(EngineParam::BatteryVoltage, raw * 0.05f);
  } else if (pgn == FEF5 && engineParamSelected(EngineParam::IntakeAirTemp) && length >= 6) {
    // AMB: SPN 172 is byte 6. The archived ECM capture sent FF (unavailable).
    if (data[5] <= 250)
      setEngineReading(EngineParam::IntakeAirTemp, static_cast<float>(data[5]) - 40.0f);
  }
}

static void decodeAftertreatmentFrame(uint32_t pgn, uint8_t sa, const twai_message_t &msg) {
  // The UDA estimate also feeds the persistent trip total, even on other pages.
  if (currentPage != Page::Aftertreatment && !(pgn == FFC3 && sa == UDA_SA)) return;
  const uint8_t *data = msg.data;
  uint8_t length = msg.data_length_code;
  AftertreatmentReading *reading = nullptr;
  if (pgn == F00F && sa != OUR_SA && sa != ECM_SA && length >= 2) {
    reading = &outletNox;
    outletNoxSa = sa;
    uint16_t raw = uint16_t(data[0]) | (uint16_t(data[1]) << 8);
    reading->valid = raw <= 0xFAFF;
    if (reading->valid) reading->value = raw * 0.05f - 200.0f;
  } else if (pgn == FFC4 && sa == ECM_SA && length >= 4) {
    reading = &defRequested;
  } else if (pgn == FFC3 && sa == UDA_SA && length >= 4) {
    reading = &defEstimated;
  }
  if (!reading) return;
  if (reading != &outletNox) {
    uint32_t raw = uint32_t(data[0]) | (uint32_t(data[1]) << 8) |
                   (uint32_t(data[2]) << 16) | (uint32_t(data[3]) << 24);
    reading->valid = raw <= MAX_DEF_RATE_RAW;
    if (reading->valid) reading->value = raw / 6000.0f; // 0.01 mL/h -> mL/min.
  }
  reading->lastMs = millis();
  if (reading == &defEstimated && reading->valid && reading->value > 0 &&
      (!lastDefEstimateCountMs || reading->lastMs - lastDefEstimateCountMs >= 100)) {
    // FFC3 reports the UDA's estimated average for the preceding 200 ms.
    // One fresh frame contributes one 200 ms window; missing frames undercount.
    trip.defEstimatedLiters += double(reading->value) / 300000.0;
    tripDirty = true;
    lastDefEstimateCountMs = reading->lastMs;
  }
}

static uint32_t j1939Pgn(uint32_t id) {
  uint32_t pgn = (id >> 8) & 0x3FFFF;
  if (((id >> 16) & 0xFF) < 0xF0) pgn &= 0x3FF00;
  return pgn;
}

static bool diagnosticPgn(uint32_t pgn) {
  return pgn == DM1 || pgn == DM2 || pgn == DM6 || pgn == DM23 || pgn == DM28;
}

static int findDiagNode(uint8_t sa, bool create) {
  for (uint8_t i = 0; i < diagNodeCount; ++i)
    if (diagNodes[i].sa == sa) return i;
  if (!create || sa == OUR_SA || sa == 0xFF || diagNodeCount >= MAX_DIAG_NODES) return -1;
  uint8_t index = diagNodeCount++;
  diagNodes[index].sa = sa;
  diagDirty = true;
  Serial.printf("DTC source discovered: %02X\n", sa);
  return index;
}

static void storeDiagPayload(uint8_t sa, uint32_t pgn, const uint8_t *data, uint16_t length) {
  if (!diagnosticPgn(pgn) || length < 6) return;
  int nodeIndex = findDiagNode(sa, true);
  if (nodeIndex < 0) return;
  DiagNode &node = diagNodes[nodeIndex];
  node.lastSeenMs = millis();
  DiagBucket &bucket = node.buckets[diagViewIndex(diagViewForPgn(pgn))];
  bucket.count = 0;
  bucket.truncated = false;
  for (uint16_t at = 2; at + 3 < length; at += 4) {
    const uint8_t *raw = data + at;
    if ((raw[0] == 0 && raw[1] == 0 && raw[2] == 0 && raw[3] == 0) ||
        (raw[0] == 0xFF && raw[1] == 0xFF && raw[2] == 0xFF && raw[3] == 0xFF)) continue;
    if (bucket.count == MAX_DIAG_DTC) { bucket.truncated = true; continue; }
    DiagDtc &dtc = bucket.codes[bucket.count++];
    dtc.spn = raw[0] | (uint32_t(raw[1]) << 8) | (uint32_t(raw[2] >> 5) << 16);
    dtc.fmi = raw[2] & 0x1F;
    dtc.occurrence = raw[3] & 0x7F;
    dtc.conversion = raw[3] >> 7;
    memcpy(dtc.raw, raw, 4);
  }
  bucket.known = true;
  bucket.waiting = false;
  bucket.timeout = false;
  bucket.lastMs = millis();
  if (diagQuery.active && diagQuery.sa == sa && diagQuery.pgn == pgn)
    diagQuery.active = false;
  if (selectedDiagNode == nodeIndex && diagViewPgn(diagView) == pgn) diagDirty = true;
  Serial.printf("DTC response source=%02X pgn=%04lX count=%u bytes=%u%s\n", sa,
                (unsigned long)pgn, bucket.count, length, bucket.truncated ? " truncated" : "");
}

static bool sendDiagTpControl(uint8_t destination, uint8_t control, uint8_t byte1,
                              uint8_t byte2, uint8_t byte3, uint32_t targetPgn) {
  if (!activeRequests || sourceConflict || canState != TWAI_STATE_RUNNING) return false;
  twai_message_t message = {};
  message.identifier = 0x1CEC0000 | (uint32_t(destination) << 8) | OUR_SA;
  message.extd = 1;
  message.data_length_code = 8;
  message.data[0] = control;
  message.data[1] = byte1;
  message.data[2] = byte2;
  message.data[3] = byte3;
  message.data[4] = 0xFF;
  message.data[5] = targetPgn & 0xFF;
  message.data[6] = (targetPgn >> 8) & 0xFF;
  message.data[7] = (targetPgn >> 16) & 0xFF;
  return twai_transmit(&message, pdMS_TO_TICKS(5)) == ESP_OK;
}

static DiagTpSession *findTpSession(uint8_t sa, uint8_t destination) {
  for (DiagTpSession &session : diagTp)
    if (session.active && session.sa == sa && session.destination == destination) return &session;
  return nullptr;
}

static DiagTpSession *newTpSession(uint8_t sa, uint8_t destination) {
  DiagTpSession *existing = findTpSession(sa, destination);
  if (existing) return existing;
  for (DiagTpSession &session : diagTp)
    if (!session.active) return &session;
  return nullptr;
}

static void handleDiagFrame(uint32_t pgn, uint8_t sa, uint8_t destination,
                            const twai_message_t &message) {
  const uint8_t *data = message.data;
  uint8_t length = message.data_length_code;
  if (diagnosticPgn(pgn)) {
    storeDiagPayload(sa, pgn, data, length);
    return;
  }
  if (pgn == 0xE800 && sa != OUR_SA && length == 8) {
    uint32_t target = data[5] | (uint32_t(data[6]) << 8) | (uint32_t(data[7]) << 16);
    int index = findDiagNode(sa, false);
    if (index >= 0 && diagQuery.active && diagQuery.sa == sa &&
        diagQuery.pgn == target && data[0] != 0) {
      DiagBucket &bucket = diagNodes[index].buckets[diagViewIndex(diagViewForPgn(target))];
      bucket.waiting = false;
      bucket.timeout = true;
      diagQuery.active = false;
      diagDirty = true;
      Serial.printf("DTC request NACK source=%02X pgn=%04lX code=%u\n", sa,
                    (unsigned long)target, data[0]);
    }
    return;
  }
  if (pgn == 0xEC00 && length == 8) {
    uint8_t control = data[0];
    uint32_t target = data[5] | (uint32_t(data[6]) << 8) | (uint32_t(data[7]) << 16);
    if (!diagnosticPgn(target)) return;
    if (control == 0xFF) {
      DiagTpSession *session = findTpSession(sa, destination);
      if (session && session->targetPgn == target) session->active = false;
      if (diagQuery.active && diagQuery.sa == sa && diagQuery.pgn == target) {
        int index = findDiagNode(sa, false);
        if (index >= 0) {
          DiagBucket &bucket = diagNodes[index].buckets[diagViewIndex(diagViewForPgn(target))];
          bucket.timeout = true;
          bucket.waiting = false;
        }
        diagQuery.active = false;
        diagDirty = true;
      }
      return;
    }
    if (control != 0x10 && control != 0x20) return;
    bool requested = diagQuery.active && diagQuery.sa == sa && diagQuery.pgn == target;
    if (control == 0x10 && (!requested || destination != OUR_SA)) return;
    if (control == 0x20 && (destination != 0xFF || target != DM1)) return;
    uint16_t size = data[1] | (uint16_t(data[2]) << 8);
    uint8_t packets = data[3];
    if (size < 6 || size > MAX_TP_BYTES || packets != (size + 6) / 7) return;
    DiagTpSession *session = newTpSession(sa, destination);
    if (!session) return;
    session->sa = sa;
    session->destination = destination;
    session->targetPgn = target;
    session->size = size;
    session->packetCount = packets;
    session->nextPacket = 1;
    session->windowEnd = min(int(TP_CTS_WINDOW), int(packets));
    session->connectionMode = control == 0x10;
    session->lastMs = millis();
    session->active = true;
    if (session->connectionMode && !sendDiagTpControl(sa, 0x11, session->windowEnd,
                                                       1, 0xFF, target)) {
      session->active = false;
      Serial.println("DTC TP CTS failed");
    }
    return;
  }
  if (pgn != 0xEB00 || length != 8) return;
  DiagTpSession *session = findTpSession(sa, destination);
  if (!session) return;
  uint8_t sequence = data[0];
  if (sequence != session->nextPacket) {
    session->active = false;
    Serial.printf("DTC TP sequence error source=%02X got=%u expected=%u\n",
                  sa, sequence, session->nextPacket);
    return;
  }
  uint16_t offset = (uint16_t(sequence) - 1) * 7;
  uint8_t copyLength = min(7, int(session->size - offset));
  memcpy(session->data + offset, data + 1, copyLength);
  session->lastMs = millis();
  ++session->nextPacket;
  if (sequence == session->packetCount) {
    if (session->connectionMode &&
        !sendDiagTpControl(sa, 0x13, session->size & 0xFF, session->size >> 8,
                           session->packetCount, session->targetPgn))
      Serial.println("DTC TP EOM ACK failed");
    storeDiagPayload(sa, session->targetPgn, session->data, session->size);
    session->active = false;
  } else if (session->connectionMode && sequence == session->windowEnd) {
    uint8_t remaining = session->packetCount - sequence;
    uint8_t window = min(int(TP_CTS_WINDOW), int(remaining));
    session->windowEnd = sequence + window;
    if (!sendDiagTpControl(sa, 0x11, window, sequence + 1, 0xFF, session->targetPgn)) {
      session->active = false;
      Serial.println("DTC TP next CTS failed");
    }
  }
}

static void queueDiagRequest(uint8_t sa, uint32_t pgn) {
  int index = findDiagNode(sa, true);
  if (index < 0 || !diagnosticPgn(pgn)) return;
  if (diagPending.queued && (diagPending.sa != sa || diagPending.pgn != pgn)) {
    int oldIndex = findDiagNode(diagPending.sa, false);
    if (oldIndex >= 0)
      diagNodes[oldIndex].buckets[diagViewIndex(diagViewForPgn(diagPending.pgn))].waiting =
          diagQuery.active && diagQuery.sa == diagPending.sa && diagQuery.pgn == diagPending.pgn;
  }
  diagPending = {pgn, sa, true};
  DiagBucket &bucket = diagNodes[index].buckets[diagViewIndex(diagViewForPgn(pgn))];
  bucket.known = false;
  bucket.count = 0;
  bucket.truncated = false;
  bucket.waiting = true;
  bucket.timeout = false;
  diagDirty = true;
  Serial.printf("DTC read queued source=%02X pgn=%04lX\n", sa, (unsigned long)pgn);
}

static void serviceDiagTimeouts(uint32_t now) {
  for (DiagTpSession &session : diagTp)
    if (session.active && now - session.lastMs > 2000) session.active = false;
  if (diagQuery.active && now - diagQuery.sentMs > 5000) {
    int index = findDiagNode(diagQuery.sa, false);
    if (index >= 0) {
      DiagBucket &bucket = diagNodes[index].buckets[diagViewIndex(diagViewForPgn(diagQuery.pgn))];
      bucket.waiting = false;
      bucket.timeout = true;
    }
    diagQuery.active = false;
    diagDirty = true;
    Serial.println("DTC read timed out");
  }
}

static uint32_t clearStepPgn() {
  if (clearJob.kind == ClearKind::OneActive || clearJob.kind == ClearKind::OnePrevious)
    return DM22;
  if (clearJob.kind == ClearKind::ActiveCategory) return DM11;
  if (clearJob.kind == ClearKind::HistoryCategory) return DM3;
  return clearJob.step == 0 ? DM11 : DM3;
}

static void invalidateClearedDtcViews() {
  int index = findDiagNode(clearJob.sa, false);
  if (index < 0) return;
  for (uint8_t view = 0; view < NETWORK_DIAG_VIEWS; ++view) {
    DiagBucket &bucket = diagNodes[index].buckets[view];
    bucket.known = false;
    bucket.count = 0;
    bucket.waiting = false;
    bucket.timeout = false;
  }
  diagDirty = true;
}

static void clearStepAcknowledged() {
  uint32_t acknowledgedPgn = clearStepPgn();
  invalidateClearedDtcViews();
  if (clearJob.kind == ClearKind::AllCategories && clearJob.step == 0) {
    clearJob.step = 1;
    clearJob.phase = ClearPhase::ReadyToSend;
  } else {
    clearJob.phase = ClearPhase::Complete;
  }
  clearJob.phaseMs = millis();
  pageNeedsRedraw = true;
  Serial.printf("DTC clear ACK source=%02X pgn=%04lX step=%u\n", clearJob.sa,
                (unsigned long)acknowledgedPgn, clearJob.step);
}

static bool handleClearFrame(uint32_t pgn, uint8_t sa, uint8_t destination,
                             const twai_message_t &message) {
  if (clearJob.phase != ClearPhase::WaitingAck || sa != clearJob.sa ||
      (destination != OUR_SA && destination != 0xFF) ||
      message.data_length_code != 8) return false;
  const uint8_t *data = message.data;
  uint32_t target = clearStepPgn();
  if (pgn == 0xE800) {
    uint32_t ackTarget = data[5] | (uint32_t(data[6]) << 8) |
                         (uint32_t(data[7]) << 16);
    if (ackTarget != target) return false;
    if (target == DM22 && data[0] == 0) return true; // DM22 needs its own DTC ACK.
    if (data[0] == 0) clearStepAcknowledged();
    else {
      clearJob.ackCode = data[0];
      clearJob.phase = clearJob.kind == ClearKind::AllCategories && clearJob.step == 1 ?
                       ClearPhase::Partial : ClearPhase::Rejected;
      pageNeedsRedraw = true;
      Serial.printf("DTC clear NACK source=%02X pgn=%04lX code=%u\n", sa,
                    (unsigned long)target, data[0]);
    }
    return true;
  }
  if (pgn != DM22 || target != DM22) return false;
  uint32_t spn = data[5] | (uint32_t(data[6]) << 8) |
                 (uint32_t(data[7] >> 5) << 16);
  uint8_t fmi = data[7] & 0x1F;
  if (spn != clearJob.spn || fmi != clearJob.fmi) return false;
  bool active = clearJob.kind == ClearKind::OneActive;
  uint8_t positive = active ? 0x12 : 0x02;
  uint8_t negative = active ? 0x13 : 0x03;
  if (data[0] == positive) clearStepAcknowledged();
  else if (data[0] == negative) {
    clearJob.ackCode = data[1];
    clearJob.phase = ClearPhase::Rejected;
    pageNeedsRedraw = true;
    Serial.printf("DM22 negative source=%02X SPN=%lu FMI=%u code=%u\n", sa,
                  (unsigned long)spn, fmi, data[1]);
  }
  return true;
}

static void receiveCan() {
  twai_message_t msg;
  int count = 0;
  while (count++ < 120 && twai_receive(&msg, 0) == ESP_OK) {
    if (!msg.extd) continue;
    uint8_t sa = msg.identifier & 0xFF;
    uint32_t pgn = j1939Pgn(msg.identifier);
    uint8_t destination = ((msg.identifier >> 16) & 0xFF) < 0xF0 ?
                          (msg.identifier >> 8) & 0xFF : 0xFF;
    if (sa == OUR_SA && !activeRequests) sourceConflict = true;
    if (!handleClearFrame(pgn, sa, destination, msg))
      handleDiagFrame(pgn, sa, destination, msg);
    decodeAftertreatmentFrame(pgn, sa, msg);
    if (sa != ECM_SA) continue;
    if (pgn == FEF5 && msg.data_length_code >= 6) lastAmbientRxMs = millis();
    else if (pgn == FEF6 && msg.data_length_code >= 3) {
      lastIntakeConditionsRxMs = millis();
      ++intakeConditionsRxCount;
    } else if (pgn == FEF7 && msg.data_length_code >= 6) lastElectricalRxMs = millis();
    if (pgn == F004) {
      ecmSeen = true;
      lastEcmMs = millis();
      if (currentPage == Page::TripEconomy && msg.data_length_code >= 3) {
        // EEC1 SPNs 512/513 are percent of reference torque, offset -125%.
        if (msg.data[1] <= 250) {
          driverTorqueCommand.value = static_cast<float>(msg.data[1]) - 125.0f;
          driverTorqueCommand.lastMs = lastEcmMs;
        }
        if (msg.data[2] <= 250) {
          actualTorque.value = static_cast<float>(msg.data[2]) - 125.0f;
          actualTorque.lastMs = lastEcmMs;
        }
      }
      if (msg.data_length_code >= 5) {
        uint16_t rawRpm = msg.data[3] | (uint16_t(msg.data[4]) << 8);
        if (rawRpm < 0xFA00) {
          engineRpm = rawRpm * 0.125f;
          lastEngineRpmMs = millis();
        }
      }
    }
    decodeSelectedEngineFrame(pgn, msg);
    if (pgn == FEF1 && msg.data_length_code >= 3) {
      uint16_t rawSpeed = msg.data[1] | (msg.data[2] << 8);
      if (rawSpeed < 0xFB00) {
        speedKmH = rawSpeed / 256.0f;
        lastSpeedMs = millis();
      }
    }
    if (pgn != FEF2 || msg.data_length_code < 6) continue;
    uint16_t rawRate = msg.data[0] | (msg.data[1] << 8);
    uint16_t rawInstant = msg.data[2] | (msg.data[3] << 8);
    uint16_t rawAverage = msg.data[4] | (msg.data[5] << 8);
    if (rawRate >= 0xFB00) continue;
    fuelLph = rawRate * 0.05f;
    instantValid = rawInstant < 0xFB00;
    averageValid = rawAverage < 0xFB00;
    if (instantValid) instantKmL = rawInstant / 512.0f;
    if (averageValid) averageKmL = rawAverage / 512.0f;
    lastFuelMs = millis();
  }
}

static bool requestPgnTo(uint32_t pgn, uint8_t destination) {
  if (!activeRequests || sourceConflict || canState != TWAI_STATE_RUNNING ||
      !ecmSeen || millis() - lastEcmMs > 3000) return false;
  twai_message_t msg = {};
  msg.identifier = 0x18EA0000 | (uint32_t(destination) << 8) | OUR_SA;
  msg.extd = 1;
  msg.data_length_code = 3;
  msg.data[0] = pgn & 0xFF;
  msg.data[1] = (pgn >> 8) & 0xFF;
  msg.data[2] = (pgn >> 16) & 0xFF;
  if (twai_transmit(&msg, pdMS_TO_TICKS(5)) != ESP_OK) {
    Serial.println("J1939 request failed");
    return false;
  }
  return true;
}

static bool requestPgn(uint32_t pgn) { return requestPgnTo(pgn, ECM_SA); }

static void serviceClearJob(uint32_t now) {
  if (clearJob.phase == ClearPhase::WaitingAck) {
    if (now - clearJob.phaseMs > 5000) {
      clearJob.phase = clearJob.kind == ClearKind::AllCategories && clearJob.step == 1 ?
                       ClearPhase::Partial : ClearPhase::TimedOut;
      pageNeedsRedraw = true;
      Serial.printf("DTC clear ACK timeout source=%02X pgn=%04lX\n", clearJob.sa,
                    (unsigned long)clearStepPgn());
    }
    return;
  }
  if (clearJob.phase != ClearPhase::ReadyToSend) return;
  // Clear traffic never overlaps an outstanding diagnostic read or TP session.
  if (diagQuery.active) {
    if (now - clearJob.phaseMs <= 6000) return;
    clearJob.phase = clearJob.kind == ClearKind::AllCategories && clearJob.step == 1 ?
                     ClearPhase::Partial : ClearPhase::SendFailed;
    pageNeedsRedraw = true;
    return;
  }
  bool freshEcm = ecmSeen && now - lastEcmMs <= 1500;
  bool stationary = lastSpeedMs && now - lastSpeedMs <= 1500 && speedKmH < 0.5f;
  bool engineOff = lastEngineRpmMs && now - lastEngineRpmMs <= 1500 && engineRpm < 0.5f;
  if (freshEcm && activeRequests && canState == TWAI_STATE_RUNNING && !engineOff &&
      now - lastClearRpmRequestMs >= 1000) {
    lastClearRpmRequestMs = now;
    requestPgnTo(F004, ECM_SA);
  }
  if (!activeRequests || sourceConflict || canState != TWAI_STATE_RUNNING ||
      !freshEcm || !stationary || !engineOff) {
    if (now - clearJob.phaseMs <= 6000) return;
    clearJob.phase = clearJob.kind == ClearKind::AllCategories && clearJob.step == 1 ?
                     ClearPhase::Partial : ClearPhase::SendFailed;
    pageNeedsRedraw = true;
    Serial.println("DTC clear NOT sent: CAN, ECM, speed, or RPM gate");
    return;
  }
  uint32_t target = clearStepPgn();
  bool sent = false;
  if (target == DM22) {
    twai_message_t msg = {};
    msg.identifier = 0x18C30000 | (uint32_t(clearJob.sa) << 8) | OUR_SA;
    msg.extd = 1;
    msg.data_length_code = 8;
    msg.data[0] = clearJob.kind == ClearKind::OneActive ? 0x11 : 0x01;
    for (uint8_t i = 1; i <= 4; ++i) msg.data[i] = 0xFF;
    msg.data[5] = clearJob.spn & 0xFF;
    msg.data[6] = (clearJob.spn >> 8) & 0xFF;
    msg.data[7] = ((clearJob.spn >> 16) & 0x07) << 5 | (clearJob.fmi & 0x1F);
    sent = twai_transmit(&msg, pdMS_TO_TICKS(5)) == ESP_OK;
  } else {
    sent = requestPgnTo(target, clearJob.sa);
  }
  if (!sent) {
    clearJob.phase = clearJob.kind == ClearKind::AllCategories && clearJob.step == 1 ?
                     ClearPhase::Partial : ClearPhase::SendFailed;
    Serial.printf("DTC clear transmit failed source=%02X pgn=%04lX\n", clearJob.sa,
                  (unsigned long)target);
  } else {
    clearJob.phase = ClearPhase::WaitingAck;
    Serial.printf("DTC clear sent source=%02X pgn=%04lX step=%u\n", clearJob.sa,
                  (unsigned long)target, clearJob.step);
  }
  clearJob.phaseMs = now;
  pageNeedsRedraw = true;
}

static void serviceDiagRequest(uint32_t now) {
  if (currentPage != Page::Diagnostics || !diagPending.queued || diagQuery.active ||
      clearJob.phase == ClearPhase::ReadyToSend ||
      clearJob.phase == ClearPhase::WaitingAck || !activeRequests ||
      canState != TWAI_STATE_RUNNING || sourceConflict) return;
  if (diagPending.sa == ECM_SA && (!ecmSeen || now - lastEcmMs > 3000)) return;
  if (!requestPgnTo(diagPending.pgn, diagPending.sa)) return;
  diagQuery = {diagPending.pgn, now, diagPending.sa, true};
  diagPending.queued = false;
  Serial.printf("DTC request sent source=%02X pgn=%04lX\n", diagQuery.sa,
                (unsigned long)diagQuery.pgn);
}

static void beginDiagSweep(uint8_t sa) {
  diagSweepSa = sa;
  diagSweepNext = 0;
  diagSweepActive = true;
  lastDiagSweepStepMs = millis() - DIAG_SWEEP_GAP_MS;
  diagDirty = true;
  Serial.printf("DTC five-category sweep started source=%02X\n", sa);
}

static void hashSavedByte(uint32_t &hash, uint8_t value) {
  hash = (hash ^ value) * 16777619UL;
}

static void storeSavedScan(uint8_t sa) {
  int nodeIndex = findDiagNode(sa, false);
  if (nodeIndex < 0) return;
  DiagNode &node = diagNodes[nodeIndex];
  for (uint8_t view = 0; view < NETWORK_DIAG_VIEWS; ++view)
    if (!node.buckets[view].known || node.buckets[view].timeout) return;
  uint32_t signature = 2166136261UL;
  hashSavedByte(signature, sa);
  for (uint8_t view = 0; view < NETWORK_DIAG_VIEWS; ++view) {
    const DiagBucket &bucket = node.buckets[view];
    hashSavedByte(signature, view);
    hashSavedByte(signature, bucket.count);
    for (uint8_t i = 0; i < bucket.count; ++i) {
      const DiagDtc &dtc = bucket.codes[i];
      for (uint8_t shift = 0; shift < 3; ++shift)
        hashSavedByte(signature, (dtc.spn >> (8 * shift)) & 0xFF);
      hashSavedByte(signature, dtc.fmi);
      hashSavedByte(signature, dtc.conversion);
      if (dtc.conversion != 0)
        for (uint8_t b = 0; b < 4; ++b) hashSavedByte(signature, dtc.raw[b]);
    }
  }
  for (uint8_t i = 0; i < savedHistory.count; ++i) {
    uint8_t slot = (savedHistory.nextSlot + MAX_SAVED_SCANS - 1 - i) % MAX_SAVED_SCANS;
    const SavedScan &previous = savedHistory.scans[slot];
    if (previous.sa == sa) {
      if (previous.signature == signature) return;
      break;
    }
  }
  SavedScan &scan = savedHistory.scans[savedHistory.nextSlot];
  memset(&scan, 0, sizeof(scan));
  scan.sequence = savedHistory.nextSequence++;
  scan.signature = signature;
  scan.tripKm = static_cast<float>(trip.km);
  scan.sa = sa;
  for (uint8_t view = 0; view < NETWORK_DIAG_VIEWS; ++view) {
    const DiagBucket &bucket = node.buckets[view];
    scan.counts[view] = bucket.count;
    if (bucket.truncated) scan.truncated = 1;
    for (uint8_t i = 0; i < bucket.count; ++i) {
      if (scan.codeCount == MAX_SAVED_CODES) { scan.truncated = 1; continue; }
      const DiagDtc &dtc = bucket.codes[i];
      scan.codes[scan.codeCount++] = {dtc.spn, dtc.fmi, view, dtc.conversion, 0};
    }
  }
  savedHistory.nextSlot = (savedHistory.nextSlot + 1) % MAX_SAVED_SCANS;
  if (savedHistory.count < MAX_SAVED_SCANS) ++savedHistory.count;
  savedHistory.lastSa = sa;
  savedHistory.lastSignature = signature;
  if (historyPrefsReady &&
      historyPrefs.putBytes("scans", &savedHistory, sizeof(savedHistory)) !=
          sizeof(savedHistory)) Serial.println("Saved DTC scan write failed");
  diagDirty = true;
  Serial.printf("Saved DTC scan #%lu source=%02X codes=%u\n",
                (unsigned long)scan.sequence, sa, scan.codeCount);
}

static void serviceDiagSweep(uint32_t now) {
  if (currentPage != Page::Diagnostics) {
    diagSweepActive = false;
    return;
  }
  if (!diagSweepActive) return;
  if (diagQuery.active || diagPending.queued ||
      now - lastDiagSweepStepMs < DIAG_SWEEP_GAP_MS) return;
  if (diagSweepNext == NETWORK_DIAG_VIEWS) {
    diagSweepActive = false;
    storeSavedScan(diagSweepSa);
    diagDirty = true;
    Serial.printf("DTC five-category sweep complete source=%02X\n", diagSweepSa);
    return;
  }
  queueDiagRequest(diagSweepSa, diagViewPgn(static_cast<DiagView>(diagSweepNext++)));
  lastDiagSweepStepMs = now;
}

static bool engineReadingOld(EngineParam param, uint32_t now, uint32_t ageMs) {
  const EngineReading &reading = engineReadings[static_cast<uint8_t>(param)];
  return !reading.lastMs || now - reading.lastMs > ageMs;
}

static bool engineNeedsRequests(uint32_t now) {
  if (currentPage != Page::Engine) return false;
  return (engineParamSelected(EngineParam::CoolantTemp) && engineReadingOld(EngineParam::CoolantTemp, now, 1500)) ||
         (engineParamSelected(EngineParam::OilTemp) && engineReadingOld(EngineParam::OilTemp, now, 1500)) ||
         (engineParamSelected(EngineParam::OilPressure) && engineReadingOld(EngineParam::OilPressure, now, 800)) ||
         (engineParamSelected(EngineParam::RailActual) && engineReadingOld(EngineParam::RailActual, now, 150)) ||
         (engineParamSelected(EngineParam::RailCommanded) && engineReadingOld(EngineParam::RailCommanded, now, 150)) ||
         (engineParamSelected(EngineParam::IntakeAirTemp) &&
          (!lastAmbientRxMs || now - lastAmbientRxMs > 2500)) ||
         engineParamSelected(EngineParam::BoostPressure) ||
         (engineParamSelected(EngineParam::ChargeAirTemp) &&
          (!lastIntakeConditionsRxMs || now - lastIntakeConditionsRxMs > 2500)) ||
         (engineParamSelected(EngineParam::BatteryVoltage) &&
          (!lastElectricalRxMs || now - lastElectricalRxMs > 2500));
}

static void pollEngineRequests(uint32_t now) {
  if (currentPage != Page::Engine || !activeRequests || !ecmSeen || now - lastEcmMs > 3000) return;
  bool needTemp = (engineParamSelected(EngineParam::CoolantTemp) && engineReadingOld(EngineParam::CoolantTemp, now, 1500)) ||
                  (engineParamSelected(EngineParam::OilTemp) && engineReadingOld(EngineParam::OilTemp, now, 1500));
  if (needTemp && now - lastEngineTempRequestMs >= ENGINE_SLOW_REQUEST_MS) {
    lastEngineTempRequestMs = now;
    if (requestPgn(FEEE)) ++engineRequestCount;
  }
  if (engineParamSelected(EngineParam::OilPressure) &&
      engineReadingOld(EngineParam::OilPressure, now, 800) &&
      now - lastOilPressureRequestMs >= ENGINE_SLOW_REQUEST_MS) {
    lastOilPressureRequestMs = now;
    if (requestPgn(FEEF)) ++engineRequestCount;
  }
  if (engineParamSelected(EngineParam::RailActual) &&
      engineReadingOld(EngineParam::RailActual, now, 150) &&
      now - lastRailActualRequestMs >= ENGINE_FAST_REQUEST_MS) {
    lastRailActualRequestMs = now;
    if (requestPgn(FEDB)) ++engineRequestCount;
  }
  if (engineParamSelected(EngineParam::RailCommanded) &&
      engineReadingOld(EngineParam::RailCommanded, now, 150) &&
      now - lastRailCommandedRequestMs >= ENGINE_FAST_REQUEST_MS) {
    lastRailCommandedRequestMs = now;
    if (requestPgn(FCFD)) ++engineRequestCount;
  }
  // Request missing slow PGNs only for open Engine windows. Boost is the one
  // exception: request its shared FEF6 PGN every 200 ms while selected, even
  // when replies are arriving, so the gauge can refresh at up to 5 Hz.
  if (engineParamSelected(EngineParam::IntakeAirTemp) &&
      (!lastAmbientRxMs || now - lastAmbientRxMs > 2500) &&
      now - lastAmbientRequestMs >= ENGINE_SLOW_REQUEST_MS) {
    lastAmbientRequestMs = now;
    if (requestPgn(FEF5)) ++engineRequestCount;
  }
  bool boostSelected = engineParamSelected(EngineParam::BoostPressure);
  bool chargeSelected = engineParamSelected(EngineParam::ChargeAirTemp);
  if ((boostSelected || (chargeSelected &&
       (!lastIntakeConditionsRxMs || now - lastIntakeConditionsRxMs > 2500))) &&
      now - lastIntakeConditionsRequestMs >=
          (boostSelected ? ENGINE_FAST_REQUEST_MS : ENGINE_SLOW_REQUEST_MS)) {
    lastIntakeConditionsRequestMs = now;
    if (requestPgn(FEF6)) {
      ++engineRequestCount;
      ++intakeConditionsRequestCount;
    }
  }
  if (engineParamSelected(EngineParam::BatteryVoltage) &&
      (!lastElectricalRxMs || now - lastElectricalRxMs > 2500) &&
      now - lastElectricalRequestMs >= ENGINE_SLOW_REQUEST_MS) {
    lastElectricalRequestMs = now;
    if (requestPgn(FEF7)) ++engineRequestCount;
  }
}

static void saveTrip() {
  if (!tripDirty) return;
  trip.version = 2;
  uint32_t started = millis();
  Serial.printf("Trip NVS save begin ms=%lu\n", (unsigned long)started);
  size_t saved = prefs.putBytes("state", &trip, sizeof(trip));
  if (saved == sizeof(trip)) tripDirty = false;
  lastSaveMs = millis();
  Serial.printf("Trip NVS save end ms=%lu duration_ms=%lu bytes=%u\n",
                (unsigned long)lastSaveMs, (unsigned long)(lastSaveMs - started),
                (unsigned)saved);
}

static void saveEngineLayout() {
  if (!enginePrefsReady) return;
  engineLayout.version = 1;
  if (enginePrefs.putBytes("layout", &engineLayout, sizeof(engineLayout)) != sizeof(engineLayout))
    Serial.println("Engine layout save failed");
}

static void integrateTrip(uint32_t now) {
  if (!lastIntegrationMs) { lastIntegrationMs = now; return; }
  uint32_t deltaMs = now - lastIntegrationMs;
  lastIntegrationMs = now;
  if (deltaMs > 500 || !lastFuelMs || !lastSpeedMs ||
      now - lastFuelMs > STALE_MS || now - lastSpeedMs > STALE_MS) return;
  double hours = deltaMs / 3600000.0;
  trip.km += speedKmH * hours;
  trip.liters += fuelLph * hours;
  tripDirty = true;
}

static bool inside(const TouchPoint &point, int x, int y, int w, int h) {
  return point.x >= x && point.x < x + w && point.y >= y && point.y < y + h;
}

static void appendWifiCharacter(char key) {
  char *input = wifiEnteringSsid ? wifiSelectedSsid : wifiPassword;
  size_t capacity = wifiEnteringSsid ? sizeof(wifiSelectedSsid) : sizeof(wifiPassword);
  size_t length = strlen(input);
  if (length >= capacity - 1) {
    snprintf(wifiInputError, sizeof(wifiInputError), "MAXIMUM %u CHARACTERS",
             static_cast<unsigned>(capacity - 1));
    return;
  }
  input[length] = key;
  input[length + 1] = '\0';
  wifiInputError[0] = '\0';
}

static void openPage(Page page) {
  if (page == currentPage) return;
  Page previousPage = currentPage;
  if (previousPage == Page::Diagnostics && page != Page::Diagnostics) {
    diagSweepActive = false;
    diagPending.queued = false;
  }
  currentPage = page;
  pageNeedsRedraw = true;
  ignoreTouchUntilRelease = true;
  resetHoldMs = 0;
  resetLatched = false;
  defResetHoldMs = 0;
  defResetLatched = false;
  clearHoldMs = 0;
  clearHoldLatched = false;
  otaInstallHoldMs = 0;
  wifiKeyHeld = false;
  if (page == Page::Diagnostics) {
    if (previousPage != Page::DiagnosticsHistoryDetail) diagPage = 0;
    diagDirty = true;
  }
  Serial.printf("Open page: %s\n", pageTitle(page));
}

static void pollTouch(uint32_t now) {
  if (!touch || now - lastTouchPollMs < 40) return;
  lastTouchPollMs = now;
  TouchPoint point;
  bool touched = touch->readPoints(&point, 1, 0) > 0;
  if (touched) lastAnyTouchMs = now;
  if (backlightOff) {
    if (!touched && now - lastAnyTouchMs > 250) wakeArmed = true;
    if (touched && wakeArmed && backlight && backlight->on()) {
      backlightOff = false;
      wakeArmed = false;
      ignoreTouchUntilRelease = true;
      resetHoldMs = 0;
      resetLatched = false;
      defResetHoldMs = 0;
      defResetLatched = false;
      Serial.printf("Backlight on by touch x=%d y=%d\n", point.x, point.y);
    }
    return;
  }
  // Consume wake and navigation presses until the finger is fully released.
  if (ignoreTouchUntilRelease) {
    if (!touched && now - lastAnyTouchMs > 250) ignoreTouchUntilRelease = false;
    return;
  }
  bool dimHit = touched && inside(point, 620, 15, 160, 70);
  if (dimHit && backlight && backlight->off()) {
    backlightOff = true;
    wakeArmed = false;
    resetHoldMs = 0;
    resetLatched = false;
    defResetHoldMs = 0;
    defResetLatched = false;
    Serial.printf("Backlight off by DIM x=%d y=%d\n", point.x, point.y);
    return;
  }
  if (touched && currentPage != Page::Home && inside(point, 490, 15, 118, 70)) {
    if (currentPage == Page::Update && ota::installing()) return;
    if (currentPage == Page::DiagnosticsConfirm) {
      if (clearJob.phase == ClearPhase::Confirm) openPage(Page::DiagnosticsClear);
      else if (clearJob.phase != ClearPhase::ReadyToSend &&
               clearJob.phase != ClearPhase::WaitingAck) openPage(Page::Diagnostics);
    } else if (currentPage == Page::DiagnosticsClear ||
               currentPage == Page::DiagnosticsHistoryDetail) openPage(Page::Diagnostics);
    else if (currentPage == Page::WifiScan) {
      ota::resumeSavedWifi();
      openPage(Page::Update);
    } else if (currentPage == Page::WifiKeyboard) {
      openPage(Page::WifiScan);
    } else openPage(currentPage == Page::EnginePicker ? Page::Engine : Page::Home);
    return;
  }
  if (currentPage == Page::Home) {
    if (!touched) return;
    if (inside(point, 20, 102, 370, 82)) openPage(Page::TripEconomy);
    else if (inside(point, 410, 102, 370, 82)) openPage(Page::Engine);
    else if (inside(point, 20, 194, 370, 82)) openPage(Page::Aftertreatment);
    else if (inside(point, 410, 194, 370, 82)) openPage(Page::Diagnostics);
    else if (inside(point, 20, 286, 760, 82)) openPage(Page::Update);
    return;
  }
  if (currentPage == Page::WifiScan) {
    if (!touched) return;
    ota::Snapshot state = ota::snapshot();
    if (inside(point, 42, 338, 178, 38)) {
      wifiScanPage = 0;
      if (state.scanBusy) ota::cancelWifiScan();
      ota::startWifiScan();
      pageNeedsRedraw = true;
      ignoreTouchUntilRelease = true;
      return;
    }
    if (inside(point, 230, 338, 126, 38) && wifiScanPage > 0) {
      --wifiScanPage;
      pageNeedsRedraw = true;
      ignoreTouchUntilRelease = true;
      return;
    }
    if (inside(point, 366, 338, 126, 38) &&
        (wifiScanPage + 1) * 4 < state.networkCount) {
      ++wifiScanPage;
      pageNeedsRedraw = true;
      ignoreTouchUntilRelease = true;
      return;
    }
    if (inside(point, 502, 338, 256, 38)) {
      wifiSelectedSsid[0] = '\0';
      wifiPassword[0] = '\0';
      wifiInputError[0] = '\0';
      wifiEnteringSsid = true;
      wifiSelectedSecured = false;
      wifiKeyboardMode = 0;
      wifiCaps = false;
      wifiShowPassword = false;
      if (state.scanBusy) ota::cancelWifiScan();
      openPage(Page::WifiKeyboard);
      return;
    }
    for (uint8_t row = 0; row < 4; ++row) {
      uint8_t index = wifiScanPage * 4 + row;
      if (index >= state.networkCount ||
          !inside(point, 42, 150 + row * 46, 716, 40)) continue;
      snprintf(wifiSelectedSsid, sizeof(wifiSelectedSsid), "%s", state.networks[index].ssid);
      wifiPassword[0] = '\0';
      wifiInputError[0] = '\0';
      wifiEnteringSsid = false;
      wifiSelectedSecured = state.networks[index].secured;
      wifiKeyboardMode = 0;
      wifiCaps = false;
      wifiShowPassword = false;
      if (wifiSelectedSecured) openPage(Page::WifiKeyboard);
      else if (ota::saveWifiCredentials(wifiSelectedSsid, "")) openPage(Page::Update);
      return;
    }
    return;
  }
  if (currentPage == Page::WifiKeyboard) {
    if (!touched) {
      wifiKeyHeld = false;
      return;
    }
    if (wifiKeyHeld) return;
    wifiKeyHeld = true;
    if (inside(point, 42, 338, 125, 38)) wifiKeyboardMode = 0;
    else if (inside(point, 174, 338, 125, 38)) wifiKeyboardMode = 1;
    else if (inside(point, 306, 338, 125, 38)) wifiKeyboardMode = 2;
    else if (inside(point, 438, 338, 144, 38)) appendWifiCharacter(' ');
    else if (inside(point, 590, 338, 168, 38)) {
      if (wifiEnteringSsid) {
        if (!wifiSelectedSsid[0])
          snprintf(wifiInputError, sizeof(wifiInputError), "ENTER A NETWORK NAME");
        else {
          wifiEnteringSsid = false;
          wifiPassword[0] = '\0';
          wifiShowPassword = false;
          wifiKeyboardMode = 0;
          wifiCaps = false;
        }
      } else {
        size_t passwordLength = strlen(wifiPassword);
        if ((wifiSelectedSecured && passwordLength == 0) ||
            (passwordLength > 0 && passwordLength < 8))
          snprintf(wifiInputError, sizeof(wifiInputError), "PASSWORD NEEDS 8-63 CHARACTERS");
        else if (ota::saveWifiCredentials(wifiSelectedSsid, wifiPassword)) {
          memset(wifiPassword, 0, sizeof(wifiPassword));
          wifiShowPassword = false;
          openPage(Page::Update);
        } else snprintf(wifiInputError, sizeof(wifiInputError), "WI-FI SETTINGS COULD NOT BE SAVED");
      }
    } else if (inside(point, 42, 295, 68, 38)) wifiCaps = !wifiCaps;
    else if (inside(point, 618, 295, 68, 38)) {
      char *input = wifiEnteringSsid ? wifiSelectedSsid : wifiPassword;
      size_t length = strlen(input);
      if (length) input[length - 1] = '\0';
      wifiInputError[0] = '\0';
    } else if (inside(point, 690, 295, 68, 38)) wifiShowPassword = !wifiShowPassword;
    else {
      for (uint8_t row = 0; row < 3; ++row) {
        const char *keys = wifiKeyRow(wifiKeyboardMode, row);
        int x0 = row == 0 ? 42 : row == 1 ? 78 : 114;
        for (size_t index = 0; keys[index]; ++index) {
          if (!inside(point, x0 + static_cast<int>(index) * 72, 211 + row * 42, 68, 38))
            continue;
          char key = keys[index];
          if (wifiKeyboardMode == 0 && wifiCaps)
            key = static_cast<char>(toupper(static_cast<unsigned char>(key)));
          appendWifiCharacter(key);
          break;
        }
      }
    }
    pageNeedsRedraw = true;
    return;
  }
  if (currentPage == Page::Update) {
    ota::Snapshot state = ota::snapshot();
    if (!touched) {
      otaInstallHoldMs = 0;
      return;
    }
    if (inside(point, 40, 318, 225, 50) && !ota::busy()) {
      wifiScanPage = 0;
      wifiInputError[0] = '\0';
      ota::startWifiScan();
      openPage(Page::WifiScan);
      return;
    }
    if (inside(point, 285, 318, 225, 50) && state.configured &&
        state.phase != ota::Phase::Connecting && !ota::busy()) {
      ota::check();
      ignoreTouchUntilRelease = true;
      pageNeedsRedraw = true;
      return;
    }
    if (inside(point, 530, 318, 230, 50) &&
        state.phase == ota::Phase::Available) {
      if (!otaInstallHoldMs) otaInstallHoldMs = now;
      if (now - otaInstallHoldMs >= 2000) {
        if (tripDirty) saveTrip();
        if (ota::install()) Serial.println("OTA install confirmed by hold");
        otaInstallHoldMs = 0;
        ignoreTouchUntilRelease = true;
        pageNeedsRedraw = true;
      }
      return;
    }
    otaInstallHoldMs = 0;
    return;
  }
  if (currentPage == Page::EnginePicker) {
    if (!touched) return;
    for (uint8_t index = 0; index < ENGINE_PARAM_COUNT; ++index) {
      int x = 20 + (index % 3) * 260;
      int y = 104 + (index / 3) * 66;
      if (inside(point, x, y, 240, 58)) {
        uint8_t param = index + 1;
        if (editingWindow < engineLayout.count) {
          engineLayout.params[editingWindow] = param;
          saveEngineLayout();
          Serial.printf("Engine window %u: %s\n", editingWindow + 1, PARAMS[param].label);
        }
        openPage(Page::Engine);
        return;
      }
    }
    return;
  }
  if (currentPage == Page::Engine) {
    if (!touched) return;
    if (inside(point, 460, 103, 145, 48)) {
      if (engineLayout.count < MAX_ENGINE_WINDOWS) {
        engineLayout.params[engineLayout.count++] = 0;
        saveEngineLayout();
        pageNeedsRedraw = true;
        ignoreTouchUntilRelease = true;
        Serial.printf("Engine windows: %u\n", engineLayout.count);
      }
      return;
    }
    if (inside(point, 615, 103, 165, 48)) {
      if (engineLayout.count > 0) {
        engineLayout.params[--engineLayout.count] = 0;
        saveEngineLayout();
        pageNeedsRedraw = true;
        ignoreTouchUntilRelease = true;
        Serial.printf("Engine windows: %u\n", engineLayout.count);
      }
      return;
    }
    for (uint8_t index = 0; index < engineLayout.count; ++index) {
      WindowRect r = engineWindowRect(index);
      if (inside(point, r.x, r.y, r.w, r.h)) {
        editingWindow = index;
        openPage(Page::EnginePicker);
        return;
      }
    }
    return;
  }
  if (currentPage == Page::DiagnosticsClear) {
    if (!touched) return;
    ClearKind kind = ClearKind::None;
    if (inside(point, 20, 165, 370, 96) && clearSelection.valid)
      kind = clearSelection.view == DiagView::Active ?
             ClearKind::OneActive : ClearKind::OnePrevious;
    else if (inside(point, 410, 165, 370, 96)) kind = ClearKind::ActiveCategory;
    else if (inside(point, 20, 273, 370, 96)) kind = ClearKind::HistoryCategory;
    else if (inside(point, 410, 273, 370, 96)) kind = ClearKind::AllCategories;
    if (kind != ClearKind::None) {
      clearJob = {clearSelection.spn, now, diagNodes[selectedDiagNode].sa,
                  clearSelection.fmi, 0, 0, kind, ClearPhase::Confirm};
      openPage(Page::DiagnosticsConfirm);
    }
    return;
  }
  if (currentPage == Page::DiagnosticsConfirm) {
    if (clearJob.phase != ClearPhase::Confirm) return;
    if (touched && inside(point, 20, 311, 370, 63)) {
      openPage(Page::DiagnosticsClear);
      return;
    }
    bool holdHit = touched && inside(point, 410, 311, 370, 63);
    if (!holdHit) {
      clearHoldMs = 0;
      clearHoldLatched = false;
      return;
    }
    if (!clearHoldMs) clearHoldMs = now;
    if (!clearHoldLatched && now - clearHoldMs >= 1500) {
      clearHoldLatched = true;
      clearJob.phase = ClearPhase::ReadyToSend;
      clearJob.phaseMs = now;
      ignoreTouchUntilRelease = true;
      pageNeedsRedraw = true;
      Serial.printf("DTC clear confirmed source=%02X kind=%u\n", clearJob.sa,
                    static_cast<unsigned>(clearJob.kind));
    }
    return;
  }
  if (currentPage == Page::DiagnosticsHistoryDetail) {
    if (!touched) return;
    const SavedScan *scan = savedScanAt(selectedHistoryOrdinal);
    if (!scan) return;
    if (inside(point, 620, 160, 70, 40)) {
      if (historyCodePage) --historyCodePage;
      pageNeedsRedraw = true;
      ignoreTouchUntilRelease = true;
    } else if (inside(point, 710, 160, 70, 40)) {
      if ((historyCodePage + 1) * DIAG_ROWS_PER_PAGE < scan->codeCount)
        ++historyCodePage;
      pageNeedsRedraw = true;
      ignoreTouchUntilRelease = true;
    }
    return;
  }
  if (currentPage == Page::Diagnostics) {
    if (!touched) return;
    for (uint8_t index = 0; index < 5; ++index) {
      if (inside(point, 20 + index * 153, 104, 148, 48)) {
        diagView = DIAG_TABS[index];
        diagPage = 0;
        pageNeedsRedraw = true;
        ignoreTouchUntilRelease = true;
        return;
      }
    }
    if (inside(point, 20, 158, 130, 44)) {
      selectedDiagNode = (selectedDiagNode + 1) % diagNodeCount;
      diagPage = 0;
      diagDirty = true;
      ignoreTouchUntilRelease = true;
      diagSweepActive = false;
      diagPending.queued = false;
    } else if (inside(point, 290, 158, 43, 44)) {
      if (diagPage) --diagPage;
      diagDirty = true;
      ignoreTouchUntilRelease = true;
    } else if (inside(point, 340, 158, 43, 44)) {
      uint8_t count = diagView == DiagView::SavedHistory ? savedScanCountForSelected() :
                      diagNodes[selectedDiagNode].buckets[diagViewIndex(diagView)].count;
      if ((diagPage + 1) * DIAG_ROWS_PER_PAGE < count) ++diagPage;
      diagDirty = true;
      ignoreTouchUntilRelease = true;
    } else if (inside(point, 390, 158, 255, 44)) {
      diagPage = 0;
      if (diagView == DiagView::Active || diagView == DiagView::SavedHistory)
        beginDiagSweep(diagNodes[selectedDiagNode].sa);
      else
        queueDiagRequest(diagNodes[selectedDiagNode].sa, diagViewPgn(diagView));
      ignoreTouchUntilRelease = true;
    } else if (inside(point, 653, 158, 127, 44)) {
      clearSelection = {};
      openPage(Page::DiagnosticsClear);
    } else if (point.x >= 20 && point.x < 780 && point.y >= 211 && point.y < 379) {
      uint8_t row = (point.y - 211) / 42;
      uint8_t index = diagPage * DIAG_ROWS_PER_PAGE + row;
      if (diagView == DiagView::SavedHistory) {
        if (row < DIAG_ROWS_PER_PAGE &&
            point.y < 211 + row * 42 + 39 && savedScanAt(index)) {
          selectedHistoryOrdinal = index;
          historyCodePage = 0;
          openPage(Page::DiagnosticsHistoryDetail);
        }
        return;
      }
      DiagBucket &bucket = diagNodes[selectedDiagNode].buckets[diagViewIndex(diagView)];
      if (row < DIAG_ROWS_PER_PAGE && index < bucket.count &&
          point.y < 211 + row * 42 + 39 && bucket.codes[index].conversion == 0 &&
          (diagView == DiagView::Active || diagView == DiagView::Previous ||
           diagView == DiagView::EmissionsHistory)) {
        const DiagDtc &dtc = bucket.codes[index];
        clearSelection = {dtc.spn, diagNodes[selectedDiagNode].sa, dtc.fmi,
                          diagView, true};
        openPage(Page::DiagnosticsClear);
      }
    }
    return;
  }
  if (currentPage == Page::Aftertreatment) {
    bool hit = touched && inside(point, 558, 330, 204, 34);
    if (hit) {
      lastDefResetTouchMs = now;
      if (!defResetHoldMs) {
        defResetHoldMs = now;
        Serial.printf("DEF reset button touch x=%d y=%d\n", point.x, point.y);
      }
      if (!defResetLatched && now - defResetHoldMs >= 1500) {
        trip.defEstimatedLiters = 0;
        tripDirty = true;
        saveTrip();
        defResetLatched = true;
        defResetFeedbackMs = now;
        Serial.println("DEF estimate reset by touch");
      }
    } else if (now - lastDefResetTouchMs > 150) {
      defResetHoldMs = 0;
      defResetLatched = false;
    }
    return;
  }
  if (currentPage != Page::TripEconomy) return;
  bool hit = touched && inside(point, 554, 318, 212, 45);
  if (hit) {
    lastTouchHitMs = now;
    if (!resetHoldMs) {
      resetHoldMs = now;
      Serial.printf("Reset button touch x=%d y=%d\n", point.x, point.y);
    }
    if (!resetLatched && now - resetHoldMs >= 1500) {
      trip.km = 0;
      trip.liters = 0;
      tripDirty = true;
      saveTrip();
      resetLatched = true;
      resetFeedbackMs = now;
      Serial.println("Trip reset by touch");
    }
  } else if (now - lastTouchHitMs > 150) {
    resetHoldMs = 0;
    resetLatched = false;
  }
}

void setup() {
  Serial.begin(115200);
  delay(200);
  Serial.printf("FuelDashboard v%s starting\n", APP_VERSION);
  // Touch registers a GPIO interrupt during board->begin(). Install its ISR
  // service before panel interrupts can nest on the 1 KB Arduino IPC stack.
  esp_err_t gpioIsrStatus = gpio_install_isr_service(0);
  if (gpioIsrStatus != ESP_OK && gpioIsrStatus != ESP_ERR_INVALID_STATE) {
    Serial.printf("GPIO ISR service install failed: %d\n", static_cast<int>(gpioIsrStatus));
  }
  board = new Board();
  if (!board || !board->init()) {
    Serial.println("Board init failed");
    ota::rollbackOnStartupFailure();
    return;
  }
  lcd = board->getLCD();
  if (!lcd) {
    Serial.println("LCD missing");
    ota::rollbackOnStartupFailure();
    return;
  }
  lcd->configFrameBufferNumber(1);
  if (!static_cast<BusRGB *>(lcd->getBus())->configRGB_BounceBufferSize(W * 20)) {
    Serial.println("RGB bounce buffer configuration failed");
    ota::rollbackOnStartupFailure();
    return;
  }
  Serial.println("RGB bounce buffer: 20 lines");
  if (!board->begin()) {
    Serial.println("Board begin failed");
    ota::rollbackOnStartupFailure();
    return;
  }
  touch = board->getTouch();
  backlight = board->getBacklight();
  Serial.println(backlight ? "Backlight switch ready" : "Backlight missing");
  // Waveshare EXIO5 selects the onboard CAN transceiver instead of native USB.
  board->getIO_Expander()->getBase()->digitalWrite(5, 1);
  pixels = static_cast<uint16_t *>(heap_caps_malloc(W * H * sizeof(uint16_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
  if (!pixels) {
    Serial.println("PSRAM framebuffer allocation failed");
    ota::rollbackOnStartupFailure();
    return;
  }
  if (prefs.begin("fueltrip", false)) {
    size_t storedSize = prefs.getBytesLength("state");
    if (storedSize == sizeof(trip)) {
      TripData saved = {};
      prefs.getBytes("state", &saved, sizeof(saved));
      if (saved.version == 2 && isfinite(saved.km) && isfinite(saved.liters) &&
          isfinite(saved.defEstimatedLiters) &&
          saved.km >= 0 && saved.km < 10000000 &&
          saved.liters >= 0 && saved.liters < 10000000 &&
          saved.defEstimatedLiters >= 0 && saved.defEstimatedLiters < 10000000) {
        trip = saved;
      }
    } else if (storedSize == sizeof(LegacyTripData)) {
      LegacyTripData saved = {};
      prefs.getBytes("state", &saved, sizeof(saved));
      if (saved.version == 1 && isfinite(saved.km) && isfinite(saved.liters) &&
          saved.km >= 0 && saved.km < 10000000 &&
          saved.liters >= 0 && saved.liters < 10000000) {
        trip.km = saved.km;
        trip.liters = saved.liters;
        tripDirty = true; // Preserve old trip totals in the version 2 record.
      }
    }
  }
  enginePrefsReady = enginePrefs.begin("engineui", false);
  if (enginePrefsReady && enginePrefs.getBytesLength("layout") == sizeof(engineLayout)) {
    EngineLayout saved = {};
    enginePrefs.getBytes("layout", &saved, sizeof(saved));
    bool valid = saved.version == 1 && saved.count <= MAX_ENGINE_WINDOWS;
    for (uint8_t index = 0; index < MAX_ENGINE_WINDOWS; ++index)
      valid = valid && saved.params[index] <= ENGINE_PARAM_COUNT;
    if (valid) engineLayout = saved;
  }
  historyPrefsReady = historyPrefs.begin("dtcscans", false);
  if (historyPrefsReady && historyPrefs.getBytesLength("scans") == sizeof(savedHistory)) {
    SavedHistory loaded = {};
    historyPrefs.getBytes("scans", &loaded, sizeof(loaded));
    bool valid = loaded.version == 1 && loaded.count <= MAX_SAVED_SCANS &&
                 loaded.nextSlot < MAX_SAVED_SCANS && loaded.nextSequence > 0;
    for (const SavedScan &scan : loaded.scans)
      valid = valid && scan.codeCount <= MAX_SAVED_CODES;
    if (valid) savedHistory = loaded;
  }
  for (uint8_t i = 0; i < savedHistory.count; ++i) {
    uint8_t slot = (savedHistory.nextSlot + MAX_SAVED_SCANS - 1 - i) % MAX_SAVED_SCANS;
    findDiagNode(savedHistory.scans[slot].sa, true);
  }
  Serial.printf("Engine layout loaded: %u windows\n", engineLayout.count);
  Serial.printf("Saved DTC scans loaded: %u\n", savedHistory.count);
  ota::begin(APP_VERSION);
  canReady = startCan(TWAI_MODE_LISTEN_ONLY);
  canState = canReady ? TWAI_STATE_RUNNING : TWAI_STATE_STOPPED;
  firstCanMs = millis();
  Serial.println(canReady ? "CAN listen-only 250000" : "CAN init failed");
  drawLive();
  if (!pageNeedsRedraw && touch && backlight && canReady) ota::markBootHealthy();
  else ota::rollbackOnStartupFailure();
}

void loop() {
  uint32_t now = millis();
  ota::service();
  if (!ota::installing()) serviceCan(now);
  if (canReady && !ota::installing()) {
    receiveCan();
    // Allow broadcast traffic first. If this ECM does not broadcast FEF2,
    // switch to the same read-only request that worked on COM4.
    if (!activeRequests && !sourceConflict && ecmSeen && now - lastEcmMs <= 3000 &&
        now - firstCanMs >= 3000 &&
        ((!lastFuelMs || now - lastFuelMs > 2000) ||
         (!lastSpeedMs || now - lastSpeedMs > 2000) ||
         engineNeedsRequests(now) || diagPending.queued)) {
      switchToRequests();
    }
    // Wait for a fresh ECM heartbeat after reconnecting. Transmitting into a
    // disconnected bus accumulates ACK errors and puts TWAI back into bus-off.
    bool ecmOnline = ecmSeen && now - lastEcmMs <= 3000;
    if (activeRequests && canState == TWAI_STATE_RUNNING && ecmOnline &&
        now - lastFuelRequestMs >= REQUEST_MS) {
      lastFuelRequestMs = now;
      if (!lastFuelMs || now - lastFuelMs > 150) requestPgn(FEF2);
    }
    if (activeRequests && canState == TWAI_STATE_RUNNING && ecmOnline &&
        now - lastSpeedRequestMs >= SPEED_REQUEST_MS) {
      lastSpeedRequestMs = now;
      if (!lastSpeedMs || now - lastSpeedMs > 300) requestPgn(FEF1);
    }
    pollEngineRequests(now);
    serviceDiagTimeouts(now);
    serviceDiagRequest(now);
    serviceDiagSweep(now);
    serviceClearJob(now);
  }
  if (!ota::installing()) integrateTrip(now);
  else lastIntegrationMs = now;
  pollTouch(now);
  if (tripDirty && !ota::installing() && now - lastSaveMs > 60000) saveTrip();
  const uint32_t drawIntervalMs =
      (currentPage == Page::TripEconomy || currentPage == Page::Engine ||
       currentPage == Page::Aftertreatment ||
       currentPage == Page::Diagnostics) ? 200 : 1000;
  if (lcd && pixels && (pageNeedsRedraw || now - lastDrawMs >= drawIntervalMs)) {
    lastDrawMs = now;
    drawLive();
  }
  if (now - lastSerialMs >= 1000) {
    lastSerialMs = now;
    Serial.printf("CAN %s state=%u recoveries=%lu page=%s engine_requests=%lu ECM=%u FEF2_age=%lu FEF1_age=%lu rate=%.2f speed=%.2f trip_km=%.3f trip_L=%.3f DEF_est_L=%.4f trip_kmL=%.2f instant=%.2f ecm_average=%.2f\n",
                  activeRequests ? "request" : "listen",
                  (unsigned)canState, (unsigned long)canRecoveryCount,
                  pageTitle(currentPage),
                  (unsigned long)engineRequestCount,
                  ecmSeen && now - lastEcmMs <= 3000 ? 1 : 0,
                  lastFuelMs ? (unsigned long)(now - lastFuelMs) : 999999UL,
                  lastSpeedMs ? (unsigned long)(now - lastSpeedMs) : 999999UL,
                  fuelLph, speedKmH, trip.km, trip.liters, trip.defEstimatedLiters,
                  trip.liters > 0.00001 ? trip.km / trip.liters : 0.0,
                  instantKmL, averageKmL);
    if (currentPage == Page::Engine) {
      Serial.printf("ENGINE FEF5_rx_age=%lu FEF6_rx_age=%lu FEF7_rx_age=%lu FEF5_req_age=%lu FEF6_req_age=%lu FEF7_req_age=%lu FEF6_rx=%lu FEF6_req=%lu\n",
                    lastAmbientRxMs ? (unsigned long)(now - lastAmbientRxMs) : 999999UL,
                    lastIntakeConditionsRxMs ? (unsigned long)(now - lastIntakeConditionsRxMs) : 999999UL,
                    lastElectricalRxMs ? (unsigned long)(now - lastElectricalRxMs) : 999999UL,
                    lastAmbientRequestMs ? (unsigned long)(now - lastAmbientRequestMs) : 999999UL,
                    lastIntakeConditionsRequestMs ? (unsigned long)(now - lastIntakeConditionsRequestMs) : 999999UL,
                    lastElectricalRequestMs ? (unsigned long)(now - lastElectricalRequestMs) : 999999UL,
                    (unsigned long)intakeConditionsRxCount,
                    (unsigned long)intakeConditionsRequestCount);
    }
    if (currentPage == Page::Aftertreatment) {
      Serial.printf("ATS NOx_SA=%02X NOx_age=%lu NOx_valid=%u NOx_ppm=%.1f DEF_req_age=%lu DEF_req_valid=%u DEF_req_ml_min=%.2f UDA_age=%lu UDA_valid=%u UDA_ml_min=%.2f\n",
                    outletNoxSa,
                    outletNox.lastMs ? (unsigned long)(now - outletNox.lastMs) : 999999UL,
                    outletNox.valid ? 1 : 0, outletNox.value,
                    defRequested.lastMs ? (unsigned long)(now - defRequested.lastMs) : 999999UL,
                    defRequested.valid ? 1 : 0, defRequested.value,
                    defEstimated.lastMs ? (unsigned long)(now - defEstimated.lastMs) : 999999UL,
                    defEstimated.valid ? 1 : 0, defEstimated.value);
    }
  }
  delay(2);
}
