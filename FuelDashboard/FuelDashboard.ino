#include <Arduino.h>
#include <esp_display_panel.hpp>
#include <driver/gpio.h>
#include <driver/twai.h>
#include <esp_io_expander.hpp>
#include <esp_heap_caps.h>
#include <esp_random.h>
#include <esp_system.h>
#include <Preferences.h>
#include <SD.h>
#include <SPI.h>
#include <WebServer.h>
#include <WiFi.h>
#include <esp_system.h>
#include <mbedtls/sha256.h>
#include <ctype.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <atomic>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include "font5x7.h"
#include "ota_update.h"
#include "storage_log.h"
#include "tyre_sync.h"
#include "tyre_state.h"
#include "maintenance_state.h"
#include "drive_diff_photo.h"
#include "drive_diff_unit_photo_v2.h"
#include "engine_eaton_unit_photo.h"
#include "drive_shaft_front_photo.h"
#include "steer_axle_overview_photo.h"
#include "steer_axle_unit_photo.h"
#include "hendrickson_aat_overview_62x61.h"
#include "hendrickson_aat_unit_43x42.h"

// Waveshare ESP32-S3-Touch-LCD-7. CAN is connected to the truck's 250 kbps
// engine backbone. This firmware transmits PGN EA00 read requests for
// FEF2/FEF1, selected Engine parameters, and public diagnostic reads.
// Public J1939 fault clear commands require an explicit confirmation hold.
// No actuator or calibration commands are transmitted.
using namespace esp_panel::board;
using namespace esp_panel::drivers;

// Render directly to the original LCD's 800x480 panel.
static constexpr int W = 800;
static constexpr int H = 480;
static constexpr int LCD_W = 800;
static constexpr int LCD_H = 480;
static constexpr int SCALE_ROWS = 20;
static constexpr char APP_VERSION[] = "0.64.1";
static constexpr int SLEEP_BUTTON_X = 662;
static constexpr int SLEEP_BUTTON_Y = 15;
static constexpr int SLEEP_BUTTON_W = 118;
static constexpr int SLEEP_BUTTON_H = 70;
enum class Page : uint8_t {
  Home, TripEconomy, TripDetail, TripLocationKeyboard,
  Engine, EnginePicker, Aftertreatment, UdaDetail,
  TyreManagement, TyreUnit, TyreDetail, TyreConfirm,
  Connections, Update, TyreSyncPair, Storage, LogFiles,
  Maintenance, MaintenanceDetail,
  Settings, FuelCorrection, DefCorrection, DefRefill, DefReview, RefuelPrompt,
  TripResetChoice, TyreSettings, ScreenLock, NumberEntry,
  WifiScan, WifiKeyboard,
  Diagnostics, DiagnosticsHistoryDetail, DiagnosticsClear, DiagnosticsConfirm,
  UdaTools, UdaDoserSampling
};
static Page currentPage = Page::Home;
static bool updatePagePending = false;
static Page udaDetailReturnPage = Page::Aftertreatment;
// The external tool protocol has not been implemented. Only a verified tool
// acknowledgement may change this state to connected in a future revision.
static bool udaToolConnected = false;
enum class UdaToolNotice : uint8_t {
  None, ConnectUnavailable, ClickUnavailable, DoseUnavailable
};
static UdaToolNotice udaToolNotice = UdaToolNotice::None;
static uint8_t homePage = 0; // Three pages of four equal Home slots.
static uint8_t selectedMaintenanceItem = 0;
static constexpr const char *MAINTENANCE_NAMES[maintenance_state::kItems] = {
  "A SERVICE", "B SERVICE", "C SERVICE", "TRANSMISSION", "DIFFERENTIAL"
};
static char maintenanceNotice[48] = {};
static bool maintenanceSaveOk = false;
static uint8_t selectedTyre = 1; // Stable number used by each tyre's own folder.
static uint8_t selectedTyreUnit = 0; // Prime mover, trailer 1, dolly, trailer 2.
static uint8_t tyreOverviewPage = 0; // 0: steer through trailer 1; 1: dolly and trailer 2.
static Page tyreDetailReturnPage = Page::TyreManagement;
enum class TyrePickMode : uint8_t { None, Selecting, MoveDestination, SwapDestination };
enum class TyreChange : uint8_t { None, New, Move, Swap, Delete };
static TyrePickMode tyrePickMode = TyrePickMode::None;
static TyreChange tyreConfirmChange = TyreChange::None;
static Page tyreConfirmReturnPage = Page::TyreManagement;
static uint64_t tyreSelectionMask = 0;
static uint64_t tyreConfirmMask = 0;
static uint8_t tyreConfirmSource = 0;
static uint8_t tyreConfirmDestination = 0;
static uint32_t tyreConfirmHoldMs = 0;
static char tyreNotice[64] = {};
static char tyreSettingsNotice[40] = {};
static bool tyreSettingsSaveOk = false;
static double lastTyreDrawKm = -1.0;
static bool tyreShowPercent = false;
static int8_t lastTyreTrustDraw = -1;
// One post-change SD snapshot stays in RAM until the background writer has
// acknowledged it. NVS sequence and the SD tail reconcile after a reboot.
static storage_log::TyreRecord tyreLogIntent = {};
static bool tyreLogIntentActive = false;
static bool tyreLogFault = false;
static uint32_t tyreLogLastAttemptMs = 0;
static uint32_t tyrePairCode = 0; // Physical display only; never in HTTP.
static uint32_t tyrePairExpiresMs = 0;
static uint8_t tyrePairAttempts = 0;
static char tyrePairNotice[28] = {};
static bool pageNeedsRedraw = true;
static constexpr uint8_t ECM_SA = 0x00;
static constexpr uint8_t BRAKE_SA = 0x0B;
static constexpr uint8_t OUR_SA = 0xF8; // COM4 fuel monitor uses F9.
static constexpr uint32_t FEF2 = 0xFEF2;
static constexpr uint32_t FEF1 = 0xFEF1;
static constexpr uint32_t FE6E = 0xFE6E; // HRW: four direct wheel-end speeds.
static constexpr uint32_t FEBF = 0xFEBF; // EBC2: reference plus six relative speeds.
static constexpr uint32_t FEC1 = 0xFEC1; // High-resolution vehicle distance, SPN 917.
static constexpr uint32_t FD09 = 0xFD09; // High-resolution engine total fuel, SPN 5054.
// Millionths preserve the five-decimal setting exactly across NVS saves.
static constexpr uint32_t DEFAULT_TRIP_FUEL_FACTOR_PPM = 1051520;
static constexpr uint32_t MIN_TRIP_FUEL_FACTOR_PPM = 900000;
static constexpr uint32_t MAX_TRIP_FUEL_FACTOR_PPM = 1200000;
static constexpr uint32_t DEFAULT_DEF_FACTOR_PPM = 1000000;
static constexpr uint32_t MIN_DEF_FACTOR_PPM = 500000;
static constexpr uint32_t MAX_DEF_FACTOR_PPM = 2000000;
static constexpr uint32_t F004 = 0xF004;
static constexpr uint32_t FEF5 = 0xFEF5;
static constexpr uint32_t FEF6 = 0xFEF6;
static constexpr uint32_t FEF7 = 0xFEF7;
static constexpr uint32_t FEE5 = 0xFEE5; // Engine hours/revolutions, SPN 247/249.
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
static constexpr uint32_t FUEL_VISIBLE_REQUEST_MS = 100;
static constexpr uint32_t FUEL_VISIBLE_REQUEST_AGE_MS = 95;
static constexpr uint32_t SPEED_REQUEST_MS = 500;
static constexpr uint32_t CUMULATIVE_REQUEST_MS = 5000;
static constexpr uint32_t CUMULATIVE_FRESH_MS = 5000;
// The ECM currently answers cumulative requests about every five seconds.
// Allow one missed response before the Lifespan page marks a reading stale.
static constexpr uint32_t LIFESPAN_DISPLAY_FRESH_MS = 10000;
static constexpr uint32_t CAN_STATUS_MS = 250;
static constexpr uint32_t CAN_SELECTOR_CHECK_MS = 1000;
static constexpr uint32_t CAN_SELECTOR_RETRY_MS = 3000;
static constexpr uint32_t CAN_RESET_COOLDOWN_MS = 10000;
static constexpr uint32_t ENGINE_FAST_REQUEST_MS = 200;
static constexpr uint32_t ENGINE_SLOW_REQUEST_MS = 1000;
static constexpr uint32_t ENGINE_HOURS_REQUEST_MS = 10000;
static constexpr uint32_t ENGINE_HOURS_FRESH_MS = 20000;
static constexpr uint32_t STALE_MS = 1600;
static constexpr uint8_t MAX_ENGINE_WINDOWS = 6;
static constexpr uint8_t ENGINE_PICKER_PAGE_SIZE = 12;
static constexpr int ENGINE_PICKER_NAV_Y = 340;
static constexpr int ENGINE_PICKER_NAV_H = 120;
static constexpr int ENGINE_PICKER_NAV_W = 235;
static constexpr int ENGINE_PICKER_NEXT_X = 545;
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
  BoostPressure, BatteryVoltage, IntakeAirTemp, ChargeAirTemp,
  HrwFrontLeft, HrwFrontRight, HrwRearLeft, HrwRearRight,
  EbcFrontLeft, EbcFrontRight, EbcRear1Left, EbcRear1Right,
  EbcRear2Left, EbcRear2Right, EngineHours
};
static constexpr uint8_t ENGINE_PARAM_COUNT = 23;
static constexpr uint8_t ENGINE_PICKER_PAGE_COUNT =
    (ENGINE_PARAM_COUNT + ENGINE_PICKER_PAGE_SIZE - 1) / ENGINE_PICKER_PAGE_SIZE;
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
  {"HRW FRONT LEFT", "KM/H", 2},
  {"HRW FRONT RIGHT", "KM/H", 2},
  {"HRW REAR LEFT", "KM/H", 2},
  {"HRW REAR RIGHT", "KM/H", 2},
  {"EBC2 FRONT LEFT", "KM/H", 2},
  {"EBC2 FRONT RIGHT", "KM/H", 2},
  {"EBC2 REAR1 LEFT", "KM/H", 2},
  {"EBC2 REAR1 RIGHT", "KM/H", 2},
  {"EBC2 REAR2 LEFT", "KM/H", 2},
  {"EBC2 REAR2 RIGHT", "KM/H", 2},
  {"ENGINE HOURS", "H", 2},
};
struct EngineLayout { uint32_t version; uint8_t count; uint8_t params[MAX_ENGINE_WINDOWS]; };
struct EngineReading { float value; uint32_t lastMs; };
struct WheelFrameTrace {
  uint32_t count, lastMs, brakeCount, lastBrakeMs;
  uint8_t lastSa, data[8], brakeData[8];
};
struct WindowRect { int x, y, w, h; };
static EngineLayout engineLayout = {1, 2, {1, 4, 0, 0, 0, 0}};
static EngineReading engineReadings[ENGINE_PARAM_COUNT + 1] = {};
static WheelFrameTrace hrwTrace = {};
static WheelFrameTrace ebc2Trace = {};
static uint8_t editingWindow = 0;
static uint8_t enginePickerPage = 0;

static Board *board = nullptr;
static LCD *lcd = nullptr;
static Touch *touch = nullptr;
static Backlight *backlight = nullptr;
static uint16_t *pixels = nullptr;
static uint16_t *scaledRows = nullptr;
static uint16_t sourceX[LCD_W];
static Preferences prefs;
static Preferences pinPrefs;
static bool pinPrefsReady = false;
struct PinRecord {
  uint32_t version;
  uint8_t salt[16];
  uint8_t digest[32];
};
enum class PinUiState : uint8_t {
  SetupFirst, SetupConfirm, Unlock, Unlocked, StorageError
};
enum class PinNotice : uint8_t { None, NeedSix, Mismatch, Wrong, Wait };
enum class LockSettingsFlow : uint8_t { None, VerifyDisable, SetupFirst, SetupConfirm };
static PinRecord pinRecord = {};
static PinRecord pendingPinRecord = {};
static PinUiState pinUiState = PinUiState::StorageError; // Fail closed until NVS loads.
static PinNotice pinNotice = PinNotice::None;
static LockSettingsFlow lockSettingsFlow = LockSettingsFlow::None;
static bool pinLockEnabled = true; // Legacy records remain enabled unless explicitly switched off.
static char lockSettingsMessage[40] = {};
static char pinInput[7] = {};
static uint8_t pinLength = 0;
static bool pinKeyHeld = false;
static uint8_t pinWrongAttempts = 0;
static uint32_t pinRetryUntilMs = 0;
static bool tripPrefsReady = false;
static uint32_t tripFuelFactorPpm = DEFAULT_TRIP_FUEL_FACTOR_PPM;
static uint32_t tripFuelFactorDraftPpm = DEFAULT_TRIP_FUEL_FACTOR_PPM;
static bool autoFuelCorrectionEnabled = false;
struct AutoHistoryMarker {
  uint32_t version;
  uint32_t handledRefuelId;
  uint32_t activationAfterId;
  uint64_t handledFingerprint;
  uint32_t check;
};
static AutoHistoryMarker autoHistoryMarker = {1};
static bool fuelAutoScanWanted = false;
static bool fuelAutoScanRunning = false;
static bool fuelAutoTripFileWasReady = false;
static uint32_t fuelAutoRetryAtMs = 0;
static bool fuelAutoScanAfterReset = false;
static bool fuelAutoPromptWhenReady = false;
static uint32_t fuelAutoScanTargetId = 0;
static bool fuelAutoReviewReady = false;
static bool fuelAutoApplyPending = false;
static storage_log::TripFuelHistoryResult fuelHistory = {};
static Page fuelAutoReviewReturnPage = Page::FuelCorrection;
static uint32_t defFactorPpm = DEFAULT_DEF_FACTOR_PPM;
static uint32_t defFactorDraftPpm = DEFAULT_DEF_FACTOR_PPM;
static bool autoDefCorrectionEnabled = false;
static uint32_t defAutoActivationId = 0;
static uint32_t defAutoHandledId = 0;
static bool defHistoryScanWanted = false;
static bool defHistoryScanRunning = false;
static bool defAutoReviewReady = false;
static storage_log::DefHistoryResult defHistory = {};
static storage_log::DefAction defRefillAction = storage_log::DefAction::FullRefill;
static bool defPumpReady = false;
static double defPumpLitres = 0;
static bool defRefillCompleted = false;
static bool defReviewOnRefill = false;
static char defNotice[72] = {};
static bool defIntentInvalid = false;
struct DefIntent {
  uint32_t version;
  uint32_t phase; // 1: append; 2: SD confirmed, interval reset pending.
  uint32_t preResetSequence; // Composite trip sequence immediately before reset.
  storage_log::DefRecord record;
  uint32_t check;
};
static DefIntent defIntent = {};
static uint32_t defIntentRetryAtMs = 0;
static bool defResetSaveInProgress = false;
enum class SettingsNotice : uint8_t { None, Saved, StorageError, TripSaveError };
static SettingsNotice settingsNotice = SettingsNotice::None;
enum class NumberTarget : uint8_t {
  None, TyreLife, FuelFactor, DefFactor, PumpLitres, TopUpLitres,
  DefPumpLitres, StartOdometer, MaintenanceDate,
  MaintenanceLastOdo, MaintenanceDueOdo
};
static NumberTarget numberTarget = NumberTarget::None;
static Page numberReturnPage = Page::Settings;
static uint8_t numberTyreGroup = 0;
static char numberInput[16] = {};
static char numberNotice[56] = {};
static bool numberReplaceOnDigit = false;
static bool numberKeyHeld = false;
static bool topUpConfirmArmed = false;
static uint32_t topUpConfirmMs = 0;
static uint32_t topUpConfirmOdoRaw = 0;
static uint32_t topUpConfirmFuelRaw = 0;
static uint32_t topUpConfirmUtcSeconds = 0;
static uint32_t topUpConfirmAmountMl = 0;
static double refuelPumpLitres = 0;
static bool refuelPumpReady = false;
static bool refuelHistorical = false;
enum class RefuelProgress : uint8_t {
  None, ResetSave, HistoryScan, FactorReview, FactorSave
};
static RefuelProgress refuelProgress = RefuelProgress::None;
static const char *refuelResetSuccess = "TRIP RESET";
static char refuelNotice[64] = {};
static char refuelFeedback[48] = {};
enum class TripResetStage : uint8_t { Choose, Looking, Ready, Error };
static TripResetStage tripResetStage = TripResetStage::Choose;
static uint32_t tripResetRequestedKm = 0;
static double tripResetEnteredKm = 0;
static bool tripResetEnteredDecimal = false;
static uint32_t tripResetStartRaw = 0;
static uint32_t tripResetFuelRaw = 0;
static uint32_t tripResetCutUtcSeconds = 0;
static char tripResetNotice[64] = {};
static bool tripResetChanged = false;
static bool tripResetNeedsFinalSave = false;
static Preferences enginePrefs;
static bool enginePrefsReady = false;
struct LegacyTripData { uint32_t version; double km; double liters; };
struct TripData { uint32_t version; double km; double liters; double defEstimatedLiters; };
static TripData trip = {2, 0, 0, 0};
static bool tripDirty = false;
// Keep the v2 main trip record unchanged so an OTA rollback can still read it.
struct TripCounter { double km; double liters; };
struct TripExtras {
  uint32_t version;
  TripCounter pointToPoint[2];
  TripCounter longTerm;
  char from[2][25];
  char to[2][25];
};
static TripExtras tripExtras = {1};
static bool tripExtrasDirty = false;
// Saved separately so older firmware can still read TripExtras and cumtrip.
struct TripNames { uint32_t version; char name[3][25]; };
static TripNames tripNames = {1};
// Keep the legacy TripExtras/cumtrip byte layout intact for OTA rollback.
struct RefuelLocations { uint32_t version; char from[25]; char to[25]; };
static RefuelLocations refuelLocations = {1};
// A separate key preserves the legacy trip/cumtrip byte layouts. Older trips
// have no trustworthy start odometer until their next reset.
struct TripStartRecord {
  uint32_t version;
  uint32_t raw[3]; // Refuelling Trip, Point to Point 1, Point to Point 2.
  uint8_t validMask;
  uint8_t reserved[3];
};
static TripStartRecord tripStarts = {1};
static constexpr uint8_t TRIP_START_MASK = 0x07;
static constexpr uint8_t TRIP_ARCHIVE_EPOCH_SHIFT = 3;
static constexpr uint8_t TRIP_ARCHIVE_EPOCH_MASK = 0xF8;
static bool tripStartOdometer(uint8_t index, double &km);
// One NVS value contains every trip total and its matching ECM raw anchors.
// Saving the totals and anchors together prevents a reboot from counting the
// same cumulative increment a second time. The two legacy keys are mirrored
// after this record so v0.14.0 remains usable as a rollback image.
struct CumulativeAnchors {
  uint32_t distanceRaw;
  uint32_t fuelRaw;
  uint8_t validMask; // Bit 0: FEC1; bit 1: FD09.
  uint8_t skipDistanceMask; // One bit per trip, set by an independent reset.
  uint8_t skipFuelMask;
  uint8_t reserved; // Bits 0..2: pending trip start; bits 3..7: last archive epoch.
};
struct CumulativeTripSnapshot {
  uint32_t version;
  uint32_t sequence;
  TripData main;
  TripExtras extras;
  CumulativeAnchors anchors;
};
static constexpr uint32_t CUMULATIVE_SNAPSHOT_VERSION = 1;
static CumulativeAnchors cumulativeAnchors = {};
static uint32_t cumulativeSaveSequence = 0;
enum class TripArchiveMode : uint8_t { Current = 0, Historical = 1 };
enum class TripArchiveFlow : uint8_t { Idle, Pending, Confirmed, Error };
enum class TripArchiveResume : uint8_t { None, Current, Historical, RefuelTouch };
struct TripArchiveIntent {
  uint32_t version;
  uint8_t mode;
  uint8_t tripIndex;
  uint8_t epoch;
  uint8_t reserved;
  uint32_t cutOdometerRaw;
  uint32_t cutFuelRaw;
  storage_log::TripRecord record;
};
static TripArchiveIntent tripArchiveIntent = {};
static TripArchiveFlow tripArchiveFlow = TripArchiveFlow::Idle;
struct TopUpIntent {
  uint32_t version;
  storage_log::TripRecord record;
};
static TopUpIntent topUpIntent = {};
static TripArchiveFlow topUpFlow = TripArchiveFlow::Idle;
static uint32_t topUpRequestedMs = 0;
static uint32_t topUpRetryAtMs = 0;
static uint32_t topUpLastId = 0;
static double topUpLastLitres = 0;
static char topUpFeedback[48] = {};
struct TopUpReceipt {
  uint32_t version;
  uint32_t id;
  uint32_t millilitres;
  uint32_t check;
};
static uint32_t tripArchiveRequestedMs = 0;
static TripArchiveResume tripArchiveResume = TripArchiveResume::None;
static int16_t tripArchiveTouchX = 0;
static int16_t tripArchiveTouchY = 0;
static char tripArchiveNotice[64] = {};
static bool anchorsDirty = false;
static bool loadedCumulativeSnapshot = false;
static bool distanceSeenThisBoot = false;
static bool fuelSeenThisBoot = false;
static bool distanceBootCandidate = false;
static bool fuelBootCandidate = false;
static bool distanceCandidateRebaseline = false;
static bool fuelCandidateRebaseline = false;
static bool distanceCandidateOffline = false;
static bool fuelCandidateOffline = false;
static uint32_t distanceCandidateRaw = 0;
static uint32_t fuelCandidateRaw = 0;
static uint32_t lastDistanceFrameMs = 0;
static uint32_t lastFuelCounterFrameMs = 0;
static uint32_t lastDistanceValidMs = 0;
static uint32_t lastFuelCounterValidMs = 0;
static uint32_t lastFuelCounterAcceptedMs = 0;
static uint32_t lastDistanceChangeMs = 0;
static uint32_t lastFuelCounterChangeMs = 0;
static uint32_t lastDistanceRequestMs = 0;
static uint32_t lastFuelCounterRequestMs = 0;
static uint32_t distanceRxCount = 0;
static uint32_t fuelCounterRxCount = 0;
static uint32_t distanceAcceptedCount = 0;
static uint32_t fuelCounterAcceptedCount = 0;
static uint32_t distanceRejectedCount = 0;
static uint32_t fuelCounterRejectedCount = 0;
static uint32_t distanceRebaselineCount = 0;
static uint32_t fuelCounterRebaselineCount = 0;
static uint32_t distanceRequestCount = 0;
static uint32_t fuelCounterRequestCount = 0;
static bool canReady = false;
static bool canSelectOk = false;
static int canSelectorInput = -1;
static uint32_t canSelectorForceCount = 0;
static uint32_t canSelectorVerifiedCount = 0;
static uint32_t canSelectorLastForceMs = 0;
static uint32_t canSelectorLastCheckMs = 0;
static uint32_t canRxCount = 0;
static uint32_t canLastRxMs = 0;
static uint32_t canLastId = 0;
static WebServer diagnosticServer(80);
static bool diagnosticServerStarted = false;
static esp_reset_reason_t bootResetReason = ESP_RST_UNKNOWN;
static std::atomic<bool> sdSelectOk{false};
static std::atomic<bool> sdMounted{false};
static std::atomic<bool> sdPathsReady{false};
static std::atomic<bool> sdMountBusy{false};
static std::atomic<bool> sdMountSafeMode{false};
static std::atomic<bool> sdRecheckBusy{false};
static std::atomic<uint32_t> lastSdMountMs{0};
static std::atomic<uint64_t> sdCapacityBytes{0};
static TaskHandle_t sdMountTaskHandle = nullptr;
static uint32_t lastStorageClockCheckMs = 0;
static uint32_t lastStorageStartAttemptMs = 0;
static bool storageClockSyncStarted = false;
static bool odometerLogBaselineValid = false;
static uint32_t odometerLogWholeKm = 0;
static bool activeRequests = false;
static twai_state_t canState = TWAI_STATE_STOPPED;
static uint32_t lastCanStatusMs = 0;
static uint32_t canRecoveryCount = 0;
static uint32_t canResetAttempts = 0;
static uint32_t canResetSuccesses = 0;
static uint32_t canLastResetMs = 0;
static bool canLastResetOk = false;
static bool sourceConflict = false;
static bool ecmSeen = false;
static uint32_t firstCanMs = 0;
static uint32_t lastFuelMs = 0;
static uint32_t fuelRequestCount = 0;
static uint32_t fuelRxCount = 0;
static uint32_t lastSpeedMs = 0;
static uint32_t lastEcmMs = 0;
static uint32_t lastFuelRequestMs = 0;
static uint32_t lastSpeedRequestMs = 0;
static uint32_t lastEngineTempRequestMs = 0;
static uint32_t lastOilPressureRequestMs = 0;
static uint32_t lastRailActualRequestMs = 0;
static uint32_t lastRailCommandedRequestMs = 0;
static uint32_t lastEngineHoursRequestMs = 0;
static uint32_t capturedEngineHoursRaw = UINT32_MAX;
static uint32_t capturedEngineHoursMs = 0;
static uint32_t lastAmbientRequestMs = 0;
static uint32_t lastIntakeConditionsRequestMs = 0;
static uint32_t lastElectricalRequestMs = 0;
static uint32_t lastAmbientRxMs = 0;
static uint32_t lastIntakeConditionsRxMs = 0;
static uint32_t lastElectricalRxMs = 0;
static uint32_t intakeConditionsRequestCount = 0;
static uint32_t intakeConditionsRxCount = 0;
static uint32_t engineRequestCount = 0;
static uint32_t lastSaveMs = 0;
static uint32_t lastTouchPollMs = 0;
static uint32_t resetHoldMs = 0;
static uint32_t resetFeedbackMs = 0;
static bool resetLatched = false;
static uint8_t selectedTrip = 0; // Main, point-to-point 1/2, ECM Lifespan.
static bool tripNameEditing = false;
static bool tripLocationFrom = true;
static char tripLocationDraft[25] = {};
static uint8_t tripLocationKeyboardMode = 0;
static bool tripLocationCaps = false;
static bool tripLocationKeyHeld = false;
static bool tripLocationTooLong = false;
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
enum class KeyFlashKind : uint8_t { None, Pin, Trip, Wifi, Number };
static KeyFlashKind keyFlashKind = KeyFlashKind::None;
static uint8_t keyFlashPhase = 0; // 1: bright press, 2: fading outline.
static int keyFlashX = 0, keyFlashY = 0, keyFlashW = 0, keyFlashH = 0;
static uint32_t keyFlashStartedMs = 0;
static bool keyFlashDirty = false;
static void startKeyFlash(KeyFlashKind kind, int x, int y, int w, int h,
                          uint32_t now) {
  keyFlashKind = kind;
  keyFlashPhase = 1;
  keyFlashX = x;
  keyFlashY = y;
  keyFlashW = w;
  keyFlashH = h;
  keyFlashStartedMs = now;
  keyFlashDirty = false; // The tap already requests its normal page redraw.
}
static void advanceKeyFlash(uint32_t now) {
  if (keyFlashKind == KeyFlashKind::None) return;
  const uint32_t age = now - keyFlashStartedMs;
  if (age >= 210 && keyFlashPhase != 0) {
    keyFlashPhase = 0;
    keyFlashDirty = true;
  } else if (age >= 90 && keyFlashPhase == 1) {
    keyFlashPhase = 2;
    keyFlashDirty = true;
  }
}
static bool keyFlashMatches(KeyFlashKind kind, int x, int y, int w, int h) {
  return keyFlashPhase && keyFlashKind == kind &&
         keyFlashX == x && keyFlashY == y &&
         keyFlashW == w && keyFlashH == h;
}
static bool refuelArchiveIntentActive() {
  return tripArchiveIntent.version == 1 && tripArchiveIntent.tripIndex == 0 &&
         tripArchiveIntent.mode == static_cast<uint8_t>(
             refuelHistorical ? TripArchiveMode::Historical : TripArchiveMode::Current) &&
         (!refuelHistorical ||
          (tripArchiveIntent.cutOdometerRaw == tripResetStartRaw &&
           tripArchiveIntent.cutFuelRaw == tripResetFuelRaw));
}
static bool refuelPumpPersisted() {
  return refuelArchiveIntentActive() &&
         (tripArchiveIntent.record.flags & storage_log::TripPumpLitersValid);
}
static bool canAddPumpToPendingHistorical() {
  return refuelHistorical && refuelArchiveIntentActive() &&
         !refuelPumpPersisted();
}
static bool refuelPumpChoiceUnlocked() {
  return !refuelArchiveIntentActive() || canAddPumpToPendingHistorical();
}
static char wifiSelectedSsid[33] = {};
static char wifiPassword[64] = {};
static char wifiInputError[48] = {};
static uint32_t lastDrawMs = 0;
static uint32_t lastTripCardsDrawMs = 0;
static uint32_t lastDefAccumDrawMs = 0;
static int8_t lastCanDotState = -1;
static int8_t lastSdDotState = -1;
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
struct UdaStatusReading {
  uint8_t raw[4]; // FFC3 payload bytes 5-8, not physical actuator feedback.
  uint32_t lastMs;
  bool valid;
};
static UdaStatusReading udaStatus = {};
static uint32_t lastDefEstimateCountMs = 0;
static uint8_t outletNoxSa = 0xFF;

static uint16_t rgb565(uint8_t r, uint8_t g, uint8_t b) {
  return ((r & 0xF8) << 8) | ((g & 0xFC) << 3) | (b >> 3);
}
static const uint16_t BG = rgb565(10, 17, 31);
static const uint16_t CARD = rgb565(24, 35, 55);
static const uint16_t CARD_HIGHLIGHT = rgb565(75, 96, 120);
static const uint16_t CARD_GLOSS = rgb565(100, 119, 140);
static const uint16_t CARD_SHADOW = rgb565(5, 10, 20);
static const uint16_t CARD_INNER_SHADOW = rgb565(11, 21, 37);
static const uint16_t WHITE = rgb565(242, 247, 253);
static const uint16_t MUTED = rgb565(158, 176, 199);
static const uint16_t CYAN = rgb565(51, 209, 223);
static const uint16_t GREEN = rgb565(99, 221, 153);
static const uint16_t RED = rgb565(237, 77, 75);
static const uint16_t STATUS_DOT_GREEN = rgb565(0, 255, 0);
static const uint16_t STATUS_DOT_RED = rgb565(255, 0, 0);
static const uint16_t AMBER = rgb565(255, 188, 72);
static const uint16_t TYRE_MATING_EDGE = rgb565(85, 110, 127);
static const uint16_t TYRE_MATING_METAL = rgb565(158, 178, 191);
static const uint16_t TYRE_MATING_LIGHT = rgb565(217, 229, 232);
static const uint16_t TYRE_SLOT_BLACK = rgb565(0, 0, 0);
static const uint16_t TYRE_CAVITY = rgb565(11, 11, 11);
static const uint16_t TYRE_RIM_SHADOW = rgb565(38, 38, 38);
static const uint16_t TYRE_RIM_GREY = rgb565(107, 107, 107);
static const uint16_t TYRE_RIM_HIGHLIGHT = rgb565(154, 154, 154);

static void fillRect(int x, int y, int w, int h, uint16_t color) {
  if (!pixels) return;
  int x0 = max(0, x), y0 = max(0, y);
  int x1 = min(W, x + w), y1 = min(H, y + h);
  for (int yy = y0; yy < y1; ++yy) {
    uint16_t *row = pixels + yy * W;
    for (int xx = x0; xx < x1; ++xx) row[xx] = color;
  }
}

static void fillRoundRect(int x, int y, int w, int h, int radius, uint16_t color) {
  radius = min(radius, min(w, h) / 2);
  fillRect(x, y + radius, w, h - 2 * radius, color);
  for (int row = 0; row < radius; ++row) {
    const int fromCenter = radius - row - 1;
    int inset = 0;
    while (inset < radius &&
           (radius - inset) * (radius - inset) + fromCenter * fromCenter >
               radius * radius)
      ++inset;
    fillRect(x + inset, y + row, w - 2 * inset, 1, color);
    fillRect(x + inset, y + h - row - 1, w - 2 * inset, 1, color);
  }
}

// Shared outline for touch buttons; keep their existing bounds and hitboxes.
static void drawOutlineButton(int x, int y, int w, int h, uint16_t edge) {
  fillRoundRect(x, y, w, h, 9, edge);
  fillRoundRect(x + 3, y + 3, w - 6, h - 6, 7, BG);
  // A restrained raised rim matches the cards without changing touch bounds.
  if (w > 22 && h > 18) {
    fillRect(x + 10, y + 1, w - 20, 2, CARD_GLOSS);
    fillRect(x + 2, y + 10, 2, h - 20, CARD_GLOSS);
    fillRect(x + 10, y + h - 3, w - 20, 2, CARD_SHADOW);
    fillRect(x + w - 4, y + 10, 2, h - 20, CARD_SHADOW);
    fillRect(x + 10, y + 4, w - 20, 1, CARD_HIGHLIGHT);
    fillRect(x + 10, y + h - 5, w - 20, 1, CARD_INNER_SHADOW);
  }
}

// Bevel only the perimeter. Live gauges still clear their centres with CARD.
static void drawCard3D(int x, int y, int w, int h) {
  if (w < 16 || h < 16) {
    fillRoundRect(x, y, w, h, min(w, h) / 4, CARD);
    return;
  }
  const int radius = min(12, min(w, h) / 2);
  fillRoundRect(x, y, w, h, radius, CARD);
  fillRect(x + radius, y, w - 2 * radius, 2, CARD_HIGHLIGHT);
  fillRect(x + radius, y + h - 2, w - 2 * radius, 2, CARD_SHADOW);
  if (h > 2 * radius + 2) {
    fillRect(x, y + radius, 2, h - 2 * radius, CARD_HIGHLIGHT);
    fillRect(x + w - 2, y + radius, 2, h - 2 * radius, CARD_SHADOW);
  }
  if (h > 2 * radius + 8) {
    fillRect(x + radius + 1, y + 3, w - 2 * radius - 2, 1, CARD_GLOSS);
    fillRect(x + 3, y + radius + 1, 1, h - 2 * radius - 2, CARD_GLOSS);
    fillRect(x + radius, y + h - 4, w - 2 * radius, 1, CARD_INNER_SHADOW);
    fillRect(x + w - 4, y + radius, 1, h - 2 * radius, CARD_INNER_SHADOW);
  }
}

// Blend a completed card toward the page background to show that its action
// is unavailable. This keeps the bevel and text visible at half opacity.
static void dimCard(int x, int y, int w, int h) {
  if (!pixels) return;
  const int x0 = max(0, x), y0 = max(0, y);
  const int x1 = min(W, x + w), y1 = min(H, y + h);
  const uint8_t bgR = (BG >> 11) & 0x1F;
  const uint8_t bgG = (BG >> 5) & 0x3F;
  const uint8_t bgB = BG & 0x1F;
  for (int yy = y0; yy < y1; ++yy) {
    uint16_t *row = pixels + yy * W;
    for (int xx = x0; xx < x1; ++xx) {
      const uint16_t foreground = row[xx];
      const uint8_t red = (((foreground >> 11) & 0x1F) + bgR) / 2;
      const uint8_t green = (((foreground >> 5) & 0x3F) + bgG) / 2;
      const uint8_t blue = ((foreground & 0x1F) + bgB) / 2;
      row[xx] = (red << 11) | (green << 5) | blue;
    }
  }
}

static void fillCircle(int cx, int cy, int radius, uint16_t color) {
  for (int dy = -radius; dy <= radius; ++dy) {
    int dx = radius;
    while (dx * dx + dy * dy > radius * radius) --dx;
    fillRect(cx - dx, cy + dy, 2 * dx + 1, 1, color);
  }
}

static void drawPageDots(int centerX, int centerY, uint8_t current,
                         uint8_t count) {
  if (!count || current >= count) return;
  constexpr int spacing = 24;
  const int firstX = centerX - (static_cast<int>(count) - 1) * spacing / 2;
  for (uint8_t page = 0; page < count; ++page)
    fillCircle(firstX + page * spacing, centerY,
               page == current ? 8 : 5, page == current ? CYAN : MUTED);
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

static constexpr uint8_t TYRE_AXLES = 11;
static constexpr uint8_t TYRE_COUNT = 42;
static constexpr int TYRE_ACTION_X = 20;
static constexpr int TYRE_ACTION_Y = 15;
static constexpr int TYRE_ACTION_W = 135;
static constexpr int TYRE_ACTION_H = 70;
static constexpr int TYRE_ACTION_GAP = 12;
static constexpr int TYRE_SELECT_X = 620;
static constexpr int TYRE_SELECT_W = 160;
static constexpr int TYRE_PERCENT_X = 390;
static constexpr int TYRE_PERCENT_Y = 15;
static constexpr int TYRE_PERCENT_W = 88;
static constexpr int TYRE_PERCENT_H = 34;
static constexpr const char *TYRE_ACTION_LABELS[5] =
    {"SELECT", "NEW", "MOVE", "SWAP", "DELETE"};
static constexpr const char *TYRE_LIFE_GROUP_NAMES[5] =
    {"STEER", "DRIVE", "TRAILER 1", "DOLLY", "TRAILER 2"};
static constexpr int TYRE_LIFE_ROW_Y = 113;
static constexpr int TYRE_LIFE_ROW_STEP = 52;
static_assert(2 + (TYRE_AXLES - 1) * 4 == TYRE_COUNT, "Tyre map count mismatch");
static uint8_t tyreLifeGroup(uint8_t axle) {
  if (axle == 0) return 0;
  if (axle <= 2) return 1;
  if (axle <= 5) return 2;
  if (axle <= 7) return 3;
  return 4;
}
static uint64_t tyreSlotBit(uint8_t slot) {
  return slot >= 1 && slot <= TYRE_COUNT ? uint64_t{1} << (slot - 1) : 0;
}
static uint8_t tyreSelectedCount() {
  uint8_t count = 0;
  for (uint8_t slot = 1; slot <= TYRE_COUNT; ++slot)
    if (tyreSelectionMask & tyreSlotBit(slot)) ++count;
  return count;
}
static uint8_t tyreFirstSelected() {
  for (uint8_t slot = 1; slot <= TYRE_COUNT; ++slot)
    if (tyreSelectionMask & tyreSlotBit(slot)) return slot;
  return 0;
}
static constexpr int TYRE_OVERVIEW_PAGE1_X[6] = {100, 250, 317, 480, 555, 630};
static constexpr int TYRE_OVERVIEW_PAGE2_X[5] = {185, 260, 465, 540, 615};
static constexpr int TYRE_OVERVIEW_PRIME_SHIFT = 35;
static constexpr int TYRE_PAGE_NAV_Y = 390;
static constexpr int TYRE_PAGE_NAV_H = 66;
static int tyreOverviewCenter(uint8_t axle) {
  return axle < 6 ? TYRE_OVERVIEW_PAGE1_X[axle] :
                    TYRE_OVERVIEW_PAGE2_X[axle - 6];
}
static bool tyreOverviewVisible(uint8_t axle) {
  return tyreOverviewPage == (axle >= 6 ? 1 : 0);
}
static constexpr int TYRE_ROW_Y[4] = {143, 179, 265, 301};
static constexpr int TYRE_W = 52;
static constexpr int TYRE_H = 27;
static constexpr int TYRE_STEER_W = TYRE_W;
static constexpr int TYRE_STEER_H = 41; // Super-single tread is 50% wider across the axle.
static constexpr int TYRE_HIT_W = 64;
static constexpr int TYRE_HIT_H = 32;
static constexpr uint8_t TYRE_UNIT_FIRST_AXLE[4] = {0, 3, 6, 8};
static constexpr uint8_t TYRE_UNIT_LAST_AXLE[4] = {2, 5, 7, 10};
// The larger unit view uses the former lower instruction strip for tyre space.
static constexpr int TYRE_UNIT_ROW_Y[4] = {139, 190, 272, 323};
static constexpr int TYRE_UNIT_PRIME_ROW_Y[4] = {125, 177, 366, 418};
static constexpr int TYRE_UNIT_PRIME_CENTER_X[3] = {145, 496, 660};
static constexpr int TYRE_UNIT_W = 112;
static constexpr int TYRE_UNIT_H = 42;
static constexpr int TYRE_UNIT_STEER_W = TYRE_UNIT_W;
static constexpr int TYRE_UNIT_STEER_H = 63;

// The steer super-singles grow inward, keeping their outside edges level with
// the other outer tyres on the map.
static int tyreOverviewCardY(uint8_t axle, uint8_t row) {
  if (axle != 0) return TYRE_ROW_Y[row];
  return row == 0 ? TYRE_ROW_Y[0] :
         TYRE_ROW_Y[3] + TYRE_H - TYRE_STEER_H;
}

static int tyreUnitRowY(uint8_t row) {
  return selectedTyreUnit == 0 ? TYRE_UNIT_PRIME_ROW_Y[row] :
                                TYRE_UNIT_ROW_Y[row];
}

static int tyreUnitCardY(uint8_t axle, uint8_t row) {
  if (axle != 0) return tyreUnitRowY(row);
  return row == 0 ? tyreUnitRowY(0) :
         tyreUnitRowY(3) + TYRE_UNIT_H - TYRE_UNIT_STEER_H;
}

static const char *tyreUnitName(uint8_t unit) {
  static constexpr const char *names[] = {
      "PRIME MOVER", "TRAILER 1", "DOLLY", "TRAILER 2"};
  return names[unit < 4 ? unit : 0];
}

static int tyreUnitColumnX(uint8_t column, uint8_t count) {
  if (selectedTyreUnit == 0 && count == 3)
    return TYRE_UNIT_PRIME_CENTER_X[column];
  return count == 2 ? (column == 0 ? 285 : 515) :
         (column == 0 ? 166 : column == 1 ? 400 : 634);
}

// Stable internal slot numbers follow the map from front to rear. Visible tyre
// IDs use the axle number and A-D, from upper right to lower left.
static uint8_t tyreNumber(uint8_t axle, uint8_t row) {
  if (axle == 0) return row == 0 ? 1 : row == 3 ? 2 : 0;
  return static_cast<uint8_t>(3 + (axle - 1) * 4 + row);
}

static uint8_t tyreAxle(uint8_t number) {
  return number <= 2 ? 0 : static_cast<uint8_t>(1 + (number - 3) / 4);
}

static uint8_t tyreRow(uint8_t number) {
  return number <= 2 ? (number == 1 ? 0 : 3) :
         static_cast<uint8_t>((number - 3) % 4);
}

static void formatTyreId(uint8_t number, char *out, size_t capacity) {
  const uint8_t axle = tyreAxle(number);
  const char letter = static_cast<char>('A' + tyreRow(number));
  snprintf(out, capacity, "%u%c", static_cast<unsigned>(axle + 1), letter);
}

static const char *tyreGroup(uint8_t axle) {
  if (axle == 0) return "STEER";
  if (axle <= 2) return "DRIVE";
  if (axle <= 5) return "TRAILER 1";
  if (axle <= 7) return "DOLLY";
  return "TRAILER 2";
}

static const char *tyrePosition(uint8_t number) {
  if (number == 1) return "RIGHT SINGLE";
  if (number == 2) return "LEFT SINGLE";
  switch (tyreRow(number)) {
    case 0: return "RIGHT OUTER";
    case 1: return "RIGHT INNER";
    case 2: return "LEFT INNER";
    default: return "LEFT OUTER";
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
  // Full left-pointing arrow and word remain within the original hitbox.
  fillRect(511, 47, 35, 6, WHITE);
  fillRect(515, 43, 8, 6, WHITE);
  fillRect(519, 39, 7, 6, WHITE);
  fillRect(515, 51, 8, 6, WHITE);
  fillRect(519, 55, 7, 6, WHITE);
  drawText(552, 43, "BACK", 2, WHITE);
}

static void drawDimIcon() {
  // Match the Back arrow's visual size inside the same-size button.
  const int centerX = SLEEP_BUTTON_X + SLEEP_BUTTON_W / 2;
  const int centerY = SLEEP_BUTTON_Y + SLEEP_BUTTON_H / 2;
  fillCircle(centerX, centerY, 16, WHITE);
  fillCircle(centerX + 6, centerY - 6, 14, BG);
}

static void clearPinInput() {
  volatile char *entry = pinInput;
  for (size_t i = 0; i < sizeof(pinInput); ++i) entry[i] = 0;
  pinLength = 0;
}

static bool pinDigestFor(const uint8_t salt[16], const char digits[7],
                         uint8_t digest[32]) {
  uint8_t material[22];
  memcpy(material, salt, 16);
  memcpy(material + 16, digits, 6);
  const bool okay = mbedtls_sha256(material, sizeof(material), digest, 0) == 0;
  volatile uint8_t *secret = material;
  for (size_t i = 0; i < sizeof(material); ++i) secret[i] = 0;
  return okay;
}

static bool samePinDigest(const uint8_t a[32], const uint8_t b[32]) {
  uint8_t difference = 0;
  for (size_t i = 0; i < 32; ++i) difference |= a[i] ^ b[i];
  return difference == 0;
}

static void loadPinRecord() {
  clearPinInput();
  pinPrefsReady = pinPrefs.begin("dashlock", false);
  if (!pinPrefsReady) {
    pinUiState = PinUiState::StorageError;
    return;
  }
  if (!pinPrefs.isKey("record")) {
    pinUiState = PinUiState::SetupFirst;
    return;
  }
  if (pinPrefs.getBytesLength("record") != sizeof(pinRecord) ||
      pinPrefs.getBytes("record", &pinRecord, sizeof(pinRecord)) != sizeof(pinRecord) ||
      pinRecord.version != 1) {
    pinUiState = PinUiState::StorageError;
    return;
  }
  if (pinPrefs.isKey("enabled")) {
    if (pinPrefs.getType("enabled") != PT_U8) {
      pinUiState = PinUiState::StorageError;
      return;
    }
    const uint8_t enabled = pinPrefs.getUChar("enabled", 0xFF);
    if (enabled > 1) {
      pinUiState = PinUiState::StorageError;
      return;
    }
    pinLockEnabled = enabled == 1;
  } else pinLockEnabled = true;
  pinUiState = pinLockEnabled ? PinUiState::Unlock : PinUiState::Unlocked;
}

static void drawPinEntry(const char *prompt) {
  drawText(211, 117, prompt, 2, WHITE);
  for (uint8_t i = 0; i < 6; ++i)
    drawText(275 + i * 44, 155, i < pinLength ? "*" : "_", 3,
             i < pinLength ? CYAN : MUTED);
  const char *notice = pinNotice == PinNotice::NeedSix ? "ENTER SIX DIGITS" :
                       pinNotice == PinNotice::Mismatch ? "PINS DID NOT MATCH" :
                       pinNotice == PinNotice::Wrong ? "INCORRECT PIN" :
                       pinNotice == PinNotice::Wait ? "WAIT 30 SECONDS" : "";
  if (*notice) drawText(239, 194, notice, 2, AMBER);
  static constexpr char keys[4][3] = {{'1','2','3'}, {'4','5','6'},
                                       {'7','8','9'}, {'<','0','>'}};
  for (int row = 0; row < 4; ++row) {
    for (int column = 0; column < 3; ++column) {
      int x = 240 + column * 108;
      int y = 224 + row * 52;
      const bool flashing = keyFlashMatches(KeyFlashKind::Pin, x, y, 96, 43);
      const uint16_t edge = keys[row][column] == '>' ? GREEN : CYAN;
      drawOutlineButton(x, y, 96, 43, flashing ? WHITE : edge);
      if (flashing && keyFlashPhase == 1)
        fillRoundRect(x + 3, y + 3, 90, 37, 7, rgb565(39, 57, 82));
      const char *label = keys[row][column] == '<' ? "DEL" :
                          keys[row][column] == '>' ? "OK" : nullptr;
      char digit[2] = {keys[row][column], '\0'};
      drawText(x + (label ? 26 : 40), y + 11, label ? label : digit, 2,
               keys[row][column] == '>' ? GREEN : WHITE);
    }
  }
}

static void drawPinScreen() {
  fillRect(0, 0, W, H, BG);
  drawText(32, 36, "SCREEN LOCK", 3, WHITE);
  drawOutlineButton(SLEEP_BUTTON_X, SLEEP_BUTTON_Y,
                    SLEEP_BUTTON_W, SLEEP_BUTTON_H, CYAN);
  drawDimIcon();
  drawCard3D(160, 101, 480, 350);
  if (pinUiState == PinUiState::StorageError) {
    drawText(203, 155, "PIN STORAGE ERROR", 3, AMBER);
    drawText(204, 209, "ACCESS LOCKED", 2, WHITE);
    drawText(204, 243, "RESTART OR SERVICE DEVICE", 2, MUTED);
    return;
  }
  drawPinEntry(pinUiState == PinUiState::SetupFirst ? "SET A 6-DIGIT PIN" :
               pinUiState == PinUiState::SetupConfirm ? "CONFIRM YOUR PIN" :
               "ENTER PIN");
}

static const char *tripDisplayName(uint8_t index) {
  if (index == 0) return "REFUEL TRIP";
  if (index < 3 && tripNames.name[index][0]) return tripNames.name[index];
  switch (index) {
    case 0: return "REFUEL TRIP";
    case 1: return "POINT TO POINT 1";
    case 2: return "POINT TO POINT 2";
    default: return "LIFETIME";
  }
}

static char *tripLocation(uint8_t index, bool from) {
  if (index == 0) return from ? refuelLocations.from : refuelLocations.to;
  if (index < 3) return from ? tripExtras.from[index - 1] :
                               tripExtras.to[index - 1];
  return nullptr;
}

static const char *pageTitle(Page page) {
  switch (page) {
    case Page::Home: return "ENGINE DASHBOARD";
    case Page::TripEconomy: return "TRIP & ECONOMY";
    case Page::TripDetail: return tripDisplayName(selectedTrip);
    case Page::TripLocationKeyboard:
      return tripNameEditing ? "ENTER TRIP NAME" :
             tripLocationFrom ? "ENTER FROM LOCATION" : "ENTER TO LOCATION";
    case Page::Engine: return "ENGINE";
    case Page::EnginePicker: return "SELECT PARAMETER";
    case Page::Aftertreatment: return "AFTERTREATMENT";
    case Page::UdaDetail: return "UDA STATUS";
    case Page::UdaTools: return "UDA TOOLS";
    case Page::UdaDoserSampling: return "DOSE SAMPLING";
    case Page::TyreManagement: return "TYRE MANAGEMENT";
    case Page::TyreUnit: return tyreUnitName(selectedTyreUnit);
    case Page::TyreDetail: {
      static char title[20];
      char id[5];
      formatTyreId(selectedTyre, id, sizeof(id));
      snprintf(title, sizeof(title), "TYRE %s", id);
      return title;
    }
    case Page::TyreConfirm: return "CONFIRM TYRE CHANGE";
    case Page::Connections: return "CONNECTIONS";
    case Page::Update: return "WIRELESS UPDATE";
    case Page::TyreSyncPair: return "TYRE WEBSITE SETUP";
    case Page::Storage: return "STORAGE";
    case Page::LogFiles: return "LOGS";
    case Page::Maintenance: return "MAINTENANCE";
    case Page::MaintenanceDetail: return MAINTENANCE_NAMES[selectedMaintenanceItem];
    case Page::Settings: return "SETTINGS";
    case Page::FuelCorrection: return "FUEL CORRECTION";
    case Page::DefCorrection: return "DEF CORRECTION";
    case Page::DefRefill: return defRefillAction == storage_log::DefAction::TopUp ?
        "DEF TOP UP" : "DEF FULL REFILL";
    case Page::DefReview: return "AUTO DEF CORRECTION";
    case Page::RefuelPrompt: return
        refuelProgress == RefuelProgress::FactorReview ||
        refuelProgress == RefuelProgress::FactorSave ?
        "AUTO FUEL CORRECTION" : "REFUELLING TRIP RESET";
    case Page::TripResetChoice: return "RESET TRIP";
    case Page::TyreSettings: return "TYRE LIFE SETTINGS";
    case Page::ScreenLock: return "SCREEN LOCK";
    case Page::NumberEntry: return numberTarget == NumberTarget::TyreLife ?
        "ENTER TYRE LIFE KM" : numberTarget == NumberTarget::FuelFactor ?
        "ENTER FUEL FACTOR" : numberTarget == NumberTarget::DefFactor ?
        "ENTER DEF FACTOR" : numberTarget == NumberTarget::DefPumpLitres ?
        "ENTER DEF LITRES" : numberTarget == NumberTarget::StartOdometer ?
        "ENTER START ODOMETER" : numberTarget == NumberTarget::TopUpLitres ?
        "ENTER TOP UP LITRES" : numberTarget == NumberTarget::MaintenanceDate ?
        "ENTER SERVICE DATE" : numberTarget == NumberTarget::MaintenanceLastOdo ?
        "ENTER LAST SERVICE ODO" : numberTarget == NumberTarget::MaintenanceDueOdo ?
        "ENTER NEXT DUE ODO" : "ENTER PUMP LITRES";
    case Page::WifiScan: return "SELECT WI-FI";
    case Page::WifiKeyboard: return wifiEnteringSsid ? "ENTER NETWORK NAME" : "ENTER WI-FI PASSWORD";
    case Page::Diagnostics: return "DIAGNOSTICS";
    case Page::DiagnosticsHistoryDetail: return "SAVED SCAN DETAIL";
    case Page::DiagnosticsClear: return "CLEAR FAULTS";
    case Page::DiagnosticsConfirm: return "CONFIRM CLEAR";
  }
  return "DASHBOARD";
}

static bool tyreToolbarPage() {
  return currentPage == Page::TyreManagement || currentPage == Page::TyreUnit ||
         currentPage == Page::TyreDetail;
}

static bool canTrafficFresh(uint32_t now) {
  return canReady && canState == TWAI_STATE_RUNNING && canLastRxMs &&
         now - canLastRxMs <= 3000;
}

static bool canDotVisible() {
  return !(tyreToolbarPage() && tyrePickMode != TyrePickMode::None);
}

static int headerTitleScale() {
  return strlen(pageTitle(currentPage)) > 23 ? 2 : 3;
}

static int headerCanDotX() {
  return min(450, 36 + static_cast<int>(strlen(pageTitle(currentPage))) *
                    6 * headerTitleScale());
}

static void drawStatusDots(uint32_t now) {
  if (!canDotVisible()) {
    lastCanDotState = -1;
    lastSdDotState = -1;
    return;
  }
  const int canX = headerCanDotX();
  const int sdX = canX + 25;
  fillRect(canX - 10, 20, 21, 21, BG);
  fillCircle(canX, 30, 9, MUTED);
  const bool receiving = canTrafficFresh(now);
  fillCircle(canX, 30, 7, receiving ? STATUS_DOT_GREEN : STATUS_DOT_RED);
  fillRect(sdX - 10, 20, 21, 21, BG);
  fillCircle(sdX, 30, 9, MUTED);
  const bool mounted = sdMounted.load();
  fillCircle(sdX, 30, 7, mounted ? STATUS_DOT_GREEN : STATUS_DOT_RED);
  lastCanDotState = receiving ? 1 : 0;
  lastSdDotState = mounted ? 1 : 0;
}

static void drawHeader() {
  const bool selectingTyres = tyreToolbarPage() && tyrePickMode != TyrePickMode::None;
  if (!selectingTyres)
    drawText(24, 19, pageTitle(currentPage), headerTitleScale(), WHITE);
  drawStatusDots(millis());
  const char *subtitle = currentPage == Page::Home ?
                         (homePage == 0 ? "SELECT AN AREA" :
                          homePage == 1 ? "MORE AREAS" :
                          "MAINTENANCE & MORE") :
                         currentPage == Page::TripEconomy ?
                         "TAP A CARD TO VIEW DETAILS" :
                         currentPage == Page::TripDetail ?
                         (selectedTrip == 3 ? "ECM TOTALS / ODOMETER / KM PER LITRE" :
                          "DISTANCE / FUEL / ECONOMY") :
                         currentPage == Page::TripLocationKeyboard ?
                         (tripNameEditing ? "TYPE NAME / TAP SAVE" :
                          "TYPE LOCATION / TAP SAVE") :
                         currentPage == Page::Engine ? "TAP WINDOW TO CHOOSE PARAMETER" :
                         currentPage == Page::Aftertreatment ? "LIVE NOx / DEF / UDA STATUS" :
                         currentPage == Page::UdaDetail ? "UDA REPORTED MODE / CIRCUIT STATUS" :
                          currentPage == Page::UdaTools ? "CONNECT / TEST / DOSE / STATUS" :
                          currentPage == Page::UdaDoserSampling ?
                         "PLACEHOLDER / NO CONTROLS YET" :
                         currentPage == Page::TyreManagement ?
                         (tyreOverviewPage == 0 ?
                          "STEER, DRIVE, TRAILER 1" :
                          "DOLLY, TRAILER 2") :
                         currentPage == Page::TyreUnit ?
                         "Crayon and Helmet mode" :
                         currentPage == Page::TyreDetail ?
                         "INDIVIDUAL TYRE FOLDER" :
                         currentPage == Page::TyreConfirm ?
                         "REVIEW AND HOLD TO CONFIRM" :
                         currentPage == Page::EnginePicker ? "TAP A PARAMETER FOR THIS WINDOW" :
                          currentPage == Page::Connections ? "UPDATE / WI-FI / TYRE WEBSITE" :
                          currentPage == Page::Update ? "CHECK AND INSTALL RELEASES OVER WI-FI" :
                          currentPage == Page::TyreSyncPair ? "PAIR FROM A PC ON THE SAME WI-FI" :
                          currentPage == Page::Storage ? "SD CARD SPACE / FILE CATEGORIES" :
                          currentPage == Page::LogFiles ? "ODOMETER / TRIP / TYRE / DEF LOGS" :
                          currentPage == Page::Maintenance ? "TAP A SERVICE RECORD TO EDIT" :
                          currentPage == Page::MaintenanceDetail ?
                          "LAST SERVICE / NEXT DUE ODOMETER" :
                          currentPage == Page::Settings ? "CHOOSE A SETTINGS FOLDER" :
                          currentPage == Page::FuelCorrection ? "ADJUST TRIP FUEL CORRECTION" :
                          currentPage == Page::DefCorrection ? "ADJUST DEF ESTIMATE CORRECTION" :
                          currentPage == Page::DefRefill ?
                          (defRefillAction == storage_log::DefAction::TopUp ?
                           "TOP UP LEAVES THE DEF INTERVAL RUNNING" :
                           "SAME-LEVEL FULL REFILLS FOR CALIBRATION") :
                          currentPage == Page::DefReview ?
                          "REVIEW THE PROPOSED DEF FACTOR" :
                          currentPage == Page::RefuelPrompt ?
                          (refuelProgress == RefuelProgress::FactorReview ?
                           "REVIEW AUTO FUEL FACTOR" :
                           "ENTER PUMP LITRES OR SKIP THIS FILL") :
                          currentPage == Page::TripResetChoice ? "CHOOSE THE TRIP START READING" :
                          currentPage == Page::TyreSettings ? "SET TYRE LIFE KM FOR EACH UNIT" :
                          currentPage == Page::ScreenLock ? "LOCK ON RESTART / PIN SETTINGS" :
                          currentPage == Page::NumberEntry ?
                          (numberTarget == NumberTarget::PumpLitres ?
                           "TYPE FINAL FILL LITRES" :
                           numberTarget == NumberTarget::TopUpLitres ?
                           "TOP UP DOES NOT RESET THE TRIP" :
                           numberTarget == NumberTarget::DefPumpLitres ?
                           "ENTER ACTUAL DEF ADDED" :
                           numberTarget == NumberTarget::StartOdometer ?
                           "ENTER A WHOLE KM FROM THE SD LOG" :
                           numberTarget == NumberTarget::MaintenanceDate ?
                           "DDMMYYYY / 0 CLEARS DATE" :
                           (numberTarget == NumberTarget::MaintenanceLastOdo ||
                            numberTarget == NumberTarget::MaintenanceDueOdo) ?
                           "WHOLE KM / 0 CLEARS FIELD" :
                           "TYPE A VALUE AND TAP SAVE") :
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
  if (!selectingTyres) drawText(24, 57, subtitle, 2, MUTED);
  if (currentPage != Page::Home && !selectingTyres) {
    drawOutlineButton(490, 15, 118, 70, GREEN);
    bool back = currentPage == Page::Connections ||
                currentPage == Page::Update ||
                currentPage == Page::TyreSyncPair ||
                currentPage == Page::EnginePicker ||
                currentPage == Page::UdaDetail ||
                currentPage == Page::UdaTools ||
                currentPage == Page::UdaDoserSampling ||
                currentPage == Page::FuelCorrection ||
                currentPage == Page::DefCorrection ||
                currentPage == Page::DefRefill ||
                currentPage == Page::DefReview ||
                currentPage == Page::RefuelPrompt ||
                currentPage == Page::TripResetChoice ||
                currentPage == Page::TyreSettings ||
                currentPage == Page::MaintenanceDetail ||
                currentPage == Page::ScreenLock ||
                currentPage == Page::NumberEntry ||
                currentPage == Page::TyreConfirm ||
                currentPage == Page::TripDetail ||
                currentPage == Page::TripLocationKeyboard ||
                currentPage == Page::WifiScan || currentPage == Page::WifiKeyboard ||
                currentPage == Page::TyreUnit ||
                currentPage == Page::TyreDetail ||
                currentPage == Page::LogFiles ||
                currentPage == Page::DiagnosticsHistoryDetail ||
                currentPage == Page::DiagnosticsClear ||
                currentPage == Page::DiagnosticsConfirm;
    if (back) drawBackIcon();
    else drawHomeIcon();
  }
  // Tyre selection occupies the former DIM position on tyre maps/folders.
  if (!tyreToolbarPage()) {
    drawOutlineButton(SLEEP_BUTTON_X, SLEEP_BUTTON_Y,
                      SLEEP_BUTTON_W, SLEEP_BUTTON_H, CYAN);
    drawDimIcon();
  }
  drawText(735, 90, "V", 1, MUTED);
  drawText(741, 90, APP_VERSION, 1, MUTED);
}

static constexpr int HOME_TILE_X[2] = {20, 410};
static constexpr int HOME_TILE_Y[2] = {102, 235};
static constexpr int HOME_TILE_W = 370;
static constexpr int HOME_TILE_H = 120;
// Ten percent smaller than the original 235 x 100 buttons, centred in place.
static constexpr int HOME_NAV_Y = 365;
static constexpr int HOME_NAV_H = 90;
static constexpr int HOME_NAV_W = 212;
static constexpr int HOME_PREV_X = 32;
static constexpr int HOME_NEXT_X = 557;
static constexpr int STORAGE_RECHECK_X = 560;
static constexpr int STORAGE_RECHECK_Y = 339;
static constexpr int STORAGE_RECHECK_W = 200;
static constexpr int STORAGE_RECHECK_H = 38;

static void drawFolderCard(int x, int y, const char *title, const char *description,
                           uint16_t accent) {
  drawCard3D(x, y, HOME_TILE_W, HOME_TILE_H);
  drawText(x + 20, y + 25, title, 3, accent);
  drawText(x + 20, y + 76, description, 2, MUTED);
  drawText(x + HOME_TILE_W - 38, y + 58, ">", 3, accent);
}

static void drawHomeStatic() {
  if (homePage == 0) {
    drawFolderCard(HOME_TILE_X[0], HOME_TILE_Y[0], "TRIP & ECONOMY", "FUEL / DIST / KM/L", CYAN);
    drawFolderCard(HOME_TILE_X[1], HOME_TILE_Y[0], "ENGINE", "LIVE ENGINE DATA", GREEN);
    drawFolderCard(HOME_TILE_X[0], HOME_TILE_Y[1], "AFTERTREATMENT", "DEF / NOx DATA", AMBER);
    drawFolderCard(HOME_TILE_X[1], HOME_TILE_Y[1], "DIAGNOSTICS", "FAULTS / SERVICE", WHITE);
  } else if (homePage == 1) {
    drawFolderCard(HOME_TILE_X[0], HOME_TILE_Y[0], "CONNECTION", "UPDATE / WI-FI", CYAN);
    drawFolderCard(HOME_TILE_X[1], HOME_TILE_Y[0], "TYRE MANAGEMENT", "TYRE LIFE / POSITIONS", GREEN);
    drawFolderCard(HOME_TILE_X[0], HOME_TILE_Y[1], "STORAGE", "SD / FILES / LOGS", AMBER);
    drawFolderCard(HOME_TILE_X[1], HOME_TILE_Y[1], "SETTINGS", "FUEL / TYRE OPTIONS", WHITE);
  } else {
    drawFolderCard(HOME_TILE_X[0], HOME_TILE_Y[0], "MAINTENANCE", "SERVICE RECORDS", CYAN);
    drawCard3D(HOME_TILE_X[1], HOME_TILE_Y[0], HOME_TILE_W, HOME_TILE_H);
    drawCard3D(HOME_TILE_X[0], HOME_TILE_Y[1], HOME_TILE_W, HOME_TILE_H);
    drawCard3D(HOME_TILE_X[1], HOME_TILE_Y[1], HOME_TILE_W, HOME_TILE_H);
  }
  drawOutlineButton(HOME_PREV_X, HOME_NAV_Y, HOME_NAV_W, HOME_NAV_H,
                    homePage == 0 ? CARD : CYAN);
  drawOutlineButton(HOME_NEXT_X, HOME_NAV_Y, HOME_NAV_W, HOME_NAV_H,
                    homePage == 2 ? CARD : CYAN);
  drawText(83, HOME_NAV_Y + 34, "< PREV", 3,
           homePage == 0 ? MUTED : CYAN);
  drawText(609, HOME_NAV_Y + 34, "NEXT >", 3,
           homePage == 2 ? MUTED : CYAN);
  drawPageDots(400, HOME_NAV_Y + HOME_NAV_H / 2, homePage, 3);
}

static void formatTripFuelFactor(uint32_t ppm, char *out, size_t size) {
  snprintf(out, size, "%lu.%05lu",
           static_cast<unsigned long>(ppm / 1000000),
           static_cast<unsigned long>((ppm % 1000000) / 10));
}

static void drawSettingsButton(int x, int y, int w, int h,
                               const char *label, uint16_t accent) {
  drawOutlineButton(x, y, w, h, accent);
  drawText(x + (w - static_cast<int>(strlen(label)) * 12) / 2,
           y + (h - 14) / 2, label, 2, accent);
}

static void drawSettingsHubStatic() {
  drawFolderCard(HOME_TILE_X[0], HOME_TILE_Y[0],
                 "FUEL CORRECTION", "TRIP FUEL FACTOR", CYAN);
  drawFolderCard(HOME_TILE_X[1], HOME_TILE_Y[0],
                 "TYRE MANAGEMENT", "LIFE LIMITS", GREEN);
  drawFolderCard(HOME_TILE_X[0], HOME_TILE_Y[1],
                 "SCREEN LOCK", "ON / OFF + PIN", AMBER);
  drawFolderCard(HOME_TILE_X[1], HOME_TILE_Y[1],
                 "DEF CORRECTION", "REFILL CALIBRATION", CYAN);
}

static void drawConnectionsStatic() {
  drawFolderCard(HOME_TILE_X[0], HOME_TILE_Y[0],
                 "UPDATE", "CHECK / INSTALL", CYAN);
  drawFolderCard(HOME_TILE_X[1], HOME_TILE_Y[0],
                 "WIFI", "SET OR CHANGE NETWORK", GREEN);
  drawOutlineButton(20, 365, 760, 84, CYAN);
  drawText(219, 393, "TYRE WEBSITE SETUP", 2, CYAN);
}

static void drawTyreSyncPairStatic() {
  drawCard3D(80, 103, 640, 340);
  drawText(116, 130, "SET UP FROM A PC ON THIS WI-FI", 2, WHITE);
  char deviceId[32];
  snprintf(deviceId, sizeof(deviceId), "DEVICE %016llX",
           static_cast<unsigned long long>(ESP.getEfuseMac()));
  drawText(116, 174, deviceId, 2, MUTED);
  if (tyrePairCode && static_cast<int32_t>(millis() - tyrePairExpiresMs) < 0) {
    char code[16];
    snprintf(code, sizeof(code), "%06lu",
             static_cast<unsigned long>(tyrePairCode));
    drawText(304, 231, code, 3, CYAN);
    drawText(116, 296, "ENTER THIS CODE WITH SERVER URL + TOKEN", 1, WHITE);
  } else {
    drawText(238, 231,
             tyrePairNotice[0] ? tyrePairNotice : "CODE EXPIRED", 2,
             tyrePairNotice[0] ? GREEN : AMBER);
  }
  drawOutlineButton(220, 352, 360, 62, CYAN);
  drawText(322, 374, "NEW CODE", 2, CYAN);
}

static void drawConnectionsStatusLive() {
  const ota::Snapshot state = ota::snapshot();
  char buf[96];
  drawCard3D(20, 243, 760, 112);
  drawText(42, 259, "WI-FI STATUS", 2, CYAN);
  snprintf(buf, sizeof(buf), "%.32s / %s",
           state.wifi[0] ? state.wifi : "NO NETWORK SET",
           state.connected ? "CONNECTED" : "OFFLINE");
  drawText(42, 289, buf, 2, state.connected ? GREEN : WHITE);
  drawText(42, 321, updatePagePending ?
           "PAUSING WEBSITE TRAFFIC FOR UPDATE" : state.status, 1,
           state.phase == ota::Phase::Failed ? AMBER : MUTED);
}

static void drawScreenLockStatic() {
  drawCard3D(160, 101, 480, 350);
  if (lockSettingsFlow == LockSettingsFlow::None) {
    drawText(211, 137, pinLockEnabled ? "SCREEN LOCK ON" : "SCREEN LOCK OFF", 3,
             pinLockEnabled ? GREEN : AMBER);
    drawText(211, 193, pinLockEnabled ? "PIN NEEDED AFTER RESTART" :
             "NO PIN NEEDED AFTER RESTART", 2, WHITE);
    drawSettingsButton(211, 268, 378, 65,
                       pinLockEnabled ? "TURN OFF" : "TURN ON", CYAN);
    if (lockSettingsMessage[0])
      drawText(211, 360, lockSettingsMessage, 1,
               strstr(lockSettingsMessage, "FAILED") ? AMBER : GREEN);
    return;
  }
  drawPinEntry(lockSettingsFlow == LockSettingsFlow::VerifyDisable ?
               "ENTER CURRENT PIN" :
               lockSettingsFlow == LockSettingsFlow::SetupFirst ?
               "SET A NEW 6-DIGIT PIN" : "CONFIRM NEW PIN");
}

static void drawTyreSettingsStatic() {
  drawCard3D(20, 108, 760, 270);
  if (!tyre_state::ready()) {
    drawText(42, 142, "TYRE STORAGE UNAVAILABLE", 2, AMBER);
    drawText(42, 176, "NO TYRE DATA CAN BE CHANGED", 2, MUTED);
    return;
  }
  for (uint8_t group = 0; group < tyre_state::kGroups; ++group) {
    const int y = TYRE_LIFE_ROW_Y + group * TYRE_LIFE_ROW_STEP;
    fillRoundRect(30, y, 740, 47, 9, rgb565(31, 45, 66));
    drawText(42, y + 14, TYRE_LIFE_GROUP_NAMES[group], 2, WHITE);
    char value[20];
    snprintf(value, sizeof(value), "%lu KM",
             static_cast<unsigned long>(tyre_state::lifeKm(group)));
    drawText(267, y + 14, value, 2, CYAN);
    drawText(619, y + 14, "EDIT >", 2, GREEN);
  }
  drawText(24, 403, "TAP A UNIT TO ENTER ITS LIFE LIMIT", 2, MUTED);
  if (tyreSettingsNotice[0])
    drawText(24, 441, tyreSettingsNotice, 2,
             tyreSettingsSaveOk ? GREEN : AMBER);
}

static void drawFuelCorrectionStatic() {
  drawCard3D(20, 108, 760, 270);
  char active[16];
  formatTripFuelFactor(tripFuelFactorPpm, active, sizeof(active));
  drawText(42, 128, "ACTIVE TRIP FUEL FACTOR", 2, MUTED);
  drawText(42, 159, active, 4, WHITE);
  const char *status = fuelAutoReviewReady ? "AUTO FACTOR READY" :
      fuelAutoScanRunning ? "SCANNING TRIP LOG" :
      fuelAutoScanWanted && autoFuelCorrectionEnabled ? "WAITING FOR SD LOG" :
      settingsNotice == SettingsNotice::Saved ? "SAVED" :
      settingsNotice == SettingsNotice::StorageError ? "SAVE FAILED" :
      settingsNotice == SettingsNotice::TripSaveError ? "TRIP SAVE FAILED" :
      "RANGE 0.90000-1.20000";
  drawText(448, 177, status, 1,
           fuelAutoReviewReady || fuelAutoScanRunning ||
           settingsNotice == SettingsNotice::StorageError ||
           settingsNotice == SettingsNotice::TripSaveError ? AMBER : MUTED);
  drawSettingsButton(42, 223, 340, 65, "ENTER FACTOR", CYAN);
  drawSettingsButton(410, 223, 348, 65,
                     autoFuelCorrectionEnabled ? "AUTO CORRECTION ON" :
                     "AUTO CORRECTION OFF", autoFuelCorrectionEnabled ? GREEN : MUTED);
  if (fuelAutoReviewReady) {
    char suggested[16];
    formatTripFuelFactor(fuelHistory.suggestedPpm, suggested, sizeof(suggested));
    char line[64];
    snprintf(line, sizeof(line), "PROPOSED %s / TAP TO REVIEW", suggested);
    drawText(42, 315, line, 2, GREEN);
  } else if (autoFuelCorrectionEnabled &&
             fuelHistory.status == storage_log::TripFuelHistoryStatus::Insufficient) {
    drawText(42, 315, "AUTO NEEDS TWO FULL REFILL RECORDS", 2, AMBER);
  } else if (autoFuelCorrectionEnabled &&
             fuelHistory.status == storage_log::TripFuelHistoryStatus::Ready &&
             fuelHistory.latestSampleRefuelId <=
                 autoHistoryMarker.activationAfterId) {
    drawText(42, 315, "WAITING FOR NEXT FULL REFILL + PUMP LITRES", 2, MUTED);
  } else if (autoFuelCorrectionEnabled &&
             (fuelHistory.status == storage_log::TripFuelHistoryStatus::Invalid ||
              fuelHistory.status == storage_log::TripFuelHistoryStatus::TooLarge ||
              fuelHistory.status == storage_log::TripFuelHistoryStatus::IoError)) {
    drawText(42, 315, "TRIP LOG SCAN FAILED / FACTOR KEPT", 2, AMBER);
  } else drawText(42, 315, "FACTOR APPLIES TO ALL TRIP FUEL TOTALS", 2, MUTED);
  char summary[72];
  snprintf(summary, sizeof(summary),
           "AUTO HISTORY: %lu FULL FILLS / %lu SAMPLES / %lu TOP UPS",
           static_cast<unsigned long>(fuelHistory.logicalRefuels),
           static_cast<unsigned long>(fuelHistory.usableIntervals),
           static_cast<unsigned long>(fuelHistory.logicalTopUps));
  drawText(42, 342, summary, 1, MUTED);
}

static void drawDefCorrectionStatic() {
  drawCard3D(20, 108, 760, 270);
  char factor[16];
  formatTripFuelFactor(defFactorPpm, factor, sizeof(factor));
  drawText(42, 128, "ACTIVE DEF ESTIMATE FACTOR", 2, MUTED);
  drawText(42, 159, factor, 4, WHITE);
  drawText(449, 177, "RANGE 0.50000-2.00000", 1, MUTED);
  drawSettingsButton(42, 223, 340, 65, "ENTER FACTOR", CYAN);
  drawSettingsButton(410, 223, 348, 65,
                     autoDefCorrectionEnabled ? "AUTO CORRECTION ON" :
                     "AUTO CORRECTION OFF",
                     autoDefCorrectionEnabled ? GREEN : MUTED);
  if (defAutoReviewReady) {
    formatTripFuelFactor(defHistory.suggestedPpm, factor, sizeof(factor));
    char line[64];
    snprintf(line, sizeof(line), "PROPOSED %s / TAP TO REVIEW", factor);
    drawText(42, 315, line, 2, GREEN);
  } else if (autoDefCorrectionEnabled &&
             defHistory.status == storage_log::DefHistoryStatus::Insufficient)
    drawText(42, 315, "AUTO NEEDS TWO FULL DEF REFILLS", 2, AMBER);
  else if (autoDefCorrectionEnabled && defHistoryScanRunning)
    drawText(42, 315, "SCANNING DEF LOG", 2, CYAN);
  else drawText(42, 315, "UDA RATE IS ESTIMATED / REVIEW EACH FACTOR", 2, MUTED);
  char summary[80];
  snprintf(summary, sizeof(summary),
           "AUTO HISTORY: %lu FULL FILLS / %lu SAMPLES / %lu TOP UPS",
           static_cast<unsigned long>(defHistory.fullRefills),
           static_cast<unsigned long>(defHistory.usableIntervals),
           static_cast<unsigned long>(defHistory.topUps));
  drawText(42, 343, summary, 1, MUTED);
  if (defNotice[0]) drawText(42, 387, defNotice, 1, AMBER);
}

static bool lifespanDistanceFresh(uint32_t now);

static void drawDefRefillStatic() {
  drawCard3D(20, 108, 760, 270);
  char line[80];
  if (defAutoReviewReady &&
      ((defRefillCompleted && defReviewOnRefill) ||
       currentPage == Page::DefReview)) {
    drawText(42, 128, "DEF REFILL SAVED / REVIEW CALIBRATION", 2, GREEN);
    snprintf(line, sizeof(line), "UDA %.3f L / PUMP %.3f L",
             defHistory.totalRawMl / 1000.0, defHistory.totalPumpMl / 1000.0);
    drawText(42, 169, line, 2, WHITE);
    char factor[16];
    formatTripFuelFactor(defHistory.suggestedPpm, factor, sizeof(factor));
    snprintf(line, sizeof(line), "PROPOSED FACTOR %s", factor);
    drawText(42, 205, line, 2, CYAN);
    drawSettingsButton(42, 264, 340, 55, "APPLY FACTOR", GREEN);
    drawSettingsButton(410, 264, 348, 55, "KEEP CURRENT", CYAN);
  } else if (defRefillCompleted) {
    drawText(42, 142, defRefillAction == storage_log::DefAction::TopUp ?
             "DEF TOP UP SAVED" : "DEF FULL REFILL SAVED", 3, GREEN);
    drawText(42, 194, autoDefCorrectionEnabled ?
             "AUTO CALIBRATION WILL BE REVIEWED IF READY" :
             "CURRENT DEF FACTOR KEPT", 1, MUTED);
    drawSettingsButton(42, 264, 716, 55, "BACK TO AFTERTREATMENT", CYAN);
  } else if (defIntent.version == 1) {
    drawText(42, 145, "SAVING DEF EVENT TO SD", 3, AMBER);
    drawText(42, 195, "DEF COUNTER IS KEPT UNTIL LOG IS CONFIRMED", 1, MUTED);
    drawText(42, 238, defNotice[0] ? defNotice : "RETRYING SD WRITER", 1, AMBER);
  } else {
    drawText(42, 128, defRefillAction == storage_log::DefAction::TopUp ?
             "TOP UP / TRIP CONTINUES" : "FULL REFILL / RESET DEF INTERVAL",
             2, CYAN);
    snprintf(line, sizeof(line), "RAW UDA ESTIMATE %.3f L",
             trip.defEstimatedLiters);
    drawText(42, 169, line, 2, WHITE);
    if (lifespanDistanceFresh(millis()))
      snprintf(line, sizeof(line), "ECM ODO %.3f KM / LIVE",
               cumulativeAnchors.distanceRaw * 0.005);
    else snprintf(line, sizeof(line), "ECM ODO STALE / TURN KEY ON");
    drawText(42, 203, line, 2, MUTED);
    drawSettingsButton(42, 264, 340, 55,
                       defPumpReady ? "EDIT DEF LITRES" : "ENTER DEF LITRES", CYAN);
    if (defRefillAction == storage_log::DefAction::FullRefill)
      drawSettingsButton(410, 264, 348, 55,
                         defPumpReady ? "SAVE & RESET" : "SKIP & RESET",
                         defPumpReady ? GREEN : AMBER);
    else if (defPumpReady)
      drawSettingsButton(410, 264, 348, 55, "SAVE TOP UP", GREEN);
    if (defPumpReady) {
      snprintf(line, sizeof(line), "ACTUAL PUMPED %.3f L", defPumpLitres);
      drawText(42, 337, line, 2, WHITE);
    }
    if (defNotice[0]) drawText(42, 384, defNotice, 1, AMBER);
  }
}

static void drawRefuelPromptStatic() {
  drawCard3D(20, 108, 760, 270);
  char line[64];
  char factor[16];
  formatTripFuelFactor(tripFuelFactorPpm, factor, sizeof(factor));
  snprintf(line, sizeof(line), "CURRENT FACTOR %s", factor);
  drawText(42, 123, line, 2, WHITE);
  if (refuelProgress == RefuelProgress::ResetSave) {
    drawText(42, 159, "REFILL SAVED / TRIP RESET PENDING", 2, AMBER);
    drawText(42, 190, "RETRY THE TRIP RESET", 2, MUTED);
    drawSettingsButton(42, 264, 340, 55, "RETRY RESET", CYAN);
  } else if (refuelProgress == RefuelProgress::HistoryScan) {
    drawText(42, 159, "TRIP SAVED / READING FUEL HISTORY", 2, CYAN);
    drawText(42, 190, "FACTOR STAYS PUT UNTIL REVIEWED", 2, MUTED);
    drawSettingsButton(42, 264, 340, 55, "CONTINUE", CYAN);
  } else if (refuelProgress == RefuelProgress::FactorReview ||
             refuelProgress == RefuelProgress::FactorSave) {
    snprintf(line, sizeof(line), "ECM %.3f L  PUMP %.3f L",
             fuelHistory.totalRawMl / 1000.0,
             fuelHistory.totalPumpMl / 1000.0);
    drawText(42, 153, line, 2, CYAN);
    formatTripFuelFactor(fuelHistory.suggestedPpm, factor, sizeof(factor));
    snprintf(line, sizeof(line), "PROPOSED FACTOR %s", factor);
    drawText(42, 186, line, 2, GREEN);
    snprintf(line, sizeof(line), "%lu FULL INTERVALS / %lu TOP UPS INCLUDED",
             static_cast<unsigned long>(fuelHistory.usableIntervals),
             static_cast<unsigned long>(fuelHistory.usedTopUps));
    drawText(42, 222, line, 1, MUTED);
    drawSettingsButton(42, 264, 340, 55,
                       refuelProgress == RefuelProgress::FactorSave ?
                       "RETRY SAVE" : "APPLY FACTOR", GREEN);
    if (refuelProgress == RefuelProgress::FactorReview)
      drawSettingsButton(410, 264, 348, 55, "KEEP CURRENT", CYAN);
  } else if (refuelArchiveIntentActive() &&
             tripArchiveFlow == TripArchiveFlow::Error &&
             !canAddPumpToPendingHistorical()) {
    drawText(42, 159, "TRIP ARCHIVE NEEDS RETRY", 2, AMBER);
    drawText(42, 190,
             refuelPumpReady ? "PUMP FUEL KEPT IN PENDING RECORD" :
                               "PUMP FUEL WAS SKIPPED", 1, MUTED);
    drawSettingsButton(42, 264, 340, 55, "RETRY SAVE", CYAN);
  } else if (refuelArchiveIntentActive() && !refuelPumpReady &&
             !canAddPumpToPendingHistorical()) {
    drawText(42, 159, "PUMP FUEL WAS SKIPPED", 2, AMBER);
    drawText(42, 190, "TRIP RECORD ALREADY QUEUED", 1, MUTED);
    drawSettingsButton(42, 264, 340, 55, "FINISH RESET", CYAN);
  } else if (refuelPumpReady) {
    snprintf(line, sizeof(line), "FINAL FULL FILL %.3f L", refuelPumpLitres);
    drawText(42, 157, line, 2, CYAN);
    drawText(42, 189, refuelPumpPersisted() ?
             "FILL SAVED IN PENDING TRIP RECORD" :
             "TOP UPS WILL BE ADDED FROM THE LOG", 1, MUTED);
    drawSettingsButton(42, 264, 340, 55, "SAVE & RESET", GREEN);
    if (refuelPumpChoiceUnlocked())
      drawSettingsButton(410, 264, 348, 55, "EDIT LITRES", CYAN);
    if (refuelPumpChoiceUnlocked())
      drawSettingsButton(42, 327, 340, 43, "SKIP & RESET", AMBER);
    if (!refuelArchiveIntentActive())
      drawSettingsButton(410, 327, 348, 43, "CANCEL RESET", MUTED);
  } else {
    drawText(42, 157, "ENTER FINAL FULL FILL OR SKIP", 2, CYAN);
    drawText(42, 189, refuelHistorical ?
             "OLD TRIP ENDS / NEW TRIP STARTS AT ENTERED ODO" :
             autoFuelCorrectionEnabled ?
             "AUTO WILL REVIEW HISTORY AFTER TRIP RESET" :
             "AUTO CORRECTION OFF / FACTOR UNCHANGED", 1, MUTED);
    drawSettingsButton(42, 264, 340, 55, "ENTER PUMP LITRES", CYAN);
    drawSettingsButton(410, 264, 348, 55, "SKIP & RESET", AMBER);
    if (!refuelArchiveIntentActive())
      drawSettingsButton(410, 327, 348, 43, "CANCEL RESET", MUTED);
  }
  if (refuelNotice[0] && refuelProgress != RefuelProgress::FactorReview)
    drawText(42, 231, refuelNotice, 1, AMBER);
  else if (autoFuelCorrectionEnabled && refuelProgress == RefuelProgress::None)
    drawText(42, 231, "AUTO CORRECTION: SAME-LEVEL FULL REFILLS ONLY", 1, MUTED);
}

static void drawTripResetChoiceStatic() {
  drawCard3D(20, 108, 760, 270);
  char line[72];
  if (tripResetStage == TripResetStage::Choose) {
    drawText(42, 135, selectedTrip == 0 ?
             "WHERE DID YOU REFUEL?" : "WHERE SHOULD THIS TRIP START?",
             2, WHITE);
    drawText(42, 182, "ENTER ODO USES THE MATCHING LOGGED FUEL TOTAL", 1, MUTED);
    drawText(42, 214, selectedTrip == 2 ?
             "POINT TO POINT 2 RESETS WITHOUT A TRIP LOG" :
             "BOTH CHOICES SAVE THIS TRIP TO TRIPDATA.BIN", 1, MUTED);
    drawSettingsButton(42, 262, 340, 58, "CURRENT ODO", CYAN);
    drawSettingsButton(410, 262, 348, 58, "ENTER START ODO", GREEN);
    if (tripResetNotice[0]) drawText(42, 239, tripResetNotice, 1, AMBER);
  } else if (tripResetStage == TripResetStage::Looking) {
    snprintf(line, sizeof(line), "FINDING KM %lu IN THE SD LOG",
             static_cast<unsigned long>(tripResetRequestedKm));
    drawText(42, 140, line, 2, WHITE);
    drawText(42, 188, "READING RECENT RECORDS / TRIP UNCHANGED", 1, MUTED);
  } else if (tripResetStage == TripResetStage::Ready) {
    snprintf(line, sizeof(line), selectedTrip == 0 ?
             "REFUEL ODO %.3f KM / %.3f L" :
             "LOG START %.3f KM / %.3f L",
             tripResetStartRaw * 0.005, tripResetFuelRaw * 0.001);
    drawText(42, 128, line, 2, CYAN);
    snprintf(line, sizeof(line), "ECM NOW %.3f KM / %.3f L",
             cumulativeAnchors.distanceRaw * 0.005,
             cumulativeAnchors.fuelRaw * 0.001);
    drawText(42, 163, line, 2, WHITE);
    if (cumulativeAnchors.distanceRaw >= tripResetStartRaw &&
        cumulativeAnchors.fuelRaw >= tripResetFuelRaw) {
      const double km = double(cumulativeAnchors.distanceRaw - tripResetStartRaw) * 0.005;
      const double liters = double(cumulativeAnchors.fuelRaw - tripResetFuelRaw) *
                            0.001 * (double(tripFuelFactorPpm) / 1000000.0);
      snprintf(line, sizeof(line), selectedTrip == 0 ?
               "NEW TRIP %.3f KM / %.3f L" :
               "TRIP %.3f KM / %.3f L", km, liters);
      drawText(42, 198, line, 2, GREEN);
    } else drawText(42, 198, "ECM TOTALS MOVED BACK / DO NOT APPLY", 2, AMBER);
    drawText(42, 233, tripResetNotice[0] ? tripResetNotice :
             "FUEL USES THE CURRENT CORRECTION FACTOR", 1,
             tripResetNotice[0] ? AMBER : MUTED);
    drawSettingsButton(42, 275, 340, 56,
                       selectedTrip == 0 ? "HOLD NEXT: PUMP FUEL" :
                       selectedTrip == 2 ? "HOLD APPLY START" :
                                           "HOLD SAVE + APPLY",
                       resetHoldMs ? AMBER : GREEN);
    drawSettingsButton(410, 275, 348, 56, "CHANGE ODO", CYAN);
  } else {
    drawText(42, 135, tripResetNotice, 2, AMBER);
    drawText(42, 182, tripResetChanged ?
             "TRIP UPDATED / START ODO MAY BE HIDDEN" : "TRIP UNCHANGED",
             2, MUTED);
    drawSettingsButton(42, 262, 340, 58,
                       tripResetNeedsFinalSave ? "RETRY SAVE" :
                       tripArchiveIntent.version &&
                       tripArchiveFlow == TripArchiveFlow::Confirmed ?
                       "RETRY RESET" : "TRY ANOTHER KM", CYAN);
    if (!tripResetNeedsFinalSave)
      drawSettingsButton(410, 262, 348, 58, "CURRENT ODO", GREEN);
  }
  drawSettingsButton(410, 332, 348, 42, "CANCEL", MUTED);
}

static void drawNumberKey(int x, int y, int w, int h,
                          const char *label, uint16_t base) {
  const bool flashing = keyFlashMatches(KeyFlashKind::Number, x, y, w, h);
  drawOutlineButton(x, y, w, h, flashing ? WHITE : base);
  if (flashing && keyFlashPhase == 1)
    fillRoundRect(x + 3, y + 3, w - 6, h - 6, 7,
                  rgb565(39, 57, 82));
  drawText(x + (w - static_cast<int>(strlen(label)) * 12) / 2,
           y + (h - 14) / 2, label, 2,
           base == MUTED ? MUTED : WHITE);
}

static void drawNumberEntryStatic() {
  drawCard3D(20, 110, 760, 268);
  const char *range = numberTarget == NumberTarget::TyreLife ?
      "10-1,000,000 KM" : numberTarget == NumberTarget::FuelFactor ?
      "0.90000-1.20000 / FIVE DECIMALS" :
      numberTarget == NumberTarget::DefFactor ?
      "0.50000-2.00000 / FIVE DECIMALS" :
      numberTarget == NumberTarget::MaintenanceDate ?
      "DDMMYYYY / 0 TO CLEAR" :
      (numberTarget == NumberTarget::MaintenanceLastOdo ||
       numberTarget == NumberTarget::MaintenanceDueOdo) ?
      "WHOLE KM / 0 TO CLEAR" :
      numberTarget == NumberTarget::StartOdometer ?
      "WHOLE KM OR LOGGED ODO / 3 DECIMALS" :
      numberTarget == NumberTarget::TopUpLitres ?
      "0.001-10,000.000 L / TOP UP ONLY" :
      numberTarget == NumberTarget::DefPumpLitres ?
      "0.001-10,000.000 L / ACTUAL DEF ADDED" :
      "0.001-10,000.000 L / FINAL FULL FILL";
  drawText(42, 122, range, 2, CYAN);
  fillRoundRect(42, 150, 716, 43, 5, rgb565(39, 57, 82));
  drawText(54, 159, numberInput[0] ? numberInput : "_", 3, WHITE);
  if (numberNotice[0]) drawText(42, 196, numberNotice, 1, AMBER);
  else drawText(42, 196, numberReplaceOnDigit ?
                "FIRST DIGIT REPLACES CURRENT VALUE" :
                "DEL TO EDIT / CLEAR TO START AGAIN", 1, MUTED);
  static constexpr char digits[4][3] = {{'1','2','3'}, {'4','5','6'},
                                         {'7','8','9'}, {'.','0','<'}};
  for (uint8_t row = 0; row < 4; ++row) {
    for (uint8_t column = 0; column < 3; ++column) {
      const int x = 42 + column * 154;
      const int y = 211 + row * 40;
      const char key = digits[row][column];
      const char *label = key == '<' ? "DEL" : nullptr;
      char single[2] = {key, '\0'};
      drawNumberKey(x, y, 140, 36, label ? label : single,
                    key == '.' && (numberTarget == NumberTarget::TyreLife ||
                                   numberTarget == NumberTarget::MaintenanceDate ||
                                   numberTarget == NumberTarget::MaintenanceLastOdo ||
                                   numberTarget == NumberTarget::MaintenanceDueOdo) ?
                    MUTED : rgb565(48, 70, 97));
    }
  }
  drawNumberKey(516, 211, 242, 45, "CLEAR", AMBER);
  drawNumberKey(516, 266, 242, 45, "CANCEL", MUTED);
  drawNumberKey(516, 321, 242, 48,
                numberTarget == NumberTarget::PumpLitres ||
                numberTarget == NumberTarget::DefPumpLitres ? "REVIEW" :
                numberTarget == NumberTarget::TopUpLitres ? "LOG TOP UP" :
                numberTarget == NumberTarget::StartOdometer ? "FIND LOG" : "SAVE", GREEN);
}

static void drawStorageStatic() {
  drawCard3D(20, 108, 760, 270);
  drawText(40, 122, "SD CARD", 2, MUTED);
  drawText(40, 150, sdMounted ? "MOUNTED" : "NO CARD", 3,
           sdMounted ? GREEN : AMBER);

  char line[48];
  if (sdMounted) {
    snprintf(line, sizeof(line), "CAPACITY %.1f GB",
             sdCapacityBytes.load() / 1000000000.0);
    drawText(40, 199, line, 2, WHITE);
    drawText(410, 199, "FREE NOT SCANNED", 2, MUTED);
    drawText(40, 237, sdMountBusy ? "CHECKING SD CARD" :
             (sdRecheckBusy ? "WRITER BUSY - TRY AGAIN" :
             (sdPathsReady ? "FOLDERS PRESENT" : "FOLDER SETUP INCOMPLETE")),
             2, sdPathsReady && !sdRecheckBusy && !sdMountBusy ? GREEN : AMBER);
  } else {
    drawText(40, 199, "INSERT FAT32 / MBR CARD", 2, WHITE);
    drawText(40, 237, sdMountSafeMode ? "SD CHECK PAUSED AFTER RESET" :
             (sdMountBusy ? "CHECKING SD CARD" :
             (sdSelectOk ? "TAP RECHECK AFTER INSERTING" :
             "SD INTERFACE UNAVAILABLE")), 2, AMBER);
  }

  static const char *const names[4] = {"LOGS", "IMAGES", "VIDEOS", "SYNC"};
  static const char *const paths[4] = {"/logs", "/images", "/videos", "/sync"};
  for (int i = 0; i < 4; ++i) {
    const int x = 40 + i * 180;
    drawOutlineButton(x, 275, 160, 54,
                      i == 0 && sdMounted ? CYAN : MUTED);
    drawText(x + 12, 285, names[i], 2, sdMounted ? CYAN : MUTED);
    drawText(x + 12, 312, paths[i], 1, MUTED);
    if (i == 0 && sdMounted) drawText(x + 132, 285, ">", 2, CYAN);
  }
  const storage_log::Stats logStats = storage_log::stats();
  snprintf(line, sizeof(line), "LOG %s / DROPPED %lu",
           logStats.running ? "ON" : "OFF",
           static_cast<unsigned long>(logStats.dropped));
  drawText(40, 352, line, 1, MUTED);
  drawOutlineButton(STORAGE_RECHECK_X, STORAGE_RECHECK_Y,
                    STORAGE_RECHECK_W, STORAGE_RECHECK_H, CYAN);
  drawText(STORAGE_RECHECK_X + 57, STORAGE_RECHECK_Y + 10,
           "RECHECK", 2, CYAN);
}

static void drawLogFilesStatic() {
  drawCard3D(20, 108, 760, 308);
  const storage_log::Stats stats = storage_log::stats();
  if (!sdMounted || !sdPathsReady) {
    drawText(44, 210, "SD CARD UNAVAILABLE", 2, AMBER);
    return;
  }
  char details[96];
  fillRoundRect(36, 122, 728, 67, 9, BG);
  drawText(50, 130, "odometer-v1.bin", 2, WHITE);
  drawText(50, 153, stats.fileReady ? "READY" : "PREPARING LOG", 1,
           stats.fileReady ? GREEN : AMBER);
  snprintf(details, sizeof(details), "%lu BYTES / ONE RECORD PER WHOLE KM",
           static_cast<unsigned long>(stats.fileBytes));
  drawText(50, 168, details, 1, MUTED);
  fillRoundRect(36, 195, 728, 67, 9, BG);
  drawText(50, 203, "tripdata.bin", 2, WHITE);
  drawText(50, 226, stats.tripFileReady ? "READY" : "PREPARING LOG", 1,
           stats.tripFileReady ? GREEN : AMBER);
  const uint32_t recordEntries = stats.tripFileBytes >= storage_log::kTripHeaderBytes ?
      (stats.tripFileBytes - storage_log::kTripHeaderBytes) /
          storage_log::kTripRecordBytes : 0;
  snprintf(details, sizeof(details), "%lu BYTES / %lu RECORD ENTRIES",
           static_cast<unsigned long>(stats.tripFileBytes),
           static_cast<unsigned long>(recordEntries));
  drawText(50, 241, details, 1, MUTED);
  fillRoundRect(36, 268, 728, 67, 9, BG);
  drawText(50, 276, "tyredata.bin", 2, WHITE);
  drawText(50, 299, tyreLogFault ? "LOG ERROR - SERVICE" :
           stats.tyreFileReady ? "READY" :
           stats.startupComplete ? "LOG UNAVAILABLE" : "PREPARING LOG", 1,
           stats.tyreFileReady && !tyreLogFault ? GREEN : AMBER);
  const uint32_t tyreEntries = stats.tyreFileBytes >= storage_log::kTyreHeaderBytes ?
      (stats.tyreFileBytes - storage_log::kTyreHeaderBytes) /
          storage_log::kTyreRecordBytes : 0;
  snprintf(details, sizeof(details), "%lu BYTES / %lu RECORD ENTRIES",
           static_cast<unsigned long>(stats.tyreFileBytes),
           static_cast<unsigned long>(tyreEntries));
  drawText(50, 314, details, 1, MUTED);
  fillRoundRect(36, 341, 728, 67, 9, BG);
  drawText(50, 349, "defdata.bin", 2, WHITE);
  drawText(50, 372, stats.defFileReady ? "READY" : "PREPARING LOG", 1,
           stats.defFileReady ? GREEN : AMBER);
  const uint32_t defEntries = stats.defFileBytes >= storage_log::kDefHeaderBytes ?
      (stats.defFileBytes - storage_log::kDefHeaderBytes) /
          storage_log::kDefRecordBytes : 0;
  snprintf(details, sizeof(details), "%lu BYTES / %lu REFILL OR TOP UP EVENTS",
           static_cast<unsigned long>(stats.defFileBytes),
           static_cast<unsigned long>(defEntries));
  drawText(50, 387, details, 1, MUTED);
}

static void drawTyreSyncStatusLive() {
  const tyre_sync::Snapshot sync = tyre_sync::snapshot();
  fillRoundRect(20, 422, 760, 44, 8, CARD);
  char label[128];
  snprintf(label, sizeof(label), "SITE SYNC: %s / PENDING %lu",
           sync.configured ? sync.state : "NOT CONFIGURED",
           static_cast<unsigned long>(sync.pendingRecords));
  drawText(36, 435, label, 1,
           !sync.configured || sync.pendingRecords ||
           strcmp(sync.state, "ALL CHANGES ACKED") != 0 ? AMBER : GREEN);
}

static void drawTripStatic() {
  const uint16_t accents[4] = {CYAN, GREEN, AMBER, WHITE};
  for (uint8_t i = 0; i < 4; ++i) {
    const int x = i % 2 ? 410 : 20;
    const int y = i < 2 ? 101 : 237;
    drawCard3D(x, y, 370, 132);
    drawText(x + 18, y + 18, tripDisplayName(i), 2, accents[i]);
    drawText(x + 338, y + 18, ">", 2, accents[i]);
    drawText(x + 18, y + 50, i == 3 ? "ODOMETER" : "DISTANCE", 1, MUTED);
    drawText(x + 200, y + 50, i == 3 ? "TOTAL FUEL" : "FUEL", 1, MUTED);
  }
}

static void tripValues(uint8_t index, double &km, double &liters) {
  if (index == 0) {
    km = trip.km;
    liters = trip.liters;
    return;
  }
  if (index > 2) { km = 0; liters = 0; return; }
  const TripCounter &counter = tripExtras.pointToPoint[index - 1];
  km = counter.km;
  liters = counter.liters;
}

// Expose only starts that still describe the saved trip distance. In addition
// to normal reset/pending validation, this hides a stale separate NVS record
// if an older firmware image changed the legacy trip during an OTA rollback.
static bool tripStartOdometer(uint8_t index, double &km) {
  if (index >= 3) return false;
  const uint8_t bit = 1U << index;
  if (!(cumulativeAnchors.validMask & 1) ||
      (cumulativeAnchors.reserved & bit) ||
      !(tripStarts.validMask & bit)) return false;
  const uint32_t raw = tripStarts.raw[index];
  if (raw >= 0xFB000000UL || cumulativeAnchors.distanceRaw < raw) return false;
  const double tripKm = index == 0 ? trip.km : tripExtras.pointToPoint[index - 1].km;
  const double odometerDelta = double(cumulativeAnchors.distanceRaw - raw) * 0.005;
  if (!isfinite(tripKm) || fabs(tripKm - odometerDelta) > 0.02) return false;
  km = double(raw) * 0.005;
  return true;
}

static bool lifespanDistanceFresh(uint32_t now) {
  return (cumulativeAnchors.validMask & 1) && lastDistanceValidMs &&
         now - lastDistanceValidMs <= LIFESPAN_DISPLAY_FRESH_MS &&
         !distanceBootCandidate;
}

static bool lifespanFuelFresh(uint32_t now) {
  return (cumulativeAnchors.validMask & 2) && lastFuelCounterValidMs &&
         now - lastFuelCounterValidMs <= LIFESPAN_DISPLAY_FRESH_MS &&
         !fuelBootCandidate;
}

static void formatMaintenanceDate(uint32_t ymd, char *out, size_t size) {
  if (!ymd) snprintf(out, size, "TAP TO ENTER");
  else snprintf(out, size, "%02lu/%02lu/%04lu",
                static_cast<unsigned long>(ymd % 100),
                static_cast<unsigned long>((ymd / 100) % 100),
                static_cast<unsigned long>(ymd / 10000));
}

static void drawMaintenanceStatic() {
  if (!maintenance_state::ready()) {
    drawCard3D(20, 108, 760, 270);
    drawText(40, 151, "SERVICE RECORDS UNAVAILABLE", 2, AMBER);
    drawText(40, 198, "STORED DATA HAS BEEN PRESERVED", 2, MUTED);
    return;
  }
  const bool liveOdo = lifespanDistanceFresh(millis()) && distanceSeenThisBoot;
  const double currentOdo = double(cumulativeAnchors.distanceRaw) * 0.005;
  for (uint8_t item = 0; item < maintenance_state::kItems; ++item) {
    maintenance_state::Entry entry = {};
    maintenance_state::get(item, entry);
    const int y = 103 + item * 56;
    drawCard3D(20, y, 760, 51);
    drawText(40, y + 16, MAINTENANCE_NAMES[item], 2, WHITE);
    char line[42];
    if (entry.dueOdoKm)
      snprintf(line, sizeof(line), "DUE ODO %lu KM",
               static_cast<unsigned long>(entry.dueOdoKm));
    else snprintf(line, sizeof(line), "SET DUE ODO");
    drawText(290, y + 16, line, 2,
             liveOdo && entry.dueOdoKm && currentOdo >= entry.dueOdoKm ?
             AMBER : MUTED);
    if (liveOdo && entry.dueOdoKm && currentOdo >= entry.dueOdoKm)
      drawText(634, y + 16, "DUE", 2, AMBER);
    drawText(742, y + 14, ">", 3, CYAN);
  }
  char current[48];
  if (liveOdo) snprintf(current, sizeof(current), "LIVE ECM ODO %lu KM",
                        static_cast<unsigned long>(cumulativeAnchors.distanceRaw / 200));
  else snprintf(current, sizeof(current), "ECM ODO NOT LIVE");
  drawText(24, 402, current, 2, liveOdo ? WHITE : MUTED);
}

static void drawMaintenanceDetailStatic() {
  maintenance_state::Entry entry = {};
  if (!maintenance_state::get(selectedMaintenanceItem, entry)) {
    drawCard3D(20, 108, 760, 270);
    drawText(40, 151, "SERVICE RECORD UNAVAILABLE", 2, AMBER);
    return;
  }
  const char *labels[3] = {"LAST SERVICE DATE", "LAST SERVICE ODO", "NEXT DUE ODO"};
  for (uint8_t field = 0; field < 3; ++field) {
    const int y = 106 + field * 83;
    drawCard3D(20, y, 760, 75);
    drawText(42, y + 8, labels[field], 2, MUTED);
    char value[48];
    if (field == 0) formatMaintenanceDate(entry.lastDateYmd, value, sizeof(value));
    else {
      const uint32_t km = field == 1 ? entry.lastOdoKm : entry.dueOdoKm;
      if (km) snprintf(value, sizeof(value), "%lu KM",
                       static_cast<unsigned long>(km));
      else snprintf(value, sizeof(value), "TAP TO ENTER");
    }
    drawText(42, y + 39, value, 2, WHITE);
    drawText(742, y + 24, ">", 3, CYAN);
  }
  if (entry.dueOdoKm && lifespanDistanceFresh(millis()) && distanceSeenThisBoot) {
    const double left = double(entry.dueOdoKm) -
                        double(cumulativeAnchors.distanceRaw) * 0.005;
    char line[48];
    if (left <= 0) snprintf(line, sizeof(line), "SERVICE DUE NOW");
    else snprintf(line, sizeof(line), "%lu KM UNTIL DUE",
                  static_cast<unsigned long>(ceil(left)));
    drawText(24, 381, line, 2, left <= 0 ? AMBER : WHITE);
  }
  if (maintenanceNotice[0])
    drawText(24, 411, maintenanceNotice, 2,
             maintenanceSaveOk ? GREEN : AMBER);
  drawText(24, 445, "ENTER 0 TO CLEAR A FIELD", 1, MUTED);
}

static void drawTripDetailStatic() {
  static const char *tripLabels[3] = {"DISTANCE", "FUEL USED", "ECONOMY"};
  static const char *lifespanLabels[3] = {"ODOMETER", "TOTAL FUEL", "TOTAL KM/L"};
  const char *const *labels = selectedTrip == 3 ? lifespanLabels : tripLabels;
  const int xs[3] = {20, 280, 540};
  for (uint8_t i = 0; i < 3; ++i) {
    drawCard3D(xs[i], 110, 240, 105);
    drawText(xs[i] + 16, 122, labels[i], 2, i == 0 ? CYAN : i == 1 ? GREEN : AMBER);
  }
  if (selectedTrip < 3) {
    if (selectedTrip != 0) {
      drawCard3D(20, 222, 760, 42);
      drawText(36, 228, "NAME", 1, CYAN);
      drawText(754, 236, ">", 2, CYAN);
    }
    const int routeY = selectedTrip == 0 ? 222 : 270;
    const int routeH = selectedTrip == 0 ? 95 : 47;
    drawCard3D(20, routeY, 370, routeH);
    drawCard3D(410, routeY, 370, routeH);
    drawText(36, routeY + 3, "FROM", 1, CYAN);
    drawText(426, routeY + 3, "TO", 1, GREEN);
    drawText(364, routeY + (selectedTrip == 0 ? 48 : 21), ">", 2, CYAN);
    drawText(754, routeY + (selectedTrip == 0 ? 48 : 21), ">", 2, GREEN);
    if (selectedTrip == 0) {
      drawCard3D(20, 325, 170, 54);
      drawText(53, 342, "TOP UP", 2, CYAN);
    }
  } else {
    drawText(36, 257, "LIFETIME READINGS FROM ENGINE MODULE", 2, MUTED);
  }
}

static void drawWifiButton(int x, int y, int w, int h, const char *label,
                           uint16_t color);
static const char *wifiKeyRow(uint8_t mode, uint8_t row);

static void drawTripLocationKeyboardLive() {
  drawCard3D(20, 110, 760, 265);
  drawText(42, 120, tripNameEditing ? "TRIP NAME" :
           tripLocationFrom ? "FROM LOCATION" : "TO LOCATION", 2, CYAN);
  drawText(42, 143, tripLocationTooLong ? "MAXIMUM 24 CHARACTERS" :
           tripNameEditing ? "CLEAR TO USE THE DEFAULT NAME" :
           "ENTER A PLACE OR LEAVE BLANK", 1, tripLocationTooLong ? AMBER : MUTED);
  fillRect(42, 160, 716, 43, rgb565(39, 57, 82));
  drawText(53, 172, tripLocationDraft, 2, WHITE);
  for (uint8_t row = 0; row < 3; ++row) {
    const char *keys = wifiKeyRow(tripLocationKeyboardMode, row);
    int x0 = row == 0 ? 42 : row == 1 ? 78 : 114;
    for (size_t index = 0; keys[index]; ++index) {
      int x = x0 + static_cast<int>(index) * 72;
      char label[2] = {keys[index], 0};
      if (tripLocationKeyboardMode == 0 && tripLocationCaps)
        label[0] = static_cast<char>(toupper(static_cast<unsigned char>(label[0])));
      drawWifiButton(x, 211 + row * 42, 68, 38, label, rgb565(67, 81, 106));
    }
  }
  drawWifiButton(42, 295, 68, 38, tripLocationCaps ? "CAP" : "SHIFT", GREEN);
  drawWifiButton(618, 295, 68, 38, "DEL", AMBER);
  drawWifiButton(690, 295, 68, 38, "CLEAR", CYAN);
  drawWifiButton(42, 338, 125, 38, "ABC", tripLocationKeyboardMode == 0 ? GREEN : MUTED);
  drawWifiButton(174, 338, 125, 38, "123", tripLocationKeyboardMode == 1 ? GREEN : MUTED);
  drawWifiButton(306, 338, 125, 38, "SYMS", tripLocationKeyboardMode == 2 ? GREEN : MUTED);
  drawWifiButton(438, 338, 144, 38, "SPACE", rgb565(67, 81, 106));
  drawWifiButton(590, 338, 168, 38, "SAVE", CYAN);
}

struct UdaFieldSpec {
  const char *name;
  uint8_t rawByte, shift;
  const char *values[4];
  const char *issues[4];
};

// FFC3 bit positions and meanings are documented in J1939_PROTOCOL.md from
// the CM2250 status receive path and ECFG. These are reported circuit/status
// fields, not a measurement of the air solenoid's physical ON/OFF state.
static const UdaFieldSpec UDA_FIELDS[] = {
    {"SOLENOID CIRCUIT", 0, 4,
     {"NO PROBLEM", "SHORTED HIGH", "SHORTED LOW", "OPEN CIRCUIT"},
     {nullptr, "SOL SHORT HIGH", "SOL SHORT LOW", "SOL OPEN"}},
    {"RETURN LINE", 0, 6,
     {"NO PROBLEM", "BLOCKED", "ERROR", "NOT AVAILABLE"},
     {nullptr, "RETURN BLOCKED", "RETURN ERROR", nullptr}},
    {"HEATER CIRCUIT", 1, 6,
     {"NO PROBLEM", "CIRCUIT FAILURE", "ERROR", "NOT AVAILABLE"},
     {nullptr, "HEATER FAIL", "HEATER ERROR", nullptr}},
    {"AIR FLOW", 2, 0,
     {"NORMAL", "LOW FLOW", "ERROR", "NOT AVAILABLE"},
     {nullptr, "AIR FLOW LOW", "AIR FLOW ERROR", nullptr}},
    {"MOTOR", 2, 2,
     {"NO PROBLEM", "MOTOR FAILURE", "ERROR", "NOT AVAILABLE"},
     {nullptr, "MOTOR FAIL", "MOTOR ERROR", nullptr}},
    {"CONTROLLER", 2, 4,
     {"NO PROBLEM", "INTERNAL PROBLEM", "ERROR", "NOT AVAILABLE"},
     {nullptr, "ECU INTERNAL", "ECU ERROR", nullptr}},
    {"PURGE REQUEST", 2, 6,
     {"NOT REQUESTED", "REQUESTED", "ERROR", "NOT AVAILABLE"},
     {nullptr, nullptr, "PURGE REQ ERROR", nullptr}},
    {"PUMP / HEATER", 3, 0,
     {"NO DOSE / HEATER OFF", "NO DOSE / HEATER ON",
      "DOSING / HEATER OFF", "DOSING / HEATER ON"},
     {nullptr, nullptr, nullptr, nullptr}},
    {"INCOMPLETE PURGE", 3, 2,
     {"COMPLETE", "INCOMPLETE", "NOT DETERMINED", "NOT AVAILABLE"},
     {nullptr, "PURGE INCOMPLETE", nullptr, nullptr}},
};
static constexpr uint8_t UDA_FIELD_COUNT =
    sizeof(UDA_FIELDS) / sizeof(UDA_FIELDS[0]);

static bool udaFrameFresh(uint32_t now) {
  return udaStatus.lastMs && now - udaStatus.lastMs <= DOSE_FRESH_MS;
}

static bool udaStatusFresh(uint32_t now) {
  return udaFrameFresh(now) && udaStatus.valid;
}

static uint8_t udaMode() { return udaStatus.raw[0] & 0x0F; }

static const char *udaModeLabel(uint8_t mode) {
  switch (mode) {
    case 0: return "INITIALIZING";
    case 1: return "STANDBY";
    case 2: return "PRIME";
    case 3: return "DOSE"; // A mode report, not proof of actual flow.
    case 4: return "PURGE";
    case 5: return "DIAGNOSTIC OVERRIDE";
    case 15: return "UNAVAILABLE";
    default: return "UNDEFINED MODE";
  }
}

static uint8_t udaFieldValue(uint8_t index) {
  const UdaFieldSpec &field = UDA_FIELDS[index];
  return (udaStatus.raw[field.rawByte] >> field.shift) & 0x03;
}

static void formatUdaFaultSummary(uint32_t now, char *out, size_t size) {
  if (!udaFrameFresh(now)) {
    snprintf(out, size, "%s", udaStatus.lastMs ? "UDA DATA STALE" : "WAITING FOR UDA");
    return;
  }
  if (!udaStatus.valid) {
    snprintf(out, size, "STATUS UNKNOWN");
    return;
  }
  const char *firstIssue = nullptr;
  uint8_t issueCount = 0;
  const bool modeKnown = udaMode() <= 5;
  bool meaningful = modeKnown;
  bool partial = !modeKnown;
  for (uint8_t i = 0; i < UDA_FIELD_COUNT; ++i) {
    const uint8_t value = udaFieldValue(i);
    if ((i != 0 && i != 7 && value == 3) ||
        (i == 8 && value == 2)) partial = true;
    if ((i == 0 && value != 0) ||
        (i != 0 && i != 7 && value < 3 && !(i == 8 && value == 2)))
      meaningful = true;
    const char *issue = UDA_FIELDS[i].issues[value];
    if (issue) {
      if (!firstIssue) firstIssue = issue;
      ++issueCount;
    }
  }
  if (issueCount > 1)
    snprintf(out, size, "FAULT %s +%u", firstIssue, issueCount - 1);
  else if (issueCount)
    snprintf(out, size, "FAULT %s", firstIssue);
  else
    snprintf(out, size, "%s", !meaningful ? "STATUS UNKNOWN" :
             partial ? "STATUS PARTIAL" : "NO REPORTED FAULT");
}

static void formatUdaDm1(uint32_t now, char *out, size_t size) {
  for (uint8_t i = 0; i < diagNodeCount; ++i) {
    if (diagNodes[i].sa != UDA_SA) continue;
    const DiagBucket &bucket =
        diagNodes[i].buckets[static_cast<uint8_t>(DiagView::Active)];
    if (!bucket.known || !bucket.lastMs || now - bucket.lastMs > 5000) break;
    if (!bucket.count) {
      snprintf(out, size, "NO ACTIVE DTC");
      return;
    }
    const DiagDtc &dtc = bucket.codes[0];
    snprintf(out, size, "SPN %lu FMI %u%s", static_cast<unsigned long>(dtc.spn),
             dtc.fmi, bucket.count > 1 ? " +MORE" : "");
    return;
  }
  snprintf(out, size, "NO RECENT DM1");
}

static void drawUdaStatusCardStatic() {
  drawCard3D(410, 243, 370, 132);
  drawText(428, 254, "UDA STATUS", 2, WHITE);
  drawText(428, 309, "MODE ONLY / NOT MEASURED FLOW", 1, MUTED);
  drawText(428, 359, "TAP FOR ALL STATUS", 1, MUTED);
}

static void drawAftertreatmentStatic() {
  const int xs[2] = {20, 410};
  const int ys[2] = {103, 243};
  for (int y : ys)
    for (int x : xs)
      if (x != 410 || y != 243) drawCard3D(x, y, 370, 132);
  drawUdaStatusCardStatic();
  drawText(38, 127, "NOx", 2, AMBER);
  drawText(428, 127, "DEF REQUESTED", 2, CYAN);
  drawText(38, 254, "UDA ESTIMATED", 2, GREEN);
  drawText(38, 191, "PPM", 2, MUTED);
  drawText(428, 191, "ML/MIN", 2, MUTED);
  drawText(38, 313, "ML/MIN", 2, MUTED);
  drawText(20, 379, "UDA RATE IS AN ESTIMATE, NOT MEASURED FLOW", 1, MUTED);
  drawCard3D(20, 399, 515, 74);
  drawText(38, 409, "DEF ESTIMATED USED", 2, GREEN);
  drawText(300, 410, "FROM UDA RATE", 1, MUTED);
  drawOutlineButton(545, 399, 235, 74, CYAN);
  drawText(581, 425, "UDA TOOLS", 3, CYAN);
}

static void drawUdaToolsStatic() {
  drawCard3D(20, 103, 370, 132);
  drawText(38, 127, udaToolConnected ? "CONNECTED" : "CONNECT", 3, CYAN);
  drawText(38, 181, "EXTERNAL UDA TOOL", 2, MUTED);
  drawText(38, 211,
           udaToolNotice == UdaToolNotice::ConnectUnavailable ?
           "TOOL NOT CONFIGURED" : "TAP TO CONNECT", 1, MUTED);
  fillCircle(314, 169, 21, MUTED);
  fillCircle(314, 169, 18,
             udaToolConnected ? STATUS_DOT_GREEN : STATUS_DOT_RED);

  drawCard3D(410, 103, 370, 132);
  drawText(428, 127, "CLICK TEST", 3, GREEN);
  drawText(428, 181, "AIR SOLENOID", 2, MUTED);
  drawText(428, 211,
           udaToolNotice == UdaToolNotice::ClickUnavailable ?
           (udaToolConnected ? "TEST NOT CONFIGURED" : "CONNECT TOOL FIRST") :
           udaToolConnected ? "TEST NOT CONFIGURED" : "REQUIRES CONNECTION",
           1, MUTED);
  if (!udaToolConnected) dimCard(410, 103, 370, 132);

  drawCard3D(20, 243, 370, 132);
  drawText(38, 267, "DOSE SAMPLING", 3, AMBER);
  drawText(38, 327,
           udaToolNotice == UdaToolNotice::DoseUnavailable ?
           "CONNECT TOOL FIRST" :
           udaToolConnected ? "PLACEHOLDER" : "REQUIRES CONNECTION",
           2, MUTED);
  drawText(352, 298, ">", 3, AMBER);
  if (!udaToolConnected) dimCard(20, 243, 370, 132);
  drawUdaStatusCardStatic();
}

static void drawUdaPlaceholderStatic() {
  drawCard3D(20, 108, 760, 270);
  drawText(42, 146, "EMPTY FOLDER", 3, CYAN);
  drawText(42, 210, "NO CONTROLS ADDED YET", 2, MUTED);
}

static void drawDefAccumulatedLive() {
  char buf[40];
  fillRect(38, 434, 430, 32, CARD);
  snprintf(buf, sizeof(buf), "%.3f L",
           trip.defEstimatedLiters * (double(defFactorPpm) / 1000000.0));
  drawText(38, 435, buf, 4, WHITE);
}

static void drawUdaDetailStatic() {
  drawCard3D(20, 103, 760, 48);
  drawCard3D(20, 159, 370, 204);
  drawCard3D(410, 159, 370, 204);
  drawCard3D(20, 369, 760, 19);
  drawText(36, 114, "MODE", 2, MUTED);
  drawText(515, 114, "FFC3 / SA 3D", 2, MUTED);
  drawText(36, 137, "UDA MODE REPORT DOES NOT CONFIRM ACTUAL FLOW", 1, MUTED);
  for (uint8_t row = 0; row < 5; ++row)
    drawText(36, 170 + row * 38, UDA_FIELDS[row].name, 1, MUTED);
  for (uint8_t row = 0; row < 4; ++row)
    drawText(428, 170 + row * 38, UDA_FIELDS[row + 5].name, 1, MUTED);
  drawText(428, 322, "UDA ACTIVE DM1", 1, MUTED);
}

static WindowRect engineWindowRect(uint8_t index) {
  if (engineLayout.count == 1) return {20, 160, 760, 210};
  if (engineLayout.count == 2) return {20 + index * 390, 160, 370, 210};
  if (engineLayout.count <= 4) return {20 + (index % 2) * 390, 160 + (index / 2) * 108, 370, 100};
  return {20 + (index % 3) * 260, 160 + (index / 3) * 108, 240, 100};
}

static void drawEngineStatic() {
  char buf[24];
  drawCard3D(20, 103, 430, 48);
  snprintf(buf, sizeof(buf), "WINDOWS %u / %u", engineLayout.count, MAX_ENGINE_WINDOWS);
  drawText(36, 118, buf, 2, MUTED);
  drawOutlineButton(460, 103, 145, 48,
                    engineLayout.count < MAX_ENGINE_WINDOWS ? GREEN : MUTED);
  drawText(501, 118, "+ ADD", 2,
           engineLayout.count < MAX_ENGINE_WINDOWS ? GREEN : MUTED);
  drawOutlineButton(615, 103, 165, 48,
                    engineLayout.count > 0 ? AMBER : MUTED);
  drawText(649, 118, "- REMOVE", 2,
           engineLayout.count > 0 ? AMBER : MUTED);
  if (engineLayout.count == 0) drawText(42, 240, "TAP + ADD TO CREATE A WINDOW", 2, MUTED);
  for (uint8_t index = 0; index < engineLayout.count; ++index) {
    WindowRect r = engineWindowRect(index);
    uint8_t paramIndex = engineLayout.params[index] <= ENGINE_PARAM_COUNT ? engineLayout.params[index] : 0;
    const ParamSpec &spec = PARAMS[paramIndex];
    drawCard3D(r.x, r.y, r.w, r.h);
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
  for (uint8_t slot = 0; slot < ENGINE_PICKER_PAGE_SIZE; ++slot) {
    const uint8_t param = enginePickerPage * ENGINE_PICKER_PAGE_SIZE + slot + 1;
    if (param > ENGINE_PARAM_COUNT) break;
    const int x = 20 + (slot % 3) * 260;
    const int y = 104 + (slot / 3) * 56;
    drawCard3D(x, y, 240, 52);
    drawText(x + 16, y + 6, PARAMS[param].label, 2, WHITE);
    drawText(x + 16, y + 30, PARAMS[param].unit, 2, MUTED);
  }
  const bool hasPrev = enginePickerPage > 0;
  const bool hasNext = enginePickerPage + 1 < ENGINE_PICKER_PAGE_COUNT;
  drawOutlineButton(20, ENGINE_PICKER_NAV_Y, ENGINE_PICKER_NAV_W,
                    ENGINE_PICKER_NAV_H, hasPrev ? CYAN : CARD);
  drawText(83, ENGINE_PICKER_NAV_Y + 49, "< PREV", 3,
           hasPrev ? CYAN : MUTED);
  drawOutlineButton(ENGINE_PICKER_NEXT_X, ENGINE_PICKER_NAV_Y,
                    ENGINE_PICKER_NAV_W, ENGINE_PICKER_NAV_H,
                    hasNext ? CYAN : CARD);
  drawText(609, ENGINE_PICKER_NAV_Y + 49, "NEXT >", 3,
           hasNext ? CYAN : MUTED);
  drawPageDots(400, ENGINE_PICKER_NAV_Y + ENGINE_PICKER_NAV_H / 2,
               enginePickerPage, ENGINE_PICKER_PAGE_COUNT);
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
    drawOutlineButton(x, 104, 148, 48, selected ? CYAN : MUTED);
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

  drawOutlineButton(20, 158, 130, 44, CYAN);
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
  drawOutlineButton(290, 158, 43, 44, CYAN);
  drawText(307, 171, "<", 2, WHITE);
  drawOutlineButton(340, 158, 43, 44, CYAN);
  drawText(357, 171, ">", 2, WHITE);
  drawOutlineButton(390, 158, 255, 44, GREEN);
  bool scanAll = diagView == DiagView::Active || historyView;
  drawText(scanAll ? 469 : 475, 171, scanAll ? "SCAN ALL" : "REFRESH", 2, GREEN);
  drawOutlineButton(653, 158, 127, 44, AMBER);
  drawText(685, 171, "CLEAR", 2, AMBER);

  if (historyView) {
    if (!historyCount) {
      drawText(55, 267, "NO SAVED SCANS FOR THIS MODULE", 2, MUTED);
      return true;
    }
    for (uint8_t row = 0; row < DIAG_ROWS_PER_PAGE; ++row) {
      const SavedScan *scan = savedScanAt(diagPage * DIAG_ROWS_PER_PAGE + row);
      if (!scan) break;
      int y = 211 + row * 42;
      drawCard3D(20, y, 760, 39);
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
    drawCard3D(20, y, 760, 39);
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
  drawOutlineButton(620, 160, 70, 40, CYAN);
  drawText(647, 170, "<", 2, WHITE);
  drawOutlineButton(710, 160, 70, 40, CYAN);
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
    drawCard3D(20, y, 760, 39);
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
  drawCard3D(x, y, 370, 96);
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
  drawCard3D(20, 110, 760, 180);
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
    drawOutlineButton(20, 311, 370, 63, CYAN);
    drawText(152, 332, "CANCEL", 2, WHITE);
    drawOutlineButton(410, 311, 370, 63, AMBER);
    drawText(470, 332, "HOLD 1.5S TO SEND", 2, AMBER);
  } else {
    drawCard3D(20, 311, 760, 63);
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

// Each wheel gets a stable, differently positioned opening. The same axle and
// pair inputs give the same arrangement in the overview and enlarged unit map.
static int tyreSlotStep(uint8_t axle, uint8_t pair, uint8_t wheel) {
  uint32_t seed = (static_cast<uint32_t>(axle) + 1) * 0x9e3779b1u ^
                  (static_cast<uint32_t>(pair) + 1) * 0x85ebca77u ^
                  (static_cast<uint32_t>(wheel) + 1) * 0xc2b2ae3du;
  seed ^= seed >> 16;
  seed *= 0x7feb352du;
  seed ^= seed >> 15;
  seed *= 0x846ca68bu;
  seed ^= seed >> 16;
  return static_cast<int>(seed % 15u) - 7;
}

// The metal mating area between a dual pair keeps the owner's inward end
// notches. A black seam and filled half-round slots show the join and wheel
// openings without changing the tyre touch regions.
static void drawTyreMating(int centerX, int top, int width, int height,
                           uint8_t axle, uint8_t pair,
                           uint8_t tipGapPercent) {
  const int left = centerX - width / 2;
  const int half = (height - 1) / 2;
  const int originalNotch = height * 7 / 10;
  const int originalHalfGap = width / 2 - originalNotch;
  const int halfGap = (originalHalfGap * tipGapPercent + 50) / 100;
  const int maxNotch = width / 2 - halfGap;
  for (int row = 0; row < height; ++row) {
    const int fromEdge = row < height - 1 - row ? row : height - 1 - row;
    const int notch = (fromEdge * maxNotch + half / 2) / half;
    const int x = left + notch;
    const int span = width - 2 * notch;
    fillRect(x, top + row, span, 1,
             row == 0 || row == height - 1 ? TYRE_MATING_LIGHT : TYRE_MATING_EDGE);
    if (row > 0 && row < height - 1)
      fillRect(x + 1, top + row, span - 2, 1, TYRE_MATING_METAL);
  }
  fillRect(centerX - width * 22 / 100, top + height / 2 - 1,
           width * 44 / 100, 2, TYRE_MATING_LIGHT);
  const int seamY = top + height / 2;
  const int seamHalf = width / 2 - maxNotch;
  fillRect(centerX - seamHalf + 1, seamY,
           width - 2 * maxNotch - 2, 1, TYRE_SLOT_BLACK);
  const int arcRadiusX = width < 50 ? 3 : 6;
  const int arcRadiusY = height < 12 ? 2 : 3;
  const int maxSlotOffset = seamHalf - arcRadiusX - 2;
  const int upperStep = tyreSlotStep(axle, pair, 0);
  int lowerStep = tyreSlotStep(axle, pair, 1);
  // Two rims can rotate independently; keep their openings distinct even if
  // the hashed positions happen to coincide.
  for (int attempt = 0; attempt < 15 && abs(upperStep - lowerStep) < 5; ++attempt)
    lowerStep = (lowerStep + 11) % 15 - 7;
  const int upperSlotX = centerX + upperStep * maxSlotOffset / 7;
  const int lowerSlotX = centerX + lowerStep * maxSlotOffset / 7;
  for (int dx = -arcRadiusX; dx <= arcRadiusX; ++dx) {
    const float ratio = static_cast<float>(dx) / arcRadiusX;
    const int rise = static_cast<int>(lroundf(
        arcRadiusY * sqrtf(1.0f - ratio * ratio)));
    fillRect(upperSlotX + dx, seamY - rise, 1, rise + 1,
             TYRE_SLOT_BLACK);
    fillRect(lowerSlotX + dx, seamY, 1, rise + 1,
             TYRE_SLOT_BLACK);
  }
}

static bool tyreDistanceTrusted() {
  if (!tyre_state::ready()) return false;
  bool hasTyres = false;
  for (uint8_t slot = 1; slot <= TYRE_COUNT; ++slot)
    if (tyre_state::active(slot)) { hasTyres = true; break; }
  // Existing tyre records require the same validated trip snapshot that owns
  // the monotonic FEC1 distance total. Never display 0 km from a lost total.
  if (hasTyres && !loadedCumulativeSnapshot) return false;
  return tyre_state::distanceContinuity(tripExtras.longTerm.km);
}

static bool tyreOdometerReady(uint32_t now);

// Older tyre records have a virtual-distance fit baseline but no captured
// ECM odometer. Derive a clearly marked estimate from the same unrounded
// travelled distance shown in this folder, only while the ECM odo is fresh.
static bool calculatedTyreFittedOdometer(uint8_t slot, double &km) {
  if (!tyre_state::active(slot) || !tyreDistanceTrusted() ||
      !tyreOdometerReady(millis())) return false;
  const double currentKm = double(cumulativeAnchors.distanceRaw) * 0.005;
  const double travelled = tyre_state::travelledKm(slot, tripExtras.longTerm.km);
  const double estimated = currentKm - travelled;
  if (!isfinite(estimated) || estimated < 0.0 || estimated > currentKm)
    return false;
  km = estimated;
  return true;
}

static bool tyreLifeExpired(uint8_t slot) {
  if (!tyre_state::active(slot) || !tyreDistanceTrusted()) return false;
  const uint32_t limit = tyre_state::lifeKm(tyreLifeGroup(tyreAxle(slot)));
  return limit > 0 && tyre_state::travelledKm(slot, tripExtras.longTerm.km) >= limit;
}

static int tyreInteriorInset(int row, int height, int radius) {
  if (row >= radius && row < height - radius) return 0;
  const int fromCenter = row < radius ? radius - row - 1 :
                         row - (height - radius);
  int inset = 0;
  while (inset < radius &&
         (radius - inset) * (radius - inset) + fromCenter * fromCenter >
             radius * radius)
    ++inset;
  return inset;
}

static uint8_t tyrePulseLevel(uint32_t now) {
  const uint8_t step = (now / 150) % 12;
  return step <= 6 ? step : 12 - step;
}

static int tyreRemainingPercent(uint8_t slot) {
  const double limit = tyre_state::lifeKm(tyreLifeGroup(tyreAxle(slot)));
  const double used = tyre_state::travelledKm(slot, tripExtras.longTerm.km);
  if (limit <= 0 || used >= limit) return 0;
  return max(1, min(100, static_cast<int>(ceil(100.0 * (1.0 - used / limit)))));
}

static void drawTyreLifeWindow(int x, int y, int w, int h, int radius,
                               uint8_t slot) {
  const bool expired = tyreLifeExpired(slot);
  const uint8_t pulse = tyrePulseLevel(millis());
  const uint16_t pulseOuter = rgb565(140 + 19 * pulse, 48 + 20 * pulse, 0);
  const uint16_t pulseInner = rgb565(85 + 16 * pulse, 31 + 13 * pulse, 0);
  if (tyreSelectionMask & tyreSlotBit(slot))
    fillRoundRect(x - 2, y - 2, w + 4, h + 4, radius + 2, WHITE);
  if (expired)
    fillRoundRect(x - 1, y - 1, w + 2, h + 2, radius + 1, pulseInner);
  const bool trusted = tyreDistanceTrusted();
  const bool untrusted = tyre_state::active(slot) && !trusted;
  // A dark rim, grey sidewall and top highlight define the rubber at the
  // 52x27 overview size without relying on each unit's accent colour.
  fillRoundRect(x, y, w, h, radius,
                expired ? pulseOuter : TYRE_RIM_SHADOW);
  fillRoundRect(x + 1, y + 1, w - 2, h - 2, radius - 1,
                expired ? pulseInner : TYRE_RIM_GREY);
  const int ix = x + 2, iy = y + 2, iw = w - 4, ih = h - 4, ir = radius - 2;
  // A neutral near-black cavity keeps the tyre free of the map's blue tint.
  fillRoundRect(ix, iy, iw, ih, ir, TYRE_CAVITY);
  fillRect(x + radius, y, w - radius * 2, 1,
           expired ? pulseOuter : TYRE_RIM_HIGHLIGHT);
  fillRect(x + radius, y + h - 1, w - radius * 2, 1,
           expired ? pulseOuter : TYRE_RIM_SHADOW);
  // Unknown distance must never look like a fresh or spent tyre. A dashed
  // sidewall and question mark stand apart from the white life-limit slashes.
  if (untrusted) {
    const int right = x + w - radius - 2;
    for (int dashX = x + radius + 2; dashX < right; dashX += 8) {
      const int dashWidth = min(4, right - dashX);
      fillRect(dashX, y + 1, dashWidth, 1, WHITE);
      fillRect(dashX, y + h - 2, dashWidth, 1, WHITE);
    }
    const int markScale = w < 60 ? 1 : w < 130 ? 2 : 3;
    drawText(x + (w - 5 * markScale) / 2,
             y + (h - 7 * markScale) / 2, "?", markScale, WHITE);
    return;
  }
  const bool occupied = tyre_state::active(slot);
  // Registered tyres retain a constant graphite tread. Life is shown only
  // through the optional percentage and the orange pulse at the limit.
  if (occupied) {
    for (int row = 0; row < ih; ++row) {
      const int inset = tyreInteriorInset(row, ih, ir);
      const int left = ix + inset;
      const int right = ix + iw - inset;
      if (right > left) {
        const int shade = 85 - 36 * row / max(1, ih - 1);
        fillRect(left, iy + row, right - left, 1,
                 rgb565(shade, shade, shade));
      }
    }
  }
  // Three zigzag tread tracks run along the tyre's fore-aft (screen X) axis.
  // Draw after the graphite so the pattern remains visible at every age.
  const int amplitude = max(2, min(6, ih / 12));
  const int period = iw < 60 ? 10 : iw < 130 ? 16 : 22;
  const int halfPeriod = period / 2;
  const int stroke = iw < 60 ? 1 : 2;
  for (int lane = 0; lane < 3; ++lane) {
    const int centreRow = ih * (lane + 1) / 4;
    for (int col = 2; col < iw - 2; ++col) {
      const int phase = (col + slot * 3 + lane * (period / 3)) % period;
      const int triangle = abs(phase - halfPeriod);
      const int zig = (2 * amplitude * triangle + halfPeriod / 2) /
                      halfPeriod - amplitude;
      for (int thick = 0; thick < stroke; ++thick) {
        const int row = centreRow + zig + thick;
        if (row < 2 || row >= ih - 2) continue;
        const int inset = tyreInteriorInset(row, ih, ir);
        if (col < inset + 2 || col >= iw - inset - 2) continue;
        fillRect(ix + col, iy + row, 1, 1,
                 occupied ? TYRE_SLOT_BLACK : WHITE);
      }
    }
  }
  if (tyreShowPercent && occupied) {
    char percent[8];
    snprintf(percent, sizeof(percent), "%d%%", tyreRemainingPercent(slot));
    const int scale = w < 60 ? 2 : w < 130 ? 3 : 4;
    const int textX = x + (w - static_cast<int>(strlen(percent)) * 6 * scale) / 2;
    const int textY = y + (h - 7 * scale) / 2 - (w >= 60 && w < 130 ? 4 : 0);
    drawText(textX + 1, textY + 1, percent, scale, TYRE_SLOT_BLACK);
    drawText(textX, textY, percent, scale, WHITE);
    drawText(textX + 1, textY, percent, scale, WHITE);
  }
}

static void drawPhoto(int x, int y, int width, int height,
                      const uint16_t *rgb, const uint8_t *alphas) {
  if (!pixels) return;
  for (int row = 0; row < height; ++row) {
    const int py = y + row;
    if (py < 0 || py >= H) continue;
    for (int col = 0; col < width; ++col) {
      const int px = x + col;
      if (px < 0 || px >= W) continue;
      const int index = row * width + col;
      const uint8_t alpha = pgm_read_byte(&alphas[index]);
      if (!alpha) continue;
      const uint16_t photo = pgm_read_word(&rgb[index]);
      uint16_t &background = pixels[py * W + px];
      if (alpha == 255) {
        background = photo;
        continue;
      }
      const uint32_t inverse = 255 - alpha;
      const uint32_t red = (((photo >> 11) & 31) * alpha +
                            ((background >> 11) & 31) * inverse + 127) / 255;
      const uint32_t green = (((photo >> 5) & 63) * alpha +
                              ((background >> 5) & 63) * inverse + 127) / 255;
      const uint32_t blue = ((photo & 31) * alpha +
                             (background & 31) * inverse + 127) / 255;
      background = static_cast<uint16_t>((red << 11) | (green << 5) | blue);
    }
  }
}

static void drawScaledPhoto(int x, int y, int width, int height,
                            int sourceWidth, int sourceHeight,
                            const uint16_t *rgb, const uint8_t *alphas) {
  if (!pixels || width < 2 || height < 2 || sourceWidth < 2 || sourceHeight < 2)
    return;
  for (int row = 0; row < height; ++row) {
    const int py = y + row;
    if (py < 0 || py >= H) continue;
    const int sourceY = row * (sourceHeight - 1) / (height - 1);
    for (int col = 0; col < width; ++col) {
      const int px = x + col;
      if (px < 0 || px >= W) continue;
      const int sourceX = col * (sourceWidth - 1) / (width - 1);
      const int index = sourceY * sourceWidth + sourceX;
      const uint8_t alpha = pgm_read_byte(&alphas[index]);
      if (!alpha) continue;
      const uint16_t photo = pgm_read_word(&rgb[index]);
      uint16_t &background = pixels[py * W + px];
      if (alpha == 255) {
        background = photo;
        continue;
      }
      const uint32_t inverse = 255 - alpha;
      const uint32_t red = (((photo >> 11) & 31) * alpha +
                            ((background >> 11) & 31) * inverse + 127) / 255;
      const uint32_t green = (((photo >> 5) & 63) * alpha +
                              ((background >> 5) & 63) * inverse + 127) / 255;
      const uint32_t blue = ((photo & 31) * alpha +
                             (background & 31) * inverse + 127) / 255;
      background = static_cast<uint16_t>((red << 11) | (green << 5) | blue);
    }
  }
}

static void drawTyreOverviewNav() {
  const uint16_t prevEdge = tyreOverviewPage == 0 ? MUTED : CYAN;
  const uint16_t nextEdge = tyreOverviewPage == 1 ? MUTED : CYAN;
  drawOutlineButton(20, TYRE_PAGE_NAV_Y, 140, TYRE_PAGE_NAV_H, prevEdge);
  drawOutlineButton(640, TYRE_PAGE_NAV_Y, 140, TYRE_PAGE_NAV_H, nextEdge);
  drawText(66, TYRE_PAGE_NAV_Y + 25, "PREV", 2,
           tyreOverviewPage == 0 ? MUTED : WHITE);
  drawText(686, TYRE_PAGE_NAV_Y + 25, "NEXT", 2,
           tyreOverviewPage == 1 ? MUTED : WHITE);
  drawPageDots(400, TYRE_PAGE_NAV_Y + TYRE_PAGE_NAV_H / 2,
               tyreOverviewPage, 2);
}

static void drawTyreStatic() {
  const uint16_t inset = rgb565(17, 29, 47);
  fillRoundRect(20, 110, 760, 263, 12, CARD);
  fillRoundRect(25, 114, 750, 251, 10, inset);

  // Bird's-eye order: steer 1, drive 2, trailer 1 3, dolly 2, trailer 2 3.
  struct GroupBand { const char *name; uint8_t first; uint8_t last; uint16_t color; };
  const GroupBand bands[] = {
      {"STEER", 0, 0, CYAN}, {"DRIVE", 1, 2, GREEN},
      {"TRAILER 1", 3, 5, AMBER}, {"DOLLY", 6, 7, CYAN},
      {"TRAILER 2", 8, 10, GREEN}};
  for (const GroupBand &band : bands) {
    if (!tyreOverviewVisible(band.first)) continue;
    const int x = band.first == 0 ? tyreOverviewCenter(0) - TYRE_STEER_W / 2 :
                  tyreOverviewCenter(band.first) - 26;
    const int width = band.first == 0 ? TYRE_STEER_W :
                      tyreOverviewCenter(band.last) -
                      tyreOverviewCenter(band.first) + 52;
    fillRect(x, 116, width, 3, band.color);
    fillRect(x, 119, width, 18, CARD);
    const int labelWidth = static_cast<int>(strlen(band.name)) * 6;
    drawText(x + (width - labelWidth) / 2, 125, band.name, 1, band.color);
  }

  // Unit names and touch targets remain; the photo-backed layout has no
  // coloured chassis rectangles behind the suspension assemblies.
  struct UnitBody { uint8_t first; uint8_t last; const char *name; };
  const UnitBody bodies[] = {
      {0, 2, "PRIME MOVER"}, {3, 5, "TRAILER 1"},
      {6, 7, "DOLLY"}, {8, 10, "TRAILER 2"}};
  const int bodyTop = TYRE_ROW_Y[1] + TYRE_H;
  const int bodyHeight = TYRE_ROW_Y[2] - bodyTop;
  // The overhead AAT cutouts end beneath the inner tyre cards. Their red axle
  // centres remain aligned with the existing tyre and axle touch columns.
  static constexpr int trailerAxleTop = TYRE_ROW_Y[1] + TYRE_H - 1;
  static_assert(trailerAxleTop + HENDRICKSON_OVERVIEW_H ==
                    TYRE_ROW_Y[2] + 1 &&
                HENDRICKSON_OVERVIEW_AXLE_X > 0 &&
                HENDRICKSON_OVERVIEW_AXLE_X < HENDRICKSON_OVERVIEW_W,
                "Overview AAT axle must meet both inner tyre cards");
  for (uint8_t axle = 0; axle < TYRE_AXLES; ++axle) {
    if (!tyreOverviewVisible(axle) || axle <= 2) continue;
    const int center = tyreOverviewCenter(axle);
    drawPhoto(center - HENDRICKSON_OVERVIEW_AXLE_X, trailerAxleTop,
              HENDRICKSON_OVERVIEW_W, HENDRICKSON_OVERVIEW_H,
              HENDRICKSON_OVERVIEW_RGB565, HENDRICKSON_OVERVIEW_ALPHA);
  }
  if (tyreOverviewPage == 0) {
    // The unit folder's X15/Eaton composite is scaled onto the overview.
    // Its output shaft meets the front drive differential between the tyres.
    static_assert(184 >= TYRE_ROW_Y[0] + TYRE_STEER_H &&
                  184 + STEER_AXLE_OVERVIEW_H <=
                      TYRE_ROW_Y[3] + TYRE_H - TYRE_STEER_H &&
                  35 + TYRE_OVERVIEW_PRIME_SHIFT +
                      STEER_AXLE_OVERVIEW_W / 2 == TYRE_OVERVIEW_PAGE1_X[0] &&
                  35 + TYRE_OVERVIEW_PRIME_SHIFT +
                      STEER_AXLE_OVERVIEW_W <=
                      TYRE_OVERVIEW_PAGE1_X[1] - TYRE_W / 2,
                  "Relocated steer axle photo must meet the steer tyres");
    drawPhoto(35 + TYRE_OVERVIEW_PRIME_SHIFT, 184,
              STEER_AXLE_OVERVIEW_W, STEER_AXLE_OVERVIEW_H,
              STEER_AXLE_OVERVIEW_RGB565, STEER_AXLE_OVERVIEW_ALPHA);
    static_assert(199 >= TYRE_ROW_Y[0] + TYRE_STEER_H &&
                  199 + 72 <=
                      TYRE_ROW_Y[3] + TYRE_H - TYRE_STEER_H &&
                  80 + 115 <=
                      TYRE_OVERVIEW_PAGE1_X[1] - TYRE_W / 2,
                  "Overview engine and gearbox must clear drive tyres");
    static_assert(190 <= 80 + 115 &&
                  190 + 35 >= TYRE_OVERVIEW_PAGE1_X[1] - 31,
                  "Overview shaft must join gearbox and front differential");
    drawScaledPhoto(190, 231, 35, 8,
                    UNIT_FRONT_SHAFT_W, UNIT_FRONT_SHAFT_H,
                    UNIT_FRONT_SHAFT_RGB565, UNIT_FRONT_SHAFT_ALPHA);
    drawScaledPhoto(80, 199, 115, 72,
                    UNIT_POWERTRAIN_W, UNIT_POWERTRAIN_H,
                    UNIT_POWERTRAIN_RGB565, UNIT_POWERTRAIN_ALPHA);
    static_assert(206 >= TYRE_ROW_Y[1] + TYRE_H &&
                  206 + DRIVE_DIFF_H <= TYRE_ROW_Y[2],
                  "Drive differential photo must clear the tyre cards");
    drawPhoto(tyreOverviewCenter(1) - 31, 206, DRIVE_DIFF_W, DRIVE_DIFF_H,
              DRIVE_DIFF_RGB565, DRIVE_DIFF_ALPHA);
  }
  for (const UnitBody &unit : bodies) {
    if (!tyreOverviewVisible(unit.first)) continue;
    if (unit.first == 0) continue; // Prime mover has no body label.
    const int middle = (tyreOverviewCenter(unit.first) +
                        tyreOverviewCenter(unit.last)) / 2;
    drawText(middle - static_cast<int>(strlen(unit.name)) * 3,
             bodyTop + bodyHeight / 2 - 4, unit.name, 1, WHITE);
  }
  drawText(19, 157, "R", 1, MUTED);
  drawText(19, 282, "L", 1, MUTED);

  for (uint8_t axle = 0; axle < TYRE_AXLES; ++axle) {
    if (!tyreOverviewVisible(axle)) continue;
    for (uint8_t row = 0; row < 4; ++row) {
      const uint8_t number = tyreNumber(axle, row);
      if (!number) continue; // Steer has one tyre per side.
      const int width = axle == 0 ? TYRE_STEER_W : TYRE_W;
      const int height = axle == 0 ? TYRE_STEER_H : TYRE_H;
      const int x = tyreOverviewCenter(axle) - width / 2;
      const int y = tyreOverviewCardY(axle, row);
      drawTyreLifeWindow(x, y, width, height, 7, number);
    }
    if (axle != 0) {
      drawTyreMating(tyreOverviewCenter(axle),
                     TYRE_ROW_Y[0] + TYRE_H - 1, 37,
                     TYRE_ROW_Y[1] - (TYRE_ROW_Y[0] + TYRE_H) + 2,
                     axle, 0, 70);
      drawTyreMating(tyreOverviewCenter(axle),
                     TYRE_ROW_Y[2] + TYRE_H - 1, 37,
                     TYRE_ROW_Y[3] - (TYRE_ROW_Y[2] + TYRE_H) + 2,
                     axle, 1, 70);
    }
  }

  drawTyreOverviewNav();
}

static void drawTyreUnitStatic() {
  const uint8_t first = TYRE_UNIT_FIRST_AXLE[selectedTyreUnit];
  const uint8_t last = TYRE_UNIT_LAST_AXLE[selectedTyreUnit];
  const uint8_t count = last - first + 1;
  const bool primeMover = selectedTyreUnit == 0;
  const uint16_t inset = rgb565(17, 29, 47);
  fillRoundRect(20, 110, 760, primeMover ? 357 : 263, 12, CARD);
  fillRoundRect(25, 114, 750, primeMover ? 349 : 251, 10, inset);
  drawText(42, 122, "RIGHT", 1, MUTED);
  drawText(42, primeMover ? 390 : 272, "LEFT", 1, MUTED);
  const int firstCenter = tyreUnitColumnX(0, count);
  const int lastCenter = tyreUnitColumnX(count - 1, count);
  const int bodyTop = tyreUnitRowY(1) + TYRE_UNIT_H;
  const int bodyHeight = tyreUnitRowY(2) - bodyTop;
  if (primeMover) {
    // The cropped photographic axle meets the fixed steer tyres behind the engine.
    static_assert(188 >= TYRE_UNIT_PRIME_ROW_Y[0] + TYRE_UNIT_STEER_H &&
                  188 + STEER_AXLE_UNIT_H <=
                      TYRE_UNIT_PRIME_ROW_Y[3] + TYRE_UNIT_H - TYRE_UNIT_STEER_H &&
                  89 + STEER_AXLE_UNIT_W / 2 == TYRE_UNIT_PRIME_CENTER_X[0],
                  "Unit steer axle photo must meet both steer tyres");
    drawPhoto(89, 188, STEER_AXLE_UNIT_W, STEER_AXLE_UNIT_H,
              STEER_AXLE_UNIT_RGB565, STEER_AXLE_UNIT_ALPHA);
    static_assert(202 >= TYRE_UNIT_PRIME_ROW_Y[0] + TYRE_UNIT_STEER_H &&
                  202 + UNIT_POWERTRAIN_H <=
                      TYRE_UNIT_PRIME_ROW_Y[3] + TYRE_UNIT_H - TYRE_UNIT_STEER_H,
                  "Unit powertrain photo must clear the steer tyre cards");
    static_assert(219 >= TYRE_UNIT_PRIME_ROW_Y[1] + TYRE_UNIT_H &&
                  219 + UNIT_DIFF_V2_H <= TYRE_UNIT_PRIME_ROW_Y[2],
                  "Unit differential photo must clear the inner tyre cards");
    static_assert(326 < 47 + UNIT_POWERTRAIN_W &&
                  326 + UNIT_FRONT_SHAFT_W >= 420,
                  "Unit shaft must bridge the gearbox and front differential");
    drawPhoto(326, 278, UNIT_FRONT_SHAFT_W, UNIT_FRONT_SHAFT_H,
              UNIT_FRONT_SHAFT_RGB565, UNIT_FRONT_SHAFT_ALPHA);
    drawPhoto(47, 202, UNIT_POWERTRAIN_W, UNIT_POWERTRAIN_H,
              UNIT_POWERTRAIN_RGB565, UNIT_POWERTRAIN_ALPHA);
    drawPhoto(420, 219, UNIT_DIFF_V2_W, UNIT_DIFF_V2_H,
              UNIT_DIFF_V2_RGB565, UNIT_DIFF_V2_ALPHA);
  }
  for (uint8_t column = 0; column < count; ++column) {
    const uint8_t axle = first + column;
    const int center = tyreUnitColumnX(column, count);
    if (!primeMover) {
      char axleLabel[8];
      snprintf(axleLabel, sizeof(axleLabel), "AX %u", static_cast<unsigned>(axle + 1));
      drawText(center - static_cast<int>(strlen(axleLabel)) * 6,
               120, axleLabel, 2, MUTED);
    }
    if (!primeMover) {
      static_assert(TYRE_UNIT_ROW_Y[1] + TYRE_UNIT_H - 1 +
                        HENDRICKSON_UNIT_H == TYRE_UNIT_ROW_Y[2] + 1 &&
                    HENDRICKSON_UNIT_AXLE_X > 0 &&
                    HENDRICKSON_UNIT_AXLE_X < HENDRICKSON_UNIT_W,
                    "Unit AAT axle must meet both inner tyre cards");
      drawPhoto(center - HENDRICKSON_UNIT_AXLE_X, bodyTop - 1,
                HENDRICKSON_UNIT_W, HENDRICKSON_UNIT_H,
                HENDRICKSON_UNIT_RGB565, HENDRICKSON_UNIT_ALPHA);
    }
    for (uint8_t row = 0; row < 4; ++row) {
      const uint8_t number = tyreNumber(axle, row);
      if (!number) continue;
      const int width = axle == 0 ? TYRE_UNIT_STEER_W : TYRE_UNIT_W;
      const int height = axle == 0 ? TYRE_UNIT_STEER_H : TYRE_UNIT_H;
      const int x = center - width / 2;
      const int y = tyreUnitCardY(axle, row);
      drawTyreLifeWindow(x, y, width, height, 8, number);
      const char *position = axle == 0 ? "SINGLE" :
                             (row == 0 || row == 3 ? "OUTER" : "INNER");
      drawText(center - static_cast<int>(strlen(position)) * 3,
               y + (axle == 0 ? 41 : 30), position, 1, WHITE);
    }
    if (axle != 0) {
      drawTyreMating(center,
                     tyreUnitRowY(0) + TYRE_UNIT_H - 2, 70,
                     tyreUnitRowY(1) -
                     (tyreUnitRowY(0) + TYRE_UNIT_H) + 4,
                     axle, 0, 100);
      drawTyreMating(center,
                     tyreUnitRowY(2) + TYRE_UNIT_H - 2, 70,
                     tyreUnitRowY(3) -
                     (tyreUnitRowY(2) + TYRE_UNIT_H) + 4,
                     axle, 1, 100);
    }
  }
  const char *name = tyreUnitName(selectedTyreUnit);
  if (selectedTyreUnit != 0)
    drawText((count == 3 ? (firstCenter + tyreUnitColumnX(1, count)) / 2 :
              (firstCenter + lastCenter) / 2) -
             static_cast<int>(strlen(name)) * 3,
             bodyTop + bodyHeight / 2 - 4, name, 1, WHITE);
}

static void drawTyreDetailStatic() {
  const uint8_t axle = tyreAxle(selectedTyre);
  const uint16_t inset = rgb565(17, 29, 47);
  char label[48];
  drawCard3D(20, 110, 760, 263);
  drawTyreLifeWindow(42, 130, 138, 122, 12, selectedTyre);
  drawText(80, 218, "TYRE", 2, WHITE);
  drawText(210, 132, "INDIVIDUAL TYRE FOLDER", 2, MUTED);
  snprintf(label, sizeof(label), "AXLE %u / %s",
           static_cast<unsigned>(axle + 1), tyreGroup(axle));
  drawText(210, 169, label, 2, WHITE);
  drawText(210, 207, tyrePosition(selectedTyre), 3, WHITE);
  drawText(210, 239, !tyreDistanceTrusted() ? "DISTANCE DATA UNAVAILABLE" :
           tyreOdometerReady(millis()) ? "DISTANCE LIVE" : "DISTANCE LAST KNOWN",
           1, tyreDistanceTrusted() ? MUTED : AMBER);
  fillRoundRect(42, 274, 350, 78, 7, inset);
  fillRoundRect(406, 274, 352, 78, 7, inset);
  if (!tyre_state::ready()) {
    drawText(62, 289, "TYRE STORAGE UNAVAILABLE", 2, AMBER);
    drawText(62, 328, "NO DATA CAN BE CHANGED", 1, MUTED);
  } else if (!tyreDistanceTrusted()) {
    drawText(62, 289, "DISTANCE DATA UNAVAILABLE", 2, AMBER);
    drawText(62, 328, "TYRE RECORDS PRESERVED; SERVICE NEEDED", 1, MUTED);
  } else if (tyre_state::active(selectedTyre)) {
    const double travelled = tyre_state::travelledKm(selectedTyre,
                                                     tripExtras.longTerm.km);
    const uint32_t limit = tyre_state::lifeKm(tyreLifeGroup(axle));
    const double remaining = max(0.0, 100.0 * (1.0 - travelled / limit));
    snprintf(label, sizeof(label), "TRAVELLED %.1f KM", travelled);
    drawText(62, 282, label, 2, WHITE);
    snprintf(label, sizeof(label), "LIFE LIMIT %lu KM",
             static_cast<unsigned long>(limit));
    drawText(62, 305, label, 2, MUTED);
    if (travelled >= limit) drawText(62, 328, "LIFE LIMIT REACHED", 2, WHITE);
    else {
      snprintf(label, sizeof(label), "%.1f%% LIFE REMAINING", remaining);
      drawText(62, 328, label, 2, WHITE);
    }
  } else {
    drawText(62, 289, "NO TYRE DATA", 3, MUTED);
    drawText(62, 328, "SELECT THIS POSITION, THEN TAP NEW", 1, MUTED);
  }
  if (tyre_state::ready() && tyre_state::active(selectedTyre)) {
    uint32_t fittedRaw = 0;
    if (tyre_state::fittedOdometerRaw(selectedTyre, fittedRaw)) {
      drawText(426, 284, "FITTED ODO", 2, MUTED);
      snprintf(label, sizeof(label), "%.3f KM", double(fittedRaw) * 0.005);
      drawText(426, 316, label, 3, WHITE);
    } else {
      drawText(426, 284, "CALC FIT ODO", 2, MUTED);
      double estimatedKm = 0;
      if (calculatedTyreFittedOdometer(selectedTyre, estimatedKm)) {
        snprintf(label, sizeof(label), "%.3f KM", estimatedKm);
        drawText(426, 316, label, 3, WHITE);
        drawText(426, 340, "ESTIMATE FROM LIVE ECM ODO", 1, MUTED);
      } else {
        drawText(426, 316, "-- KM", 3, MUTED);
        drawText(426, 340, !tyreDistanceTrusted() ?
                 "DISTANCE DATA UNAVAILABLE" :
                 !tyreOdometerReady(millis()) ?
                 "WAIT FOR LIVE ECM ODO" : "ODO HISTORY MISMATCH",
                 1, AMBER);
      }
    }
  }
}

static void drawTyreActionBar() {
  char status[64];
  const uint8_t selectedCount = tyreSelectedCount();
  const bool unusable = !tyre_state::ready() || !tyreDistanceTrusted();
  if (!tyre_state::ready())
    snprintf(status, sizeof(status), "TYRE STORAGE UNAVAILABLE - SERVICE");
  else if (!tyreDistanceTrusted())
    snprintf(status, sizeof(status), "DISTANCE DATA UNAVAILABLE - SERVICE");
  else if (tyreNotice[0]) snprintf(status, sizeof(status), "%s", tyreNotice);
  else if (tyrePickMode == TyrePickMode::MoveDestination)
    snprintf(status, sizeof(status), "MOVE: TAP AN UNREGISTERED DESTINATION");
  else if (tyrePickMode == TyrePickMode::SwapDestination)
    snprintf(status, sizeof(status), "SWAP: TAP A REGISTERED DESTINATION");
  else if (tyrePickMode == TyrePickMode::Selecting)
    snprintf(status, sizeof(status), "%u SELECTED / TAP TYRES TO CHOOSE", selectedCount);
  else status[0] = '\0';
  if (status[0])
    drawText(24, 92, status, 1, unusable || tyreNotice[0] ? AMBER : MUTED);
  if (tyrePickMode == TyrePickMode::None) {
    drawOutlineButton(TYRE_PERCENT_X, TYRE_PERCENT_Y, TYRE_PERCENT_W,
                      TYRE_PERCENT_H, tyreShowPercent ? WHITE : MUTED);
    drawText(TYRE_PERCENT_X + 8, TYRE_PERCENT_Y + 10,
             tyreShowPercent ? "HIDE %" : "SHOW %", 2, WHITE);
  }
  const uint16_t selectEdge = tyrePickMode == TyrePickMode::None ? GREEN : CYAN;
  drawOutlineButton(TYRE_SELECT_X, TYRE_ACTION_Y, TYRE_SELECT_W,
                    TYRE_ACTION_H, selectEdge);
  drawText(TYRE_SELECT_X + 26, TYRE_ACTION_Y + 24, "SELECT", 3, WHITE);
  if (tyrePickMode == TyrePickMode::None) return;
  for (uint8_t i = 1; i < 5; ++i) {
    const int x = TYRE_ACTION_X + (i - 1) * (TYRE_ACTION_W + TYRE_ACTION_GAP);
    const char *label = TYRE_ACTION_LABELS[i];
    const uint16_t edge = selectedCount ? (i == 4 ? AMBER : GREEN) : MUTED;
    drawOutlineButton(x, TYRE_ACTION_Y, TYRE_ACTION_W, TYRE_ACTION_H,
                      edge);
    drawText(x + (TYRE_ACTION_W - static_cast<int>(strlen(label)) * 12) / 2,
             TYRE_ACTION_Y + 27, label, 2, selectedCount ? WHITE : MUTED);
  }
}

static void drawTyreConfirmStatic() {
  drawCard3D(20, 110, 760, 268);
  const char *action = tyreConfirmChange == TyreChange::New ? "NEW TYRE" :
                       tyreConfirmChange == TyreChange::Move ? "MOVE TYRE DATA" :
                       tyreConfirmChange == TyreChange::Swap ? "SWAP TYRE DATA" :
                       "DELETE TYRE DATA";
  drawText(42, 127, action, 3, WHITE);
  char summary[72];
  if (tyreConfirmChange == TyreChange::New ||
      tyreConfirmChange == TyreChange::Delete) {
    uint8_t count = 0, replacements = 0;
    for (uint8_t slot = 1; slot <= TYRE_COUNT; ++slot) {
      if (!(tyreConfirmMask & tyreSlotBit(slot))) continue;
      ++count;
      if (tyre_state::active(slot)) ++replacements;
    }
    snprintf(summary, sizeof(summary), "%u POSITION%s SELECTED",
             count, count == 1 ? "" : "S");
    drawText(42, 161, summary, 2, CYAN);
    // Show every fixed position ID before replacing or clearing its data.
    // Fourteen position IDs fit the logical 800x480 screen at font scale two.
    char ids[72] = {};
    uint8_t line = 0, onLine = 0;
    for (uint8_t slot = 1; slot <= TYRE_COUNT; ++slot) {
      if (!(tyreConfirmMask & tyreSlotBit(slot))) continue;
      char id[5];
      formatTyreId(slot, id, sizeof(id));
      if (onLine) strncat(ids, " ", sizeof(ids) - strlen(ids) - 1);
      strncat(ids, id, sizeof(ids) - strlen(ids) - 1);
      if (++onLine == 14) {
        drawText(42, 188 + line * 25, ids, 2, WHITE);
        ids[0] = '\0';
        onLine = 0;
        ++line;
      }
    }
    if (onLine) drawText(42, 188 + line * 25, ids, 2, WHITE);
    if (tyreConfirmChange == TyreChange::New) {
      drawText(42, 276, replacements ?
               "EXISTING DATA REPLACED; COUNTERS START AT 0 KM" :
               "COUNTERS START AT 0 KM", 2, replacements ? AMBER : GREEN);
    } else {
      drawText(42, 276, "CLEARS TYRE DATA; POSITION IDS STAY FIXED", 2, AMBER);
    }
  } else {
    char source[5], destination[5];
    formatTyreId(tyreConfirmSource, source, sizeof(source));
    formatTyreId(tyreConfirmDestination, destination, sizeof(destination));
    snprintf(summary, sizeof(summary), "%s  ->  %s", source, destination);
    drawText(42, 179, summary, 3, CYAN);
    drawText(42, 224, tyreConfirmChange == TyreChange::Move ?
             "SOURCE DATA MOVES; SOURCE IS CLEARED" :
             "BOTH COUNTERS EXCHANGE POSITIONS", 2, MUTED);
  }
  if (tyreNotice[0]) drawText(42, 296, tyreNotice, 1, AMBER);
  drawOutlineButton(40, 315, 720, 55,
                    tyreConfirmHoldMs ? AMBER : GREEN);
  drawText(263, 334, "HOLD 1.5S TO CONFIRM", 2,
           tyreConfirmHoldMs ? AMBER : GREEN);
}

static void drawUpdateLive(uint32_t now) {
  ota::Snapshot state = ota::snapshot();
  char buf[96];
  drawCard3D(20, 110, 760, 265);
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
  const bool canCheck = state.configured && !ota::busy() &&
                        state.phase != ota::Phase::Connecting;
  const bool canInstall = state.phase == ota::Phase::Available;
  drawOutlineButton(40, 318, 350, 50, canCheck ? GREEN : MUTED);
  drawText(185, 333, "CHECK", 2, canCheck ? GREEN : MUTED);
  drawOutlineButton(410, 318, 350, 50, canInstall ? AMBER : MUTED);
  drawText(543, 333, otaInstallHoldMs ? "HOLD 2S" : "INSTALL", 2,
           canInstall ? AMBER : MUTED);
}

static void drawWifiButton(int x, int y, int w, int h, const char *label,
                           uint16_t color) {
  const KeyFlashKind kind = currentPage == Page::TripLocationKeyboard ?
                            KeyFlashKind::Trip :
                            currentPage == Page::WifiKeyboard ?
                            KeyFlashKind::Wifi : KeyFlashKind::None;
  const bool flashing = kind != KeyFlashKind::None &&
                        keyFlashMatches(kind, x, y, w, h);
  drawOutlineButton(x, y, w, h, flashing ? WHITE : color);
  if (flashing && keyFlashPhase == 1)
    fillRoundRect(x + 3, y + 3, w - 6, h - 6, 7,
                  rgb565(39, 57, 82));
  int textWidth = static_cast<int>(strlen(label)) * 12;
  drawText(x + (w - textWidth) / 2, y + (h - 14) / 2, label, 2,
           color == MUTED ? MUTED : WHITE);
}

static const char *wifiKeyRow(uint8_t mode, uint8_t row) {
  static const char *letters[] = {"qwertyuiop", "asdfghjkl", "zxcvbnm"};
  static const char *numbers[] = {"1234567890", "-_@./:\\?!", "#$%&*+="};
  static const char *symbols[] = {"`~^|[]{}()", ";,'\"<>", ""};
  return mode == 0 ? letters[row] : mode == 1 ? numbers[row] : symbols[row];
}

static void drawWifiScanLive() {
  ota::Snapshot state = ota::snapshot();
  drawCard3D(20, 110, 760, 265);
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
    drawOutlineButton(42, y, 716, 40, CYAN);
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
  drawCard3D(20, 110, 760, 265);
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
  else if (currentPage == Page::TripDetail) drawTripDetailStatic();
  else if (currentPage == Page::TripLocationKeyboard) { /* Keyboard below. */ }
  else if (currentPage == Page::Aftertreatment) drawAftertreatmentStatic();
  else if (currentPage == Page::UdaDetail) drawUdaDetailStatic();
  else if (currentPage == Page::UdaTools) drawUdaToolsStatic();
  else if (currentPage == Page::UdaDoserSampling) drawUdaPlaceholderStatic();
  else if (currentPage == Page::Engine) drawEngineStatic();
  else if (currentPage == Page::EnginePicker) drawEnginePickerStatic();
  else if (currentPage == Page::Diagnostics) drawDiagStatic();
  else if (currentPage == Page::DiagnosticsHistoryDetail) drawSavedScanDetailStatic();
  else if (currentPage == Page::DiagnosticsClear) drawClearMenuStatic();
  else if (currentPage == Page::DiagnosticsConfirm) drawClearConfirmStatic();
  else if (currentPage == Page::Connections) drawConnectionsStatic();
  else if (currentPage == Page::Update) { /* Dynamic card below. */ }
  else if (currentPage == Page::TyreSyncPair) drawTyreSyncPairStatic();
  else if (currentPage == Page::Storage) drawStorageStatic();
  else if (currentPage == Page::LogFiles) drawLogFilesStatic();
  else if (currentPage == Page::Maintenance) drawMaintenanceStatic();
  else if (currentPage == Page::MaintenanceDetail) drawMaintenanceDetailStatic();
  else if (currentPage == Page::Settings) drawSettingsHubStatic();
  else if (currentPage == Page::FuelCorrection) drawFuelCorrectionStatic();
  else if (currentPage == Page::DefCorrection) drawDefCorrectionStatic();
  else if (currentPage == Page::DefRefill) drawDefRefillStatic();
  else if (currentPage == Page::DefReview) drawDefRefillStatic();
  else if (currentPage == Page::ScreenLock) drawScreenLockStatic();
  else if (currentPage == Page::RefuelPrompt) drawRefuelPromptStatic();
  else if (currentPage == Page::TripResetChoice) drawTripResetChoiceStatic();
  else if (currentPage == Page::NumberEntry) drawNumberEntryStatic();
  else if (currentPage == Page::TyreSettings) drawTyreSettingsStatic();
  else if (currentPage == Page::WifiScan || currentPage == Page::WifiKeyboard) { /* Dynamic card below. */ }
  else if (currentPage == Page::TyreManagement) drawTyreStatic();
  else if (currentPage == Page::TyreUnit) drawTyreUnitStatic();
  else if (currentPage == Page::TyreDetail) drawTyreDetailStatic();
  else if (currentPage == Page::TyreConfirm) drawTyreConfirmStatic();
  if (currentPage == Page::TyreManagement || currentPage == Page::TyreUnit ||
      currentPage == Page::TyreDetail) drawTyreActionBar();
}

static void drawTripLive(uint32_t now) {
  char buf[48];
  for (uint8_t i = 0; i < 4; ++i) {
    const int x = i % 2 ? 410 : 20;
    const int y = i < 2 ? 101 : 237;
    double km = 0, liters = 0;
    const bool distanceFresh = i != 3 || lifespanDistanceFresh(now);
    const bool fuelFresh = i != 3 || lifespanFuelFresh(now);
    if (i == 3) {
      km = cumulativeAnchors.distanceRaw * 0.005;
      liters = cumulativeAnchors.fuelRaw * 0.001;
    } else tripValues(i, km, liters);
    fillRect(x + 18, y + 62, 332, 59, CARD);
    if (distanceFresh) snprintf(buf, sizeof(buf), "%.1f KM", km);
    else snprintf(buf, sizeof(buf), "-- KM");
    drawText(x + 18, y + 65, buf, 2, WHITE);
    if (fuelFresh) snprintf(buf, sizeof(buf), "%.1f L", liters);
    else snprintf(buf, sizeof(buf), "-- L");
    drawText(x + 200, y + 65, buf, 2, WHITE);
    if (distanceFresh && fuelFresh && liters > 0.00001)
      snprintf(buf, sizeof(buf), "%.2f KM/L", km / liters);
    else snprintf(buf, sizeof(buf), "-- KM/L");
    drawText(x + 18, y + 94, buf, 2, MUTED);
    if (i < 3) {
      double startKm = 0;
      drawText(x + 200, y + 93, "START ODO", 1, MUTED);
      if (tripStartOdometer(i, startKm))
        snprintf(buf, sizeof(buf), "%.3f KM", startKm);
      else snprintf(buf, sizeof(buf), "-- KM");
      drawText(x + 200, y + 105, buf, 2, WHITE);
    }
  }
}

static void drawTripDetailLive(uint32_t now) {
  double km = 0, liters = 0;
  const bool lifespan = selectedTrip == 3;
  const bool distanceFresh = !lifespan || lifespanDistanceFresh(now);
  const bool fuelFresh = !lifespan || lifespanFuelFresh(now);
  if (lifespan) {
    km = cumulativeAnchors.distanceRaw * 0.005;
    liters = cumulativeAnchors.fuelRaw * 0.001;
  } else tripValues(selectedTrip, km, liters);
  char buf[48];
  fillRect(36, 159, 208, 38, CARD);
  if (distanceFresh) snprintf(buf, sizeof(buf), lifespan ? "%.3f KM" : "%.2f KM", km);
  else snprintf(buf, sizeof(buf), "-- KM");
  drawText(36, 165, buf, 2, WHITE);
  fillRect(296, 159, 208, 38, CARD);
  if (fuelFresh) snprintf(buf, sizeof(buf), lifespan ? "%.3f L" : "%.2f L", liters);
  else snprintf(buf, sizeof(buf), "-- L");
  drawText(296, 165, buf, 2, WHITE);
  fillRect(556, 159, 208, 38, CARD);
  if (distanceFresh && fuelFresh && liters > 0.00001)
    snprintf(buf, sizeof(buf), "%.2f KM/L", km / liters);
  else snprintf(buf, sizeof(buf), "-- KM/L");
  drawText(556, 165, buf, 2, WHITE);
  if (selectedTrip > 0 && selectedTrip < 3) {
    fillRect(110, 239, 608, 21, CARD);
    drawText(110, 241, tripDisplayName(selectedTrip), 2, WHITE);
  }
  if (selectedTrip < 3) {
    const char *from = selectedTrip == 0 ? refuelLocations.from :
                       tripExtras.from[selectedTrip - 1];
    const char *to = selectedTrip == 0 ? refuelLocations.to :
                     tripExtras.to[selectedTrip - 1];
    const int valueY = selectedTrip == 0 ? 265 : 291;
    fillRect(36, valueY, 312, 23, CARD);
    fillRect(426, valueY, 312, 23, CARD);
    drawText(36, valueY + 3, from[0] ? from : "TAP TO SET", 2,
             from[0] ? WHITE : MUTED);
    drawText(426, valueY + 3, to[0] ? to : "TAP TO SET", 2,
             to[0] ? WHITE : MUTED);
  }
  if (lifespan) {
    drawCard3D(20, 315, 760, 60);
    drawText(40, 334, distanceFresh ? "ODOMETER LIVE" :
             lastDistanceValidMs ? "ODOMETER STALE" : "ODOMETER WAITING", 2,
             distanceFresh ? GREEN : AMBER);
    drawText(430, 334, fuelFresh ? "FUEL LIVE" :
             lastFuelCounterValidMs ? "FUEL STALE" : "FUEL WAITING", 2,
             fuelFresh ? GREEN : AMBER);
  } else {
    const uint16_t resetColor = resetHoldMs ? AMBER : CYAN;
    const int resetX = selectedTrip == 0 ? 202 : 20;
    const int resetW = selectedTrip == 0 ? 578 : 760;
    drawOutlineButton(resetX, 325, resetW, 54, resetColor);
    const char *label = tripArchiveFlow == TripArchiveFlow::Pending ?
        "SAVING TRIP TO SD LOG..." :
        tripArchiveFlow == TripArchiveFlow::Error ?
        "TRIP LOG FAILED - HOLD TO RETRY" :
        resetFeedbackMs && now - resetFeedbackMs < 2500 ?
        (refuelFeedback[0] ? refuelFeedback : "TRIP RESET") :
        selectedTrip == 2 ? "HOLD 1.5S TO RESET TRIP" :
                            "HOLD 1.5S TO SAVE + RESET TRIP";
    drawText(resetX + resetW / 2 - static_cast<int>(strlen(label)) * 6,
             343, label, 2, resetHoldMs ? AMBER : WHITE);
    if (selectedTrip == 0) {
      drawOutlineButton(20, 325, 170, 54,
                        topUpFlow == TripArchiveFlow::Error ? AMBER : CYAN);
      char topUpLabel[26];
      if (topUpIntent.version)
        snprintf(topUpLabel, sizeof(topUpLabel), "%s",
                 topUpFlow == TripArchiveFlow::Error ? "RETRY SAVE" : "SAVING...");
      else if (topUpLastId)
        snprintf(topUpLabel, sizeof(topUpLabel), "LAST %.1f L", topUpLastLitres);
      else snprintf(topUpLabel, sizeof(topUpLabel), "LOG A TOP UP");
      drawText(32, 348, topUpLabel, 1,
               topUpFlow == TripArchiveFlow::Error ? AMBER : CYAN);
    }
  }
}

static void drawUdaStatusCardLive(uint32_t now) {
  char buf[48];
  fillRect(428, 279, 332, 27, CARD);
  fillRect(428, 327, 332, 20, CARD);
  if (udaStatusFresh(now)) {
    const char *mode = udaModeLabel(udaMode());
    drawText(428, 280, mode, strlen(mode) <= 17 ? 3 : 2,
             udaMode() == 15 ? AMBER : WHITE);
  } else {
    drawText(428, 280, udaFrameFresh(now) ? "UNKNOWN" : "--", 3, MUTED);
  }
  formatUdaFaultSummary(now, buf, sizeof(buf));
  drawText(428, 330, buf, 2, strncmp(buf, "FAULT ", 6) == 0 ? AMBER :
           strcmp(buf, "NO REPORTED FAULT") == 0 ? GREEN : MUTED);
}

static void drawAftertreatmentLive(uint32_t now) {
  const AftertreatmentReading *readings[3] = {&outletNox, &defRequested, &defEstimated};
  const int xs[3] = {38, 428, 38};
  const int valueYs[3] = {155, 155, 282};
  const int statusYs[3] = {214, 214, 315};
  char buf[48];
  for (uint8_t i = 0; i < 3; ++i) {
    const AftertreatmentReading &reading = *readings[i];
    bool fresh = reading.lastMs && now - reading.lastMs <= (i == 0 ? NOX_FRESH_MS : DOSE_FRESH_MS);
    fillRect(xs[i], valueYs[i], 300, 32, CARD);
    fillRect(i == 2 ? 296 : xs[i], statusYs[i], i == 2 ? 84 : 145, 18, CARD);
    if (fresh && reading.valid) {
      if (i == 0) snprintf(buf, sizeof(buf), "%.1f", reading.value);
      else snprintf(buf, sizeof(buf), "%.2f", reading.value);
      drawText(xs[i], valueYs[i], buf, 4, WHITE);
      drawText(i == 2 ? 296 : xs[i], statusYs[i], "LIVE", 2, GREEN);
    } else {
      drawText(xs[i], valueYs[i], "--", 4, MUTED);
      drawText(i == 2 ? 296 : xs[i], statusYs[i],
               i == 2 ? (!reading.lastMs ? "WAIT" : fresh ? "N/A" : "STALE") :
               (!reading.lastMs ? "WAITING" : fresh ? "UNAVAILABLE" : "STALE"),
               2, AMBER);
    }
  }
  drawOutlineButton(38, 337, 160, 34, GREEN);
  drawText(44, 347, "DEF REFILL", 2, GREEN);
  drawOutlineButton(210, 337, 160, 34, CYAN);
  drawText(233, 347, "TOP UP", 2, CYAN);
  drawUdaStatusCardLive(now);
}

static void drawUdaDetailLive(uint32_t now) {
  const bool fresh = udaStatusFresh(now);
  char buf[48];
  fillRect(124, 112, 374, 21, CARD);
  drawText(126, 114, fresh ? udaModeLabel(udaMode()) :
           udaFrameFresh(now) ? "STATUS UNKNOWN" :
           udaStatus.lastMs ? "DATA STALE" : "WAITING FOR UDA", 2,
           fresh && udaMode() != 15 ? WHITE : MUTED);
  for (uint8_t i = 0; i < UDA_FIELD_COUNT; ++i) {
    const bool right = i >= 5;
    const uint8_t row = right ? i - 5 : i;
    const int x = right ? 428 : 36;
    const int y = 182 + row * 38;
    fillRect(x, y, 340, 19, CARD);
    const uint8_t value = fresh ? udaFieldValue(i) : 3;
    const bool unavailable = i != 0 && i != 7 && value == 3;
    drawText(x, y, fresh ? UDA_FIELDS[i].values[value] : "--", 2,
             fresh && UDA_FIELDS[i].issues[value] ? AMBER :
             !fresh || unavailable || (i == 8 && value == 2) ? MUTED : WHITE);
  }
  fillRect(428, 334, 340, 19, CARD);
  formatUdaDm1(now, buf, sizeof(buf));
  drawText(428, 334, buf, 2,
           strncmp(buf, "SPN ", 4) == 0 ? AMBER :
           strcmp(buf, "NO ACTIVE DTC") == 0 ? GREEN : MUTED);
  fillRect(36, 373, 720, 12, CARD);
  if (udaFrameFresh(now))
    snprintf(buf, sizeof(buf), "RAW B5-B8: %02X %02X %02X %02X",
             udaStatus.raw[0], udaStatus.raw[1], udaStatus.raw[2], udaStatus.raw[3]);
  else snprintf(buf, sizeof(buf), "RAW B5-B8: -- (NO FRESH FRAME)");
  drawText(36, 374, buf, 1, MUTED);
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
  if (param == EngineParam::EngineHours) maxAge = ENGINE_HOURS_FRESH_MS;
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

static bool flushRows(int y, int height) {
  if (!lcd || !pixels || !scaledRows || y < 0 || height < 1 || y + height > H)
    return false;
  // Expand each changed logical band into a small physical band. A single
  // staging buffer avoids keeping a second full-screen image in PSRAM.
  const int first = y * LCD_H / H;
  const int end = ((y + height) * LCD_H + H - 1) / H;
  for (int physicalY = first; physicalY < end; physicalY += SCALE_ROWS) {
    const int count = min(SCALE_ROWS, end - physicalY);
    for (int row = 0; row < count; ++row) {
      const int sourceY = (physicalY + row) * H / LCD_H;
      const uint16_t *source = pixels + sourceY * W;
      uint16_t *target = scaledRows + row * LCD_W;
      for (int x = 0; x < LCD_W; ++x) target[x] = source[sourceX[x]];
    }
    if (!lcd->drawBitmap(0, physicalY, LCD_W, count,
                         reinterpret_cast<const uint8_t *>(scaledRows), 1000))
      return false;
  }
  return true;
}

// Only the expired tyre cards change during the orange pulse. Repaint their
// bands without rescaling the whole photo-backed map on every animation step.
static void drawTyrePulse() {
  if (!tyreDistanceTrusted()) return;
  bool upper = false, lower = false;
  if (currentPage == Page::TyreManagement) {
    for (uint8_t axle = 0; axle < TYRE_AXLES; ++axle) {
      if (!tyreOverviewVisible(axle)) continue;
      bool upperPair = false, lowerPair = false;
      for (uint8_t row = 0; row < 4; ++row) {
        const uint8_t slot = tyreNumber(axle, row);
        if (!slot || !tyreLifeExpired(slot)) continue;
        const int w = axle == 0 ? TYRE_STEER_W : TYRE_W;
        const int h = axle == 0 ? TYRE_STEER_H : TYRE_H;
        drawTyreLifeWindow(tyreOverviewCenter(axle) - w / 2,
                           tyreOverviewCardY(axle, row), w, h, 7, slot);
        if (row < 2) upper = upperPair = true;
        else lower = lowerPair = true;
      }
      if (axle != 0 && upperPair)
        drawTyreMating(tyreOverviewCenter(axle), TYRE_ROW_Y[0] + TYRE_H - 1,
                       37, TYRE_ROW_Y[1] - (TYRE_ROW_Y[0] + TYRE_H) + 2,
                       axle, 0, 70);
      if (axle != 0 && lowerPair)
        drawTyreMating(tyreOverviewCenter(axle), TYRE_ROW_Y[2] + TYRE_H - 1,
                       37, TYRE_ROW_Y[3] - (TYRE_ROW_Y[2] + TYRE_H) + 2,
                       axle, 1, 70);
    }
    if (upper) flushRows(140, 68);
    if (lower) flushRows(263, 68);
  } else if (currentPage == Page::TyreUnit) {
    const uint8_t first = TYRE_UNIT_FIRST_AXLE[selectedTyreUnit];
    const uint8_t last = TYRE_UNIT_LAST_AXLE[selectedTyreUnit];
    const uint8_t count = last - first + 1;
    for (uint8_t column = 0; column < count; ++column) {
      const uint8_t axle = first + column;
      const int center = tyreUnitColumnX(column, count);
      bool upperPair = false, lowerPair = false;
      for (uint8_t row = 0; row < 4; ++row) {
        const uint8_t slot = tyreNumber(axle, row);
        if (!slot || !tyreLifeExpired(slot)) continue;
        const int w = axle == 0 ? TYRE_UNIT_STEER_W : TYRE_UNIT_W;
        const int h = axle == 0 ? TYRE_UNIT_STEER_H : TYRE_UNIT_H;
        const int y = tyreUnitCardY(axle, row);
        drawTyreLifeWindow(center - w / 2, y, w, h, 8, slot);
        const char *position = axle == 0 ? "SINGLE" :
            (row == 0 || row == 3 ? "OUTER" : "INNER");
        drawText(center - static_cast<int>(strlen(position)) * 3,
                 y + (axle == 0 ? 41 : 30), position, 1, WHITE);
        if (row < 2) upper = upperPair = true;
        else lower = lowerPair = true;
      }
      if (axle != 0 && upperPair)
        drawTyreMating(center, tyreUnitRowY(0) + TYRE_UNIT_H - 2,
                       70, tyreUnitRowY(1) - (tyreUnitRowY(0) + TYRE_UNIT_H) + 4,
                       axle, 0, 100);
      if (axle != 0 && lowerPair)
        drawTyreMating(center, tyreUnitRowY(2) + TYRE_UNIT_H - 2,
                       70, tyreUnitRowY(3) - (tyreUnitRowY(2) + TYRE_UNIT_H) + 4,
                       axle, 1, 100);
    }
    if (selectedTyreUnit == 0) {
      if (upper) flushRows(122, 100);
      if (lower) flushRows(363, 102);
    } else {
      if (upper) flushRows(136, 99);
      if (lower) flushRows(269, 99);
    }
  } else if (currentPage == Page::TyreDetail && tyreLifeExpired(selectedTyre)) {
    drawTyreLifeWindow(42, 130, 138, 122, 12, selectedTyre);
    drawText(80, 218, "TYRE", 2, WHITE);
    flushRows(127, 128);
  }
}

static void drawLive() {
  if (pinUiState != PinUiState::Unlocked) {
    if (pageNeedsRedraw) {
      drawPinScreen();
      if (flushRows(0, H)) {
        pageNeedsRedraw = false;
        keyFlashDirty = false;
      }
      else Serial.println("LCD lock screen redraw failed");
    } else if (keyFlashDirty && keyFlashKind == KeyFlashKind::Pin) {
      drawPinScreen();
      if (flushRows(keyFlashY, keyFlashH)) {
        keyFlashDirty = false;
        if (keyFlashPhase == 0) keyFlashKind = KeyFlashKind::None;
      }
    }
    return;
  }
  if (currentPage == Page::TyreSyncPair && tyrePairCode &&
      static_cast<int32_t>(millis() - tyrePairExpiresMs) >= 0) {
    tyrePairCode = 0;
    pageNeedsRedraw = true;
  }
  if ((currentPage == Page::NumberEntry || currentPage == Page::ScreenLock) &&
      keyFlashDirty)
    pageNeedsRedraw = true;
  const bool tyreDistancePage = currentPage == Page::TyreManagement ||
                                currentPage == Page::TyreUnit ||
                                currentPage == Page::TyreDetail;
  static int8_t lastMaintenanceOdoFresh = -1;
  static uint32_t lastMaintenanceWholeKm = 0;
  if (currentPage == Page::Maintenance || currentPage == Page::MaintenanceDetail) {
    const int8_t fresh = lifespanDistanceFresh(millis()) &&
                         distanceSeenThisBoot ? 1 : 0;
    const uint32_t wholeKm = fresh ? cumulativeAnchors.distanceRaw / 200 : 0;
    if (lastMaintenanceOdoFresh != fresh ||
        (fresh && lastMaintenanceWholeKm != wholeKm)) pageNeedsRedraw = true;
    lastMaintenanceOdoFresh = fresh;
    lastMaintenanceWholeKm = wholeKm;
  } else lastMaintenanceOdoFresh = -1;
  if (tyreDistancePage && lastTyreTrustDraw >= 0 &&
      tyreDistanceTrusted() != (lastTyreTrustDraw != 0))
    pageNeedsRedraw = true;
  double tyreRedrawStepKm = 1.0;
  if (tyreDistancePage)
    for (uint8_t group = 0; group < tyre_state::kGroups; ++group)
      tyreRedrawStepKm = min(tyreRedrawStepKm,
                            tyre_state::lifeKm(group) / 200.0);
  if (tyreDistancePage && lastTyreDrawKm >= 0.0 &&
      fabs(tripExtras.longTerm.km - lastTyreDrawKm) >= tyreRedrawStepKm)
    pageNeedsRedraw = true;
  static int8_t lastCalculatedFitOdoFresh = -1;
  uint32_t storedFitRaw = 0;
  if (currentPage == Page::TyreDetail && tyre_state::ready() &&
      tyre_state::active(selectedTyre) &&
      !tyre_state::fittedOdometerRaw(selectedTyre, storedFitRaw)) {
    const int8_t fresh = tyreOdometerReady(millis()) ? 1 : 0;
    if (lastCalculatedFitOdoFresh != fresh) pageNeedsRedraw = true;
    lastCalculatedFitOdoFresh = fresh;
  } else lastCalculatedFitOdoFresh = -1;
  static int8_t lastDefEntryOdoFresh = -1;
  if (currentPage == Page::DefRefill && !defRefillCompleted &&
      defIntent.version != 1) {
    const int8_t fresh = lifespanDistanceFresh(millis()) ? 1 : 0;
    if (lastDefEntryOdoFresh != fresh) pageNeedsRedraw = true;
    lastDefEntryOdoFresh = fresh;
  } else lastDefEntryOdoFresh = -1;
  bool fullRedraw = pageNeedsRedraw;
  const bool keyFlashOnly = keyFlashDirty && !fullRedraw &&
      (currentPage == Page::TripLocationKeyboard ||
       currentPage == Page::WifiKeyboard);
  uint32_t now = millis();
  static uint32_t lastConnectionsDrawMs = 0;
  const bool connectionsDue = currentPage == Page::Connections &&
      (fullRedraw || now - lastConnectionsDrawMs >= 1000);
  bool tripCardsDue = currentPage == Page::TripEconomy &&
                      (fullRedraw || now - lastTripCardsDrawMs >= 1000);
  if (fullRedraw) {
    drawPageStatic();
  }
  if (connectionsDue) {
    drawConnectionsStatusLive();
    lastConnectionsDrawMs = now;
  }
  const bool statusDotsDue = canDotVisible() &&
      (lastCanDotState != (canTrafficFresh(now) ? 1 : 0) ||
       lastSdDotState != (sdMounted.load() ? 1 : 0));
  if (statusDotsDue) drawStatusDots(now);
  const bool defAccumDue = currentPage == Page::Aftertreatment &&
                           (fullRedraw || now - lastDefAccumDrawMs >= 1000);
  if (defAccumDue) {
    drawDefAccumulatedLive();
    lastDefAccumDrawMs = now;
  }
  if (currentPage == Page::TripEconomy) {
    if (tripCardsDue) {
      drawTripLive(now);
      lastTripCardsDrawMs = now;
    }
  }
  else if (currentPage == Page::TripDetail) drawTripDetailLive(now);
  else if (currentPage == Page::TripLocationKeyboard) drawTripLocationKeyboardLive();
  else if (currentPage == Page::Aftertreatment) drawAftertreatmentLive(now);
  else if (currentPage == Page::UdaTools) drawUdaStatusCardLive(now);
  else if (currentPage == Page::UdaDetail) drawUdaDetailLive(now);
  else if (currentPage == Page::Engine) drawEngineLive(now);
  else if (currentPage == Page::Update) drawUpdateLive(now);
  else if (currentPage == Page::WifiScan) drawWifiScanLive();
  else if (currentPage == Page::WifiKeyboard) drawWifiKeyboardLive();
  else if (currentPage == Page::LogFiles) drawTyreSyncStatusLive();
  bool diagPainted = currentPage == Page::Diagnostics && drawDiagLive(now, fullRedraw);
  if (fullRedraw) {
    if (flushRows(0, H)) {
      pageNeedsRedraw = false;
      keyFlashDirty = false;
      if (tyreDistancePage) {
        lastTyreDrawKm = tripExtras.longTerm.km;
        lastTyreTrustDraw = tyreDistanceTrusted() ? 1 : 0;
      }
    }
    else Serial.println("LCD full redraw failed");
    return;
  }
  if (currentPage == Page::TripEconomy) {
    if (tripCardsDue) flushRows(160, 210);
  } else if (currentPage == Page::Connections) {
    if (connectionsDue) flushRows(243, 112);
  } else if (currentPage == Page::LogFiles) {
    flushRows(422, 44);
  } else if (currentPage == Page::TripDetail) {
    flushRows(159, 226);
  } else if (currentPage == Page::TripLocationKeyboard) {
    if (keyFlashOnly) {
      if (flushRows(keyFlashY, keyFlashH)) {
        keyFlashDirty = false;
        if (keyFlashPhase == 0) keyFlashKind = KeyFlashKind::None;
      }
    } else flushRows(110, 265);
  } else if (currentPage == Page::Aftertreatment) {
    flushRows(155, 78);    // Top-row readings and freshness.
    flushRows(279, 92);    // Bottom-row reading, UDA status and DEF reset.
    if (defAccumDue) flushRows(399, 74);
  } else if (currentPage == Page::UdaTools) {
    flushRows(279, 92);    // The same live UDA status card as Aftertreatment.
  } else if (currentPage == Page::UdaDetail) {
    flushRows(112, 21);    // UDA mode.
    flushRows(182, 204);   // Status fields, DM1 and raw bytes.
  } else if (currentPage == Page::Engine && engineLayout.count > 0) {
    if (engineLayout.count <= 2) {
      flushRows(245, 40);  // Large-card values.
    } else {
      flushRows(211, 30);  // First row of small-card values.
      flushRows(319, 30);  // Second row of small-card values.
    }
  } else if (diagPainted) {
    flushRows(157, 228);
  } else if (tyreDistancePage) {
    drawTyrePulse();
  } else if (currentPage == Page::WifiKeyboard && keyFlashOnly) {
    if (flushRows(keyFlashY, keyFlashH)) {
      keyFlashDirty = false;
      if (keyFlashPhase == 0) keyFlashKind = KeyFlashKind::None;
    }
  } else if (currentPage == Page::Update || currentPage == Page::WifiScan ||
             currentPage == Page::WifiKeyboard) {
    flushRows(110, 265);
  }
  if (statusDotsDue) flushRows(20, 21);
}

static void sendCanDiagnostics() {
  const uint32_t now = millis();
  twai_status_info_t status = {};
  const bool statusOk = canReady && twai_get_status_info(&status) == ESP_OK;
  char body[896];
  snprintf(body, sizeof(body),
           "{\"board\":\"7\",\"version\":\"%s\",\"uptime_ms\":%lu,"
           "\"wifi_ip\":\"%s\",\"can_select_ok\":%s,\"can_ready\":%s,"
           "\"twai_state\":%d,\"twai_status_ok\":%s,\"rx_count\":%lu,"
           "\"last_rx_age_ms\":%ld,\"last_id\":\"%08lX\","
           "\"rx_queue\":%lu,\"rx_missed\":%lu,\"rx_overrun\":%lu,"
           "\"bus_errors\":%lu,\"tx_failed\":%lu,\"ecm_seen\":%s,"
           "\"last_ecm_age_ms\":%ld,\"active_requests\":%s,"
           "\"source_conflict\":%s,\"selector_input\":%d,"
           "\"selector_forces\":%lu,\"selector_verified\":%lu,"
           "\"selector_force_age_ms\":%ld,"
           "\"reset_attempts\":%lu,\"reset_successes\":%lu,"
           "\"reset_last_ok\":%s,\"reset_age_ms\":%ld}",
           APP_VERSION, static_cast<unsigned long>(now),
           WiFi.localIP().toString().c_str(),
           canSelectOk ? "true" : "false", canReady ? "true" : "false",
           statusOk ? static_cast<int>(status.state) : -1,
           statusOk ? "true" : "false",
           static_cast<unsigned long>(canRxCount),
           canLastRxMs ? static_cast<long>(now - canLastRxMs) : -1L,
           static_cast<unsigned long>(canLastId),
           statusOk ? static_cast<unsigned long>(status.msgs_to_rx) : 0UL,
           statusOk ? static_cast<unsigned long>(status.rx_missed_count) : 0UL,
           statusOk ? static_cast<unsigned long>(status.rx_overrun_count) : 0UL,
           statusOk ? static_cast<unsigned long>(status.bus_error_count) : 0UL,
           statusOk ? static_cast<unsigned long>(status.tx_failed_count) : 0UL,
           ecmSeen ? "true" : "false",
           ecmSeen ? static_cast<long>(now - lastEcmMs) : -1L,
           activeRequests ? "true" : "false",
           sourceConflict ? "true" : "false", canSelectorInput,
           static_cast<unsigned long>(canSelectorForceCount),
           static_cast<unsigned long>(canSelectorVerifiedCount),
           canSelectorLastForceMs ? static_cast<long>(now - canSelectorLastForceMs) : -1L,
           static_cast<unsigned long>(canResetAttempts),
           static_cast<unsigned long>(canResetSuccesses),
           canLastResetOk ? "true" : "false",
           canResetAttempts ? static_cast<long>(now - canLastResetMs) : -1L);
  diagnosticServer.sendHeader("Cache-Control", "no-store");
  diagnosticServer.send(200, "application/json", body);
}

static void wheelPayloadHex(const uint8_t data[8], bool present, char output[17]) {
  if (!present) {
    output[0] = '\0';
    return;
  }
  static constexpr char digits[] = "0123456789ABCDEF";
  for (uint8_t i = 0; i < 8; ++i) {
    output[i * 2] = digits[data[i] >> 4];
    output[i * 2 + 1] = digits[data[i] & 0x0F];
  }
  output[16] = '\0';
}

static void sendWheelDiagnostics() {
  const uint32_t now = millis();
  char hrwRaw[17], hrwBrakeRaw[17], ebcRaw[17], ebcBrakeRaw[17];
  wheelPayloadHex(hrwTrace.data, hrwTrace.count != 0, hrwRaw);
  wheelPayloadHex(hrwTrace.brakeData, hrwTrace.brakeCount != 0, hrwBrakeRaw);
  wheelPayloadHex(ebc2Trace.data, ebc2Trace.count != 0, ebcRaw);
  wheelPayloadHex(ebc2Trace.brakeData, ebc2Trace.brakeCount != 0, ebcBrakeRaw);
  char body[768];
  snprintf(body, sizeof(body),
           "{\"board\":\"7\",\"version\":\"%s\",\"uptime_ms\":%lu,"
           "\"hrw\":{\"pgn\":\"FE6E\",\"count\":%lu,\"last_sa\":%d,"
           "\"age_ms\":%ld,\"raw\":\"%s\",\"brake_count\":%lu,"
           "\"brake_age_ms\":%ld,\"brake_raw\":\"%s\"},"
           "\"ebc2\":{\"pgn\":\"FEBF\",\"count\":%lu,\"last_sa\":%d,"
           "\"age_ms\":%ld,\"raw\":\"%s\",\"brake_count\":%lu,"
           "\"brake_age_ms\":%ld,\"brake_raw\":\"%s\"}}",
           APP_VERSION, static_cast<unsigned long>(now),
           static_cast<unsigned long>(hrwTrace.count),
           hrwTrace.count ? static_cast<int>(hrwTrace.lastSa) : -1,
           hrwTrace.count ? static_cast<long>(now - hrwTrace.lastMs) : -1L,
           hrwRaw, static_cast<unsigned long>(hrwTrace.brakeCount),
           hrwTrace.brakeCount ? static_cast<long>(now - hrwTrace.lastBrakeMs) : -1L,
           hrwBrakeRaw, static_cast<unsigned long>(ebc2Trace.count),
           ebc2Trace.count ? static_cast<int>(ebc2Trace.lastSa) : -1,
           ebc2Trace.count ? static_cast<long>(now - ebc2Trace.lastMs) : -1L,
           ebcRaw, static_cast<unsigned long>(ebc2Trace.brakeCount),
           ebc2Trace.brakeCount ? static_cast<long>(now - ebc2Trace.lastBrakeMs) : -1L,
           ebcBrakeRaw);
  diagnosticServer.sendHeader("Cache-Control", "no-store");
  diagnosticServer.send(200, "application/json", body);
}

static void sendTripTotalsDiagnostics() {
  const uint32_t now = millis();
  char body[1400];
  snprintf(body, sizeof(body),
           "{\"board\":\"7\",\"version\":\"%s\",\"uptime_ms\":%lu,"
           "\"snapshot_loaded\":%s,\"snapshot_seq\":%lu,"
           "\"distance\":{\"pgn\":\"FEC1\",\"spn\":917,\"valid\":%s,"
           "\"raw\":%lu,\"km\":%.3f,\"age_ms\":%ld,\"rx\":%lu,"
           "\"requests\":%lu,\"accepted\":%lu,\"rejected\":%lu,\"rebaselined\":%lu},"
           "\"fuel\":{\"pgn\":\"FD09\",\"spn\":5054,\"valid\":%s,"
           "\"raw\":%lu,\"liters\":%.3f,\"age_ms\":%ld,\"rx\":%lu,"
           "\"requests\":%lu,\"accepted\":%lu,\"rejected\":%lu,\"rebaselined\":%lu},"
           "\"trips\":[{\"km\":%.3f,\"liters\":%.3f},"
           "{\"km\":%.3f,\"liters\":%.3f},{\"km\":%.3f,\"liters\":%.3f},"
           "{\"km\":%.3f,\"liters\":%.3f}],\"def_liters\":%.4f,"
           "\"skip_distance_mask\":%u,\"skip_fuel_mask\":%u}",
           APP_VERSION, static_cast<unsigned long>(now),
           loadedCumulativeSnapshot ? "true" : "false",
           static_cast<unsigned long>(cumulativeSaveSequence),
           (cumulativeAnchors.validMask & 1) ? "true" : "false",
           static_cast<unsigned long>(cumulativeAnchors.distanceRaw),
           cumulativeAnchors.distanceRaw * 0.005,
           lastDistanceValidMs ? static_cast<long>(now - lastDistanceValidMs) : -1L,
           static_cast<unsigned long>(distanceRxCount),
           static_cast<unsigned long>(distanceRequestCount),
           static_cast<unsigned long>(distanceAcceptedCount),
           static_cast<unsigned long>(distanceRejectedCount),
           static_cast<unsigned long>(distanceRebaselineCount),
           (cumulativeAnchors.validMask & 2) ? "true" : "false",
           static_cast<unsigned long>(cumulativeAnchors.fuelRaw),
           cumulativeAnchors.fuelRaw * 0.001,
           lastFuelCounterValidMs ? static_cast<long>(now - lastFuelCounterValidMs) : -1L,
           static_cast<unsigned long>(fuelCounterRxCount),
           static_cast<unsigned long>(fuelCounterRequestCount),
           static_cast<unsigned long>(fuelCounterAcceptedCount),
           static_cast<unsigned long>(fuelCounterRejectedCount),
           static_cast<unsigned long>(fuelCounterRebaselineCount),
           trip.km, trip.liters,
           tripExtras.pointToPoint[0].km, tripExtras.pointToPoint[0].liters,
           tripExtras.pointToPoint[1].km, tripExtras.pointToPoint[1].liters,
           tripExtras.longTerm.km, tripExtras.longTerm.liters,
           trip.defEstimatedLiters,
           unsigned(cumulativeAnchors.skipDistanceMask),
           unsigned(cumulativeAnchors.skipFuelMask));
  diagnosticServer.sendHeader("Cache-Control", "no-store");
  diagnosticServer.send(200, "application/json", body);
}

static void sendRawCanDiagnostics() {
  const int selectorLevel = board && board->getIO_Expander() &&
                            board->getIO_Expander()->getBase() ?
                            board->getIO_Expander()->getBase()->digitalRead(5) : -1;
  const uint32_t start = micros();
  int previous = gpio_get_level(GPIO_NUM_19);
  uint32_t transitions = 0;
  uint32_t highSamples = 0;
  uint32_t lowSamples = 0;
  while (static_cast<uint32_t>(micros() - start) < 100000) {
    const int level = gpio_get_level(GPIO_NUM_19);
    if (level != previous) ++transitions;
    if (level) ++highSamples;
    else ++lowSamples;
    previous = level;
  }
  twai_status_info_t status = {};
  const bool statusOk = canReady && twai_get_status_info(&status) == ESP_OK;
  char body[320];
  snprintf(body, sizeof(body),
           "{\"board\":\"7\",\"version\":\"%s\","
           "\"selector_pin_level\":%d,\"rx_gpio\":19,"
           "\"sample_us\":%lu,\"transitions\":%lu,"
           "\"high_samples\":%lu,\"low_samples\":%lu,"
           "\"twai_status_ok\":%s,\"twai_state\":%d,"
           "\"rx_queue\":%lu,\"bus_errors\":%lu}",
           APP_VERSION, selectorLevel,
           static_cast<unsigned long>(micros() - start),
           static_cast<unsigned long>(transitions),
           static_cast<unsigned long>(highSamples),
           static_cast<unsigned long>(lowSamples),
           statusOk ? "true" : "false",
           statusOk ? static_cast<int>(status.state) : -1,
           statusOk ? static_cast<unsigned long>(status.msgs_to_rx) : 0UL,
           statusOk ? static_cast<unsigned long>(status.bus_error_count) : 0UL);
  diagnosticServer.sendHeader("Cache-Control", "no-store");
  diagnosticServer.send(200, "application/json", body);
}

static bool forceCanSelector() {
  auto *expander = board && board->getIO_Expander() ?
                   board->getIO_Expander()->getBase() : nullptr;
  ++canSelectorForceCount;
  canSelectorLastForceMs = millis();
  // CH422G caches output levels. Toggle first so a repeated reassertion
  // performs a real I2C write even when the cached state was already HIGH.
  const bool lowOk = expander && expander->digitalWrite(5, 0);
  delay(2);
  const bool highOk = expander && expander->digitalWrite(5, 1);
  delay(2); // Let the mux settle before reading the physical EXIO5 pin.
  canSelectorInput = expander ? expander->digitalRead(5) : -1;
  canSelectOk = lowOk && highOk && canSelectorInput == 1;
  if (canSelectOk) ++canSelectorVerifiedCount;
  Serial.printf("CAN selector low=%u high=%u input=%d verified=%u attempts=%lu\n",
                lowOk ? 1 : 0, highOk ? 1 : 0, canSelectorInput,
                canSelectOk ? 1 : 0,
                static_cast<unsigned long>(canSelectorForceCount));
  return canSelectOk;
}

static void serviceCanSelector(uint32_t now) {
  if (now - canSelectorLastCheckMs < CAN_SELECTOR_CHECK_MS) return;
  canSelectorLastCheckMs = now;
  auto *expander = board && board->getIO_Expander() ?
                   board->getIO_Expander()->getBase() : nullptr;
  canSelectorInput = expander ? expander->digitalRead(5) : -1;
  if (canSelectorInput == 1) {
    canSelectOk = true;
    return;
  }
  canSelectOk = false;
  const uint32_t lastTrafficMs = canLastRxMs ? canLastRxMs : firstCanMs;
  if (now - lastTrafficMs >= CAN_SELECTOR_RETRY_MS &&
      now - canSelectorLastForceMs >= CAN_SELECTOR_RETRY_MS) {
    forceCanSelector();
  }
}

static void sendExpanderDiagnostics() {
  auto *expander = board && board->getIO_Expander() ?
                   board->getIO_Expander()->getBase() : nullptr;
  const int canSelectLevel = expander ? expander->digitalRead(5) : -1;
  const int sdSelectLevel = expander ? expander->digitalRead(4) : -1;
  char body[256];
  snprintf(body, sizeof(body),
           "{\"board\":\"7\",\"version\":\"%s\","
           "\"expander\":\"CH422G\",\"can_select_pin\":%d,"
           "\"sd_select_pin\":%d,\"rx_gpio\":%d,"
           "\"can_ready\":%s,\"rx_count\":%lu}",
           APP_VERSION, canSelectLevel, sdSelectLevel,
           gpio_get_level(GPIO_NUM_19),
           canReady ? "true" : "false", static_cast<unsigned long>(canRxCount));
  diagnosticServer.sendHeader("Cache-Control", "no-store");
  diagnosticServer.send(200, "application/json", body);
}

static void sendStorageDiagnostics() {
  const storage_log::Stats logStats = storage_log::stats();
  char body[768];
  snprintf(body, sizeof(body),
           "{\"board\":\"7\",\"version\":\"%s\","
           "\"uptime_ms\":%lu,\"reset_reason\":%d,"
           "\"free_internal_heap\":%lu,\"min_internal_heap\":%lu,"
           "\"sd_select_ok\":%s,\"sd_mounted\":%s,"
           "\"paths_ready\":%s,\"sd_mount_busy\":%s,"
           "\"sd_safe_mode\":%s,\"sd_mount_ms\":%lu,"
           "\"capacity_bytes\":%llu,\"space_checked\":false,"
           "\"logger_running\":%s,\"log_written\":%lu,"
           "\"log_file_ready\":%s,\"log_file_bytes\":%lu,"
           "\"log_dropped\":%lu,\"log_write_failures\":%lu,"
           "\"odometer_rows\":%lu,\"odometer_dropped\":%lu,"
           "\"legacy_logs_removed\":%lu,\"legacy_removal_failures\":%lu,"
           "\"clock_valid\":%s}",
           APP_VERSION, static_cast<unsigned long>(millis()),
           static_cast<int>(bootResetReason),
           static_cast<unsigned long>(heap_caps_get_free_size(MALLOC_CAP_INTERNAL)),
           static_cast<unsigned long>(heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL)),
           sdSelectOk ? "true" : "false",
           sdMounted ? "true" : "false", sdPathsReady ? "true" : "false",
           sdMountBusy ? "true" : "false",
           sdMountSafeMode ? "true" : "false",
           static_cast<unsigned long>(lastSdMountMs),
           static_cast<unsigned long long>(sdCapacityBytes.load()),
           logStats.running ? "true" : "false",
           static_cast<unsigned long>(logStats.written),
           logStats.fileReady ? "true" : "false",
           static_cast<unsigned long>(logStats.fileBytes),
           static_cast<unsigned long>(logStats.dropped),
           static_cast<unsigned long>(logStats.writeFailures),
           static_cast<unsigned long>(logStats.odometerWritten),
           static_cast<unsigned long>(logStats.odometerDropped),
           static_cast<unsigned long>(logStats.removedLegacyFiles),
           static_cast<unsigned long>(logStats.legacyRemovalFailures),
           time(nullptr) >= 1700000000LL ? "true" : "false");
  diagnosticServer.sendHeader("Cache-Control", "no-store");
  diagnosticServer.send(200, "application/json", body);
}

static bool tyreSyncSetupScreenOpen() {
  return pinUiState == PinUiState::Unlocked &&
         (currentPage == Page::Connections || currentPage == Page::TyreSyncPair);
}

static void sendMaintenanceDiagnostics(){
 maintenance_state::Snapshot state={};const auto log=storage_log::stats();
 if(!maintenance_state::snapshot(state)){diagnosticServer.send(503,"application/json","{\"error\":\"Service storage unavailable\"}");return;}
 char body[1024];size_t used=snprintf(body,sizeof(body),"{\"sequence\":%lu,\"log_ready\":%s,\"log_sequence\":%lu,\"log_bytes\":%lu,\"items\":[",static_cast<unsigned long>(state.sequence),log.serviceFileReady?"true":"false",static_cast<unsigned long>(log.serviceLastSequence),static_cast<unsigned long>(log.serviceFileBytes));
 for(unsigned i=0;i<5;++i)used+=snprintf(body+used,sizeof(body)-used,"%s{\"id\":%u,\"lastDateYmd\":%lu,\"lastOdoKm\":%lu,\"dueOdoKm\":%lu}",i?",":"",i,static_cast<unsigned long>(state.items[i].lastDateYmd),static_cast<unsigned long>(state.items[i].lastOdoKm),static_cast<unsigned long>(state.items[i].dueOdoKm));
 snprintf(body+used,sizeof(body)-used,"]}");diagnosticServer.sendHeader("Cache-Control","no-store");diagnosticServer.send(200,"application/json",body);
}

static void sendTelemetryDiagnostics() {
  const auto log=storage_log::stats();
  const uint32_t now=millis();
  const bool valid=capturedEngineHoursMs && now-capturedEngineHoursMs<=ENGINE_HOURS_FRESH_MS && capturedEngineHoursRaw<0xFB000000UL;
  char body[256];
  snprintf(body,sizeof(body),"{\"engine_hours_valid\":%s,\"engine_hours_raw\":%lu,\"engine_hours_age_ms\":%lu,\"telemetry_ready\":%s,\"telemetry_bytes\":%lu,\"first_odometer_sequence\":%lu}",
    valid?"true":"false",static_cast<unsigned long>(capturedEngineHoursRaw),static_cast<unsigned long>(capturedEngineHoursMs?now-capturedEngineHoursMs:UINT32_MAX),
    log.telemetryFileReady?"true":"false",static_cast<unsigned long>(log.telemetryFileBytes),static_cast<unsigned long>(log.telemetryFirstOdometerSequence));
  diagnosticServer.sendHeader("Cache-Control","no-store");diagnosticServer.send(200,"application/json",body);
}

static void sendTyreSyncDiagnostics() {
  diagnosticServer.sendHeader("Cache-Control", "no-store");
  if (!tyreSyncSetupScreenOpen()) {
    diagnosticServer.send(403, "application/json",
                          "{\"error\":\"unlock LCD and open CONNECTIONS\"}");
    return;
  }
  const tyre_sync::Snapshot sync = tyre_sync::snapshot();
  char deviceId[17];
  snprintf(deviceId, sizeof(deviceId), "%016llX",
           static_cast<unsigned long long>(ESP.getEfuseMac()));
  char body[384];
  snprintf(body, sizeof(body),
           "{\"configured\":%s,\"started\":%s,\"wifi_connected\":%s,"
           "\"device_id\":\"%s\",\"url\":\"%s\",\"state\":\"%s\","
           "\"ack_sequence\":%lu,"
           "\"pending_records\":%lu,\"last_http_status\":%ld,"
           "\"last_success_ms\":%lu}",
           sync.configured ? "true" : "false",
           sync.started ? "true" : "false",
           sync.wifiConnected ? "true" : "false",
           deviceId, sync.url, sync.state,
           static_cast<unsigned long>(sync.acknowledgedSequence),
           static_cast<unsigned long>(sync.pendingRecords),
           static_cast<long>(sync.lastHttpStatus),
           static_cast<unsigned long>(sync.lastSuccessMs));
  diagnosticServer.send(200, "application/json", body);
}

static void configureTyreSync() {
  diagnosticServer.sendHeader("Cache-Control", "no-store");
  if (pinUiState != PinUiState::Unlocked ||
      currentPage != Page::TyreSyncPair) {
    diagnosticServer.send(403, "application/json",
                          "{\"error\":\"unlock LCD and open TYRE WEBSITE SETUP\"}");
    return;
  }
  if (!diagnosticServer.hasArg("url") ||
      !diagnosticServer.hasArg("token") ||
      !diagnosticServer.hasArg("pair")) {
    diagnosticServer.send(400, "text/plain",
                          "Send form fields url, token and pair");
    return;
  }
  const String pair = diagnosticServer.arg("pair");
  char expected[7];
  snprintf(expected, sizeof(expected), "%06lu",
           static_cast<unsigned long>(tyrePairCode));
  if (!tyrePairCode ||
      static_cast<int32_t>(millis() - tyrePairExpiresMs) >= 0 ||
      pair != expected) {
    if (++tyrePairAttempts >= 5) tyrePairCode = 0;
    pageNeedsRedraw = true;
    diagnosticServer.send(403, "text/plain", "pair code invalid or expired");
    return;
  }
  tyrePairCode = 0; // A correct code authorizes one attempt only.
  pageNeedsRedraw = true;
  const String url = diagnosticServer.arg("url");
  const String token = diagnosticServer.arg("token");
  if (url.length() >= 128 || token.length() >= 96) {
    diagnosticServer.send(400, "text/plain", "URL or token too long");
    return;
  }
  const tyre_sync::ConfigResult result =
      tyre_sync::configure(url.c_str(), token.c_str());
  const bool success = result == tyre_sync::ConfigResult::Saved ||
      result == tyre_sync::ConfigResult::Unchanged ||
      result == tyre_sync::ConfigResult::Disabled;
  if (success)
    snprintf(tyrePairNotice, sizeof(tyrePairNotice), "%s",
             result == tyre_sync::ConfigResult::Disabled ?
             "SYNC DISABLED" : "CONFIG SAVED");
  diagnosticServer.send(success ? 200 :
                        result == tyre_sync::ConfigResult::StorageError ||
                        result == tyre_sync::ConfigResult::NotStarted ? 503 : 400,
                        "text/plain", tyre_sync::configResultText(result));
}

static const char *tripFuelHistoryStatusName(
    storage_log::TripFuelHistoryStatus status) {
  using storage_log::TripFuelHistoryStatus;
  switch (status) {
    case TripFuelHistoryStatus::Idle: return "idle";
    case TripFuelHistoryStatus::Scanning: return "scanning";
    case TripFuelHistoryStatus::Ready: return "ready";
    case TripFuelHistoryStatus::Insufficient: return "insufficient";
    case TripFuelHistoryStatus::Invalid: return "invalid";
    case TripFuelHistoryStatus::TooLarge: return "too_large";
    case TripFuelHistoryStatus::NotReady: return "not_ready";
    case TripFuelHistoryStatus::IoError: return "io_error";
  }
  return "unknown";
}

static void sendFuelAutoDiagnostics() {
  char body[640];
  snprintf(body, sizeof(body),
           "{\"version\":\"%s\",\"enabled\":%s,\"status\":\"%s\","
           "\"active_factor_ppm\":%lu,\"suggested_factor_ppm\":%lu,"
           "\"review_ready\":%s,\"full_refills\":%lu,"
           "\"top_ups\":%lu,\"used_top_ups\":%lu,"
           "\"usable_intervals\":%lu,\"rejected_intervals\":%lu,"
           "\"latest_refuel_id\":%lu,\"latest_sample_id\":%lu,"
           "\"handled_refuel_id\":%lu,\"activation_after_id\":%lu,"
           "\"handled_fingerprint\":\"%016llx\",\"ecm_ml\":%llu,"
           "\"pump_ml\":%llu,\"top_up_ml\":%llu,\"scanned_bytes\":%lu}",
           APP_VERSION, autoFuelCorrectionEnabled ? "true" : "false",
           tripFuelHistoryStatusName(fuelHistory.status),
           static_cast<unsigned long>(tripFuelFactorPpm),
           static_cast<unsigned long>(fuelHistory.suggestedPpm),
           fuelAutoReviewReady ? "true" : "false",
           static_cast<unsigned long>(fuelHistory.logicalRefuels),
           static_cast<unsigned long>(fuelHistory.logicalTopUps),
           static_cast<unsigned long>(fuelHistory.usedTopUps),
           static_cast<unsigned long>(fuelHistory.usableIntervals),
           static_cast<unsigned long>(fuelHistory.rejectedIntervals),
           static_cast<unsigned long>(fuelHistory.latestRefuelId),
           static_cast<unsigned long>(fuelHistory.latestSampleRefuelId),
           static_cast<unsigned long>(autoHistoryMarker.handledRefuelId),
           static_cast<unsigned long>(autoHistoryMarker.activationAfterId),
           static_cast<unsigned long long>(autoHistoryMarker.handledFingerprint),
           static_cast<unsigned long long>(fuelHistory.totalRawMl),
           static_cast<unsigned long long>(fuelHistory.totalPumpMl),
           static_cast<unsigned long long>(fuelHistory.totalTopUpMl),
           static_cast<unsigned long>(fuelHistory.scannedBytes));
  diagnosticServer.sendHeader("Cache-Control", "no-store");
  diagnosticServer.send(200, "application/json", body);
}

// Transfer one bounded chunk per request. The SD read finishes and releases
// the logger mutex before Wi-Fi sends any bytes, so a slow client cannot hold
// up the odometer writer. The PC downloader uses the first X-Log-Size as its
// snapshot length while the logger may append later records.
static void sendOdometerLogChunk() {
  uint32_t offset = 0;
  if (diagnosticServer.hasArg("offset")) {
    const String value = diagnosticServer.arg("offset");
    bool valid = value.length() > 0 && value.length() <= 10;
    for (size_t i = 0; valid && i < value.length(); ++i) {
      const char ch = value[i];
      if (ch < '0' || ch > '9') { valid = false; break; }
      const uint32_t digit = static_cast<uint32_t>(ch - '0');
      if (offset > (UINT32_MAX - digit) / 10U) { valid = false; break; }
      offset = offset * 10U + digit;
    }
    if (!valid) {
      diagnosticServer.sendHeader("Cache-Control", "no-store");
      diagnosticServer.send(400, "application/json", "{\"error\":\"invalid offset\"}");
      return;
    }
  }
  static uint8_t chunk[storage_log::kDownloadChunkBytes];
  const storage_log::ReadResult read = storage_log::readOdometerChunk(offset, chunk);
  diagnosticServer.sendHeader("Cache-Control", "no-store");
  if (read.status == storage_log::ReadStatus::NotReady ||
      read.status == storage_log::ReadStatus::Busy) {
    diagnosticServer.sendHeader("Retry-After", "1");
    diagnosticServer.send(503, "application/json", "{\"error\":\"log unavailable or busy\"}");
    return;
  }
  if (read.status == storage_log::ReadStatus::IoError) {
    diagnosticServer.send(500, "application/json", "{\"error\":\"log read failed\"}");
    return;
  }
  diagnosticServer.sendHeader("X-Log-Size", String(read.fileBytes));
  if (read.status == storage_log::ReadStatus::OutOfRange) {
    diagnosticServer.send(416, "application/json", "{\"error\":\"offset past end\"}");
    return;
  }
  diagnosticServer.sendHeader("X-Log-Offset", String(offset));
  diagnosticServer.setContentLength(read.bytesRead);
  diagnosticServer.send(200, "application/octet-stream", "");
  diagnosticServer.sendContent(reinterpret_cast<const char *>(chunk), read.bytesRead);
}

// Read exactly the newest fixed trip record. The SD mutex is released before
// Wi-Fi sends it, and no directory or historical file scan runs in the loop.
static void sendLatestTripRecord() {
  if (pinUiState != PinUiState::Unlocked || currentPage != Page::LogFiles) {
    diagnosticServer.sendHeader("Cache-Control", "no-store");
    diagnosticServer.send(403, "application/json",
                          "{\"error\":\"open Storage > Logs on the unlocked LCD\"}");
    return;
  }
  static uint8_t record[storage_log::kTripRecordBytes];
  const storage_log::ReadResult read = storage_log::readLatestTripRecord(record);
  diagnosticServer.sendHeader("Cache-Control", "no-store");
  if (read.status == storage_log::ReadStatus::NotReady ||
      read.status == storage_log::ReadStatus::Busy) {
    diagnosticServer.sendHeader("Retry-After", "1");
    diagnosticServer.send(503, "application/json",
                          "{\"error\":\"trip log unavailable or busy\"}");
    return;
  }
  if (read.status == storage_log::ReadStatus::IoError) {
    diagnosticServer.send(500, "application/json",
                          "{\"error\":\"trip record read failed\"}");
    return;
  }
  diagnosticServer.sendHeader("X-Log-Size", String(read.fileBytes));
  if (read.status == storage_log::ReadStatus::OutOfRange) {
    diagnosticServer.send(404, "application/json",
                          "{\"error\":\"no saved trip records\"}");
    return;
  }
  diagnosticServer.sendHeader("X-Log-Offset",
                              String(read.fileBytes - read.bytesRead));
  diagnosticServer.setContentLength(read.bytesRead);
  diagnosticServer.send(200, "application/octet-stream", "");
  diagnosticServer.sendContent(reinterpret_cast<const char *>(record),
                               read.bytesRead);
}

// A bounded read of the newest tyre snapshot for on-device verification.
// Physical access to the unlocked Logs screen is required, as with tripdata.
static void sendLatestTyreRecord() {
  diagnosticServer.sendHeader("Cache-Control", "no-store");
  if (pinUiState != PinUiState::Unlocked || currentPage != Page::LogFiles) {
    diagnosticServer.send(403, "application/json",
                          "{\"error\":\"open Storage > Logs on the unlocked LCD\"}");
    return;
  }
  const storage_log::Stats log = storage_log::stats();
  if (!log.tyreFileReady || !log.startupComplete) {
    diagnosticServer.sendHeader("Retry-After", "1");
    diagnosticServer.send(503, "application/json",
                          "{\"error\":\"tyre log unavailable\"}");
    return;
  }
  static uint8_t record[storage_log::kTyreRecordBytes];
  const storage_log::ReadResult read = storage_log::readLatestTyreRecord(record);
  if (read.status == storage_log::ReadStatus::NotReady ||
      read.status == storage_log::ReadStatus::Busy) {
    diagnosticServer.sendHeader("Retry-After", "1");
    diagnosticServer.send(503, "application/json",
                          "{\"error\":\"tyre log busy\"}");
    return;
  }
  if (read.status != storage_log::ReadStatus::Ok) {
    if (read.status == storage_log::ReadStatus::OutOfRange) {
      diagnosticServer.send(404, "application/json",
                            "{\"error\":\"no tyre records yet\"}");
      return;
    }
    diagnosticServer.send(500, "application/json",
                          "{\"error\":\"tyre record read failed\"}");
    return;
  }
  diagnosticServer.sendHeader("X-Log-Size", String(read.fileBytes));
  diagnosticServer.sendHeader("X-Log-Offset",
                              String(read.fileBytes - read.bytesRead));
  diagnosticServer.setContentLength(read.bytesRead);
  diagnosticServer.send(200, "application/octet-stream", "");
  diagnosticServer.sendContent(reinterpret_cast<const char *>(record),
                               read.bytesRead);
}

static bool ensureSdDirectory(const char *path) {
  File existing = SD.open(path);
  if (existing) {
    const bool isDirectory = existing.isDirectory();
    existing.close();
    return isDirectory;
  }
  if (SD.mkdir(path)) return true;
  Serial.printf("SD directory unavailable: %s\n", path);
  return false;
}

static void mountSdStorage() {
  const uint32_t mountStartedMs = millis();
  lastSdMountMs = 0;
  // The original 7 wires its card to SPI. CH422G EXIO4 is active-low CS;
  // keep EXIO5 high so the separate USB/CAN mux stays in CAN mode.
  auto *expander = board && board->getIO_Expander() ?
                   board->getIO_Expander()->getBase() : nullptr;
  sdSelectOk = expander && expander->digitalWrite(4, 0) &&
               expander->digitalRead(4) == 0;
  if (!sdSelectOk) {
    Serial.println("SD select line unavailable");
    lastSdMountMs = millis() - mountStartedMs;
    return;
  }
  SPI.setHwCs(false);
  SPI.begin(12, 13, 11, -1);
  if (!SD.begin(static_cast<uint8_t>(-1), SPI, 4000000, "/sdcard")) {
    Serial.println("SD mount failed or no card inserted");
    SD.end();
    lastSdMountMs = millis() - mountStartedMs;
    return;
  }
  if (SD.cardType() == CARD_NONE) {
    Serial.println("SD card not detected");
    SD.end();
    lastSdMountMs = millis() - mountStartedMs;
    return;
  }
  sdCapacityBytes = SD.cardSize();
  bool pathsReady = ensureSdDirectory("/logs");
  pathsReady = ensureSdDirectory("/images") && pathsReady;
  pathsReady = ensureSdDirectory("/videos") && pathsReady;
  pathsReady = ensureSdDirectory("/sync") && pathsReady;
  sdPathsReady = pathsReady;
  if (pathsReady && !storage_log::begin())
    Serial.println("SD logger could not start");
  lastSdMountMs = millis() - mountStartedMs;
  sdMounted = true; // Publish the card only after initialization has returned.
  Serial.printf("SD mounted: %llu bytes; storage directories %s\n",
                static_cast<unsigned long long>(sdCapacityBytes.load()),
                pathsReady ? "ready" : "incomplete");
}

static bool readSdMountPending(bool &pending) {
  Preferences guard;
  if (!guard.begin("sdboot", false)) return false;
  pending = guard.getBool("pending", false);
  guard.end();
  return true;
}

static bool writeSdMountPending(bool pending) {
  Preferences guard;
  if (!guard.begin("sdboot", false)) return false;
  const bool saved = guard.putBool("pending", pending) == sizeof(uint8_t);
  guard.end();
  return saved;
}

// All SD begin/end and writer-stop operations live in this low-priority task.
// If SD I/O stalls, the display, CAN loop and HTTP diagnostics stay available.
static void sdMountTask(void *) {
  bool firstAttempt = true;
  for (;;) {
    if (!firstAttempt) ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
    firstAttempt = false;
    if (!writeSdMountPending(true)) {
      Serial.println("SD check skipped: recovery latch could not be saved");
      sdMountSafeMode = true;
      sdMountBusy = false;
      continue;
    }
    if (sdMounted && !storage_log::stop(5000)) {
      Serial.println("SD check deferred: logger is still writing");
      sdRecheckBusy = true;
      sdMountSafeMode = true;
      sdMountBusy = false;
      continue;
    }
    sdMounted = false;
    sdPathsReady = false;
    if (sdSelectOk) SD.end();
    sdSelectOk = false;
    sdCapacityBytes = 0;
    mountSdStorage();
    // Keep the recovery latch set until the logger has opened its file and
    // finished its one-time migration. Those are SD operations too.
    bool storageReady = !sdMounted || !sdPathsReady;
    if (!storageReady) {
      for (;;) {
        const storage_log::Stats log = storage_log::stats();
        if (!log.running) break;
        if (log.startupComplete) {
          storageReady = true;
          break;
        }
        vTaskDelay(pdMS_TO_TICKS(100));
      }
    }
    if (!storageReady) {
      Serial.println("SD logger failed before file became ready");
      sdMountSafeMode = true;
      sdMountBusy = false;
      continue;
    }
    if (!writeSdMountPending(false)) {
      Serial.println("SD recovery latch could not be cleared");
      sdMountSafeMode = true;
    } else {
      sdMountSafeMode = false;
    }
    sdRecheckBusy = false;
    sdMountBusy = false;
  }
}

static void scheduleSdMount() {
  if (sdMountBusy.exchange(true)) return;
  sdRecheckBusy = false;
  if (!sdMountTaskHandle) {
    if (xTaskCreate(sdMountTask, "sd_mount", 8192, nullptr, 0,
                    &sdMountTaskHandle) != pdPASS) {
      Serial.println("SD mount worker could not start");
      sdMountBusy = false;
    }
  } else {
    xTaskNotifyGive(sdMountTaskHandle);
  }
}

static void serviceStorageClock(uint32_t now) {
  if (now - lastStorageClockCheckMs < 1000) return;
  lastStorageClockCheckMs = now;
  if (sdMountBusy || sdMountSafeMode || sdRecheckBusy ||
      !sdMounted || !sdPathsReady || ota::installing()) return;
  if (!storage_log::stats().running &&
      now - lastStorageStartAttemptMs >= 5000) {
    lastStorageStartAttemptMs = now;
    if (!storage_log::begin()) Serial.println("SD logger retry failed");
  }
  // Start SNTP when ordinary Wi-Fi connects; OTA CHECK is not required.
  if (!storageClockSyncStarted && WiFi.status() == WL_CONNECTED) {
    configTime(0, 0, "pool.ntp.org", "time.google.com");
    storageClockSyncStarted = true;
  }
}

static void recordOdometerEvent(uint32_t now, uint32_t raw) {
  // SPN 917 is 0.005 km per count: 200 counts are one whole kilometre.
  const uint32_t wholeKm = raw / 200U;
  if (!odometerLogBaselineValid) {
    odometerLogWholeKm = wholeKm;
    odometerLogBaselineValid = true;
    return;
  }
  if (wholeKm <= odometerLogWholeKm) return;
  odometerLogWholeKm = wholeKm;
  if (!sdMounted || !sdPathsReady || ota::installing()) return;
  storage_log::OdometerEvent event = {};
  event.uptimeMs = now;
  const time_t wallTime = time(nullptr);
  if (wallTime >= 1700000000LL && wallTime <= UINT32_MAX)
    event.utcSeconds = static_cast<uint32_t>(wallTime);
  event.odometerRaw = raw;
  event.engineHoursValid = capturedEngineHoursMs && now-capturedEngineHoursMs<=ENGINE_HOURS_FRESH_MS && capturedEngineHoursRaw<0xFB000000UL;
  event.engineHoursRaw = capturedEngineHoursRaw;
  event.fuelValid = lifespanFuelFresh(now);
  if (event.fuelValid) event.fuelRaw = cumulativeAnchors.fuelRaw;
  storage_log::submitOdometer(event);
}

static void reassertCanSelector() {
  auto *expander = board && board->getIO_Expander() ?
                   board->getIO_Expander()->getBase() : nullptr;
  const int inputBefore = expander ? expander->digitalRead(5) : -1;
  const bool writeOk = forceCanSelector();
  char body[256];
  snprintf(body, sizeof(body),
           "{\"board\":\"7\",\"version\":\"%s\","
           "\"write_ok\":%s,\"input_before\":%d,"
           "\"input_after\":%d,\"force_count\":%lu,\"rx_count\":%lu}",
           APP_VERSION, writeOk ? "true" : "false", inputBefore,
           canSelectorInput, static_cast<unsigned long>(canSelectorForceCount),
           static_cast<unsigned long>(canRxCount));
  diagnosticServer.sendHeader("Cache-Control", "no-store");
  diagnosticServer.send(writeOk ? 200 : 503, "application/json", body);
}

static void serviceDiagnosticServer() {
  if (WiFi.status() != WL_CONNECTED) return;
  if (!diagnosticServerStarted) {
    diagnosticServer.begin();
    diagnosticServerStarted = true;
    Serial.printf("Wi-Fi diagnostics at http://%s/diag\n",
                  WiFi.localIP().toString().c_str());
  }
  diagnosticServer.handleClient();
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

static void sendCanResetResult(int httpStatus, const char *result,
                               int stopError, int uninstallError,
                               uint32_t retryAfterMs = 0) {
  twai_status_info_t status = {};
  const bool statusOk = canReady && twai_get_status_info(&status) == ESP_OK;
  char body[384];
  snprintf(body, sizeof(body),
           "{\"board\":\"7\",\"version\":\"%s\","
           "\"result\":\"%s\",\"can_ready\":%s,\"twai_state\":%d,"
           "\"selector_ok\":%s,\"reset_attempts\":%lu,"
           "\"reset_successes\":%lu,\"rx_count\":%lu,"
           "\"stop_error\":%d,\"uninstall_error\":%d,"
           "\"retry_after_ms\":%lu}",
           APP_VERSION, result, canReady ? "true" : "false",
           statusOk ? static_cast<int>(status.state) : -1,
           canSelectOk ? "true" : "false",
           static_cast<unsigned long>(canResetAttempts),
           static_cast<unsigned long>(canResetSuccesses),
           static_cast<unsigned long>(canRxCount), stopError, uninstallError,
           static_cast<unsigned long>(retryAfterMs));
  diagnosticServer.sendHeader("Cache-Control", "no-store");
  diagnosticServer.send(httpStatus, "application/json", body);
}

static void resetCanController() {
  if (ota::installing()) {
    sendCanResetResult(409, "update_in_progress", -1, -1);
    return;
  }
  if (clearJob.phase == ClearPhase::ReadyToSend ||
      clearJob.phase == ClearPhase::WaitingAck) {
    sendCanResetResult(409, "dtc_clear_in_progress", -1, -1);
    return;
  }
  const uint32_t now = millis();
  if (canResetAttempts && now - canLastResetMs < CAN_RESET_COOLDOWN_MS) {
    sendCanResetResult(429, "cooldown", -1, -1,
                       CAN_RESET_COOLDOWN_MS - (now - canLastResetMs));
    return;
  }
  ++canResetAttempts;
  canLastResetMs = now;
  canLastResetOk = false;
  int stopError = -1;
  int uninstallError = -1;
  if (canReady) {
    stopError = static_cast<int>(twai_stop());
    uninstallError = static_cast<int>(twai_driver_uninstall());
    if (uninstallError != ESP_OK) {
      Serial.printf("CAN manual reset uninstall failed: %d\n", uninstallError);
      sendCanResetResult(503, "uninstall_failed", stopError, uninstallError);
      return;
    }
  }

  canReady = false;
  activeRequests = false;
  canState = TWAI_STATE_STOPPED;
  ecmSeen = false;
  lastEcmMs = 0;
  canLastRxMs = 0;
  canLastId = 0;
  firstCanMs = now;
  lastCanStatusMs = 0;
  // An in-flight scan cannot finish after the driver is replaced.
  diagSweepActive = false;
  diagPending.queued = false;
  diagQuery.active = false;
  for (DiagTpSession &session : diagTp) session.active = false;
  for (DiagNode &node : diagNodes)
    for (DiagBucket &bucket : node.buckets) bucket.waiting = false;
  diagDirty = true;

  const bool selectorOk = forceCanSelector();
  canReady = startCan(TWAI_MODE_LISTEN_ONLY);
  canState = canReady ? TWAI_STATE_RUNNING : TWAI_STATE_STOPPED;
  canLastResetOk = canReady;
  if (canReady) ++canResetSuccesses;
  Serial.printf("CAN manual reset: controller=%u selector=%u attempts=%lu\n",
                canReady ? 1 : 0, selectorOk ? 1 : 0,
                static_cast<unsigned long>(canResetAttempts));
  sendCanResetResult(canReady ? 200 : 503,
                     !canReady ? "start_failed" :
                     selectorOk ? "running_listen_only" : "running_selector_unverified",
                     stopError, uninstallError);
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

static bool fuelRateVisible() {
  return engineParamSelected(EngineParam::FuelRate);
}

static void setEngineReading(EngineParam param, float value) {
  EngineReading &reading = engineReadings[static_cast<uint8_t>(param)];
  reading.value = value;
  reading.lastMs = millis();
}

static void invalidateEngineReading(EngineParam param) {
  engineReadings[static_cast<uint8_t>(param)].lastMs = 0;
}

static void decodeSelectedEngineFrame(uint32_t pgn, const twai_message_t &msg) {
  if (pgn == FEE5) {
    if (!msg.rtr && msg.data_length_code == 8) {
      const uint32_t raw=readLe32(msg.data);
      if(raw<0xFB000000UL){capturedEngineHoursRaw=raw;capturedEngineHoursMs=millis();}
      else {capturedEngineHoursRaw=UINT32_MAX;capturedEngineHoursMs=0;}
    } else {capturedEngineHoursRaw=UINT32_MAX;capturedEngineHoursMs=0;}
  }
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
  } else if (pgn == FEE5 && engineParamSelected(EngineParam::EngineHours)) {
    // HOURS: SPN 247, bytes 1-4 little-endian at 0.05 hours per bit.
    if (msg.rtr || length != 8) {
      invalidateEngineReading(EngineParam::EngineHours);
      return;
    }
    const uint32_t raw = uint32_t(data[0]) | (uint32_t(data[1]) << 8) |
                         (uint32_t(data[2]) << 16) | (uint32_t(data[3]) << 24);
    if (raw < 0xFB000000UL)
      setEngineReading(EngineParam::EngineHours, raw * 0.05f);
    else
      invalidateEngineReading(EngineParam::EngineHours);
  }
}

static void noteWheelFrame(uint32_t pgn, uint8_t sa, const twai_message_t &msg) {
  if (msg.rtr || msg.data_length_code != 8) return;
  WheelFrameTrace *trace = pgn == FE6E ? &hrwTrace :
                           pgn == FEBF ? &ebc2Trace : nullptr;
  if (!trace) return;
  const uint32_t now = millis();
  ++trace->count;
  trace->lastMs = now;
  trace->lastSa = sa;
  memcpy(trace->data, msg.data, 8);
  if (sa == BRAKE_SA) {
    ++trace->brakeCount;
    trace->lastBrakeMs = now;
    memcpy(trace->brakeData, msg.data, 8);
  }
}

static void decodeSelectedWheelFrame(uint32_t pgn, uint8_t sa,
                                     const twai_message_t &msg) {
  // The archived truck capture identifies brake controller SA 0B as the
  // source of both wheel-speed PGNs. Observe other sources in /diag/wheels,
  // but never mix an unverified source into the Engine gauge values.
  if (currentPage != Page::Engine || sa != BRAKE_SA || msg.rtr ||
      msg.data_length_code != 8) return;
  static constexpr EngineParam hrwParams[4] = {
      EngineParam::HrwFrontLeft, EngineParam::HrwFrontRight,
      EngineParam::HrwRearLeft, EngineParam::HrwRearRight};
  static constexpr EngineParam ebcParams[6] = {
      EngineParam::EbcFrontLeft, EngineParam::EbcFrontRight,
      EngineParam::EbcRear1Left, EngineParam::EbcRear1Right,
      EngineParam::EbcRear2Left, EngineParam::EbcRear2Right};
  if (pgn == FE6E) {
    // HRW: four direct, little-endian 16-bit wheel speeds, 1/256 km/h.
    for (uint8_t i = 0; i < 4; ++i) {
      const EngineParam param = hrwParams[i];
      if (!engineParamSelected(param)) continue;
      const uint16_t raw = uint16_t(msg.data[2 * i]) |
                           (uint16_t(msg.data[2 * i + 1]) << 8);
      if (raw < 0xFB00) setEngineReading(param, raw / 256.0f);
      else invalidateEngineReading(param);
    }
  } else if (pgn == FEBF) {
    // EBC2: SPN 904 front-axle reference plus SPNs 905-910 relative speeds.
    // The relative byte's zero offset is 125/16 = 7.8125 km/h.
    const uint16_t rawReference = uint16_t(msg.data[0]) |
                                  (uint16_t(msg.data[1]) << 8);
    const bool referenceValid = rawReference < 0xFB00;
    const float reference = rawReference / 256.0f;
    for (uint8_t i = 0; i < 6; ++i) {
      const EngineParam param = ebcParams[i];
      if (!engineParamSelected(param)) continue;
      const uint8_t rawRelative = msg.data[i + 2];
      const float wheelSpeed = reference + rawRelative / 16.0f - 7.8125f;
      if (referenceValid && rawRelative <= 250 &&
          wheelSpeed >= 0.0f && wheelSpeed <= 250.0f)
        setEngineReading(param, wheelSpeed);
      else invalidateEngineReading(param);
    }
  }
}

static void decodeAftertreatmentFrame(uint32_t pgn, uint8_t sa, const twai_message_t &msg) {
  // The UDA estimate also feeds the persistent trip total, even on other pages.
  if (msg.rtr) return;
  if (currentPage != Page::Aftertreatment && currentPage != Page::UdaDetail &&
      currentPage != Page::UdaTools &&
      !(pgn == FFC3 && sa == UDA_SA)) return;
  const uint8_t *data = msg.data;
  uint8_t length = msg.data_length_code;
  // UDA status is only decoded from a complete, passive FFC3 response.
  if (pgn == FFC3 && sa == UDA_SA && length == 8) {
    memcpy(udaStatus.raw, data + 4, sizeof(udaStatus.raw));
    udaStatus.lastMs = millis();
    udaStatus.valid = !(udaStatus.raw[0] == 0xFF && udaStatus.raw[1] == 0xFF &&
                        udaStatus.raw[2] == 0xFF && udaStatus.raw[3] == 0xFF);
  }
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

static uint32_t readLe32(const uint8_t *data) {
  return uint32_t(data[0]) | (uint32_t(data[1]) << 8) |
         (uint32_t(data[2]) << 16) | (uint32_t(data[3]) << 24);
}

static bool saveTripStarts(const TripStartRecord &record) {
  return tripPrefsReady &&
         prefs.putBytes("tripStarts", &record, sizeof(record)) == sizeof(record);
}

// The composite trip snapshot marks resets as pending. Only a validated ECM
// distance sample that consumes the skip can establish the true start raw.
// Write this separate record first; pending still hides it after a power cut.
static uint8_t capturePendingTripStarts(uint32_t raw) {
  // Capture only while this counter is consuming its one reset skip. If the
  // separate NVS write fails, the skip still ends and the trip keeps counting;
  // pending then leaves START ODO unknown rather than inventing a later start.
  const uint8_t pending = cumulativeAnchors.reserved &
                          cumulativeAnchors.skipDistanceMask & TRIP_START_MASK;
  if (!pending) return 0;
  TripStartRecord updated = tripStarts;
  updated.version = 1;
  for (uint8_t index = 0; index < 3; ++index) {
    const uint8_t bit = 1U << index;
    if (!(pending & bit)) continue;
    updated.raw[index] = raw;
    updated.validMask |= bit;
  }
  if (!saveTripStarts(updated)) {
    Serial.println("Trip start odometer save failed; capture remains pending");
    return 0;
  }
  tripStarts = updated;
  cumulativeAnchors.reserved &= ~pending;
  anchorsDirty = true;
  return pending;
}

static bool saveTrip();

static void applyCumulativeSample(bool distance, uint32_t raw, uint32_t now) {
  const uint8_t validBit = distance ? 1 : 2;
  const double scale = distance ? 0.005 : 0.001;
  uint32_t &anchor = distance ? cumulativeAnchors.distanceRaw : cumulativeAnchors.fuelRaw;
  uint8_t &skipMask = distance ? cumulativeAnchors.skipDistanceMask :
                                 cumulativeAnchors.skipFuelMask;
  bool &seenThisBoot = distance ? distanceSeenThisBoot : fuelSeenThisBoot;
  bool &candidate = distance ? distanceBootCandidate : fuelBootCandidate;
  bool &candidateRebaseline = distance ? distanceCandidateRebaseline :
                                       fuelCandidateRebaseline;
  bool &candidateOffline = distance ? distanceCandidateOffline : fuelCandidateOffline;
  uint32_t &candidateRaw = distance ? distanceCandidateRaw : fuelCandidateRaw;
  uint32_t &lastFrame = distance ? lastDistanceFrameMs : lastFuelCounterFrameMs;
  uint32_t &lastChange = distance ? lastDistanceChangeMs : lastFuelCounterChangeMs;
  uint32_t &rxCount = distance ? distanceRxCount : fuelCounterRxCount;
  uint32_t &acceptedCount = distance ? distanceAcceptedCount : fuelCounterAcceptedCount;
  uint32_t &rejectedCount = distance ? distanceRejectedCount : fuelCounterRejectedCount;
  uint32_t &rebaselineCount = distance ? distanceRebaselineCount : fuelCounterRebaselineCount;
  lastFrame = now;
  ++rxCount;
  if (raw >= 0xFB000000UL) {
    ++rejectedCount;
    return;
  }
  if (distance) lastDistanceValidMs = now;
  else lastFuelCounterValidMs = now;
  if (!(cumulativeAnchors.validMask & validBit)) {
    // First ever sample is only a baseline. Existing v0.14.0 trip values survive.
    anchor = raw;
    cumulativeAnchors.validMask |= validBit;
    const uint8_t capturedStarts = distance ? capturePendingTripStarts(raw) : 0;
    skipMask = 0;
    anchorsDirty = true;
    seenThisBoot = true;
    lastChange = now;
    if (!distance) lastFuelCounterAcceptedMs = now;
    if (distance) recordOdometerEvent(now, raw);
    if (capturedStarts) saveTrip();
    Serial.printf("%s cumulative baseline raw=%lu\n", distance ? "FEC1" : "FD09",
                  static_cast<unsigned long>(raw));
    return;
  }
  if (!seenThisBoot) {
    seenThisBoot = true;
    lastChange = now;
    if (raw == anchor) {
      if (!distance) lastFuelCounterAcceptedMs = now;
      if (distance) recordOdometerEvent(now, raw);
      return;
    }
    // Uptime was lost across reboot. Require a second matching/forward sample
    // before adding any genuine offline movement or fuel use.
    candidate = true;
    candidateOffline = true;
    candidateRebaseline = raw < anchor;
    candidateRaw = raw;
    return;
  }
  bool confirmedOfflineSample = false;
  if (candidate) {
    if (candidateOffline && candidateRaw < anchor && raw >= anchor) {
      if (raw == anchor) {
        candidate = false;
        if (distance) recordOdometerEvent(now, raw);
        return;
      }
      candidateRaw = raw;
      candidateRebaseline = false;
      return;
    }
    if (candidateOffline && candidateRaw > anchor && raw < candidateRaw &&
        raw >= anchor) {
      if (raw == anchor) {
        candidate = false;
        if (distance) recordOdometerEvent(now, raw);
        return;
      }
      // The first boot sample was too high. Confirm this lower offline value
      // before applying it, rather than treating it as a live speed spike.
      candidateRaw = raw;
      return;
    }
    if (!candidateOffline &&
        ((candidateRaw < anchor && raw >= anchor) ||
         (candidateRaw > anchor && raw < candidateRaw))) {
      candidate = false;
      candidateRebaseline = false;
    } else if (raw >= candidateRaw) {
      candidate = false;
      if (candidateRebaseline || raw < anchor ||
          double(raw - anchor) * scale > (distance ? 100000.0 : 100000.0)) {
        // A sustained decrease or extraordinary forward jump suggests an ECM
        // counter reset/replacement. Keep the trip, but start a new anchor.
        // The old start positions belong to the previous ECM odometer scale.
        // Clear their separate record before saving a new distance anchor.
        // If NVS rejects this write, the read invariant still hides old starts.
        if (distance && tripStarts.validMask) {
          TripStartRecord invalidated = tripStarts;
          invalidated.validMask = 0;
          if (!saveTripStarts(invalidated))
            Serial.println("Trip start odometer invalidate failed; display will validate anchor");
          tripStarts = invalidated;
        }
        anchor = raw;
        const uint8_t capturedStarts = distance ? capturePendingTripStarts(raw) : 0;
        skipMask = 0;
        anchorsDirty = true;
        lastChange = now;
        ++rebaselineCount;
        if (distance) {
          odometerLogBaselineValid = false;
          recordOdometerEvent(now, raw);
          if (capturedStarts) saveTrip();
        }
        if (!distance) {
          lastFuelCounterAcceptedMs = now;
          fuelAutoReviewReady = false;
          fuelAutoScanWanted = autoFuelCorrectionEnabled;
          snprintf(refuelNotice, sizeof(refuelNotice),
                   "ECM TOTAL RESET - AUTO HISTORY WILL REBASE");
        }
        Serial.printf("%s cumulative rebaseline raw=%lu\n", distance ? "FEC1" : "FD09",
                      static_cast<unsigned long>(raw));
        return;
      }
      confirmedOfflineSample = candidateOffline;
      candidateOffline = false;
    } else {
      candidateRaw = raw;
      return;
    }
  }
  if (raw == anchor) {
    if (!distance) lastFuelCounterAcceptedMs = now;
    if (distance) recordOdometerEvent(now, raw);
    return;
  }
  if (raw < anchor) {
    candidate = true;
    candidateOffline = false;
    candidateRebaseline = true;
    candidateRaw = raw;
    ++rejectedCount;
    return;
  }
  const double delta = double(raw - anchor) * scale;
  const uint32_t elapsedMs = lastChange ? now - lastChange : 1000;
  const double liveLimit = distance ? 0.25 + 300.0 * elapsedMs / 3600000.0 :
                                      0.5 + 3000.0 * elapsedMs / 3600000.0;
  // The first confirmed sample after reboot can represent hours or days with
  // the LCD off. Only apply the per-interval speed/rate limit to live samples.
  if (!confirmedOfflineSample && delta > liveLimit) {
    candidate = true;
    candidateOffline = false;
    candidateRebaseline = true;
    candidateRaw = raw;
    ++rejectedCount;
    Serial.printf("%s implausible cumulative jump %.3f (elapsed %lu ms)\n",
                  distance ? "FEC1" : "FD09", delta,
                  static_cast<unsigned long>(elapsedMs));
    return;
  }
  // Correct accepted trip fuel increments only. The FD09 anchor and Lifespan
  // values remain the ECM's unmodified high-resolution totals.
  const double tripDelta = distance ? delta :
      delta * (double(tripFuelFactorPpm) / 1000000.0);
  if (!(skipMask & 0x01)) {
    if (distance) trip.km += tripDelta;
    else trip.liters += tripDelta;
  }
  for (uint8_t i = 0; i < 2; ++i) {
    if (skipMask & (1 << (i + 1))) continue;
    if (distance) tripExtras.pointToPoint[i].km += tripDelta;
    else tripExtras.pointToPoint[i].liters += tripDelta;
  }
  if (!(skipMask & 0x08)) {
    if (distance) tripExtras.longTerm.km += tripDelta;
    else tripExtras.longTerm.liters += tripDelta;
  }
  const uint8_t capturedStarts = distance ? capturePendingTripStarts(raw) : 0;
  skipMask = 0;
  anchor = raw;
  lastChange = now;
  if (!distance) lastFuelCounterAcceptedMs = now;
  ++acceptedCount;
  if (distance) recordOdometerEvent(now, raw);
  tripDirty = true;
  tripExtrasDirty = true;
  anchorsDirty = true;
  if (capturedStarts) saveTrip();
}

static void receiveCan() {
  twai_message_t msg;
  int count = 0;
  while (count++ < 120 && twai_receive(&msg, 0) == ESP_OK) {
    ++canRxCount;
    canLastRxMs = millis();
    canLastId = msg.identifier;
    if (!msg.extd) continue;
    uint8_t sa = msg.identifier & 0xFF;
    uint32_t pgn = j1939Pgn(msg.identifier);
    uint8_t destination = ((msg.identifier >> 16) & 0xFF) < 0xF0 ?
                          (msg.identifier >> 8) & 0xFF : 0xFF;
    if (sa == OUR_SA && !activeRequests) sourceConflict = true;
    if (!handleClearFrame(pgn, sa, destination, msg))
      handleDiagFrame(pgn, sa, destination, msg);
    decodeAftertreatmentFrame(pgn, sa, msg);
    noteWheelFrame(pgn, sa, msg);
    decodeSelectedWheelFrame(pgn, sa, msg);
    if (sa != ECM_SA) continue;
    if (pgn == FEF5 && msg.data_length_code >= 6) lastAmbientRxMs = millis();
    else if (pgn == FEF6 && msg.data_length_code >= 3) {
      lastIntakeConditionsRxMs = millis();
      ++intakeConditionsRxCount;
    } else if (pgn == FEF7 && msg.data_length_code >= 6) lastElectricalRxMs = millis();
    if (pgn == F004) {
      ecmSeen = true;
      lastEcmMs = millis();
      if (msg.data_length_code >= 5) {
        uint16_t rawRpm = msg.data[3] | (uint16_t(msg.data[4]) << 8);
        if (rawRpm < 0xFA00) {
          engineRpm = rawRpm * 0.125f;
          lastEngineRpmMs = millis();
        }
      }
    }
    decodeSelectedEngineFrame(pgn, msg);
    if (!msg.rtr && pgn == FEC1 && msg.data_length_code == 8)
      applyCumulativeSample(true, readLe32(msg.data), millis());
    if (!msg.rtr && pgn == FD09 && msg.data_length_code == 8)
      applyCumulativeSample(false, readLe32(msg.data + 4), millis());
    if (pgn == FEF1 && msg.data_length_code >= 3) {
      uint16_t rawSpeed = msg.data[1] | (msg.data[2] << 8);
      if (rawSpeed < 0xFB00) {
        uint32_t sampleNow = millis();
        speedKmH = rawSpeed / 256.0f;
        lastSpeedMs = sampleNow;
      }
    }
    if (pgn != FEF2 || msg.data_length_code < 6) continue;
    uint16_t rawRate = msg.data[0] | (msg.data[1] << 8);
    uint16_t rawInstant = msg.data[2] | (msg.data[3] << 8);
    uint16_t rawAverage = msg.data[4] | (msg.data[5] << 8);
    if (rawRate >= 0xFB00) continue;
    uint32_t sampleNow = millis();
    ++fuelRxCount;
    fuelLph = rawRate * 0.05f;
    instantValid = rawInstant < 0xFB00;
    averageValid = rawAverage < 0xFB00;
    if (instantValid) instantKmL = rawInstant / 512.0f;
    if (averageValid) averageKmL = rawAverage / 512.0f;
    lastFuelMs = sampleNow;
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
  if (!capturedEngineHoursMs || now-capturedEngineHoursMs>=ENGINE_HOURS_REQUEST_MS) return true;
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
          (!lastElectricalRxMs || now - lastElectricalRxMs > 2500)) ||
         engineParamSelected(EngineParam::EngineHours);
}

static void pollEngineRequests(uint32_t now) {
  if (!activeRequests || !ecmSeen || now - lastEcmMs > 3000) return;
  if (!lastEngineHoursRequestMs || now-lastEngineHoursRequestMs>=ENGINE_HOURS_REQUEST_MS) {
    lastEngineHoursRequestMs=now;
    if(requestPgn(FEE5))++engineRequestCount;
  }
  if (currentPage != Page::Engine) return;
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

static bool validTripCounter(const TripCounter &counter) {
  return isfinite(counter.km) && isfinite(counter.liters) &&
         counter.km >= 0 && counter.km < 10000000 &&
         counter.liters >= 0 && counter.liters < 10000000;
}

static bool validMainTrip(const TripData &saved) {
  return saved.version == 2 && isfinite(saved.km) && isfinite(saved.liters) &&
         isfinite(saved.defEstimatedLiters) &&
         saved.km >= 0 && saved.km < 10000000 &&
         saved.liters >= 0 && saved.liters < 10000000 &&
         saved.defEstimatedLiters >= 0 && saved.defEstimatedLiters < 10000000;
}

static bool validTripExtras(const TripExtras &saved) {
  bool valid = saved.version == 1 && validTripCounter(saved.longTerm);
  for (uint8_t i = 0; i < 2; ++i)
    valid = valid && validTripCounter(saved.pointToPoint[i]) &&
            memchr(saved.from[i], '\0', sizeof(saved.from[i])) &&
            memchr(saved.to[i], '\0', sizeof(saved.to[i]));
  return valid;
}

static bool validTripStarts(const TripStartRecord &saved) {
  if (saved.version != 1 || (saved.validMask & ~TRIP_START_MASK)) return false;
  for (uint8_t index = 0; index < 3; ++index) {
    if ((saved.validMask & (1U << index)) && saved.raw[index] >= 0xFB000000UL)
      return false;
  }
  return true;
}

static bool validCumulativeSnapshot(const CumulativeTripSnapshot &saved) {
  if (saved.version != CUMULATIVE_SNAPSHOT_VERSION || !saved.sequence ||
      !validMainTrip(saved.main) || !validTripExtras(saved.extras) ||
      (saved.anchors.validMask & ~uint8_t(3)) ||
      (saved.anchors.skipDistanceMask & ~uint8_t(15)) ||
      (saved.anchors.skipFuelMask & ~uint8_t(15))) return false;
  return (!(saved.anchors.validMask & 1) || saved.anchors.distanceRaw < 0xFB000000UL) &&
         (!(saved.anchors.validMask & 2) || saved.anchors.fuelRaw < 0xFB000000UL);
}

static bool saveTrip() {
  // The DEF journal's sequence check must identify the *next* composite save
  // as its reset. Keep unrelated trip saves from advancing that sequence.
  if (defIntent.phase == 2 && !defResetSaveInProgress) return false;
  if (!tripDirty && !tripExtrasDirty && !anchorsDirty) return true;
  if (!tripPrefsReady) return false;
  const uint32_t started = millis();
  trip.version = 2;
  tripExtras.version = 1;
  CumulativeTripSnapshot snapshot = {};
  snapshot.version = CUMULATIVE_SNAPSHOT_VERSION;
  snapshot.sequence = cumulativeSaveSequence + 1;
  if (!snapshot.sequence) snapshot.sequence = 1;
  snapshot.main = trip;
  snapshot.extras = tripExtras;
  snapshot.anchors = cumulativeAnchors;
  // The composite record commits first. If power fails while mirroring the
  // legacy keys, v0.15.0 can still recover a consistent totals/anchor pair.
  const size_t snapSaved = prefs.putBytes("cumtrip", &snapshot, sizeof(snapshot));
  if (snapSaved != sizeof(snapshot)) {
    lastSaveMs = millis();
    Serial.println("Cumulative trip snapshot save failed");
    return false;
  }
  cumulativeSaveSequence = snapshot.sequence;
  loadedCumulativeSnapshot = true;
  const size_t mainSaved = prefs.putBytes("state", &trip, sizeof(trip));
  const size_t extraSaved = prefs.putBytes("extra", &tripExtras, sizeof(tripExtras));
  const bool mirrored = mainSaved == sizeof(trip) && extraSaved == sizeof(tripExtras) &&
                        prefs.putUInt("mirrorSeq", snapshot.sequence) == sizeof(uint32_t);
  if (mirrored) {
    tripDirty = false;
    tripExtrasDirty = false;
    anchorsDirty = false;
  }
  lastSaveMs = millis();
  Serial.printf("Trip NVS save seq=%lu snapshot=%u main=%u extra=%u mirror=%u ms=%lu\n",
                static_cast<unsigned long>(snapshot.sequence), (unsigned)snapSaved,
                (unsigned)mainSaved, (unsigned)extraSaved, mirrored ? 1 : 0,
                static_cast<unsigned long>(lastSaveMs - started));
  return true; // The composite snapshot is authoritative; legacy mirrors can retry.
}

static bool saveTripFuelFactor() {
  if (!tripPrefsReady ||
      tripFuelFactorDraftPpm < MIN_TRIP_FUEL_FACTOR_PPM ||
      tripFuelFactorDraftPpm > MAX_TRIP_FUEL_FACTOR_PPM ||
      tripFuelFactorDraftPpm % 10 != 0) {
    settingsNotice = SettingsNotice::StorageError;
    pageNeedsRedraw = true;
    return false;
  }
  if (tripFuelFactorDraftPpm == tripFuelFactorPpm) {
    settingsNotice = SettingsNotice::Saved;
    pageNeedsRedraw = true;
    return true;
  }
  // Commit any pending litres and their raw ECM anchors before switching the
  // factor, so a power loss cannot replay that interval at the new rate.
  if (!saveTrip()) {
    settingsNotice = SettingsNotice::TripSaveError;
    pageNeedsRedraw = true;
    return false;
  }
  if (prefs.putUInt("fuelCorr", tripFuelFactorDraftPpm) != sizeof(uint32_t)) {
    settingsNotice = SettingsNotice::StorageError;
    pageNeedsRedraw = true;
    return false;
  }
  tripFuelFactorPpm = tripFuelFactorDraftPpm;
  settingsNotice = SettingsNotice::Saved;
  pageNeedsRedraw = true;
  Serial.printf("Trip fuel correction saved ppm=%lu\n",
                static_cast<unsigned long>(tripFuelFactorPpm));
  return true;
}

static uint64_t mixAutoHistoryWord(uint64_t hash, uint64_t value) {
  for (uint8_t byte = 0; byte < 8; ++byte) {
    hash ^= static_cast<uint8_t>(value);
    hash *= 1099511628211ULL;
    value >>= 8;
  }
  return hash;
}

static uint32_t defIntentCheck(const DefIntent &intent) {
  uint64_t hash = 14695981039346656037ULL;
  hash = mixAutoHistoryWord(hash, intent.version);
  hash = mixAutoHistoryWord(hash, intent.phase);
  hash = mixAutoHistoryWord(hash, intent.preResetSequence);
  hash = mixAutoHistoryWord(hash, intent.record.id);
  hash = mixAutoHistoryWord(hash, static_cast<uint8_t>(intent.record.action));
  hash = mixAutoHistoryWord(hash, intent.record.flags);
  hash = mixAutoHistoryWord(hash, intent.record.utcSeconds);
  hash = mixAutoHistoryWord(hash, intent.record.odometerRaw);
  hash = mixAutoHistoryWord(hash, intent.record.uptimeMs);
  hash = mixAutoHistoryWord(hash, intent.record.rawUsedMl);
  hash = mixAutoHistoryWord(hash, intent.record.pumpMl);
  hash = mixAutoHistoryWord(hash, intent.record.factorPpm);
  return static_cast<uint32_t>(hash ^ (hash >> 32));
}

static bool validDefIntent(const DefIntent &intent) {
  const uint16_t knownFlags = storage_log::DefOdometerValid |
      storage_log::DefPumpLitersValid | storage_log::DefUtcValid;
  const bool pumpValid = intent.record.flags & storage_log::DefPumpLitersValid;
  return intent.version == 1 && (intent.phase == 1 || intent.phase == 2) &&
         intent.record.id &&
         (intent.record.action == storage_log::DefAction::FullRefill ||
          intent.record.action == storage_log::DefAction::TopUp) &&
         (intent.record.flags & ~knownFlags) == 0 &&
         (!(intent.record.flags & storage_log::DefUtcValid) ||
          intent.record.utcSeconds != 0) &&
         (!(intent.record.flags & storage_log::DefOdometerValid) ||
          intent.record.odometerRaw != UINT32_MAX) &&
         intent.record.rawUsedMl <= 20000000ULL &&
         (intent.phase != 2 || intent.preResetSequence != 0) &&
         intent.record.pumpMl <= 10000000UL &&
         (pumpValid ? intent.record.pumpMl > 0 : intent.record.pumpMl == 0) &&
         (intent.record.action != storage_log::DefAction::TopUp || pumpValid) &&
         intent.record.factorPpm >= MIN_DEF_FACTOR_PPM &&
         intent.record.factorPpm <= MAX_DEF_FACTOR_PPM &&
         intent.check == defIntentCheck(intent);
}

static bool persistDefIntent(const DefIntent &intent) {
  if (!tripPrefsReady) return false;
  DefIntent saved = intent;
  saved.check = defIntentCheck(saved);
  DefIntent readback = {};
  if (prefs.putBytes("defIntent", &saved, sizeof(saved)) != sizeof(saved) ||
      prefs.getBytes("defIntent", &readback, sizeof(readback)) != sizeof(readback) ||
      !validDefIntent(readback) || readback.record.id != saved.record.id ||
      readback.phase != saved.phase) {
    // The write may have reached NVS even if verification failed. Until a
    // reboot rereads that key, never allow a new ID to overwrite it.
    defIntentInvalid = true;
    return false;
  }
  defIntent = saved;
  defIntentInvalid = false;
  return true;
}

static bool saveDefFactor(uint32_t factorPpm) {
  if (!tripPrefsReady || factorPpm < MIN_DEF_FACTOR_PPM ||
      factorPpm > MAX_DEF_FACTOR_PPM || factorPpm % 10 != 0 ||
      prefs.putUInt("defCorr", factorPpm) != sizeof(uint32_t)) {
    snprintf(defNotice, sizeof(defNotice), "DEF FACTOR SAVE FAILED");
    pageNeedsRedraw = true;
    return false;
  }
  defFactorPpm = factorPpm;
  defFactorDraftPpm = factorPpm;
  snprintf(defNotice, sizeof(defNotice), "DEF FACTOR SAVED");
  pageNeedsRedraw = true;
  return true;
}

static bool stageDefEvent(storage_log::DefAction action, bool pumpReady,
                          double pumpLitres) {
  if (defIntent.version == 1 || defIntentInvalid || !tripPrefsReady) {
    snprintf(defNotice, sizeof(defNotice), "PREVIOUS DEF LOG STILL PENDING");
    return false;
  }
  const storage_log::Stats log = storage_log::stats();
  if (!log.defFileReady || !log.startupComplete) {
    snprintf(defNotice, sizeof(defNotice), "WAIT FOR SD DEF LOG");
    return false;
  }
  if (!lifespanDistanceFresh(millis()) ||
      cumulativeAnchors.distanceRaw >= 0xFB000000UL) {
    snprintf(defNotice, sizeof(defNotice), "WAIT FOR LIVE ECM ODOMETER");
    return false;
  }
  if (action == storage_log::DefAction::TopUp && !pumpReady) {
    snprintf(defNotice, sizeof(defNotice), "ENTER DEF TOP UP LITRES");
    return false;
  }
  if (!isfinite(trip.defEstimatedLiters) || trip.defEstimatedLiters < 0 ||
      trip.defEstimatedLiters > 20000.0 ||
      (pumpReady && (!isfinite(pumpLitres) || pumpLitres < 0.001 ||
                     pumpLitres > 10000.0))) {
    snprintf(defNotice, sizeof(defNotice), "DEF VALUES OUT OF RANGE");
    return false;
  }
  // Commit the raw interval before creating its SD transaction. The UDA
  // accumulator can continue increasing while the worker writes this event.
  if (!saveTrip()) {
    snprintf(defNotice, sizeof(defNotice), "TRIP SAVE FAILED / DEF KEPT");
    return false;
  }
  const uint32_t lastId = prefs.getUInt("defNext", 0);
  if (lastId == UINT32_MAX ||
      prefs.putUInt("defNext", lastId + 1) != sizeof(uint32_t)) {
    snprintf(defNotice, sizeof(defNotice), "DEF ID SAVE FAILED");
    return false;
  }
  DefIntent staged = {};
  staged.version = 1;
  staged.phase = 1;
  staged.record.id = lastId + 1;
  staged.record.action = action;
  staged.record.flags = storage_log::DefOdometerValid;
  staged.record.odometerRaw = cumulativeAnchors.distanceRaw;
  staged.record.uptimeMs = millis();
  staged.record.rawUsedMl = static_cast<uint64_t>(llround(
      trip.defEstimatedLiters * 1000.0));
  staged.record.factorPpm = defFactorPpm;
  if (pumpReady) {
    staged.record.flags |= storage_log::DefPumpLitersValid;
    staged.record.pumpMl = static_cast<uint32_t>(llround(pumpLitres * 1000.0));
  }
  const time_t wallTime = time(nullptr);
  if (wallTime >= 1700000000LL && wallTime <= UINT32_MAX) {
    staged.record.flags |= storage_log::DefUtcValid;
    staged.record.utcSeconds = static_cast<uint32_t>(wallTime);
  }
  if (!persistDefIntent(staged)) {
    snprintf(defNotice, sizeof(defNotice), "DEF PENDING SAVE FAILED");
    return false;
  }
  defIntentRetryAtMs = 0;
  snprintf(defNotice, sizeof(defNotice), "SAVING DEF EVENT TO SD");
  pageNeedsRedraw = true;
  return true;
}

static void pollDefLog(uint32_t now) {
  if (defIntent.version != 1) return;
  if (defIntent.phase == 1) {
    const storage_log::DefAppendResult result = storage_log::defResult();
    if (result.id == defIntent.record.id &&
        (result.status == storage_log::DefAppendStatus::Written ||
         result.status == storage_log::DefAppendStatus::AlreadyPresent)) {
      DefIntent logged = defIntent;
      logged.phase = 2;
      logged.preResetSequence = cumulativeSaveSequence;
      if (!persistDefIntent(logged)) {
        snprintf(defNotice, sizeof(defNotice), "DEF ACK SAVE FAILED / RETRYING");
        return;
      }
    } else {
      if (result.id == defIntent.record.id &&
          (result.status == storage_log::DefAppendStatus::Pending ||
           result.status == storage_log::DefAppendStatus::Writing)) return;
      if (static_cast<int32_t>(now - defIntentRetryAtMs) >= 0) {
        storage_log::submitDef(defIntent.record);
        defIntentRetryAtMs = now + 3000;
      }
      return;
    }
  }
  if (defIntent.phase != 2) return;
  if (defIntent.record.action == storage_log::DefAction::FullRefill) {
    const double savedRaw = defIntent.record.rawUsedMl / 1000.0;
    // The composite trip sequence proves whether the reset was committed,
    // even if power failed before this intent could be removed from NVS.
    if (cumulativeSaveSequence == defIntent.preResetSequence) {
      const double before = trip.defEstimatedLiters;
      trip.defEstimatedLiters = max(0.0, before - savedRaw);
      tripDirty = true;
      defResetSaveInProgress = true;
      const bool saved = saveTrip();
      defResetSaveInProgress = false;
      if (!saved) {
        trip.defEstimatedLiters = before;
        tripDirty = true;
        snprintf(defNotice, sizeof(defNotice), "DEF RESET SAVE FAILED / RETRYING");
        return;
      }
    }
  }
  const uint32_t finishedId = defIntent.record.id;
  const bool full = defIntent.record.action == storage_log::DefAction::FullRefill;
  if (!prefs.remove("defIntent") && prefs.getBytesLength("defIntent")) {
    snprintf(defNotice, sizeof(defNotice), "DEF LOG CLEANUP RETRYING");
    return;
  }
  defIntent = {};
  defRefillCompleted = true;
  snprintf(defNotice, sizeof(defNotice), "%s SAVED",
           full ? "DEF FULL REFILL" : "DEF TOP UP");
  if (autoDefCorrectionEnabled && full) {
    defHistoryScanWanted = true;
    defReviewOnRefill = currentPage == Page::DefRefill;
  }
  pageNeedsRedraw = true;
  Serial.printf("DEF event %lu saved; interval %s\n",
                static_cast<unsigned long>(finishedId),
                full ? "reset" : "continued");
}

static void pollDefHistory() {
  if (!autoDefCorrectionEnabled) return;
  if (defHistoryScanWanted && !defHistoryScanRunning) {
    if (storage_log::requestDefHistoryScan()) {
      defHistoryScanWanted = false;
      defHistoryScanRunning = true;
    }
  }
  if (!defHistoryScanRunning) return;
  const storage_log::DefHistoryResult result = storage_log::defHistoryResult();
  if (result.status == storage_log::DefHistoryStatus::Scanning) return;
  defHistoryScanRunning = false;
  defHistory = result;
  if (result.status == storage_log::DefHistoryStatus::NotReady) {
    defHistoryScanWanted = true;
    return;
  }
  defAutoReviewReady = result.status == storage_log::DefHistoryStatus::Ready &&
      result.latestSampleFullId > defAutoActivationId &&
      result.latestSampleFullId > defAutoHandledId &&
      result.latestSampleFullId == result.latestFullId &&
      result.suggestedPpm >= MIN_DEF_FACTOR_PPM &&
      result.suggestedPpm <= MAX_DEF_FACTOR_PPM;
  pageNeedsRedraw = true;
}

static bool finishDefReview(bool apply) {
  if (!defAutoReviewReady || !tripPrefsReady) return false;
  if (apply) {
    const uint32_t rounded = ((defHistory.suggestedPpm + 5) / 10) * 10;
    if (!saveDefFactor(rounded)) return false;
  }
  if (prefs.putUInt("defHandled", defHistory.latestSampleFullId) !=
      sizeof(uint32_t)) {
    snprintf(defNotice, sizeof(defNotice), "DEF REVIEW SAVE FAILED");
    return false;
  }
  defAutoHandledId = defHistory.latestSampleFullId;
  defAutoReviewReady = false;
  defReviewOnRefill = false;
  snprintf(defNotice, sizeof(defNotice), apply ?
           "NEW DEF FACTOR APPLIED" : "CURRENT DEF FACTOR KEPT");
  pageNeedsRedraw = true;
  return true;
}

static uint64_t autoHistoryFingerprint(
    const storage_log::TripFuelHistoryResult &history) {
  uint64_t hash = 14695981039346656037ULL;
  hash = mixAutoHistoryWord(hash, history.latestSampleRefuelId);
  hash = mixAutoHistoryWord(hash, history.totalRawMl);
  hash = mixAutoHistoryWord(hash, history.totalPumpMl);
  hash = mixAutoHistoryWord(hash, history.totalTopUpMl);
  hash = mixAutoHistoryWord(hash, history.usableIntervals);
  hash = mixAutoHistoryWord(hash, history.usedTopUps);
  return hash;
}

static uint32_t autoHistoryMarkerCheck(const AutoHistoryMarker &marker) {
  uint64_t hash = 14695981039346656037ULL;
  hash = mixAutoHistoryWord(hash, marker.version);
  hash = mixAutoHistoryWord(hash, marker.handledRefuelId);
  hash = mixAutoHistoryWord(hash, marker.activationAfterId);
  hash = mixAutoHistoryWord(hash, marker.handledFingerprint);
  return static_cast<uint32_t>(hash ^ (hash >> 32));
}

static bool saveAutoHistoryMarker(const AutoHistoryMarker &marker) {
  if (!tripPrefsReady) return false;
  AutoHistoryMarker saved = marker;
  saved.version = 1;
  saved.check = autoHistoryMarkerCheck(saved);
  AutoHistoryMarker readback = {};
  if (prefs.putBytes("autoHist", &saved, sizeof(saved)) != sizeof(saved) ||
      prefs.getBytes("autoHist", &readback, sizeof(readback)) !=
          sizeof(readback) ||
      readback.version != 1 ||
      readback.check != autoHistoryMarkerCheck(readback) ||
      readback.handledRefuelId != saved.handledRefuelId ||
      readback.activationAfterId != saved.activationAfterId ||
      readback.handledFingerprint != saved.handledFingerprint)
    return false;
  autoHistoryMarker = saved;
  return true;
}

static bool markAutoFactorHandled(
    const storage_log::TripFuelHistoryResult &history) {
  if (!history.latestSampleRefuelId) return false;
  AutoHistoryMarker updated = autoHistoryMarker;
  updated.handledRefuelId = history.latestSampleRefuelId;
  updated.handledFingerprint = autoHistoryFingerprint(history);
  if (!saveAutoHistoryMarker(updated)) {
    settingsNotice = SettingsNotice::StorageError;
    return false;
  }
  return true;
}

static void saveTripNames() {
  if (!tripPrefsReady) {
    Serial.println("Trip name save skipped: NVS unavailable");
    return;
  }
  tripNames.version = 1;
  if (prefs.putBytes("names", &tripNames, sizeof(tripNames)) != sizeof(tripNames))
    Serial.println("Trip name NVS save failed");
}

static bool saveRefuelLocations() {
  if (!tripPrefsReady) return false;
  refuelLocations.version = 1;
  return prefs.putBytes("refuelRoute", &refuelLocations,
                        sizeof(refuelLocations)) == sizeof(refuelLocations);
}

static void tripArchiveMessage(const char *message) {
  snprintf(tripArchiveNotice, sizeof(tripArchiveNotice), "%s", message);
  if (currentPage == Page::TripResetChoice)
    snprintf(tripResetNotice, sizeof(tripResetNotice), "%s", message);
  else if (currentPage == Page::RefuelPrompt)
    snprintf(refuelNotice, sizeof(refuelNotice), "%s", message);
  else {
    resetLatched = true;
    resetFeedbackMs = millis();
    snprintf(refuelFeedback, sizeof(refuelFeedback), "%s", message);
  }
  pageNeedsRedraw = true;
}

static bool tripArchiveResetApplied(const TripArchiveIntent &intent) {
  return intent.version == 1 && intent.tripIndex < 3 &&
         intent.epoch == ((cumulativeAnchors.reserved &
                           TRIP_ARCHIVE_EPOCH_MASK) >>
                          TRIP_ARCHIVE_EPOCH_SHIFT);
}

static bool finishTripArchive() {
  if (!tripArchiveIntent.version) return true;
  if (tripArchiveIntent.tripIndex == 0) {
    RefuelLocations cleared = {1};
    if (prefs.putBytes("refuelRoute", &cleared, sizeof(cleared)) !=
        sizeof(cleared)) return false;
    refuelLocations = cleared;
  }
  if (!prefs.remove("tripArcIntent")) return false;
  tripArchiveIntent = {};
  tripArchiveFlow = TripArchiveFlow::Idle;
  tripArchiveResume = TripArchiveResume::None;
  tripArchiveNotice[0] = '\0';
  return true;
}

static bool completeCommittedTripReset() {
  if (!tripArchiveIntent.version ||
      !tripArchiveResetApplied(tripArchiveIntent)) return false;
  const uint8_t index = tripArchiveIntent.tripIndex;
  const uint8_t bit = 1U << index;
  const bool hasStart =
      tripArchiveIntent.mode == static_cast<uint8_t>(TripArchiveMode::Historical) ||
      (tripArchiveIntent.reserved & 1);
  if (hasStart) {
    if (!(tripStarts.validMask & bit) ||
        tripStarts.raw[index] != tripArchiveIntent.cutOdometerRaw) {
      TripStartRecord updated = tripStarts;
      updated.raw[index] = tripArchiveIntent.cutOdometerRaw;
      updated.validMask |= bit;
      if (!saveTripStarts(updated)) return false;
      tripStarts = updated;
    }
    if (cumulativeAnchors.reserved & bit) {
      cumulativeAnchors.reserved &= ~bit;
      anchorsDirty = true;
      if (!saveTrip()) return false;
    }
  }
  return finishTripArchive();
}

static uint32_t topUpReceiptCheck(const TopUpReceipt &receipt) {
  return 0x54555031UL ^ receipt.version ^ receipt.id ^ receipt.millilitres;
}

static bool saveTopUpReceipt(const storage_log::TripRecord &record) {
  if (!tripPrefsReady || record.pumpLiters <= 0 ||
      record.pumpLiters > 10000.0) return false;
  TopUpReceipt saved = {1, record.id,
      static_cast<uint32_t>(llround(record.pumpLiters * 1000.0)), 0};
  saved.check = topUpReceiptCheck(saved);
  TopUpReceipt readback = {};
  if (prefs.putBytes("topUpReceipt", &saved, sizeof(saved)) != sizeof(saved) ||
      prefs.getBytes("topUpReceipt", &readback, sizeof(readback)) !=
          sizeof(readback) || memcmp(&saved, &readback, sizeof(saved)) != 0)
    return false;
  topUpLastId = saved.id;
  topUpLastLitres = saved.millilitres / 1000.0;
  return true;
}

static bool submitTopUpIntent() {
  if (topUpIntent.version != 1 || tripArchiveIntent.version ||
      tripArchiveFlow == TripArchiveFlow::Pending ||
      !storage_log::stats().tripFileReady ||
      !storage_log::submitTrip(topUpIntent.record)) {
    topUpFlow = TripArchiveFlow::Error;
    topUpRetryAtMs = millis() + 5000;
    snprintf(topUpFeedback, sizeof(topUpFeedback), "TOP UP SAVE NEEDS RETRY");
    pageNeedsRedraw = true;
    return false;
  }
  topUpFlow = TripArchiveFlow::Pending;
  topUpRequestedMs = millis();
  snprintf(topUpFeedback, sizeof(topUpFeedback), "SAVING TOP UP...");
  pageNeedsRedraw = true;
  return true;
}

static bool stageTopUp(double litres, uint32_t odometerRaw, uint32_t fuelRaw,
                       uint32_t utcSeconds) {
  if (!tripPrefsReady || !isfinite(litres) || litres < 0.001 ||
      litres > 10000.0 || topUpIntent.version || tripArchiveIntent.version ||
      tripArchiveFlow == TripArchiveFlow::Pending) {
    snprintf(topUpFeedback, sizeof(topUpFeedback), "TOP UP STORAGE NOT READY");
    pageNeedsRedraw = true;
    return false;
  }
  if (odometerRaw >= 0xFB000000UL || fuelRaw >= 0xFB000000UL) {
    snprintf(topUpFeedback, sizeof(topUpFeedback), "ECM TOTALS OUT OF RANGE");
    pageNeedsRedraw = true;
    return false;
  }
  TopUpIntent staged = {};
  staged.version = 1;
  staged.record.tripIndex = 3; // An individual fill without a Refuel Trip reset.
  staged.record.flags = storage_log::TripEndOdometerValid |
                        storage_log::TripEndFuelValid |
                        storage_log::TripPumpLitersValid;
  staged.record.endOdometerRaw = odometerRaw;
  staged.record.endFuelRaw = fuelRaw;
  staged.record.fuelFactorPpm = tripFuelFactorPpm;
  staged.record.distanceKm = trip.km;
  staged.record.fuelLiters = trip.liters;
  staged.record.pumpLiters = litres;
  snprintf(staged.record.name, sizeof(staged.record.name), "TOP UP");
  if (utcSeconds >= 1700000000UL) {
    staged.record.endUtcSeconds = utcSeconds;
    staged.record.flags |= storage_log::TripEndTimeValid;
  }
  uint32_t nextId = prefs.getUInt("tripArcNext", 0) + 1;
  if (!nextId) nextId = 1;
  staged.record.id = nextId;
  if (prefs.putUInt("tripArcNext", nextId) != sizeof(nextId) ||
      prefs.putBytes("topUpIntent", &staged, sizeof(staged)) !=
          sizeof(staged)) {
    snprintf(topUpFeedback, sizeof(topUpFeedback), "TOP UP INTENT SAVE FAILED");
    pageNeedsRedraw = true;
    return false;
  }
  topUpIntent = staged;
  topUpFlow = TripArchiveFlow::Idle;
  submitTopUpIntent();
  return true; // The durable intent is accepted even if SD needs a later retry.
}

static void pollTopUpLog(uint32_t now) {
  if (!topUpIntent.version) return;
  if (topUpFlow == TripArchiveFlow::Idle ||
      (topUpFlow == TripArchiveFlow::Error &&
       static_cast<int32_t>(now - topUpRetryAtMs) >= 0)) {
    if (storage_log::stats().tripFileReady) submitTopUpIntent();
    return;
  }
  if (topUpFlow != TripArchiveFlow::Pending) return;
  const storage_log::TripAppendResult result = storage_log::tripResult();
  if (result.id != topUpIntent.record.id) {
    if (!storage_log::stats().running ||
        result.status == storage_log::TripAppendStatus::Idle) {
      topUpFlow = TripArchiveFlow::Error;
      topUpRetryAtMs = now + 5000;
      snprintf(topUpFeedback, sizeof(topUpFeedback), "TOP UP SAVE NEEDS RETRY");
      pageNeedsRedraw = true;
    }
    return;
  }
  if (result.status == storage_log::TripAppendStatus::Pending ||
      result.status == storage_log::TripAppendStatus::Writing) {
    if (now - topUpRequestedMs > 10000)
      snprintf(topUpFeedback, sizeof(topUpFeedback), "SD STILL WRITING TOP UP");
    return;
  }
  if (result.status != storage_log::TripAppendStatus::Written &&
      result.status != storage_log::TripAppendStatus::AlreadyPresent) {
    topUpFlow = TripArchiveFlow::Error;
    topUpRetryAtMs = now + 5000;
    snprintf(topUpFeedback, sizeof(topUpFeedback), "TOP UP SAVE NEEDS RETRY");
    pageNeedsRedraw = true;
    return;
  }
  if (!saveTopUpReceipt(topUpIntent.record) ||
      !prefs.remove("topUpIntent")) {
    topUpFlow = TripArchiveFlow::Error;
    topUpRetryAtMs = now + 5000;
    snprintf(topUpFeedback, sizeof(topUpFeedback), "TOP UP NVS NEEDS RETRY");
    pageNeedsRedraw = true;
    return;
  }
  topUpIntent = {};
  topUpFlow = TripArchiveFlow::Idle;
  snprintf(topUpFeedback, sizeof(topUpFeedback), "TOP UP LOGGED");
  pageNeedsRedraw = true;
  fuelAutoScanWanted = autoFuelCorrectionEnabled;
}

static bool buildTripArchive(storage_log::TripRecord &record,
                             uint8_t index, TripArchiveMode mode,
                             uint32_t cutOdo, uint32_t cutFuel,
                             double &nextKm, double &nextLiters) {
  if (index >= 3) return false;
  double currentKm = 0, currentLiters = 0;
  tripValues(index, currentKm, currentLiters);
  nextKm = 0;
  nextLiters = 0;
  if (mode == TripArchiveMode::Historical) {
    if (!(cumulativeAnchors.validMask & 3) ||
        cutOdo > cumulativeAnchors.distanceRaw ||
        cutFuel > cumulativeAnchors.fuelRaw) return false;
    const uint8_t bit = 1U << index;
    if ((tripStarts.validMask & bit) &&
        !(cumulativeAnchors.reserved & bit) &&
        cutOdo < tripStarts.raw[index]) return false;
    nextKm = double(cumulativeAnchors.distanceRaw - cutOdo) * 0.005;
    nextLiters = double(cumulativeAnchors.fuelRaw - cutFuel) * 0.001 *
                 (double(tripFuelFactorPpm) / 1000000.0);
    if (nextKm > currentKm + 0.02 ||
        nextLiters > currentLiters + 0.02) return false;
  }
  record = {};
  record.tripIndex = index;
  record.fuelFactorPpm = tripFuelFactorPpm;
  record.distanceKm = max(0.0, currentKm - nextKm);
  record.fuelLiters = max(0.0, currentLiters - nextLiters);
  if (mode == TripArchiveMode::Historical)
    record.flags |= storage_log::TripFuelSplitEstimated;
  snprintf(record.name, sizeof(record.name), "%s", tripDisplayName(index));
  snprintf(record.from, sizeof(record.from), "%s", tripLocation(index, true));
  snprintf(record.to, sizeof(record.to), "%s", tripLocation(index, false));
  double startKm = 0;
  if (tripStartOdometer(index, startKm)) {
    record.startOdometerRaw = tripStarts.raw[index];
    record.flags |= storage_log::TripStartOdometerValid;
  }
  if (mode == TripArchiveMode::Historical) {
    record.endOdometerRaw = cutOdo;
    record.endFuelRaw = cutFuel;
    record.flags |= storage_log::TripEndOdometerValid |
                    storage_log::TripEndFuelValid;
  } else {
    const uint32_t now = millis();
    if (lifespanDistanceFresh(now)) {
      record.endOdometerRaw = cumulativeAnchors.distanceRaw;
      record.flags |= storage_log::TripEndOdometerValid;
    }
    if (lifespanFuelFresh(now)) {
      record.endFuelRaw = cumulativeAnchors.fuelRaw;
      record.flags |= storage_log::TripEndFuelValid;
    }
  }
  const time_t wallTime = time(nullptr);
  const uint32_t endUtc = mode == TripArchiveMode::Historical ?
      tripResetCutUtcSeconds :
      wallTime >= 1700000000LL && wallTime <= UINT32_MAX ?
          static_cast<uint32_t>(wallTime) : 0;
  if (endUtc >= 1700000000UL) {
    record.endUtcSeconds = endUtc;
    record.flags |= storage_log::TripEndTimeValid;
  }
  return isfinite(record.distanceKm) && isfinite(record.fuelLiters) &&
         record.distanceKm < 10000000.0 && record.fuelLiters < 10000000.0;
}

static bool ensureTripArchived(uint8_t index, TripArchiveMode mode,
                               uint32_t cutOdo = 0,
                               uint32_t cutFuel = 0,
                               double pumpLiters = -1.0) {
  if (topUpIntent.version) {
    tripArchiveMessage("FINISH TOP UP SAVE BEFORE TRIP RESET");
    return false;
  }
  if (tripArchiveIntent.version) {
    if (tripArchiveResetApplied(tripArchiveIntent)) {
      if (!completeCommittedTripReset()) {
        tripArchiveMessage("FINISHING PREVIOUS TRIP SAVE");
        return false;
      }
      tripArchiveMessage("PREVIOUS TRIP RESET COMPLETE");
      return false;
    } else if (tripArchiveIntent.tripIndex != index ||
               tripArchiveIntent.mode != static_cast<uint8_t>(mode) ||
               (mode == TripArchiveMode::Historical &&
                (tripArchiveIntent.cutOdometerRaw != cutOdo ||
                 tripArchiveIntent.cutFuelRaw != cutFuel))) {
      tripArchiveMessage("FINISH PREVIOUS TRIP RESET FIRST");
      return false;
    }
    if (index == 0 && mode == TripArchiveMode::Historical &&
        isfinite(pumpLiters) && pumpLiters >= 0 &&
        !(tripArchiveIntent.record.flags & storage_log::TripPumpLitersValid)) {
      const storage_log::TripAppendResult worker = storage_log::tripResult();
      if (worker.id == tripArchiveIntent.record.id &&
          (worker.status == storage_log::TripAppendStatus::Pending ||
           worker.status == storage_log::TripAppendStatus::Writing)) {
        tripArchiveMessage("SD STILL WRITING - WAIT");
        return false;
      }
      TripArchiveIntent amended = tripArchiveIntent;
      amended.record.pumpLiters = pumpLiters;
      amended.record.flags |= storage_log::TripPumpLitersValid |
                              storage_log::TripPumpRevision;
      if (!tripPrefsReady ||
          prefs.putBytes("tripArcIntent", &amended, sizeof(amended)) !=
              sizeof(amended)) {
        tripArchiveMessage("PUMP RECORD SAVE FAILED - RETRY");
        return false;
      }
      tripArchiveIntent = amended;
      tripArchiveFlow = TripArchiveFlow::Idle;
    }
  }
  if (!tripArchiveIntent.version) {
    if (index != 2 && !storage_log::stats().tripFileReady) {
      tripArchiveMessage("SD TRIP LOG NOT READY - RETRY");
      return false;
    }
    if (mode == TripArchiveMode::Current &&
        (!lifespanDistanceFresh(millis()) || !lifespanFuelFresh(millis()))) {
      tripArchiveMessage("WAIT FOR FRESH ECM ODO + FUEL");
      return false;
    }
    if (!saveTrip()) {
      tripArchiveMessage("TRIP SAVE FAILED - RETRY");
      return false;
    }
    TripArchiveIntent staged = {};
    staged.version = 1;
    staged.mode = static_cast<uint8_t>(mode);
    staged.tripIndex = index;
    staged.epoch = ((cumulativeAnchors.reserved &
                     TRIP_ARCHIVE_EPOCH_MASK) >>
                    TRIP_ARCHIVE_EPOCH_SHIFT) + 1;
    staged.epoch &= 31;
    staged.cutOdometerRaw = mode == TripArchiveMode::Historical ? cutOdo :
        cumulativeAnchors.distanceRaw;
    staged.cutFuelRaw = mode == TripArchiveMode::Historical ? cutFuel :
        cumulativeAnchors.fuelRaw;
    const uint8_t bit = 1U << index;
    staged.reserved =
        (lifespanDistanceFresh(millis()) &&
         !(cumulativeAnchors.skipDistanceMask & bit) ? 1 : 0) |
        (lifespanFuelFresh(millis()) &&
         !(cumulativeAnchors.skipFuelMask & bit) ? 2 : 0);
    double nextKm = 0, nextLiters = 0;
    if (!buildTripArchive(staged.record, index, mode, cutOdo, cutFuel,
                          nextKm, nextLiters)) {
      tripArchiveMessage("START ODO CANNOT SPLIT THIS TRIP");
      return false;
    }
    if (isfinite(pumpLiters) && pumpLiters >= 0) {
      staged.record.pumpLiters = pumpLiters;
      staged.record.flags |= storage_log::TripPumpLitersValid;
    }
    if (!tripPrefsReady) {
      tripArchiveMessage("TRIP STORAGE UNAVAILABLE");
      return false;
    }
    uint32_t nextId = prefs.getUInt("tripArcNext", 0) + 1;
    if (!nextId) nextId = 1;
    staged.record.id = nextId;
    if (prefs.putUInt("tripArcNext", nextId) != sizeof(nextId) ||
        prefs.putBytes("tripArcIntent", &staged, sizeof(staged)) !=
            sizeof(staged)) {
      tripArchiveMessage("TRIP ARCHIVE INTENT SAVE FAILED");
      return false;
    }
    tripArchiveIntent = staged;
  }
  // Point to Point 2 keeps the same NVS reset intent and rollback path, but
  // its resets do not add records to tripdata.bin.
  if (index == 2) {
    tripArchiveFlow = TripArchiveFlow::Confirmed;
    return true;
  }
  if (tripArchiveFlow == TripArchiveFlow::Confirmed) return true;
  if (tripArchiveFlow == TripArchiveFlow::Pending) return false;
  if (!storage_log::submitTrip(tripArchiveIntent.record)) {
    tripArchiveFlow = TripArchiveFlow::Error;
    tripArchiveMessage("SD TRIP LOG UNAVAILABLE - RETRY");
    return false;
  }
  tripArchiveFlow = TripArchiveFlow::Pending;
  tripArchiveRequestedMs = millis();
  tripArchiveMessage("SAVING TRIP TO SD LOG...");
  return false;
}

static void saveEngineLayout() {
  if (!enginePrefsReady) return;
  engineLayout.version = 1;
  if (enginePrefs.putBytes("layout", &engineLayout, sizeof(engineLayout)) != sizeof(engineLayout))
    Serial.println("Engine layout save failed");
}


static bool inside(const TouchPoint &point, int x, int y, int w, int h) {
  return point.x >= x && point.x < x + w && point.y >= y && point.y < y + h;
}

static void flashKeyboardKey(const TouchPoint &point, KeyFlashKind kind,
                             uint8_t mode, uint32_t now) {
  for (uint8_t row = 0; row < 3; ++row) {
    const char *keys = wifiKeyRow(mode, row);
    const int x0 = row == 0 ? 42 : row == 1 ? 78 : 114;
    for (size_t index = 0; keys[index]; ++index) {
      const int x = x0 + static_cast<int>(index) * 72;
      const int y = 211 + row * 42;
      if (!inside(point, x, y, 68, 38)) continue;
      startKeyFlash(kind, x, y, 68, 38, now);
      return;
    }
  }
  static constexpr int special[][4] = {
      {42, 295, 68, 38}, {618, 295, 68, 38}, {690, 295, 68, 38},
      {42, 338, 125, 38}, {174, 338, 125, 38}, {306, 338, 125, 38},
      {438, 338, 144, 38}, {590, 338, 168, 38}};
  for (const auto &rect : special) {
    if (!inside(point, rect[0], rect[1], rect[2], rect[3])) continue;
    startKeyFlash(kind, rect[0], rect[1], rect[2], rect[3], now);
    return;
  }
}

static void submitPin(uint32_t now) {
  if (pinLength != 6) {
    pinNotice = PinNotice::NeedSix;
    pageNeedsRedraw = true;
    return;
  }
  uint8_t digest[32] = {};
  if (pinUiState == PinUiState::SetupFirst) {
    pendingPinRecord = {};
    pendingPinRecord.version = 1;
    esp_fill_random(pendingPinRecord.salt, sizeof(pendingPinRecord.salt));
    if (!pinDigestFor(pendingPinRecord.salt, pinInput, pendingPinRecord.digest)) {
      pinUiState = PinUiState::StorageError;
    } else {
      pinUiState = PinUiState::SetupConfirm;
      pinNotice = PinNotice::None;
    }
  } else if (pinUiState == PinUiState::SetupConfirm) {
    if (!pinDigestFor(pendingPinRecord.salt, pinInput, digest)) {
      pinUiState = PinUiState::StorageError;
    } else if (!samePinDigest(digest, pendingPinRecord.digest)) {
      pendingPinRecord = {};
      pinUiState = PinUiState::SetupFirst;
      pinNotice = PinNotice::Mismatch;
    } else {
      PinRecord readback = {};
      if (!pinPrefsReady ||
          pinPrefs.putBytes("record", &pendingPinRecord, sizeof(pendingPinRecord)) != sizeof(pendingPinRecord) ||
          pinPrefs.getBytes("record", &readback, sizeof(readback)) != sizeof(readback) ||
          memcmp(&readback, &pendingPinRecord, sizeof(readback)) != 0) {
        pinUiState = PinUiState::StorageError;
      } else {
        pinRecord = readback;
        pendingPinRecord = {};
        pinUiState = PinUiState::Unlocked;
        pinNotice = PinNotice::None;
        currentPage = Page::Home;
        homePage = 0;
        ignoreTouchUntilRelease = true;
        pinKeyHeld = false;
      }
    }
  } else if (pinUiState == PinUiState::Unlock) {
    if (!pinDigestFor(pinRecord.salt, pinInput, digest)) {
      pinUiState = PinUiState::StorageError;
    } else if (samePinDigest(digest, pinRecord.digest)) {
      pinUiState = PinUiState::Unlocked;
      pinNotice = PinNotice::None;
      pinWrongAttempts = 0;
      currentPage = Page::Home;
      homePage = 0;
      ignoreTouchUntilRelease = true;
      pinKeyHeld = false;
    } else if (++pinWrongAttempts >= 5) {
      pinWrongAttempts = 0;
      pinRetryUntilMs = now + 30000;
      pinNotice = PinNotice::Wait;
    } else {
      pinNotice = PinNotice::Wrong;
    }
  }
  volatile uint8_t *temporary = digest;
  for (size_t i = 0; i < sizeof(digest); ++i) temporary[i] = 0;
  if (pinUiState == PinUiState::Unlocked) {
    keyFlashKind = KeyFlashKind::None;
    keyFlashPhase = 0;
    keyFlashDirty = false;
  }
  clearPinInput();
  pageNeedsRedraw = true;
}

static bool savePinLockEnabled(uint8_t enabled) {
  return pinPrefsReady && pinPrefs.putUChar("enabled", enabled) == 1 &&
         pinPrefs.getType("enabled") == PT_U8 &&
         pinPrefs.getUChar("enabled", 0xFF) == enabled;
}

static void submitSettingsPin(uint32_t now) {
  if (pinLength != 6) {
    pinNotice = PinNotice::NeedSix;
    pageNeedsRedraw = true;
    return;
  }
  uint8_t digest[32] = {};
  if (lockSettingsFlow == LockSettingsFlow::VerifyDisable) {
    if (!pinDigestFor(pinRecord.salt, pinInput, digest)) {
      snprintf(lockSettingsMessage, sizeof(lockSettingsMessage), "PIN CHECK FAILED");
      lockSettingsFlow = LockSettingsFlow::None;
    } else if (!samePinDigest(digest, pinRecord.digest)) {
      if (++pinWrongAttempts >= 5) {
        pinWrongAttempts = 0;
        pinRetryUntilMs = now + 30000;
        pinNotice = PinNotice::Wait;
      } else pinNotice = PinNotice::Wrong;
    } else if (!savePinLockEnabled(0)) {
      snprintf(lockSettingsMessage, sizeof(lockSettingsMessage), "PIN SAVE FAILED");
      lockSettingsFlow = LockSettingsFlow::None;
    } else {
      pinLockEnabled = false;
      pinWrongAttempts = 0;
      pinRetryUntilMs = 0;
      lockSettingsFlow = LockSettingsFlow::None;
      snprintf(lockSettingsMessage, sizeof(lockSettingsMessage), "LOCK OFF / SAVED");
    }
  } else if (lockSettingsFlow == LockSettingsFlow::SetupFirst) {
    pendingPinRecord = {};
    pendingPinRecord.version = 1;
    esp_fill_random(pendingPinRecord.salt, sizeof(pendingPinRecord.salt));
    if (!pinDigestFor(pendingPinRecord.salt, pinInput, pendingPinRecord.digest)) {
      snprintf(lockSettingsMessage, sizeof(lockSettingsMessage), "PIN SAVE FAILED");
      lockSettingsFlow = LockSettingsFlow::None;
    } else {
      lockSettingsFlow = LockSettingsFlow::SetupConfirm;
      pinNotice = PinNotice::None;
    }
  } else if (lockSettingsFlow == LockSettingsFlow::SetupConfirm) {
    if (!pinDigestFor(pendingPinRecord.salt, pinInput, digest)) {
      snprintf(lockSettingsMessage, sizeof(lockSettingsMessage), "PIN SAVE FAILED");
      lockSettingsFlow = LockSettingsFlow::None;
    } else if (!samePinDigest(digest, pendingPinRecord.digest)) {
      pendingPinRecord = {};
      lockSettingsFlow = LockSettingsFlow::SetupFirst;
      pinNotice = PinNotice::Mismatch;
    } else {
      PinRecord readback = {};
      if (!pinPrefsReady ||
          pinPrefs.putBytes("record", &pendingPinRecord, sizeof(pendingPinRecord)) != sizeof(pendingPinRecord) ||
          pinPrefs.getBytes("record", &readback, sizeof(readback)) != sizeof(readback) ||
          memcmp(&readback, &pendingPinRecord, sizeof(readback)) != 0) {
        snprintf(lockSettingsMessage, sizeof(lockSettingsMessage), "PIN SAVE FAILED");
        lockSettingsFlow = LockSettingsFlow::None;
      } else {
        pinRecord = readback;
        if (!savePinLockEnabled(1)) {
          snprintf(lockSettingsMessage, sizeof(lockSettingsMessage), "PIN SAVE FAILED");
        } else {
          pinLockEnabled = true;
          snprintf(lockSettingsMessage, sizeof(lockSettingsMessage), "LOCK ON / SAVED");
        }
        lockSettingsFlow = LockSettingsFlow::None;
      }
    }
  }
  volatile uint8_t *temporary = digest;
  for (size_t i = 0; i < sizeof(digest); ++i) temporary[i] = 0;
  if (lockSettingsFlow == LockSettingsFlow::None) {
    pendingPinRecord = {};
    pinNotice = PinNotice::None;
    keyFlashKind = KeyFlashKind::None;
    keyFlashPhase = 0;
    keyFlashDirty = false;
  }
  clearPinInput();
  pageNeedsRedraw = true;
}

static void pollScreenLockTouch(const TouchPoint &point, bool touched,
                                uint32_t now) {
  if (!touched) {
    pinKeyHeld = false;
    return;
  }
  if (pinKeyHeld) return;
  pinKeyHeld = true;
  if (lockSettingsFlow == LockSettingsFlow::None) {
    if (inside(point, 211, 268, 378, 65)) {
      clearPinInput();
      pinNotice = PinNotice::None;
      lockSettingsMessage[0] = '\0';
      pendingPinRecord = {};
      lockSettingsFlow = pinLockEnabled ? LockSettingsFlow::VerifyDisable :
                                     LockSettingsFlow::SetupFirst;
      pageNeedsRedraw = true;
    }
    return;
  }
  if (lockSettingsFlow == LockSettingsFlow::VerifyDisable &&
      pinRetryUntilMs && static_cast<int32_t>(now - pinRetryUntilMs) < 0) {
    pinNotice = PinNotice::Wait;
    pageNeedsRedraw = true;
    return;
  }
  if (pinRetryUntilMs && static_cast<int32_t>(now - pinRetryUntilMs) >= 0) {
    pinRetryUntilMs = 0;
    pinNotice = PinNotice::None;
  }
  for (int row = 0; row < 4; ++row) {
    for (int column = 0; column < 3; ++column) {
      const int x = 240 + column * 108;
      const int y = 224 + row * 52;
      if (!inside(point, x, y, 96, 43)) continue;
      startKeyFlash(KeyFlashKind::Pin, x, y, 96, 43, now);
      if (row == 3 && column == 0) {
        if (pinLength) pinInput[--pinLength] = '\0';
        pinNotice = PinNotice::None;
      } else if (row == 3 && column == 2) {
        submitSettingsPin(now);
      } else if (pinLength < 6) {
        pinInput[pinLength++] = row == 3 ? '0' :
            static_cast<char>('1' + row * 3 + column);
        pinInput[pinLength] = '\0';
        pinNotice = PinNotice::None;
      }
      pageNeedsRedraw = true;
      return;
    }
  }
}

static void pollPinTouch(const TouchPoint &point, bool touched, uint32_t now) {
  if (!touched) {
    pinKeyHeld = false;
    return;
  }
  if (pinKeyHeld || pinUiState == PinUiState::StorageError) return;
  pinKeyHeld = true;
  if (pinUiState == PinUiState::Unlock && pinRetryUntilMs &&
      static_cast<int32_t>(now - pinRetryUntilMs) < 0) return;
  if (pinRetryUntilMs && static_cast<int32_t>(now - pinRetryUntilMs) >= 0) {
    pinRetryUntilMs = 0;
    pinNotice = PinNotice::None;
  }
  for (int row = 0; row < 4; ++row) {
    for (int column = 0; column < 3; ++column) {
      if (!inside(point, 240 + column * 108, 224 + row * 52, 96, 43)) continue;
      startKeyFlash(KeyFlashKind::Pin, 240 + column * 108,
                    224 + row * 52, 96, 43, now);
      if (row == 3 && column == 0) {
        if (pinLength) pinInput[--pinLength] = '\0';
        pinNotice = PinNotice::None;
      } else if (row == 3 && column == 2) {
        submitPin(now);
      } else if (pinLength < 6) {
        pinInput[pinLength++] = row == 3 ? '0' : static_cast<char>('1' + row * 3 + column);
        pinInput[pinLength] = '\0';
        pinNotice = PinNotice::None;
      }
      pageNeedsRedraw = true;
      return;
    }
  }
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

static void appendTripLocationCharacter(char key) {
  const size_t length = strlen(tripLocationDraft);
  if (length >= sizeof(tripLocationDraft) - 1) {
    tripLocationTooLong = true;
    return;
  }
  tripLocationDraft[length] = key;
  tripLocationDraft[length + 1] = '\0';
  tripLocationTooLong = false;
}

static void openPage(Page page) {
  if (page == currentPage) return;
  if (page == Page::Update && !tyre_sync::updatePagePauseReady()) {
    tyre_sync::pauseForUpdatePage();
    updatePagePending = true;
    pageNeedsRedraw = true;
    return;
  }
  if (updatePagePending && page != Page::Update) {
    updatePagePending = false;
    tyre_sync::resumeAfterUpdatePage();
  }
  Page previousPage = currentPage;
  if (previousPage == Page::Update && page != Page::Update)
    tyre_sync::resumeAfterUpdatePage();
  if (previousPage == Page::TyreSyncPair) tyrePairCode = 0;
  if (previousPage == Page::TripResetChoice)
    storage_log::cancelLookup();
  const bool wasTyrePage = previousPage == Page::TyreManagement ||
      previousPage == Page::TyreUnit || previousPage == Page::TyreDetail ||
      previousPage == Page::TyreConfirm;
  const bool enteringTyrePage = page == Page::TyreManagement ||
      page == Page::TyreUnit || page == Page::TyreDetail ||
      page == Page::TyreConfirm;
  if (wasTyrePage && !enteringTyrePage) {
    tyrePickMode = TyrePickMode::None;
    tyreSelectionMask = 0;
    tyreNotice[0] = '\0';
  }
  if (previousPage == Page::Diagnostics && page != Page::Diagnostics) {
    diagSweepActive = false;
    diagPending.queued = false;
  }
  if (previousPage == Page::ScreenLock || page == Page::ScreenLock) {
    clearPinInput();
    pendingPinRecord = {};
    lockSettingsFlow = LockSettingsFlow::None;
    lockSettingsMessage[0] = '\0';
    pinNotice = PinNotice::None;
    pinKeyHeld = false;
  }
  currentPage = page;
  if (page == Page::Update) updatePagePending = false;
  tyreConfirmHoldMs = 0;
  if (page == Page::FuelCorrection) {
    tripFuelFactorDraftPpm = tripFuelFactorPpm;
    settingsNotice = SettingsNotice::None;
  }
  if (page == Page::RefuelPrompt &&
      (previousPage == Page::TripDetail || previousPage == Page::TripResetChoice)) {
    refuelNotice[0] = '\0';
  }
  keyFlashKind = KeyFlashKind::None;
  keyFlashPhase = 0;
  keyFlashDirty = false;
  pageNeedsRedraw = true;
  ignoreTouchUntilRelease = true;
  resetHoldMs = 0;
  resetLatched = false;
  resetFeedbackMs = 0;
  clearHoldMs = 0;
  clearHoldLatched = false;
  otaInstallHoldMs = 0;
  wifiKeyHeld = false;
  tripLocationKeyHeld = false;
  numberKeyHeld = false;
  if (page == Page::Diagnostics) {
    if (previousPage != Page::DiagnosticsHistoryDetail) diagPage = 0;
    diagDirty = true;
  }
  Serial.printf("Open page: %s\n", pageTitle(page));
}

static void showTyreNotice(const char *message) {
  snprintf(tyreNotice, sizeof(tyreNotice), "%s", message);
  pageNeedsRedraw = true;
  ignoreTouchUntilRelease = true;
}

static bool stageTyreLog(storage_log::TyreAction action, uint64_t affectedMask,
                         uint8_t source = 0, uint8_t destination = 0) {
  if (tyreLogIntentActive) return false;
  tyre_state::SnapshotView state = {};
  if (!tyre_state::snapshot(state) || !state.sequence) return false;
  storage_log::TyreRecord record = {};
  record.sequence = state.sequence;
  record.action = action;
  record.source = source;
  record.destination = destination;
  record.affectedMask = affectedMask;
  const time_t wallTime = time(nullptr);
  record.utcSeconds = wallTime >= 1700000000LL && wallTime <= UINT32_MAX ?
                      static_cast<uint32_t>(wallTime) : 0;
  record.uptimeMs = millis();
  record.virtualKm = isfinite(tripExtras.longTerm.km) &&
                     tripExtras.longTerm.km >= 0.0 ?
                     tripExtras.longTerm.km : 0.0;
  record.activeMask = state.activeMask;
  memcpy(record.baselineKm, state.baselineKm, sizeof(record.baselineKm));
  memcpy(record.lifeKm, state.lifeKm, sizeof(record.lifeKm));
  tyreLogIntent = record;
  tyreLogIntentActive = true;
  tyreLogLastAttemptMs = 0;
  return true;
}

static bool tyreLogReadyForChange() {
  if (!tyre_state::ready() || !sdMounted || !sdPathsReady ||
      sdMountBusy || ota::installing() || tyreLogIntentActive ||
      tyreLogFault) return false;
  tyre_state::SnapshotView state = {};
  if (!tyre_state::snapshot(state)) return false;
  const storage_log::Stats log = storage_log::stats();
  return log.running && log.startupComplete && log.tyreFileReady &&
         log.tyreLastSequence == state.sequence;
}

static const char *tyreLogWaitMessage() {
  if (tyreLogFault) return "TYRE LOG ERROR - SERVICE";
  if (!sdMounted || !sdPathsReady) return "SD TYRE LOG UNAVAILABLE";
  if (tyreLogIntentActive) return "TYRE CHANGE LOGGING - WAIT";
  tyre_state::SnapshotView state = {};
  const storage_log::Stats log = storage_log::stats();
  if (tyre_state::snapshot(state) &&
      log.tyreFileReady && log.tyreLastSequence > state.sequence)
    return "TYRE LOG AHEAD - SERVICE";
  return "WAIT FOR SD TYRE LOG";
}

static void pollTyreLog(uint32_t now) {
  if (!tyre_state::ready() || ota::installing()) return;
  const storage_log::Stats log = storage_log::stats();
  if (!log.running || !log.startupComplete || !log.tyreFileReady ||
      !sdMounted || !sdPathsReady)
    return;
  if (tyreLogFault) return;
  if (!tyreLogIntentActive) {
    tyre_state::SnapshotView state = {};
    if (tyre_state::snapshot(state) && state.sequence &&
        log.tyreLastSequence < state.sequence) {
      // One initial/recovery snapshot also makes pre-existing tyres visible
      // to a future website without scanning NVS from the server.
      stageTyreLog(storage_log::TyreAction::Recovery, 0);
    }
    return;
  }
  const storage_log::TyreAppendResult result = storage_log::tyreResult();
  if (result.sequence == tyreLogIntent.sequence &&
      (result.status == storage_log::TyreAppendStatus::Written ||
       result.status == storage_log::TyreAppendStatus::AlreadyPresent)) {
    tyreLogIntentActive = false;
    if (currentPage == Page::LogFiles) pageNeedsRedraw = true;
    return;
  }
  if (result.sequence == tyreLogIntent.sequence &&
      (result.status == storage_log::TyreAppendStatus::Pending ||
       result.status == storage_log::TyreAppendStatus::Writing)) return;
  if (result.sequence == tyreLogIntent.sequence &&
      (result.status == storage_log::TyreAppendStatus::Conflict ||
       result.status == storage_log::TyreAppendStatus::Invalid)) {
    tyreLogFault = true;
    snprintf(tyreNotice, sizeof(tyreNotice), "TYRE LOG ERROR - SERVICE");
    snprintf(tyreSettingsNotice, sizeof(tyreSettingsNotice),
             "TYRE LOG ERROR - SERVICE");
    tyreSettingsSaveOk = false;
    pageNeedsRedraw = true;
    Serial.printf("Tyre journal refused sequence %lu (status %u)\n",
                  static_cast<unsigned long>(result.sequence),
                  static_cast<unsigned>(result.status));
    return;
  }
  if (tyreLogLastAttemptMs && now - tyreLogLastAttemptMs < 1000) return;
  tyreLogLastAttemptMs = now;
  storage_log::submitTyre(tyreLogIntent);
}

static const char *tyreResultMessage(tyre_state::Result result) {
  switch (result) {
    case tyre_state::Result::Ok: return "SAVED";
    case tyre_state::Result::StorageUnavailable: return "TYRE STORAGE UNAVAILABLE";
    case tyre_state::Result::Corrupt: return "TYRE DATA NEEDS SERVICE";
    case tyre_state::Result::InvalidSelection: return "SELECT A TYRE POSITION";
    case tyre_state::Result::InvalidSlot: return "INVALID TYRE POSITION";
    case tyre_state::Result::InvalidValue: return "INVALID ODOMETER OR LIFE LIMIT";
    case tyre_state::Result::MissingSource: return "SOURCE HAS NO TYRE DATA";
    case tyre_state::Result::DestinationOccupied: return "DESTINATION HAS DATA; USE SWAP";
    case tyre_state::Result::SaveFailed: return "TYRE SAVE FAILED";
  }
  return "TYRE CHANGE FAILED";
}

static void openNumberEntry(NumberTarget target, uint8_t group = 0) {
  numberReturnPage = currentPage;
  numberTarget = target;
  topUpConfirmArmed = false;
  numberTyreGroup = group;
  numberNotice[0] = '\0';
  numberInput[0] = '\0';
  numberReplaceOnDigit = target != NumberTarget::PumpLitres &&
                         target != NumberTarget::TopUpLitres &&
                         target != NumberTarget::DefPumpLitres &&
                         target != NumberTarget::StartOdometer;
  if (target == NumberTarget::TyreLife)
    snprintf(numberInput, sizeof(numberInput), "%lu",
             static_cast<unsigned long>(tyre_state::lifeKm(group)));
  else if (target == NumberTarget::FuelFactor)
    formatTripFuelFactor(tripFuelFactorPpm, numberInput, sizeof(numberInput));
  else if (target == NumberTarget::DefFactor)
    formatTripFuelFactor(defFactorPpm, numberInput, sizeof(numberInput));
  else if (target == NumberTarget::MaintenanceDate ||
           target == NumberTarget::MaintenanceLastOdo ||
           target == NumberTarget::MaintenanceDueOdo) {
    maintenance_state::Entry entry = {};
    if (maintenance_state::get(selectedMaintenanceItem, entry)) {
      if (target == NumberTarget::MaintenanceDate && entry.lastDateYmd)
        snprintf(numberInput, sizeof(numberInput), "%02lu%02lu%04lu",
                 static_cast<unsigned long>(entry.lastDateYmd % 100),
                 static_cast<unsigned long>((entry.lastDateYmd / 100) % 100),
                 static_cast<unsigned long>(entry.lastDateYmd / 10000));
      else if (target == NumberTarget::MaintenanceLastOdo && entry.lastOdoKm)
        snprintf(numberInput, sizeof(numberInput), "%lu",
                 static_cast<unsigned long>(entry.lastOdoKm));
      else if (target == NumberTarget::MaintenanceDueOdo && entry.dueOdoKm)
        snprintf(numberInput, sizeof(numberInput), "%lu",
                 static_cast<unsigned long>(entry.dueOdoKm));
    }
  }
  openPage(Page::NumberEntry);
}

static bool parseNumberInput(double &value) {
  if (!numberInput[0]) return false;
  uint8_t decimalCount = 0, fractionalDigits = 0;
  for (const char *cursor = numberInput; *cursor; ++cursor) {
    if (*cursor == '.') {
      if (++decimalCount > 1) return false;
    } else if (*cursor >= '0' && *cursor <= '9') {
      if (decimalCount) ++fractionalDigits;
    } else return false;
  }
  const bool wholeNumber = numberTarget == NumberTarget::TyreLife ||
      numberTarget == NumberTarget::MaintenanceLastOdo ||
      numberTarget == NumberTarget::MaintenanceDueOdo;
  const uint8_t maxFraction = wholeNumber ? 0 :
                              numberTarget == NumberTarget::FuelFactor ||
                              numberTarget == NumberTarget::DefFactor ? 5 : 3;
  if (fractionalDigits > maxFraction ||
      (wholeNumber && decimalCount)) return false;
  char *end = nullptr;
  value = strtod(numberInput, &end);
  return end && *end == '\0' && isfinite(value) && value >= 0.0;
}

static void finishMaintenanceSave(maintenance_state::Result result) {
  if (result == maintenance_state::Result::Ok) {
    maintenanceSaveOk = true;
    snprintf(maintenanceNotice, sizeof(maintenanceNotice), "SERVICE DETAIL SAVED");
    openPage(Page::MaintenanceDetail);
    return;
  }
  const char *message = result == maintenance_state::Result::LogPending ?
      "SAVING PREVIOUS CHANGE - TRY AGAIN" :
      result == maintenance_state::Result::LogUnavailable ? "SERVICE LOG UNAVAILABLE" :
      result == maintenance_state::Result::InvalidValue ?
      "INVALID DATE OR ODOMETER" :
      result == maintenance_state::Result::SaveFailed ?
      "SAVE FAILED - TRY AGAIN" : "SERVICE STORAGE UNAVAILABLE";
  snprintf(numberNotice, sizeof(numberNotice), "%s", message);
  pageNeedsRedraw = true;
}

static void saveNumberEntry() {
  if (numberTarget == NumberTarget::MaintenanceDate) {
    const size_t length = strlen(numberInput);
    uint32_t ymd = 0;
    if (length == 1 && numberInput[0] == '0') {
      // Zero explicitly clears an old date.
    } else if (length == 8) {
      for (size_t index = 0; index < length; ++index)
        if (numberInput[index] < '0' || numberInput[index] > '9') {
          snprintf(numberNotice, sizeof(numberNotice), "USE DDMMYYYY OR 0");
          pageNeedsRedraw = true;
          return;
        }
      const uint32_t day = (numberInput[0] - '0') * 10 + numberInput[1] - '0';
      const uint32_t month = (numberInput[2] - '0') * 10 + numberInput[3] - '0';
      const uint32_t year = (numberInput[4] - '0') * 1000 +
          (numberInput[5] - '0') * 100 + (numberInput[6] - '0') * 10 +
          numberInput[7] - '0';
      ymd = year * 10000 + month * 100 + day;
    } else {
      snprintf(numberNotice, sizeof(numberNotice), "USE DDMMYYYY OR 0");
      pageNeedsRedraw = true;
      return;
    }
    finishMaintenanceSave(
        maintenance_state::setDate(selectedMaintenanceItem, ymd));
    return;
  }
  double value = 0;
  if (!parseNumberInput(value)) {
    snprintf(numberNotice, sizeof(numberNotice), "ENTER A VALID NUMBER");
    pageNeedsRedraw = true;
    return;
  }
  if (numberTarget == NumberTarget::MaintenanceLastOdo ||
      numberTarget == NumberTarget::MaintenanceDueOdo) {
    if (value > maintenance_state::kMaxOdoKm) {
      snprintf(numberNotice, sizeof(numberNotice), "ODOMETER OUT OF RANGE");
      pageNeedsRedraw = true;
      return;
    }
    const uint32_t km = static_cast<uint32_t>(value);
    finishMaintenanceSave(numberTarget == NumberTarget::MaintenanceLastOdo ?
        maintenance_state::setLastOdo(selectedMaintenanceItem, km) :
        maintenance_state::setDueOdo(selectedMaintenanceItem, km));
    return;
  }
  if (numberTarget == NumberTarget::TopUpLitres) {
    if (value < 0.001 || value > 10000.0) {
      snprintf(numberNotice, sizeof(numberNotice), "USE 0.001 TO 10,000.000 L");
      pageNeedsRedraw = true;
      return;
    }
    const uint32_t now = millis();
    const uint32_t amountMl = static_cast<uint32_t>(llround(value * 1000.0));
    if (!topUpConfirmArmed || amountMl != topUpConfirmAmountMl ||
        now - topUpConfirmMs > 60000) {
      if (!lifespanDistanceFresh(now) || !lifespanFuelFresh(now)) {
        snprintf(numberNotice, sizeof(numberNotice), "WAIT FOR LIVE ECM ODO + FUEL");
        pageNeedsRedraw = true;
        return;
      }
      topUpConfirmOdoRaw = cumulativeAnchors.distanceRaw;
      topUpConfirmFuelRaw = cumulativeAnchors.fuelRaw;
      const time_t wallTime = time(nullptr);
      topUpConfirmUtcSeconds =
          wallTime >= 1700000000LL && wallTime <= UINT32_MAX ?
          static_cast<uint32_t>(wallTime) : 0;
      topUpConfirmAmountMl = amountMl;
      topUpConfirmMs = now;
      topUpConfirmArmed = true;
      snprintf(numberNotice, sizeof(numberNotice),
               "CONFIRM %.3f L: TAP LOG AGAIN", value);
      pageNeedsRedraw = true;
      return;
    }
    if (now - topUpConfirmMs < 500) return;
    if (!stageTopUp(value, topUpConfirmOdoRaw, topUpConfirmFuelRaw,
                    topUpConfirmUtcSeconds)) {
      snprintf(numberNotice, sizeof(numberNotice), "%s", topUpFeedback);
      pageNeedsRedraw = true;
      return;
    }
    topUpConfirmArmed = false;
    openPage(Page::TripDetail);
    return;
  }
  if (numberTarget == NumberTarget::TyreLife) {
    if (value < 10 || value > 1000000) {
      snprintf(numberNotice, sizeof(numberNotice), "USE 10 TO 1,000,000 KM");
      pageNeedsRedraw = true;
      return;
    }
    const uint32_t limit = static_cast<uint32_t>(value);
    const bool changed = limit != tyre_state::lifeKm(numberTyreGroup);
    if (changed && !tyreLogReadyForChange()) {
      snprintf(numberNotice, sizeof(numberNotice), "%s", tyreLogWaitMessage());
      pageNeedsRedraw = true;
      return;
    }
    const tyre_state::Result result = tyre_state::setLifeKm(numberTyreGroup, limit);
    const bool logged = result != tyre_state::Result::Ok || !changed ||
        stageTyreLog(storage_log::TyreAction::SetLife, 0, numberTyreGroup);
    tyreSettingsSaveOk = result == tyre_state::Result::Ok;
    snprintf(tyreSettingsNotice, sizeof(tyreSettingsNotice), "%s",
             result == tyre_state::Result::Ok && !logged ?
             "SAVED; LOG RECOVERY PENDING" :
             result == tyre_state::Result::Ok ? "LIFE LIMIT SAVED" :
             tyreResultMessage(result));
    openPage(Page::TyreSettings);
    return;
  }
  if (numberTarget == NumberTarget::FuelFactor) {
    if (value < 0.9 || value > 1.2) {
      snprintf(numberNotice, sizeof(numberNotice), "USE 0.90000 TO 1.20000");
      pageNeedsRedraw = true;
      return;
    }
    tripFuelFactorDraftPpm = static_cast<uint32_t>(llround(value * 100000.0)) * 10;
    saveTripFuelFactor();
    const SettingsNotice result = settingsNotice;
    openPage(Page::FuelCorrection);
    settingsNotice = result;
    return;
  }
  if (numberTarget == NumberTarget::DefFactor) {
    if (value < 0.5 || value > 2.0) {
      snprintf(numberNotice, sizeof(numberNotice), "USE 0.50000 TO 2.00000");
      pageNeedsRedraw = true;
      return;
    }
    defFactorDraftPpm = static_cast<uint32_t>(llround(value * 100000.0)) * 10;
    const bool saved = saveDefFactor(defFactorDraftPpm);
    openPage(Page::DefCorrection);
    if (!saved) snprintf(defNotice, sizeof(defNotice), "DEF FACTOR SAVE FAILED");
    return;
  }
  if (numberTarget == NumberTarget::StartOdometer) {
    if (value >= double(0xFB000000UL) * 0.005) {
      snprintf(numberNotice, sizeof(numberNotice), "ODOMETER OUT OF RANGE");
      pageNeedsRedraw = true;
      return;
    }
    tripResetRequestedKm = static_cast<uint32_t>(floor(value));
    tripResetEnteredKm = value;
    tripResetEnteredDecimal = strchr(numberInput, '.') != nullptr;
    tripResetCutUtcSeconds = 0;
    if (!storage_log::requestLookup(tripResetRequestedKm)) {
      snprintf(numberNotice, sizeof(numberNotice), "SD LOG BUSY OR NOT READY");
      pageNeedsRedraw = true;
      return;
    }
    tripResetStage = TripResetStage::Looking;
    openPage(Page::TripResetChoice);
    return;
  }
  if (numberTarget == NumberTarget::PumpLitres) {
    if (value < 0.001 || value > 10000.0) {
      snprintf(numberNotice, sizeof(numberNotice), "USE 0.001 TO 10,000.000 L");
      pageNeedsRedraw = true;
      return;
    }
    if (refuelArchiveIntentActive() &&
        !canAddPumpToPendingHistorical()) {
      snprintf(numberNotice, sizeof(numberNotice), "PUMP FUEL ALREADY SAVED IN TRIP LOG");
      pageNeedsRedraw = true;
      return;
    }
    refuelPumpLitres = value;
    refuelPumpReady = true;
    refuelNotice[0] = '\0';
    if (autoFuelCorrectionEnabled)
      snprintf(refuelNotice, sizeof(refuelNotice),
               "AUTO FACTOR CALCULATES AFTER THE TRIP IS SAVED");
    openPage(Page::RefuelPrompt);
    return;
  }
  if (numberTarget == NumberTarget::DefPumpLitres) {
    if (value < 0.001 || value > 10000.0) {
      snprintf(numberNotice, sizeof(numberNotice), "USE 0.001 TO 10,000.000 L");
      pageNeedsRedraw = true;
      return;
    }
    defPumpLitres = value;
    defPumpReady = true;
    defNotice[0] = '\0';
    openPage(Page::DefRefill);
  }
}

static void pollNumberTouch(const TouchPoint &point, bool touched, uint32_t now) {
  if (!touched) {
    numberKeyHeld = false;
    return;
  }
  if (numberKeyHeld) return;
  numberKeyHeld = true;
  static constexpr char digits[4][3] = {{'1','2','3'}, {'4','5','6'},
                                         {'7','8','9'}, {'.','0','<'}};
  for (uint8_t row = 0; row < 4; ++row) {
    for (uint8_t column = 0; column < 3; ++column) {
      const int x = 42 + column * 154;
      const int y = 211 + row * 40;
      if (!inside(point, x, y, 140, 36)) continue;
      const char key = digits[row][column];
      if (key == '.' && (numberTarget == NumberTarget::TyreLife ||
                         numberTarget == NumberTarget::MaintenanceDate ||
                         numberTarget == NumberTarget::MaintenanceLastOdo ||
                         numberTarget == NumberTarget::MaintenanceDueOdo)) return;
      startKeyFlash(KeyFlashKind::Number, x, y, 140, 36, now);
      topUpConfirmArmed = false;
      numberNotice[0] = '\0';
      size_t length = strlen(numberInput);
      if (key == '<') {
        if (length) numberInput[length - 1] = '\0';
        numberReplaceOnDigit = false;
      } else {
        if (numberReplaceOnDigit) {
          numberInput[0] = '\0';
          length = 0;
          numberReplaceOnDigit = false;
        }
        if (key == '.') {
          if (strchr(numberInput, '.')) return;
          if (!length) { numberInput[0] = '0'; numberInput[1] = '\0'; length = 1; }
        }
        if (length + 1 < sizeof(numberInput)) {
          numberInput[length] = key;
          numberInput[length + 1] = '\0';
        }
      }
      pageNeedsRedraw = true;
      return;
    }
  }
  if (inside(point, 516, 211, 242, 45)) {
    startKeyFlash(KeyFlashKind::Number, 516, 211, 242, 45, now);
    topUpConfirmArmed = false;
    numberInput[0] = '\0';
    numberReplaceOnDigit = false;
    numberNotice[0] = '\0';
  } else if (inside(point, 516, 266, 242, 45)) {
    topUpConfirmArmed = false;
    openPage(numberReturnPage);
  } else if (inside(point, 516, 321, 242, 48)) {
    startKeyFlash(KeyFlashKind::Number, 516, 321, 242, 48, now);
    saveNumberEntry();
  }
  pageNeedsRedraw = true;
}

static bool resetTripCounter(uint8_t index, uint32_t now,
                             const char *feedback = "TRIP RESET") {
  if (tripArchiveFlow != TripArchiveFlow::Confirmed ||
      tripArchiveIntent.version != 1 || tripArchiveIntent.tripIndex != index ||
      tripArchiveIntent.mode != static_cast<uint8_t>(TripArchiveMode::Current)) {
    tripArchiveMessage(index == 2 ? "TRIP RESET NOT READY" :
                       "SAVE TRIP TO SD BEFORE RESET");
    return false;
  }
  // Preserve the old totals before touching this counter. The composite NVS
  // snapshot is the rollback point if the reset snapshot cannot be written.
  if (!saveTrip()) {
    resetLatched = true;
    resetFeedbackMs = now;
    snprintf(refuelFeedback, sizeof(refuelFeedback), "TRIP SAVE FAILED - RETRY");
    pageNeedsRedraw = true;
    return false;
  }
  const TripData priorTrip = trip;
  const TripExtras priorExtras = tripExtras;
  const auto priorAnchors = cumulativeAnchors;
  const bool priorTripDirty = tripDirty;
  const bool priorExtrasDirty = tripExtrasDirty;
  const bool priorAnchorsDirty = anchorsDirty;
  double liveKm = 0, liveLiters = 0;
  tripValues(index, liveKm, liveLiters);
  const double carryKm = liveKm - tripArchiveIntent.record.distanceKm;
  const double carryLiters = liveLiters - tripArchiveIntent.record.fuelLiters;
  if (carryKm < -0.02 || carryLiters < -0.02) {
    tripArchiveMessage("TRIP COUNTER CHANGED - RESET HELD");
    return false;
  }
  if (index == 0) {
    trip.km = max(0.0, carryKm);
    trip.liters = max(0.0, carryLiters);
    tripDirty = true;
  } else {
    tripExtras.pointToPoint[index - 1] =
        {max(0.0, carryKm), max(0.0, carryLiters)};
    tripExtras.from[index - 1][0] = '\0';
    tripExtras.to[index - 1][0] = '\0';
    tripExtrasDirty = true;
  }
  // Accepted CAN increments received while preparing the reset belong to the
  // new trip. A known ECM anchor lets subsequent deltas continue without a skip.
  if (tripArchiveIntent.reserved & 1)
    cumulativeAnchors.skipDistanceMask &= ~(1 << index);
  else cumulativeAnchors.skipDistanceMask |= 1 << index;
  if (tripArchiveIntent.reserved & 2)
    cumulativeAnchors.skipFuelMask &= ~(1 << index);
  else cumulativeAnchors.skipFuelMask |= 1 << index;
  // The pending bit hides the separate start reading until it is saved.
  // Both the new counter and the archive epoch commit in the same snapshot.
  cumulativeAnchors.reserved |= 1 << index;
  cumulativeAnchors.reserved =
      (cumulativeAnchors.reserved & TRIP_START_MASK) |
      (tripArchiveIntent.epoch << TRIP_ARCHIVE_EPOCH_SHIFT);
  anchorsDirty = true;
  if (!saveTrip()) {
    trip = priorTrip;
    tripExtras = priorExtras;
    cumulativeAnchors = priorAnchors;
    tripDirty = priorTripDirty;
    tripExtrasDirty = priorExtrasDirty;
    anchorsDirty = priorAnchorsDirty;
    resetLatched = true;
    resetFeedbackMs = now;
    snprintf(refuelFeedback, sizeof(refuelFeedback), "TRIP SAVE FAILED - RETRY");
    pageNeedsRedraw = true;
    return false;
  }
  resetLatched = true;
  resetFeedbackMs = now;
  if (completeCommittedTripReset())
    snprintf(refuelFeedback, sizeof(refuelFeedback), "%s", feedback);
  else
    snprintf(refuelFeedback, sizeof(refuelFeedback),
             "TRIP RESET / FINISH SAVE RETRY");
  pageNeedsRedraw = true;
  Serial.printf("Trip counter %u reset by touch\n", index);
  return true;
}

static void applyHistoricalTripReset(uint32_t now);

static bool finishRefuellingReset(uint32_t now, const char *feedback) {
  if (refuelHistorical) {
    applyHistoricalTripReset(now);
    if (currentPage != Page::TripDetail) {
      if (tripResetStage == TripResetStage::Error) {
        refuelProgress = RefuelProgress::None;
        openPage(Page::TripResetChoice);
      }
      return false;
    }
    refuelHistorical = false;
    refuelProgress = RefuelProgress::None;
    resetLatched = true;
    resetFeedbackMs = now;
    snprintf(refuelFeedback, sizeof(refuelFeedback), "%s",
             tripArchiveIntent.version ? "START SET / ROUTE CLEANUP RETRY" :
             feedback);
    return true;
  }
  if (!resetTripCounter(0, now, feedback)) {
    snprintf(refuelNotice, sizeof(refuelNotice), "TRIP SAVE FAILED - RETRY RESET");
    ignoreTouchUntilRelease = true;
    return false;
  }
  refuelProgress = RefuelProgress::None;
  refuelNotice[0] = '\0';
  openPage(Page::TripDetail);
  resetLatched = true;
  resetFeedbackMs = now;
  snprintf(refuelFeedback, sizeof(refuelFeedback), "%s",
           tripArchiveIntent.version ? "TRIP RESET / FINISH SAVE RETRY" :
           feedback);
  ignoreTouchUntilRelease = true;
  return true;
}

static bool finishRefuelWithHistory(uint32_t now, const char *feedback) {
  const uint32_t savedId = tripArchiveIntent.record.id;
  const bool reviewAfterReset = autoFuelCorrectionEnabled && refuelPumpReady;
  if (!finishRefuellingReset(now, feedback)) return false;
  if (autoFuelCorrectionEnabled) fuelAutoScanWanted = true;
  // The trip archive, reset snapshot and route cleanup must all be committed
  // before a recalculated factor can change future fuel accumulation.
  if (reviewAfterReset && !tripArchiveIntent.version && savedId) {
    fuelAutoScanTargetId = savedId;
    fuelAutoScanAfterReset = true;
    fuelAutoPromptWhenReady = true;
    fuelAutoReviewReturnPage = Page::TripDetail;
    refuelProgress = RefuelProgress::HistoryScan;
    openPage(Page::RefuelPrompt);
  }
  return true;
}

static void finishAutoReview(bool apply) {
  if (!fuelAutoReviewReady ||
      fuelHistory.status != storage_log::TripFuelHistoryStatus::Ready ||
      !fuelHistory.latestSampleRefuelId) return;
  fuelAutoApplyPending = apply;
  if (apply) {
    tripFuelFactorDraftPpm = fuelHistory.suggestedPpm;
    if (!saveTripFuelFactor()) {
      refuelProgress = RefuelProgress::FactorSave;
      snprintf(refuelNotice, sizeof(refuelNotice), "FACTOR SAVE FAILED - RETRY");
      pageNeedsRedraw = true;
      ignoreTouchUntilRelease = true;
      return;
    }
  }
  if (!markAutoFactorHandled(fuelHistory)) {
    refuelProgress = RefuelProgress::FactorSave;
    snprintf(refuelNotice, sizeof(refuelNotice), "AUTO REVIEW SAVE FAILED - RETRY");
    pageNeedsRedraw = true;
    ignoreTouchUntilRelease = true;
    return;
  }
  fuelAutoReviewReady = false;
  fuelAutoApplyPending = false;
  refuelProgress = RefuelProgress::None;
  snprintf(refuelFeedback, sizeof(refuelFeedback), "%s",
           apply ? "AUTO FACTOR APPLIED" : "AUTO FACTOR KEPT");
  resetFeedbackMs = millis();
  openPage(fuelAutoReviewReturnPage);
  pageNeedsRedraw = true;
  ignoreTouchUntilRelease = true;
}

static bool requireRefuelTripArchive(const TouchPoint &point) {
  tripArchiveResume = TripArchiveResume::RefuelTouch;
  const double pumpLiters = refuelPumpReady &&
      inside(point, 42, 264, 340, 55) ? refuelPumpLitres : -1.0;
  // A review-screen SKIP is lower-left; after storing a no-pump intent the
  // callback must replay the no-pump upper-right action, not the old button.
  const bool reviewSkip = pumpLiters < 0 &&
      inside(point, 42, 327, 340, 43);
  tripArchiveTouchX = reviewSkip ? 500 : point.x;
  tripArchiveTouchY = reviewSkip ? 280 : point.y;
  const bool archived = ensureTripArchived(
      0, refuelHistorical ? TripArchiveMode::Historical : TripArchiveMode::Current,
      refuelHistorical ? tripResetStartRaw : 0,
      refuelHistorical ? tripResetFuelRaw : 0, pumpLiters);
  if (refuelArchiveIntentActive()) {
    if (refuelPumpPersisted() || pumpLiters < 0) {
      refuelPumpReady = refuelPumpPersisted();
      refuelPumpLitres = refuelPumpReady ?
          tripArchiveIntent.record.pumpLiters : 0;
    }
  }
  return archived;
}

static void pollFuelAutoHistory() {
  const bool tripFileReady = storage_log::stats().tripFileReady;
  if (!tripFileReady) fuelAutoTripFileWasReady = false;
  else if (!fuelAutoTripFileWasReady) {
    fuelAutoTripFileWasReady = true;
    if (autoFuelCorrectionEnabled) fuelAutoScanWanted = true;
  }
  if (!autoFuelCorrectionEnabled || !tripPrefsReady ||
      tripArchiveIntent.version || topUpIntent.version || ota::installing()) return;
  if (refuelProgress == RefuelProgress::FactorReview ||
      refuelProgress == RefuelProgress::FactorSave) return;
  if (fuelAutoScanWanted && !fuelAutoScanRunning) {
    if (static_cast<int32_t>(millis() - fuelAutoRetryAtMs) < 0 ||
        !tripFileReady ||
        !storage_log::requestTripFuelHistoryScan()) return;
    fuelAutoScanWanted = false;
    fuelAutoScanRunning = true;
    fuelAutoReviewReady = false;
    fuelHistory = {storage_log::TripFuelHistoryStatus::Scanning};
    pageNeedsRedraw = true;
  }
  if (!fuelAutoScanRunning) return;
  const storage_log::TripFuelHistoryResult result =
      storage_log::tripFuelHistoryResult();
  if (result.status == storage_log::TripFuelHistoryStatus::Scanning ||
      result.status == storage_log::TripFuelHistoryStatus::Idle) return;
  fuelAutoScanRunning = false;
  fuelHistory = result;
  if (result.status == storage_log::TripFuelHistoryStatus::NotReady ||
      result.status == storage_log::TripFuelHistoryStatus::IoError) {
    fuelAutoScanWanted = true;
    fuelAutoRetryAtMs = millis() + 5000;
    pageNeedsRedraw = true;
    return;
  }
  if (fuelAutoScanAfterReset && result.latestRefuelId < fuelAutoScanTargetId &&
      result.status != storage_log::TripFuelHistoryStatus::Invalid &&
      result.status != storage_log::TripFuelHistoryStatus::TooLarge &&
      result.status != storage_log::TripFuelHistoryStatus::IoError) {
    // A scan started before the just-saved refill; take a fresh file snapshot.
    fuelAutoScanWanted = true;
    return;
  }
  const bool newSample =
      result.status == storage_log::TripFuelHistoryStatus::Ready &&
      result.latestSampleRefuelId > autoHistoryMarker.activationAfterId &&
      (result.latestSampleRefuelId != autoHistoryMarker.handledRefuelId ||
       autoHistoryFingerprint(result) !=
           autoHistoryMarker.handledFingerprint) &&
      result.suggestedPpm >= MIN_TRIP_FUEL_FACTOR_PPM &&
      result.suggestedPpm <= MAX_TRIP_FUEL_FACTOR_PPM &&
      result.suggestedPpm % 10 == 0;
  const bool currentFillUsable = !fuelAutoScanAfterReset ||
      result.latestSampleRefuelId == fuelAutoScanTargetId;
  fuelAutoReviewReady = newSample && currentFillUsable;
  if (fuelAutoScanAfterReset) {
    if (fuelAutoReviewReady) {
      fuelAutoReviewReturnPage = fuelAutoPromptWhenReady ?
          Page::TripDetail : Page::FuelCorrection;
      if (fuelAutoPromptWhenReady) {
        refuelProgress = RefuelProgress::FactorReview;
        openPage(Page::RefuelPrompt);
      }
    } else {
      refuelProgress = RefuelProgress::None;
      snprintf(refuelFeedback, sizeof(refuelFeedback), "%s",
               result.status == storage_log::TripFuelHistoryStatus::Insufficient ?
               "FIRST FULL FILL / FACTOR KEPT" :
               "AUTO SAMPLE UNAVAILABLE / FACTOR KEPT");
      resetFeedbackMs = millis();
      if (currentPage == Page::RefuelPrompt) openPage(Page::TripDetail);
    }
  } else if (fuelAutoReviewReady) {
    fuelAutoReviewReturnPage = Page::FuelCorrection;
  }
  fuelAutoScanAfterReset = false;
  fuelAutoPromptWhenReady = false;
  fuelAutoScanTargetId = 0;
  pageNeedsRedraw = true;
}

static void pollRefuelPromptTouch(const TouchPoint &point, bool touched,
                                  uint32_t now) {
  if (!touched) return;
  const bool upperLeft = inside(point, 42, 264, 340, 55);
  const bool upperRight = inside(point, 410, 264, 348, 55);
  const bool lowerLeft = inside(point, 42, 327, 340, 43);
  const bool lowerRight = inside(point, 410, 327, 348, 43);
  if (refuelProgress == RefuelProgress::HistoryScan) {
    if (upperLeft) {
      fuelAutoPromptWhenReady = false;
      refuelProgress = RefuelProgress::None;
      openPage(Page::TripDetail);
    }
    return;
  }
  if (refuelProgress == RefuelProgress::FactorReview) {
    if (upperLeft) finishAutoReview(true);
    else if (upperRight) finishAutoReview(false);
    return;
  }
  if (refuelProgress == RefuelProgress::FactorSave) {
    if (upperLeft) finishAutoReview(fuelAutoApplyPending);
    return;
  }
  if (refuelProgress == RefuelProgress::ResetSave) {
    if (upperLeft) finishRefuelWithHistory(now, refuelResetSuccess);
    return;
  }
  if (refuelArchiveIntentActive() && tripArchiveFlow == TripArchiveFlow::Error &&
      !canAddPumpToPendingHistorical()) {
    if (upperLeft) {
      TouchPoint retry = point;
      if (!refuelPumpReady) retry.x = 500;
      requireRefuelTripArchive(retry);
    }
    return;
  }
  if (refuelArchiveIntentActive() && !refuelPumpReady && upperLeft &&
      !canAddPumpToPendingHistorical()) {
    TouchPoint retry = point;
    retry.x = 500;
    if (requireRefuelTripArchive(retry))
      pollRefuelPromptTouch(retry, true, now);
    return;
  }
  if (lowerRight && !refuelArchiveIntentActive()) {
    openPage(Page::TripDetail); // Cancel leaves the trip and calibration untouched.
    return;
  }
  if ((refuelPumpReady && lowerLeft && refuelPumpChoiceUnlocked()) ||
      (!refuelPumpReady && upperRight)) {
    if (!requireRefuelTripArchive(point)) return;
    refuelProgress = RefuelProgress::ResetSave;
    refuelResetSuccess = "TRIP RESET / PUMP SKIPPED";
    finishRefuelWithHistory(now, refuelResetSuccess);
    return;
  }
  if (refuelPumpReady) {
    if (upperRight && refuelPumpChoiceUnlocked())
      openNumberEntry(NumberTarget::PumpLitres);
    else if (upperLeft) {
      if (!requireRefuelTripArchive(point)) return;
      refuelProgress = RefuelProgress::ResetSave;
      refuelResetSuccess = "TRIP RESET / PUMP FUEL LOGGED";
      finishRefuelWithHistory(now, refuelResetSuccess);
    }
  } else if (upperLeft) openNumberEntry(NumberTarget::PumpLitres);
}

static void restoreRefuelArchiveChoice() {
  refuelPumpReady = refuelArchiveIntentActive() &&
      (tripArchiveIntent.record.flags & storage_log::TripPumpLitersValid);
  refuelPumpLitres = refuelPumpReady ? tripArchiveIntent.record.pumpLiters : 0;
  if (!refuelPumpReady) return;
  snprintf(refuelNotice, sizeof(refuelNotice),
           "PUMP FUEL ALREADY SAVED / FINISH RESET");
}

static void startCurrentTripReset(uint32_t now) {
  refuelHistorical = false;
  if (selectedTrip == 0 && tripArchiveIntent.version == 1 &&
      tripArchiveIntent.tripIndex == 0 &&
      tripArchiveIntent.mode == static_cast<uint8_t>(TripArchiveMode::Historical)) {
    tripResetStartRaw = tripArchiveIntent.cutOdometerRaw;
    tripResetFuelRaw = tripArchiveIntent.cutFuelRaw;
    tripResetStage = TripResetStage::Ready;
    snprintf(tripResetNotice, sizeof(tripResetNotice),
             "FINISH THE EARLIER ODO RESET FIRST");
    pageNeedsRedraw = true;
    return;
  }
  if (selectedTrip == 0 && refuelProgress == RefuelProgress::ResetSave) {
    finishRefuelWithHistory(now, refuelResetSuccess);
    return;
  }
  if (selectedTrip == 0) {
    refuelProgress = RefuelProgress::None;
    openPage(Page::RefuelPrompt);
    restoreRefuelArchiveChoice();
    return;
  }
  tripArchiveResume = TripArchiveResume::Current;
  if (!ensureTripArchived(selectedTrip, TripArchiveMode::Current)) return;
  openPage(Page::TripDetail);
  resetTripCounter(selectedTrip, now);
}

static void startHistoricalRefuelPrompt() {
  if (tripResetStage != TripResetStage::Ready || selectedTrip != 0) return;
  ignoreTouchUntilRelease = true;
  refuelHistorical = true;
  refuelProgress = RefuelProgress::None;
  openPage(Page::RefuelPrompt);
  restoreRefuelArchiveChoice();
}

static void pollTripResetLookup(uint32_t now) {
  if (tripResetStage != TripResetStage::Looking) return;
  const storage_log::LookupResult result = storage_log::lookupResult();
  if (result.status == storage_log::LookupStatus::Searching) return;
  tripResetStage = TripResetStage::Error;
  switch (result.status) {
    case storage_log::LookupStatus::Found:
      if (tripResetEnteredDecimal &&
          fabs(result.odometerRaw * 0.005 - tripResetEnteredKm) > 0.02)
        snprintf(tripResetNotice, sizeof(tripResetNotice), "ODO DOES NOT MATCH LOG ROW");
      else if (!lifespanDistanceFresh(now) || !lifespanFuelFresh(now))
        snprintf(tripResetNotice, sizeof(tripResetNotice), "WAIT FOR FRESH ECM TOTALS");
      else if (result.odometerRaw > cumulativeAnchors.distanceRaw ||
               result.fuelRaw > cumulativeAnchors.fuelRaw)
        snprintf(tripResetNotice, sizeof(tripResetNotice), "LOG START IS AFTER ECM TOTALS");
      else {
        tripResetStartRaw = result.odometerRaw;
        tripResetFuelRaw = result.fuelRaw;
        tripResetCutUtcSeconds = result.utcSeconds;
        tripResetStage = TripResetStage::Ready;
        tripResetNotice[0] = '\0';
      }
      break;
    case storage_log::LookupStatus::MissingFuel:
      snprintf(tripResetNotice, sizeof(tripResetNotice), "LOGGED FUEL IS MISSING");
      break;
    case storage_log::LookupStatus::TooOld:
      snprintf(tripResetNotice, sizeof(tripResetNotice), "OUTSIDE RECENT 5 MIB OF LOG");
      break;
    case storage_log::LookupStatus::NotFound:
      snprintf(tripResetNotice, sizeof(tripResetNotice), "KM NOT FOUND IN SD LOG");
      break;
    case storage_log::LookupStatus::NotReady:
      snprintf(tripResetNotice, sizeof(tripResetNotice), "SD LOG NOT READY");
      break;
    default:
      snprintf(tripResetNotice, sizeof(tripResetNotice), "SD LOG READ FAILED");
      break;
  }
  pageNeedsRedraw = true;
}

static void applyHistoricalTripReset(uint32_t now) {
  if (tripResetStage != TripResetStage::Ready || selectedTrip >= 3) return;
  ignoreTouchUntilRelease = true;
  if (!lifespanDistanceFresh(now) || !lifespanFuelFresh(now)) {
    tripResetStage = TripResetStage::Error;
    snprintf(tripResetNotice, sizeof(tripResetNotice), "WAIT FOR FRESH ECM TOTALS");
    pageNeedsRedraw = true;
    return;
  }
  if (tripResetStartRaw > cumulativeAnchors.distanceRaw ||
      tripResetFuelRaw > cumulativeAnchors.fuelRaw) {
    tripResetStage = TripResetStage::Error;
    snprintf(tripResetNotice, sizeof(tripResetNotice), "ECM TOTALS MOVED BACKWARDS");
    pageNeedsRedraw = true;
    return;
  }
  const double km = double(cumulativeAnchors.distanceRaw - tripResetStartRaw) * 0.005;
  const double liters = double(cumulativeAnchors.fuelRaw - tripResetFuelRaw) *
                        0.001 * (double(tripFuelFactorPpm) / 1000000.0);
  if (!isfinite(km) || !isfinite(liters) || km >= 10000000.0 ||
      liters >= 10000000.0) {
    tripResetStage = TripResetStage::Error;
    snprintf(tripResetNotice, sizeof(tripResetNotice), "TRIP SAVE FAILED / NO CHANGE");
    pageNeedsRedraw = true;
    return;
  }
  tripArchiveResume = TripArchiveResume::Historical;
  if (!ensureTripArchived(selectedTrip, TripArchiveMode::Historical,
                          tripResetStartRaw, tripResetFuelRaw)) return;
  if (!saveTrip()) {
    tripResetStage = TripResetStage::Error;
    snprintf(tripResetNotice, sizeof(tripResetNotice), "TRIP SAVE FAILED / NO CHANGE");
    pageNeedsRedraw = true;
    return;
  }
  const TripData oldTrip = trip;
  const TripExtras oldExtras = tripExtras;
  const CumulativeAnchors oldAnchors = cumulativeAnchors;
  const bool oldTripDirty = tripDirty;
  const bool oldExtrasDirty = tripExtrasDirty;
  const bool oldAnchorsDirty = anchorsDirty;
  const uint8_t bit = 1U << selectedTrip;
  if (selectedTrip == 0) {
    trip.km = km;
    trip.liters = liters;
    tripDirty = true;
  } else {
    tripExtras.pointToPoint[selectedTrip - 1] = {km, liters};
    tripExtras.from[selectedTrip - 1][0] = '\0';
    tripExtras.to[selectedTrip - 1][0] = '\0';
    tripExtrasDirty = true;
  }
  cumulativeAnchors.skipDistanceMask &= ~bit;
  cumulativeAnchors.skipFuelMask &= ~bit;
  // Commit the new trip with START ODO hidden. A power cut before both NVS
  // records are saved cannot display a new start with old trip totals.
  cumulativeAnchors.reserved |= bit;
  cumulativeAnchors.reserved =
      (cumulativeAnchors.reserved & TRIP_START_MASK) |
      (tripArchiveIntent.epoch << TRIP_ARCHIVE_EPOCH_SHIFT);
  anchorsDirty = true;
  if (!saveTrip()) {
    trip = oldTrip;
    tripExtras = oldExtras;
    cumulativeAnchors = oldAnchors;
    tripDirty = oldTripDirty;
    tripExtrasDirty = oldExtrasDirty;
    anchorsDirty = oldAnchorsDirty;
    tripResetStage = TripResetStage::Error;
    snprintf(tripResetNotice, sizeof(tripResetNotice), "TRIP SAVE FAILED / NO CHANGE");
    pageNeedsRedraw = true;
    return;
  }
  const TripData newTrip = trip;
  const TripExtras newExtras = tripExtras;
  const CumulativeAnchors pendingAnchors = cumulativeAnchors;
  TripStartRecord newStarts = tripStarts;
  newStarts.raw[selectedTrip] = tripResetStartRaw;
  newStarts.validMask |= bit;
  if (!saveTripStarts(newStarts)) {
    trip = oldTrip;
    tripExtras = oldExtras;
    cumulativeAnchors = oldAnchors;
    tripDirty = true;
    tripExtrasDirty = true;
    anchorsDirty = true;
    const bool restored = saveTrip();
    if (!restored) {
      trip = newTrip;
      tripExtras = newExtras;
      cumulativeAnchors = pendingAnchors;
      tripResetChanged = true;
    }
    tripResetStage = TripResetStage::Error;
    snprintf(tripResetNotice, sizeof(tripResetNotice), "%s", restored ?
             "START SAVE FAILED / NO CHANGE" : "TRIP SAVE INCOMPLETE");
    pageNeedsRedraw = true;
    return;
  }
  tripStarts = newStarts;
  cumulativeAnchors.reserved &= ~bit;
  anchorsDirty = true;
  if (!saveTrip()) {
    tripResetChanged = true;
    tripResetNeedsFinalSave = true;
    tripResetStage = TripResetStage::Error;
    snprintf(tripResetNotice, sizeof(tripResetNotice), "START SAVED / FINAL SAVE RETRY");
    pageNeedsRedraw = true;
    return;
  }
  if (!completeCommittedTripReset())
    snprintf(tripResetNotice, sizeof(tripResetNotice),
             "START SET / ROUTE CLEANUP RETRY");
  openPage(Page::TripDetail);
  resetLatched = true;
  resetFeedbackMs = now;
  snprintf(refuelFeedback, sizeof(refuelFeedback), "%s",
           tripArchiveIntent.version ? "START SET / ROUTE CLEANUP RETRY" :
           "START ODO SET FROM LOG");
  Serial.printf("Trip counter %u backdated to %.3f km using logged fuel %.3f L\n",
                selectedTrip, tripResetStartRaw * 0.005, tripResetFuelRaw * 0.001);
}

static void pollTripResetChoiceTouch(const TouchPoint &point, bool touched,
                                     uint32_t now) {
  if (!touched) {
    if (resetHoldMs) pageNeedsRedraw = true;
    resetHoldMs = 0;
    return;
  }
  if (inside(point, 410, 332, 348, 42)) {
    openPage(Page::TripDetail);
    return;
  }
  if (tripResetStage == TripResetStage::Looking) return;
  if (tripResetStage == TripResetStage::Ready) {
    if (inside(point, 410, 275, 348, 56)) openNumberEntry(NumberTarget::StartOdometer);
    else if (inside(point, 42, 275, 340, 56)) {
      if (!resetHoldMs) { resetHoldMs = now; pageNeedsRedraw = true; }
      if (now - resetHoldMs >= 1500) {
        if (selectedTrip == 0) startHistoricalRefuelPrompt();
        else applyHistoricalTripReset(now);
      }
    } else resetHoldMs = 0;
    return;
  }
  if (tripResetStage == TripResetStage::Choose) {
    if (inside(point, 42, 262, 340, 58)) startCurrentTripReset(now);
    else if (inside(point, 410, 262, 348, 58))
      openNumberEntry(NumberTarget::StartOdometer);
  } else if (inside(point, 42, 262, 340, 58)) {
    if (tripResetNeedsFinalSave) {
      ignoreTouchUntilRelease = true;
      if (saveTrip()) {
        tripResetNeedsFinalSave = false;
        if (!completeCommittedTripReset())
          snprintf(tripResetNotice, sizeof(tripResetNotice),
                   "ROUTE CLEANUP WILL RETRY");
        openPage(Page::TripDetail);
        resetLatched = true;
        resetFeedbackMs = now;
        snprintf(refuelFeedback, sizeof(refuelFeedback), "START ODO SET FROM LOG");
      } else {
        snprintf(tripResetNotice, sizeof(tripResetNotice), "FINAL SAVE STILL FAILED");
        pageNeedsRedraw = true;
      }
    } else if (tripArchiveIntent.version &&
               tripArchiveFlow == TripArchiveFlow::Confirmed &&
               tripArchiveIntent.mode ==
                   static_cast<uint8_t>(TripArchiveMode::Historical)) {
      tripResetStage = TripResetStage::Ready;
      applyHistoricalTripReset(now);
    } else openNumberEntry(NumberTarget::StartOdometer);
  } else if (!tripResetNeedsFinalSave && inside(point, 410, 262, 348, 58))
    startCurrentTripReset(now);
}

static void pollTripArchive(uint32_t now) {
  if (tripArchiveFlow != TripArchiveFlow::Pending) return;
  const storage_log::TripAppendResult result = storage_log::tripResult();
  if (result.id != tripArchiveIntent.record.id) {
    if (!storage_log::stats().running ||
        result.status == storage_log::TripAppendStatus::Idle) {
      tripArchiveFlow = TripArchiveFlow::Error;
      tripArchiveMessage("SD LOG RESTARTED - RETRY RESET");
    }
    return;
  }
  if (result.status == storage_log::TripAppendStatus::Pending ||
      result.status == storage_log::TripAppendStatus::Writing) {
    if (millis() - tripArchiveRequestedMs > 10000 &&
        strcmp(tripArchiveNotice, "SD STILL WRITING - WAIT") != 0)
      tripArchiveMessage("SD STILL WRITING - WAIT");
    return;
  }
  if (result.status != storage_log::TripAppendStatus::Written &&
      result.status != storage_log::TripAppendStatus::AlreadyPresent) {
    tripArchiveFlow = TripArchiveFlow::Error;
    tripArchiveMessage("TRIP LOG WRITE FAILED - RETRY RESET");
    return;
  }
  tripArchiveFlow = TripArchiveFlow::Confirmed;
  const TripArchiveResume resume = tripArchiveResume;
  if (resume == TripArchiveResume::Historical) {
    applyHistoricalTripReset(now);
  } else if (resume == TripArchiveResume::RefuelTouch) {
    TouchPoint point = {};
    point.x = tripArchiveTouchX;
    point.y = tripArchiveTouchY;
    pollRefuelPromptTouch(point, true, now);
  } else if (resume == TripArchiveResume::Current) {
    selectedTrip = tripArchiveIntent.tripIndex;
    startCurrentTripReset(now);
  }
}

static void toggleAutoFuelCorrection() {
  if (!tripPrefsReady) {
    settingsNotice = SettingsNotice::StorageError;
    pageNeedsRedraw = true;
    return;
  }
  const bool next = !autoFuelCorrectionEnabled;
  if (next) {
    // Enabling scans the old log for context but does not propose its history.
    // The next completed full refill receives an ID above this watermark.
    AutoHistoryMarker updated = autoHistoryMarker;
    updated.activationAfterId = prefs.getUInt("tripArcNext", 0);
    if (!saveAutoHistoryMarker(updated)) {
      settingsNotice = SettingsNotice::StorageError;
      pageNeedsRedraw = true;
      return;
    }
  }
  if (prefs.putBool("fuelAuto", next) != sizeof(bool)) {
    settingsNotice = SettingsNotice::StorageError;
    pageNeedsRedraw = true;
    return;
  }
  autoFuelCorrectionEnabled = next;
  fuelAutoReviewReady = false;
  fuelAutoScanAfterReset = false;
  fuelAutoPromptWhenReady = false;
  fuelAutoScanTargetId = 0;
  fuelAutoScanRunning = false;
  fuelAutoScanWanted = next;
  fuelAutoRetryAtMs = 0;
  settingsNotice = SettingsNotice::Saved;
  pageNeedsRedraw = true;
}

static void beginTyreConfirmation(TyreChange change, uint64_t mask,
                                  uint8_t source = 0, uint8_t destination = 0) {
  tyreConfirmChange = change;
  tyreConfirmMask = mask;
  tyreConfirmSource = source;
  tyreConfirmDestination = destination;
  tyreConfirmReturnPage = currentPage;
  tyreNotice[0] = '\0';
  openPage(Page::TyreConfirm);
}

static bool tyreOdometerReady(uint32_t now) {
  return (cumulativeAnchors.validMask & 1) && distanceSeenThisBoot &&
         !distanceBootCandidate && lastDistanceValidMs &&
         now - lastDistanceValidMs <= CUMULATIVE_FRESH_MS;
}

static void applyConfirmedTyreChange(uint32_t now) {
  if (!tyreDistanceTrusted()) {
    showTyreNotice("DISTANCE DATA UNAVAILABLE - SERVICE");
    return;
  }
  if (!tyreLogReadyForChange()) {
    showTyreNotice(tyreLogWaitMessage());
    return;
  }
  tyre_state::SnapshotView before = {};
  if (!tyre_state::snapshot(before)) {
    showTyreNotice("TYRE STORAGE UNAVAILABLE");
    return;
  }
  tyre_state::Result result = tyre_state::Result::InvalidSelection;
  if (tyreConfirmChange == TyreChange::New) {
    if (!tyreOdometerReady(now)) {
      showTyreNotice("WAIT FOR LIVE ECM ODOMETER");
      return;
    }
    // The virtual high-definition odometer and raw anchor must be committed
    // before NEW stores its baseline in the separate tyre snapshot.
    if (tripDirty || tripExtrasDirty || anchorsDirty) saveTrip();
    if (tripDirty || tripExtrasDirty || anchorsDirty) {
      showTyreNotice("TRIP SAVE FAILED; NEW NOT STARTED");
      return;
    }
    result = tyre_state::newTyres(tyreConfirmMask, tripExtras.longTerm.km,
                                  cumulativeAnchors.distanceRaw);
  } else if (tyreConfirmChange == TyreChange::Move) {
    result = tyre_state::move(tyreConfirmSource, tyreConfirmDestination);
  } else if (tyreConfirmChange == TyreChange::Swap) {
    result = tyre_state::swap(tyreConfirmSource, tyreConfirmDestination);
  } else if (tyreConfirmChange == TyreChange::Delete) {
    result = tyre_state::clear(tyreConfirmMask);
  }
  if (result != tyre_state::Result::Ok) {
    showTyreNotice(tyreResultMessage(result));
    return;
  }
  uint64_t affectedMask = tyreConfirmMask;
  if (tyreConfirmChange == TyreChange::Move ||
      tyreConfirmChange == TyreChange::Swap)
    affectedMask = tyreSlotBit(tyreConfirmSource) |
                   tyreSlotBit(tyreConfirmDestination);
  const storage_log::TyreAction action =
      tyreConfirmChange == TyreChange::New ? storage_log::TyreAction::New :
      tyreConfirmChange == TyreChange::Move ? storage_log::TyreAction::Move :
      tyreConfirmChange == TyreChange::Swap ? storage_log::TyreAction::Swap :
      storage_log::TyreAction::Delete;
  tyre_state::SnapshotView after = {};
  const bool logStaged = tyre_state::snapshot(after) &&
      (after.sequence == before.sequence ||
       stageTyreLog(action, affectedMask, tyreConfirmSource,
                    tyreConfirmDestination));
  const char *completed = tyreConfirmChange == TyreChange::New ?
      "NEW TYRE COUNTER STARTED" : tyreConfirmChange == TyreChange::Move ?
      "TYRE DATA MOVED" : tyreConfirmChange == TyreChange::Swap ?
      "TYRE DATA SWAPPED" : "TYRE DATA DELETED";
  const Page returnPage = tyreConfirmReturnPage;
  tyreSelectionMask = 0;
  tyrePickMode = TyrePickMode::None;
  tyreConfirmChange = TyreChange::None;
  openPage(returnPage);
  showTyreNotice(logStaged ? completed : "SAVED; LOG RECOVERY PENDING");
}

static void handleTyreToolbar(uint8_t action) {
  if (action == 0) {
    tyreNotice[0] = '\0';
    if (tyrePickMode != TyrePickMode::None) {
      tyreSelectionMask = 0;
      tyrePickMode = TyrePickMode::None;
    } else {
      tyrePickMode = TyrePickMode::Selecting;
      if (currentPage == Page::TyreDetail)
        tyreSelectionMask |= tyreSlotBit(selectedTyre);
    }
    pageNeedsRedraw = true;
    ignoreTouchUntilRelease = true;
    return;
  }
  if (tyrePickMode == TyrePickMode::MoveDestination ||
      tyrePickMode == TyrePickMode::SwapDestination) {
    showTyreNotice("TAP A DESTINATION OR SELECT TO CANCEL");
    return;
  }
  if (!tyre_state::ready()) {
    showTyreNotice("TYRE STORAGE UNAVAILABLE");
    return;
  }
  if (!tyreDistanceTrusted()) {
    showTyreNotice("DISTANCE DATA UNAVAILABLE - SERVICE");
    return;
  }
  const uint8_t count = tyreSelectedCount();
  if (!count) {
    showTyreNotice("TAP SELECT, THEN CHOOSE TYRES");
    return;
  }
  if (action == 1) {
    if (!tyreOdometerReady(millis())) {
      showTyreNotice("WAIT FOR LIVE ECM ODOMETER");
      return;
    }
    beginTyreConfirmation(TyreChange::New, tyreSelectionMask);
    return;
  }
  if (action == 4) {
    bool hasData = false;
    for (uint8_t slot = 1; slot <= TYRE_COUNT; ++slot)
      if ((tyreSelectionMask & tyreSlotBit(slot)) && tyre_state::active(slot))
        hasData = true;
    if (!hasData) showTyreNotice("SELECTED POSITIONS HAVE NO DATA");
    else beginTyreConfirmation(TyreChange::Delete, tyreSelectionMask);
    return;
  }
  if (count != 1) {
    showTyreNotice("MOVE OR SWAP NEEDS ONE SELECTED TYRE");
    return;
  }
  const uint8_t source = tyreFirstSelected();
  if (!tyre_state::active(source)) {
    showTyreNotice("SELECTED POSITION HAS NO TYRE DATA");
    return;
  }
  tyrePickMode = action == 2 ? TyrePickMode::MoveDestination :
                               TyrePickMode::SwapDestination;
  tyreNotice[0] = '\0';
  if (currentPage == Page::TyreManagement) {
    pageNeedsRedraw = true;
    ignoreTouchUntilRelease = true;
  } else openPage(Page::TyreManagement);
}

static void handleTyrePositionTap(uint8_t slot) {
  if (tyrePickMode == TyrePickMode::Selecting) {
    tyreSelectionMask ^= tyreSlotBit(slot);
    tyreNotice[0] = '\0';
    pageNeedsRedraw = true;
    ignoreTouchUntilRelease = true;
    return;
  }
  if (tyrePickMode == TyrePickMode::MoveDestination ||
      tyrePickMode == TyrePickMode::SwapDestination) {
    const uint8_t source = tyreFirstSelected();
    if (slot == source) {
      showTyreNotice("CHOOSE A DIFFERENT POSITION");
      return;
    }
    const bool occupied = tyre_state::active(slot);
    if (tyrePickMode == TyrePickMode::MoveDestination && occupied) {
      showTyreNotice("DESTINATION HAS DATA; USE SWAP");
      return;
    }
    if (tyrePickMode == TyrePickMode::SwapDestination && !occupied) {
      showTyreNotice("DESTINATION HAS NO DATA; USE MOVE");
      return;
    }
    beginTyreConfirmation(tyrePickMode == TyrePickMode::MoveDestination ?
        TyreChange::Move : TyreChange::Swap, tyreSelectionMask, source, slot);
    return;
  }
  selectedTyre = slot;
  tyreDetailReturnPage = currentPage;
  openPage(Page::TyreDetail);
}

static void handleTyreAxleTap(uint8_t axle) {
  if (tyrePickMode != TyrePickMode::Selecting) return;
  uint64_t axleMask = 0;
  for (uint8_t row = 0; row < 4; ++row) {
    const uint8_t slot = tyreNumber(axle, row);
    if (slot) axleMask |= tyreSlotBit(slot);
  }
  if ((tyreSelectionMask & axleMask) == axleMask)
    tyreSelectionMask &= ~axleMask;
  else
    tyreSelectionMask |= axleMask;
  tyreNotice[0] = '\0';
  pageNeedsRedraw = true;
  ignoreTouchUntilRelease = true;
}

static void pollTouch(uint32_t now) {
  if (!touch || now - lastTouchPollMs < 40) return;
  lastTouchPollMs = now;
  TouchPoint point;
  bool touched = touch->readPoints(&point, 1, 0) > 0;
  if (touched) {
    point.x = min(W - 1, static_cast<int>(point.x) * W / LCD_W);
    point.y = min(H - 1, static_cast<int>(point.y) * H / LCD_H);
  }
  if (touched) lastAnyTouchMs = now;
  if (backlightOff) {
    if (!touched && now - lastAnyTouchMs > 250) wakeArmed = true;
    if (touched && wakeArmed && backlight) {
      // If already locked, paint the PIN screen while the panel is dark so
      // wake never flashes a page behind it.
      if (pinUiState != PinUiState::Unlocked) {
        pageNeedsRedraw = true;
        drawLive();
        if (pageNeedsRedraw) return;
      }
      if (!backlight->on()) return;
      backlightOff = false;
      wakeArmed = false;
      ignoreTouchUntilRelease = true;
      pinKeyHeld = false;
      resetHoldMs = 0;
      resetLatched = false;
      tripLocationKeyHeld = false;
      Serial.println("Backlight on by touch");
    }
    return;
  }
  // Consume wake and navigation presses until the finger is fully released.
  if (ignoreTouchUntilRelease) {
    if (!touched && now - lastAnyTouchMs > 250) ignoreTouchUntilRelease = false;
    return;
  }
  if (pinUiState == PinUiState::Unlocked && touched && tyreToolbarPage() &&
      tyrePickMode == TyrePickMode::None &&
      inside(point, TYRE_PERCENT_X, TYRE_PERCENT_Y,
             TYRE_PERCENT_W, TYRE_PERCENT_H)) {
    tyreShowPercent = !tyreShowPercent;
    Preferences viewPrefs;
    if (viewPrefs.begin("tyreview", false)) {
      viewPrefs.putBool("show_pct", tyreShowPercent);
      viewPrefs.end();
    }
    pageNeedsRedraw = true;
    ignoreTouchUntilRelease = true;
    return;
  }
  if (pinUiState == PinUiState::Unlocked && touched && tyreToolbarPage() &&
      inside(point, TYRE_SELECT_X, TYRE_ACTION_Y,
             TYRE_SELECT_W, TYRE_ACTION_H)) {
    handleTyreToolbar(0);
    return;
  }
  bool dimHit = touched && !tyreToolbarPage() &&
      inside(point, SLEEP_BUTTON_X, SLEEP_BUTTON_Y,
             SLEEP_BUTTON_W, SLEEP_BUTTON_H);
  if (dimHit && backlight) {
    if (currentPage == Page::TyreSyncPair) tyrePairCode = 0;
    clearPinInput();
    pinNotice = PinNotice::None;
    pinKeyHeld = false;
    pageNeedsRedraw = true;
    if (!backlight->off()) {
      drawLive();
      return;
    }
    backlightOff = true;
    wakeArmed = false;
    resetHoldMs = 0;
    resetLatched = false;
    tripLocationKeyHeld = false;
    drawLive();
    Serial.println("Backlight off by DIM");
    return;
  }
  if (pinUiState != PinUiState::Unlocked) {
    pollPinTouch(point, touched, now);
    return;
  }
  // Keep the reset context stable until the SD worker confirms its write.
  // The global DIM action above remains available.
  if (tripArchiveFlow == TripArchiveFlow::Pending) return;
  if (touched && currentPage != Page::Home &&
      !(tyreToolbarPage() && tyrePickMode != TyrePickMode::None) &&
      inside(point, 490, 15, 118, 70)) {
    if (currentPage == Page::Update && ota::installing()) return;
    if (currentPage == Page::RefuelPrompt &&
        (refuelProgress != RefuelProgress::None ||
         refuelArchiveIntentActive())) return;
    if (currentPage == Page::DiagnosticsConfirm) {
      if (clearJob.phase == ClearPhase::Confirm) openPage(Page::DiagnosticsClear);
      else if (clearJob.phase != ClearPhase::ReadyToSend &&
               clearJob.phase != ClearPhase::WaitingAck) openPage(Page::Diagnostics);
    } else if (currentPage == Page::TripLocationKeyboard) openPage(Page::TripDetail);
    else if (currentPage == Page::LogFiles) openPage(Page::Storage);
    else if (currentPage == Page::MaintenanceDetail) openPage(Page::Maintenance);
    else if (currentPage == Page::TripDetail) openPage(Page::TripEconomy);
    else if (currentPage == Page::NumberEntry) openPage(numberReturnPage);
    else if (currentPage == Page::RefuelPrompt) openPage(Page::TripDetail);
    else if (currentPage == Page::DefRefill) openPage(Page::Aftertreatment);
    else if (currentPage == Page::DefReview) openPage(Page::DefCorrection);
    else if (currentPage == Page::TripResetChoice) openPage(Page::TripDetail);
    else if (currentPage == Page::FuelCorrection ||
             currentPage == Page::DefCorrection ||
             currentPage == Page::TyreSettings ||
             currentPage == Page::ScreenLock) openPage(Page::Settings);
    else if (currentPage == Page::TyreConfirm) {
      tyreConfirmChange = TyreChange::None;
      tyreNotice[0] = '\0';
      if (tyrePickMode == TyrePickMode::MoveDestination ||
          tyrePickMode == TyrePickMode::SwapDestination)
        tyrePickMode = TyrePickMode::Selecting;
      openPage(tyreConfirmReturnPage);
    }
    else if (currentPage == Page::TyreDetail) openPage(tyreDetailReturnPage);
    else if (currentPage == Page::UdaDetail) openPage(udaDetailReturnPage);
    else if (currentPage == Page::UdaTools) openPage(Page::Aftertreatment);
    else if (currentPage == Page::UdaDoserSampling) openPage(Page::UdaTools);
    else if (currentPage == Page::TyreUnit) openPage(Page::TyreManagement);
    else if (currentPage == Page::DiagnosticsClear ||
               currentPage == Page::DiagnosticsHistoryDetail) openPage(Page::Diagnostics);
    else if (currentPage == Page::Connections) openPage(Page::Home);
    else if (currentPage == Page::Update) openPage(Page::Connections);
    else if (currentPage == Page::TyreSyncPair) openPage(Page::Connections);
    else if (currentPage == Page::WifiScan) {
      ota::resumeSavedWifi();
      openPage(Page::Connections);
    } else if (currentPage == Page::WifiKeyboard) {
      openPage(Page::WifiScan);
    } else openPage(currentPage == Page::EnginePicker ? Page::Engine : Page::Home);
    return;
  }
  if (currentPage == Page::TyreConfirm) {
    if (touched && inside(point, 40, 315, 720, 55)) {
      if (!tyreConfirmHoldMs) {
        tyreConfirmHoldMs = now;
        pageNeedsRedraw = true;
      }
      if (now - tyreConfirmHoldMs >= 1500) {
        tyreConfirmHoldMs = 0;
        applyConfirmedTyreChange(now);
      }
    } else if (tyreConfirmHoldMs) {
      tyreConfirmHoldMs = 0;
      pageNeedsRedraw = true;
    }
    return;
  }
  if (currentPage == Page::Home) {
    if (!touched) return;
    if (inside(point, HOME_PREV_X, HOME_NAV_Y, HOME_NAV_W, HOME_NAV_H) && homePage > 0) {
      --homePage;
      pageNeedsRedraw = true;
      ignoreTouchUntilRelease = true;
      Serial.printf("Home page %u of 3\n", static_cast<unsigned>(homePage + 1));
    } else if (inside(point, HOME_NEXT_X, HOME_NAV_Y, HOME_NAV_W,
                      HOME_NAV_H) && homePage < 2) {
      ++homePage;
      pageNeedsRedraw = true;
      ignoreTouchUntilRelease = true;
      Serial.printf("Home page %u of 3\n", static_cast<unsigned>(homePage + 1));
    } else if (homePage == 0) {
      if (inside(point, HOME_TILE_X[0], HOME_TILE_Y[0], HOME_TILE_W, HOME_TILE_H))
        openPage(Page::TripEconomy);
      else if (inside(point, HOME_TILE_X[1], HOME_TILE_Y[0], HOME_TILE_W, HOME_TILE_H))
        openPage(Page::Engine);
      else if (inside(point, HOME_TILE_X[0], HOME_TILE_Y[1], HOME_TILE_W, HOME_TILE_H))
        openPage(Page::Aftertreatment);
      else if (inside(point, HOME_TILE_X[1], HOME_TILE_Y[1], HOME_TILE_W, HOME_TILE_H))
        openPage(Page::Diagnostics);
    } else if (homePage == 1) {
      if (inside(point, HOME_TILE_X[0], HOME_TILE_Y[0], HOME_TILE_W, HOME_TILE_H))
        openPage(Page::Connections);
      else if (inside(point, HOME_TILE_X[1], HOME_TILE_Y[0], HOME_TILE_W, HOME_TILE_H))
        openPage(Page::TyreManagement);
      else if (inside(point, HOME_TILE_X[0], HOME_TILE_Y[1], HOME_TILE_W, HOME_TILE_H))
        openPage(Page::Storage);
      else if (inside(point, HOME_TILE_X[1], HOME_TILE_Y[1], HOME_TILE_W, HOME_TILE_H))
        openPage(Page::Settings);
    } else if (inside(point, HOME_TILE_X[0], HOME_TILE_Y[0], HOME_TILE_W, HOME_TILE_H)) {
      openPage(Page::Maintenance);
    }
    return;
  }
  if (currentPage == Page::Maintenance) {
    if (!touched || !maintenance_state::ready()) return;
    for (uint8_t item = 0; item < maintenance_state::kItems; ++item) {
      if (!inside(point, 20, 103 + item * 56, 760, 51)) continue;
      selectedMaintenanceItem = item;
      maintenanceNotice[0] = '\0';
      maintenanceSaveOk = false;
      openPage(Page::MaintenanceDetail);
      return;
    }
    return;
  }
  if (currentPage == Page::MaintenanceDetail) {
    if (!touched || !maintenance_state::ready()) return;
    for (uint8_t field = 0; field < 3; ++field) {
      if (!inside(point, 20, 106 + field * 83, 760, 75)) continue;
      maintenanceNotice[0] = '\0';
      maintenanceSaveOk = false;
      openNumberEntry(field == 0 ? NumberTarget::MaintenanceDate :
                      field == 1 ? NumberTarget::MaintenanceLastOdo :
                                   NumberTarget::MaintenanceDueOdo);
      return;
    }
    return;
  }
  if (currentPage == Page::Connections) {
    if (updatePagePending) return;
    if (!touched) return;
    if (inside(point, HOME_TILE_X[0], HOME_TILE_Y[0], HOME_TILE_W, HOME_TILE_H))
      openPage(Page::Update);
    else if (inside(point, HOME_TILE_X[1], HOME_TILE_Y[0], HOME_TILE_W, HOME_TILE_H) &&
             !ota::busy()) {
      wifiScanPage = 0;
      wifiInputError[0] = '\0';
      if (ota::startWifiScan()) openPage(Page::WifiScan);
    }
    else if (inside(point, 20, 365, 760, 84)) {
      openPage(Page::TyreSyncPair);
      tyrePairCode = 100000U + (esp_random() % 900000U);
      tyrePairExpiresMs = now + 120000U;
      tyrePairAttempts = 0;
      tyrePairNotice[0] = '\0';
    }
    return;
  }
  if (currentPage == Page::TyreSyncPair) {
    if (touched && inside(point, 220, 352, 360, 62)) {
      tyrePairCode = 100000U + (esp_random() % 900000U);
      tyrePairExpiresMs = now + 120000U;
      tyrePairAttempts = 0;
      tyrePairNotice[0] = '\0';
      pageNeedsRedraw = true;
      ignoreTouchUntilRelease = true;
    }
    return;
  }
  if (currentPage == Page::Settings) {
    if (!touched) return;
    if (inside(point, HOME_TILE_X[0], HOME_TILE_Y[0], HOME_TILE_W, HOME_TILE_H))
      openPage(Page::FuelCorrection);
    else if (inside(point, HOME_TILE_X[1], HOME_TILE_Y[0], HOME_TILE_W, HOME_TILE_H))
      openPage(Page::TyreSettings);
    else if (inside(point, HOME_TILE_X[0], HOME_TILE_Y[1], HOME_TILE_W, HOME_TILE_H))
      openPage(Page::ScreenLock);
    else if (inside(point, HOME_TILE_X[1], HOME_TILE_Y[1], HOME_TILE_W, HOME_TILE_H))
      openPage(Page::DefCorrection);
    return;
  }
  if (currentPage == Page::ScreenLock) {
    pollScreenLockTouch(point, touched, now);
    return;
  }
  if (currentPage == Page::TyreSettings) {
    if (!touched) return;
    for (uint8_t group = 0; group < tyre_state::kGroups; ++group) {
      const int y = TYRE_LIFE_ROW_Y + group * TYRE_LIFE_ROW_STEP;
      if (inside(point, 30, y, 740, 47)) {
        openNumberEntry(NumberTarget::TyreLife, group);
        return;
      }
    }
    return;
  }
  if (currentPage == Page::FuelCorrection) {
    if (!touched) return;
    if (inside(point, 42, 223, 340, 65))
      openNumberEntry(NumberTarget::FuelFactor);
    else if (inside(point, 410, 223, 348, 65)) {
      toggleAutoFuelCorrection();
      ignoreTouchUntilRelease = true;
    } else if (fuelAutoReviewReady && inside(point, 42, 302, 716, 70)) {
      fuelAutoReviewReturnPage = Page::FuelCorrection;
      refuelProgress = RefuelProgress::FactorReview;
      openPage(Page::RefuelPrompt);
    }
    return;
  }
  if (currentPage == Page::DefCorrection) {
    if (!touched) return;
    if (inside(point, 42, 223, 340, 65))
      openNumberEntry(NumberTarget::DefFactor);
    else if (inside(point, 410, 223, 348, 65)) {
      if (!tripPrefsReady) {
        snprintf(defNotice, sizeof(defNotice), "DEF SETTINGS UNAVAILABLE");
      } else {
        const bool next = !autoDefCorrectionEnabled;
        const uint32_t activation = prefs.getUInt("defNext", 0);
        if (next && prefs.putUInt("defActivate", activation) != sizeof(uint32_t))
          snprintf(defNotice, sizeof(defNotice), "DEF AUTO SAVE FAILED");
        else if (prefs.putBool("defAuto", next) != sizeof(bool))
          snprintf(defNotice, sizeof(defNotice), "DEF AUTO SAVE FAILED");
        else {
          autoDefCorrectionEnabled = next;
          if (next) defAutoActivationId = activation;
          defHistoryScanWanted = next;
          defHistoryScanRunning = false;
          defAutoReviewReady = false;
          snprintf(defNotice, sizeof(defNotice),
                   next ? "AUTO DEF CORRECTION ON" : "AUTO DEF CORRECTION OFF");
        }
      }
      pageNeedsRedraw = true;
      ignoreTouchUntilRelease = true;
    } else if (defAutoReviewReady && inside(point, 42, 302, 716, 70))
      openPage(Page::DefReview);
    return;
  }
  if (currentPage == Page::DefReview || currentPage == Page::DefRefill) {
    if (!touched) return;
    const bool reviewing = defAutoReviewReady &&
        (currentPage == Page::DefReview ||
         (defRefillCompleted && defReviewOnRefill));
    if (reviewing) {
      if (inside(point, 42, 264, 340, 55)) {
        if (finishDefReview(true) && currentPage == Page::DefReview)
          openPage(Page::DefCorrection);
      } else if (inside(point, 410, 264, 348, 55)) {
        if (finishDefReview(false) && currentPage == Page::DefReview)
          openPage(Page::DefCorrection);
      }
      return;
    }
    if (currentPage == Page::DefReview) return;
    if (defRefillCompleted) {
      if (inside(point, 42, 264, 716, 55)) openPage(Page::Aftertreatment);
      return;
    }
    if (defIntent.version == 1) return;
    if (inside(point, 42, 264, 340, 55)) {
      openNumberEntry(NumberTarget::DefPumpLitres);
      return;
    }
    if (inside(point, 410, 264, 348, 55) &&
        (defPumpReady || defRefillAction == storage_log::DefAction::FullRefill)) {
      stageDefEvent(defRefillAction, defPumpReady, defPumpLitres);
      pageNeedsRedraw = true;
      ignoreTouchUntilRelease = true;
    }
    return;
  }
  if (currentPage == Page::NumberEntry) {
    pollNumberTouch(point, touched, now);
    return;
  }
  if (currentPage == Page::RefuelPrompt) {
    pollRefuelPromptTouch(point, touched, now);
    return;
  }
  if (currentPage == Page::TripResetChoice) {
    pollTripResetChoiceTouch(point, touched, now);
    return;
  }
  if (currentPage == Page::Storage) {
    if (touched && inside(point, 40, 275, 160, 54)) {
      openPage(Page::LogFiles);
      return;
    }
    if (touched && inside(point, STORAGE_RECHECK_X, STORAGE_RECHECK_Y,
                          STORAGE_RECHECK_W, STORAGE_RECHECK_H)) {
      scheduleSdMount();
      pageNeedsRedraw = true;
      ignoreTouchUntilRelease = true;
    }
    return;
  }
  if (currentPage == Page::LogFiles) {
    return;
  }
  if (touched && tyreToolbarPage() && tyrePickMode != TyrePickMode::None) {
    for (uint8_t action = 1; action < 5; ++action) {
      const int x = TYRE_ACTION_X +
                    (action - 1) * (TYRE_ACTION_W + TYRE_ACTION_GAP);
      if (!inside(point, x, TYRE_ACTION_Y, TYRE_ACTION_W, TYRE_ACTION_H))
        continue;
      handleTyreToolbar(action);
      return;
    }
  }
  if (currentPage == Page::TyreManagement) {
    if (!touched) return;
    if (inside(point, 20, TYRE_PAGE_NAV_Y, 140, TYRE_PAGE_NAV_H)) {
      if (tyreOverviewPage != 0) {
        tyreOverviewPage = 0;
        pageNeedsRedraw = true;
        ignoreTouchUntilRelease = true;
      }
      return;
    }
    if (inside(point, 640, TYRE_PAGE_NAV_Y, 140, TYRE_PAGE_NAV_H)) {
      if (tyreOverviewPage != 1) {
        tyreOverviewPage = 1;
        pageNeedsRedraw = true;
        ignoreTouchUntilRelease = true;
      }
      return;
    }
    // The invisible hit area around each rounded rectangle is larger than the
    // drawn tyre and never overlaps another tyre or the shared header/footer.
    for (uint8_t axle = 0; axle < TYRE_AXLES; ++axle) {
      if (!tyreOverviewVisible(axle)) continue;
      for (uint8_t row = 0; row < 4; ++row) {
        const uint8_t number = tyreNumber(axle, row);
        if (!number) continue;
        const int center = tyreOverviewCenter(axle);
        const int hitX = axle == 0 ? center - TYRE_HIT_W / 2 :
                         axle == 1 ? center - TYRE_W / 2 :
                         center - TYRE_HIT_W / 2;
        const int hitW = axle == 0 ? TYRE_HIT_W :
                         axle == 1 ? TYRE_HIT_W - (TYRE_HIT_W - TYRE_W) / 2 :
                         TYRE_HIT_W;
        const int hitY = axle == 0 ? tyreOverviewCardY(axle, row) - 2 :
                         TYRE_ROW_Y[row] - 2;
        const int hitH = axle == 0 ? TYRE_STEER_H + 4 : TYRE_HIT_H;
        if (inside(point, hitX, hitY, hitW, hitH)) {
          handleTyrePositionTap(number);
          return;
        }
      }
    }
    // In SELECT mode, the visible axle between the tyres is a group target.
    // Individual tyre hitboxes above retain priority at the ends of the beam.
    if (tyrePickMode == TyrePickMode::Selecting) {
      for (uint8_t axle = 0; axle < TYRE_AXLES; ++axle) {
        if (!tyreOverviewVisible(axle)) continue;
        const int top = tyreOverviewCardY(axle, 0) +
                        (axle == 0 ? TYRE_STEER_H : TYRE_H);
        const int bottom = tyreOverviewCardY(axle, 3);
        if (inside(point, tyreOverviewCenter(axle) - 14,
                   top, 28, bottom - top)) {
          handleTyreAxleTap(axle);
          return;
        }
      }
    }
    // Invisible unit targets cover the space between end axle columns;
    // tyre hitboxes are checked first at their shared edges.
    for (uint8_t unit = 0; unit < 4; ++unit) {
      if (!tyreOverviewVisible(TYRE_UNIT_FIRST_AXLE[unit])) continue;
      const int firstCenter = tyreOverviewCenter(TYRE_UNIT_FIRST_AXLE[unit]);
      const int lastCenter = tyreOverviewCenter(TYRE_UNIT_LAST_AXLE[unit]);
      const int targetX = unit == 0 ? 25 + TYRE_OVERVIEW_PRIME_SHIFT :
                          firstCenter + 6;
      const int targetY = unit == 0 ? 184 : TYRE_ROW_Y[1] + TYRE_H;
      const int targetW = unit == 0 ? lastCenter + TYRE_W / 2 - targetX :
                          lastCenter - firstCenter - 12;
      const int targetH = unit == 0 ? STEER_AXLE_OVERVIEW_H :
                          TYRE_ROW_Y[2] - (TYRE_ROW_Y[1] + TYRE_H);
      if (inside(point, targetX, targetY, targetW, targetH)) {
        selectedTyreUnit = unit;
        openPage(Page::TyreUnit);
        return;
      }
    }
    return;
  }
  if (currentPage == Page::TyreUnit) {
    if (!touched) return;
    const uint8_t first = TYRE_UNIT_FIRST_AXLE[selectedTyreUnit];
    const uint8_t last = TYRE_UNIT_LAST_AXLE[selectedTyreUnit];
    const uint8_t count = last - first + 1;
    for (uint8_t column = 0; column < count; ++column) {
      const uint8_t axle = first + column;
      const int center = tyreUnitColumnX(column, count);
      for (uint8_t row = 0; row < 4; ++row) {
        const uint8_t number = tyreNumber(axle, row);
        if (!number) continue;
        const int width = axle == 0 ? TYRE_UNIT_STEER_W : TYRE_UNIT_W;
        const int height = axle == 0 ? TYRE_UNIT_STEER_H : TYRE_UNIT_H;
        if (inside(point, center - width / 2 - 4,
                   tyreUnitCardY(axle, row) - 1,
                   width + 8, height + 2)) {
          handleTyrePositionTap(number);
          return;
        }
      }
    }
    if (tyrePickMode == TyrePickMode::Selecting) {
      for (uint8_t column = 0; column < count; ++column) {
        const uint8_t axle = first + column;
        const int center = tyreUnitColumnX(column, count);
        const int top = tyreUnitCardY(axle, 0) +
                        (axle == 0 ? TYRE_UNIT_STEER_H : TYRE_UNIT_H);
        const int bottom = tyreUnitCardY(axle, 3);
        if (inside(point, center - 14, top, 28, bottom - top)) {
          handleTyreAxleTap(axle);
          return;
        }
      }
    }
    return;
  }
  if (currentPage == Page::TyreDetail) return;
  if (currentPage == Page::TripEconomy) {
    if (!touched) return;
    for (uint8_t i = 0; i < 4; ++i) {
      const int x = i % 2 ? 410 : 20;
      const int y = i < 2 ? 101 : 237;
      if (inside(point, x, y, 370, 132)) {
        selectedTrip = i;
        openPage(Page::TripDetail);
        return;
      }
    }
    return;
  }
  if (currentPage == Page::TripDetail) {
    if (selectedTrip == 3) {
      // Lifespan is the ECM's non-resettable lifetime odometer and fuel used.
      resetHoldMs = 0;
      resetLatched = false;
      return;
    }
    if (selectedTrip == 0 && touched && inside(point, 20, 325, 170, 54)) {
      if (topUpIntent.version) {
        if (topUpFlow == TripArchiveFlow::Error) submitTopUpIntent();
      } else if (tripArchiveIntent.version) {
        snprintf(topUpFeedback, sizeof(topUpFeedback),
                 "FINISH PENDING TRIP RESET");
      } else openNumberEntry(NumberTarget::TopUpLitres);
      pageNeedsRedraw = true;
      ignoreTouchUntilRelease = true;
      return;
    }
    const int routeY = selectedTrip == 0 ? 222 : 270;
    const int routeH = selectedTrip == 0 ? 95 : 47;
    const bool nameHit = touched && selectedTrip != 0 &&
        inside(point, 20, 222, 760, 42);
    const bool routeHit = touched && selectedTrip < 3 &&
        (inside(point, 20, routeY, 370, routeH) ||
         inside(point, 410, routeY, 370, routeH));
    if ((nameHit || routeHit) && tripArchiveIntent.version &&
        tripArchiveIntent.tripIndex == selectedTrip) {
      if (!tripArchiveResetApplied(tripArchiveIntent) ||
          !completeCommittedTripReset()) {
        tripArchiveMessage("FINISH PENDING TRIP RESET FIRST");
        return;
      }
    }
    if (nameHit) {
      tripNameEditing = true;
      snprintf(tripLocationDraft, sizeof(tripLocationDraft), "%s",
               tripDisplayName(selectedTrip));
      tripLocationKeyboardMode = 0;
      tripLocationCaps = false;
      tripLocationTooLong = false;
      openPage(Page::TripLocationKeyboard);
      return;
    }
    if (routeHit) {
      tripNameEditing = false;
      tripLocationFrom = inside(point, 20, routeY, 370, routeH);
      const char *saved = tripLocation(selectedTrip, tripLocationFrom);
      snprintf(tripLocationDraft, sizeof(tripLocationDraft), "%s", saved);
      tripLocationKeyboardMode = 0;
      tripLocationCaps = false;
      tripLocationTooLong = false;
      openPage(Page::TripLocationKeyboard);
      return;
    }
    const bool resetHit = touched && inside(point,
        selectedTrip == 0 ? 202 : 20, 325,
        selectedTrip == 0 ? 578 : 760, 54);
    if (resetHit) {
      if (selectedTrip == 0 && topUpIntent.version) {
        snprintf(refuelFeedback, sizeof(refuelFeedback),
                 "FINISH TOP UP SAVE FIRST");
        resetLatched = true;
        resetFeedbackMs = now;
        pageNeedsRedraw = true;
        return;
      }
      if (!resetHoldMs) resetHoldMs = now;
      if (!resetLatched && now - resetHoldMs >= 1500) {
        if (selectedTrip == 0 &&
            refuelProgress == RefuelProgress::ResetSave) {
          startCurrentTripReset(now);
          return;
        }
        tripResetStage = TripResetStage::Choose;
        tripResetNotice[0] = '\0';
        if (tripArchiveIntent.version &&
            tripArchiveIntent.tripIndex == selectedTrip &&
            tripArchiveIntent.mode ==
                static_cast<uint8_t>(TripArchiveMode::Historical)) {
          tripResetStartRaw = tripArchiveIntent.cutOdometerRaw;
          tripResetFuelRaw = tripArchiveIntent.cutFuelRaw;
          tripResetStage = TripResetStage::Ready;
          snprintf(tripResetNotice, sizeof(tripResetNotice),
                   "PREVIOUS SAVE PENDING - HOLD TO RETRY");
        }
        tripResetChanged = false;
        tripResetNeedsFinalSave = false;
        openPage(Page::TripResetChoice);
      }
    } else {
      resetHoldMs = 0;
      resetLatched = false;
    }
    return;
  }
  if (currentPage == Page::TripLocationKeyboard) {
    if (!touched) {
      tripLocationKeyHeld = false;
      return;
    }
    if (tripLocationKeyHeld) return;
    tripLocationKeyHeld = true;
    flashKeyboardKey(point, KeyFlashKind::Trip, tripLocationKeyboardMode, now);
    if (inside(point, 42, 338, 125, 38)) tripLocationKeyboardMode = 0;
    else if (inside(point, 174, 338, 125, 38)) tripLocationKeyboardMode = 1;
    else if (inside(point, 306, 338, 125, 38)) tripLocationKeyboardMode = 2;
    else if (inside(point, 438, 338, 144, 38)) appendTripLocationCharacter(' ');
    else if (inside(point, 590, 338, 168, 38)) {
      if (tripNameEditing && selectedTrip > 0 && selectedTrip < 3) {
        snprintf(tripNames.name[selectedTrip], sizeof(tripNames.name[0]), "%s",
                 tripLocationDraft);
        saveTripNames();
      } else if (selectedTrip < 3) {
        char *target = tripLocation(selectedTrip, tripLocationFrom);
        char previous[25];
        memcpy(previous, target, sizeof(previous));
        snprintf(target, 25, "%s", tripLocationDraft);
        if (selectedTrip == 0) {
          if (!saveRefuelLocations()) {
            memcpy(target, previous, sizeof(previous));
            tripLocationTooLong = false;
            return;
          }
        } else {
          tripExtrasDirty = true;
          if (!saveTrip()) {
            memcpy(target, previous, sizeof(previous));
            return;
          }
        }
      }
      openPage(Page::TripDetail);
      return;
    } else if (inside(point, 42, 295, 68, 38)) tripLocationCaps = !tripLocationCaps;
    else if (inside(point, 618, 295, 68, 38)) {
      const size_t length = strlen(tripLocationDraft);
      if (length) tripLocationDraft[length - 1] = '\0';
      tripLocationTooLong = false;
    } else if (inside(point, 690, 295, 68, 38)) {
      tripLocationDraft[0] = '\0';
      tripLocationTooLong = false;
    } else {
      for (uint8_t row = 0; row < 3; ++row) {
        const char *keys = wifiKeyRow(tripLocationKeyboardMode, row);
        const int x0 = row == 0 ? 42 : row == 1 ? 78 : 114;
        for (size_t index = 0; keys[index]; ++index) {
          if (!inside(point, x0 + static_cast<int>(index) * 72,
                      211 + row * 42, 68, 38)) continue;
          char key = keys[index];
          if (tripLocationKeyboardMode == 0 && tripLocationCaps)
            key = static_cast<char>(toupper(static_cast<unsigned char>(key)));
          appendTripLocationCharacter(key);
          break;
        }
      }
    }
    pageNeedsRedraw = true;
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
      else if (ota::saveWifiCredentials(wifiSelectedSsid, "")) openPage(Page::Connections);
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
    flashKeyboardKey(point, KeyFlashKind::Wifi, wifiKeyboardMode, now);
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
          openPage(Page::Connections);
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
    if (inside(point, 40, 318, 350, 50) && state.configured &&
        state.phase != ota::Phase::Connecting && !ota::busy()) {
      ota::check();
      ignoreTouchUntilRelease = true;
      pageNeedsRedraw = true;
      return;
    }
    if (inside(point, 410, 318, 350, 50) &&
        state.phase == ota::Phase::Available) {
      if (!otaInstallHoldMs) otaInstallHoldMs = now;
      if (now - otaInstallHoldMs >= 2000) {
        if (tripDirty || tripExtrasDirty || anchorsDirty) saveTrip();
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
    if (inside(point, 20, ENGINE_PICKER_NAV_Y, ENGINE_PICKER_NAV_W,
               ENGINE_PICKER_NAV_H) && enginePickerPage) {
      --enginePickerPage;
      pageNeedsRedraw = true;
      ignoreTouchUntilRelease = true;
      return;
    }
    if (inside(point, ENGINE_PICKER_NEXT_X, ENGINE_PICKER_NAV_Y,
               ENGINE_PICKER_NAV_W, ENGINE_PICKER_NAV_H) &&
        enginePickerPage + 1 < ENGINE_PICKER_PAGE_COUNT) {
      ++enginePickerPage;
      pageNeedsRedraw = true;
      ignoreTouchUntilRelease = true;
      return;
    }
    for (uint8_t slot = 0; slot < ENGINE_PICKER_PAGE_SIZE; ++slot) {
      const uint8_t param = enginePickerPage * ENGINE_PICKER_PAGE_SIZE + slot + 1;
      if (param > ENGINE_PARAM_COUNT) break;
      const int x = 20 + (slot % 3) * 260;
      const int y = 104 + (slot / 3) * 56;
      if (inside(point, x, y, 240, 52)) {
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
        const uint8_t selected = engineLayout.params[index];
        enginePickerPage = selected ? (selected - 1) / ENGINE_PICKER_PAGE_SIZE : 0;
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
  if (currentPage == Page::UdaTools) {
    if (!touched) return;
    if (inside(point, 20, 103, 370, 132)) {
      // No tool transport or handshake exists yet: never imply a connection.
      if (udaToolNotice != UdaToolNotice::ConnectUnavailable) {
        udaToolNotice = UdaToolNotice::ConnectUnavailable;
        pageNeedsRedraw = true;
      }
    } else if (inside(point, 410, 103, 370, 132)) {
      // An actuator command must not be sent until a real tool is configured.
      if (udaToolNotice != UdaToolNotice::ClickUnavailable) {
        udaToolNotice = UdaToolNotice::ClickUnavailable;
        pageNeedsRedraw = true;
      }
    } else if (inside(point, 20, 243, 370, 132)) {
      if (udaToolConnected) {
        openPage(Page::UdaDoserSampling);
      } else if (udaToolNotice != UdaToolNotice::DoseUnavailable) {
        udaToolNotice = UdaToolNotice::DoseUnavailable;
        pageNeedsRedraw = true;
      }
    } else if (inside(point, 410, 243, 370, 132)) {
      udaDetailReturnPage = Page::UdaTools;
      openPage(Page::UdaDetail);
    }
    return;
  }
  if (currentPage == Page::UdaDoserSampling) return;
  if (currentPage == Page::Aftertreatment) {
    if (!touched) return;
    if (inside(point, 38, 337, 160, 34) ||
        inside(point, 210, 337, 160, 34)) {
      defRefillAction = inside(point, 210, 337, 160, 34) ?
          storage_log::DefAction::TopUp : storage_log::DefAction::FullRefill;
      defPumpReady = false;
      defPumpLitres = 0;
      defRefillCompleted = false;
      defReviewOnRefill = false;
      defNotice[0] = '\0';
      openPage(Page::DefRefill);
    } else if (inside(point, 410, 243, 370, 132)) {
      udaDetailReturnPage = Page::Aftertreatment;
      openPage(Page::UdaDetail);
    } else if (inside(point, 545, 399, 235, 74))
      openPage(Page::UdaTools);
    return;
  }
}

void setup() {
  Serial.begin(115200);
  delay(200);
  bootResetReason = esp_reset_reason();
  Serial.printf("FuelDashboard v%s starting\n", APP_VERSION);
  Serial.printf("Reset reason: %d\n", static_cast<int>(bootResetReason));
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
  if (!static_cast<BusRGB *>(lcd->getBus())->configRGB_BounceBufferSize(LCD_W * 20)) {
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
  // A reset can leave the panel showing its last frame. Hide it until the
  // first lock screen has been fully written.
  if (backlight && !backlight->off()) Serial.println("Boot backlight blank failed");
  // Waveshare EXIO5 selects the onboard CAN transceiver instead of native USB.
  canSelectOk = forceCanSelector();
  if (!canSelectOk) Serial.println("CAN selector write failed");
  pixels = static_cast<uint16_t *>(heap_caps_malloc(W * H * sizeof(uint16_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
  scaledRows = static_cast<uint16_t *>(heap_caps_malloc(LCD_W * SCALE_ROWS * sizeof(uint16_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
  if (!pixels || !scaledRows) {
    Serial.println("PSRAM drawing buffer allocation failed");
    ota::rollbackOnStartupFailure();
    return;
  }
  for (int x = 0; x < LCD_W; ++x) sourceX[x] = x * W / LCD_W;
  loadPinRecord();
  if (!maintenance_state::begin())
    Serial.println("Maintenance records unavailable; stored data preserved");
  tripPrefsReady = prefs.begin("fueltrip", false);
  if (tripPrefsReady) {
    if (prefs.getBytesLength("refuelRoute") == sizeof(refuelLocations)) {
      RefuelLocations saved = {};
      if (prefs.getBytes("refuelRoute", &saved, sizeof(saved)) == sizeof(saved) &&
          saved.version == 1 &&
          memchr(saved.from, '\0', sizeof(saved.from)) &&
          memchr(saved.to, '\0', sizeof(saved.to))) refuelLocations = saved;
    }
    autoFuelCorrectionEnabled = prefs.getBool("fuelAuto", false);
    const size_t markerBytes = prefs.getBytesLength("autoHist");
    if (markerBytes == sizeof(AutoHistoryMarker)) {
      AutoHistoryMarker saved = {};
      if (prefs.getBytes("autoHist", &saved, sizeof(saved)) == sizeof(saved) &&
          saved.version == 1 &&
          saved.check == autoHistoryMarkerCheck(saved))
        autoHistoryMarker = saved;
      else {
        // A damaged acknowledgement must not cause an old factor to be
        // proposed again without the driver explicitly re-enabling Auto.
        autoFuelCorrectionEnabled = false;
        Serial.println("Invalid auto fuel history marker; Auto disabled");
      }
    } else if (markerBytes != 0) {
      autoFuelCorrectionEnabled = false;
      Serial.println("Wrong-size auto fuel history marker; Auto disabled");
    } else if (autoFuelCorrectionEnabled) {
      // Older firmware stored only the Auto switch. Establish the current
      // archive ID as the activation boundary before scanning its history.
      AutoHistoryMarker migrated = autoHistoryMarker;
      migrated.activationAfterId = prefs.getUInt("tripArcNext", 0);
      if (!saveAutoHistoryMarker(migrated)) {
        autoFuelCorrectionEnabled = false;
        Serial.println("Auto fuel history migration failed; Auto disabled");
      }
    }
    fuelAutoScanWanted = autoFuelCorrectionEnabled;
    const uint32_t storedFactor = prefs.getUInt("fuelCorr", DEFAULT_TRIP_FUEL_FACTOR_PPM);
    if (storedFactor >= MIN_TRIP_FUEL_FACTOR_PPM &&
        storedFactor <= MAX_TRIP_FUEL_FACTOR_PPM && storedFactor % 10 == 0)
      tripFuelFactorPpm = storedFactor;
    else Serial.println("Invalid stored trip fuel correction; using default");
    tripFuelFactorDraftPpm = tripFuelFactorPpm;
    const uint32_t storedDefFactor = prefs.getUInt("defCorr", DEFAULT_DEF_FACTOR_PPM);
    if (storedDefFactor >= MIN_DEF_FACTOR_PPM &&
        storedDefFactor <= MAX_DEF_FACTOR_PPM && storedDefFactor % 10 == 0)
      defFactorPpm = storedDefFactor;
    defFactorDraftPpm = defFactorPpm;
    autoDefCorrectionEnabled = prefs.getBool("defAuto", false);
    defAutoActivationId = prefs.getUInt("defActivate", 0);
    defAutoHandledId = prefs.getUInt("defHandled", 0);
    defHistoryScanWanted = autoDefCorrectionEnabled;
    if (prefs.getBytesLength("names") == sizeof(tripNames)) {
      TripNames saved = {};
      if (prefs.getBytes("names", &saved, sizeof(saved)) == sizeof(saved)) {
        bool valid = saved.version == 1;
        for (uint8_t i = 0; i < 3; ++i)
          valid = valid && memchr(saved.name[i], '\0', sizeof(saved.name[i]));
        if (valid) tripNames = saved;
      }
    }
    bool legacyMainValid = false;
    bool legacyExtrasValid = false;
    size_t storedSize = prefs.getBytesLength("state");
    if (storedSize == sizeof(trip)) {
      TripData saved = {};
      prefs.getBytes("state", &saved, sizeof(saved));
      if (validMainTrip(saved)) {
        trip = saved;
        legacyMainValid = true;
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
    if (prefs.getBytesLength("extra") == sizeof(tripExtras)) {
      TripExtras saved = {};
      if (prefs.getBytes("extra", &saved, sizeof(saved)) == sizeof(saved)) {
        if (validTripExtras(saved)) {
          tripExtras = saved;
          legacyExtrasValid = true;
        }
      }
    }
    if (prefs.getBytesLength("cumtrip") == sizeof(CumulativeTripSnapshot)) {
      CumulativeTripSnapshot saved = {};
      if (prefs.getBytes("cumtrip", &saved, sizeof(saved)) == sizeof(saved) &&
          validCumulativeSnapshot(saved)) {
        const bool legacyChangedAfterRollback =
            prefs.getUInt("mirrorSeq", 0) == saved.sequence &&
            ((legacyMainValid && memcmp(&trip, &saved.main, sizeof(trip)) != 0) ||
             (legacyExtrasValid && memcmp(&tripExtras, &saved.extras, sizeof(tripExtras)) != 0));
        cumulativeSaveSequence = saved.sequence;
        if (legacyChangedAfterRollback) {
          // v0.14.0 wrote its legacy records after a rollback. Preserve those
          // counters and establish fresh ECM anchors on the next broadcasts.
          cumulativeAnchors = {};
          tripDirty = true;
          tripExtrasDirty = true;
          anchorsDirty = true;
          Serial.println("Trip legacy rollback changes found; cumulative anchors reset");
        } else {
          trip = saved.main;
          tripExtras = saved.extras;
          cumulativeAnchors = saved.anchors;
          loadedCumulativeSnapshot = true;
          tripDirty = false;
          tripExtrasDirty = false;
          Serial.printf("Cumulative trip snapshot loaded seq=%lu distance=%u fuel=%u\n",
                        static_cast<unsigned long>(saved.sequence),
                        (saved.anchors.validMask & 1) ? 1 : 0,
                        (saved.anchors.validMask & 2) ? 1 : 0);
        }
      }
    }
    if (!loadedCumulativeSnapshot) {
      tripDirty = true;
      tripExtrasDirty = true;
      anchorsDirty = true;
    } else {
      // Keep the archive epoch in bits 3..7; it proves a reset committed in
      // this same composite NVS snapshot before the journal is removed.
      if (prefs.getBytesLength("tripStarts") == sizeof(tripStarts)) {
        TripStartRecord saved = {};
        if (prefs.getBytes("tripStarts", &saved, sizeof(saved)) == sizeof(saved) &&
            validTripStarts(saved)) {
          tripStarts = saved;
        }
      }
    }
    const size_t defIntentBytes = prefs.getBytesLength("defIntent");
    if (defIntentBytes) {
      DefIntent saved = {};
      if (defIntentBytes == sizeof(saved) &&
          prefs.getBytes("defIntent", &saved, sizeof(saved)) == sizeof(saved) &&
          validDefIntent(saved)) {
        defIntent = saved;
        Serial.printf("Pending DEF event %lu recovered\n",
                      static_cast<unsigned long>(saved.record.id));
      } else {
        defIntentInvalid = true;
        Serial.println("Invalid DEF intent; new DEF events disabled");
      }
    }
    if (prefs.getBytesLength("topUpReceipt") == sizeof(TopUpReceipt)) {
      TopUpReceipt saved = {};
      if (prefs.getBytes("topUpReceipt", &saved, sizeof(saved)) == sizeof(saved) &&
          saved.version == 1 && saved.id &&
          saved.check == topUpReceiptCheck(saved)) {
        topUpLastId = saved.id;
        topUpLastLitres = saved.millilitres / 1000.0;
      }
    }
    if (prefs.getBytesLength("topUpIntent") == sizeof(TopUpIntent)) {
      TopUpIntent saved = {};
      if (prefs.getBytes("topUpIntent", &saved, sizeof(saved)) == sizeof(saved) &&
          saved.version == 1 && saved.record.id &&
          saved.record.tripIndex == 3 &&
          (saved.record.flags & (storage_log::TripPumpLitersValid |
                                 storage_log::TripEndOdometerValid |
                                 storage_log::TripEndFuelValid)) ==
              (storage_log::TripPumpLitersValid |
               storage_log::TripEndOdometerValid |
               storage_log::TripEndFuelValid) &&
          isfinite(saved.record.pumpLiters) &&
          saved.record.pumpLiters >= 0.001 &&
          saved.record.pumpLiters <= 10000.0)
        topUpIntent = saved;
      else Serial.println("Invalid saved top-up intent");
    }
    if (prefs.getBytesLength("tripArcIntent") == sizeof(tripArchiveIntent)) {
      TripArchiveIntent saved = {};
      if (prefs.getBytes("tripArcIntent", &saved, sizeof(saved)) == sizeof(saved) &&
          saved.version == 1 && saved.tripIndex < 3 &&
          saved.mode <= static_cast<uint8_t>(TripArchiveMode::Historical) &&
          saved.record.id && saved.record.tripIndex == saved.tripIndex &&
          isfinite(saved.record.distanceKm) &&
          isfinite(saved.record.fuelLiters) &&
          memchr(saved.record.name, '\0', sizeof(saved.record.name)) &&
          memchr(saved.record.from, '\0', sizeof(saved.record.from)) &&
          memchr(saved.record.to, '\0', sizeof(saved.record.to))) {
        tripArchiveIntent = saved;
        if (tripArchiveResetApplied(saved)) {
          if (!completeCommittedTripReset())
            Serial.println("Trip archive cleanup will retry after reboot");
        }
      } else Serial.println("Invalid saved trip archive intent");
    }
  }
  if (!tyre_state::begin())
    Serial.println("Tyre data NVS unavailable or invalid; mutations disabled");
  else Serial.println("Tyre data NVS ready");
  {
    Preferences viewPrefs;
    if (viewPrefs.begin("tyreview", true)) {
      tyreShowPercent = viewPrefs.getBool("show_pct", false);
      viewPrefs.end();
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
  diagnosticServer.on("/diag", HTTP_GET, sendCanDiagnostics);
  diagnosticServer.on("/diag/wheels", HTTP_GET, sendWheelDiagnostics);
  diagnosticServer.on("/diag/totals", HTTP_GET, sendTripTotalsDiagnostics);
  diagnosticServer.on("/diag/raw", HTTP_GET, sendRawCanDiagnostics);
  diagnosticServer.on("/diag/expander", HTTP_GET, sendExpanderDiagnostics);
  diagnosticServer.on("/diag/storage", HTTP_GET, sendStorageDiagnostics);
  diagnosticServer.on("/diag/fuel-auto", HTTP_GET, sendFuelAutoDiagnostics);
  diagnosticServer.on("/diag/log/odometer", HTTP_GET, sendOdometerLogChunk);
  diagnosticServer.on("/diag/log/trip-last", HTTP_GET, sendLatestTripRecord);
  diagnosticServer.on("/diag/log/tyre-last", HTTP_GET, sendLatestTyreRecord);
  diagnosticServer.on("/diag/maintenance", HTTP_GET, sendMaintenanceDiagnostics);
  diagnosticServer.on("/diag/telemetry", HTTP_GET, sendTelemetryDiagnostics);
  diagnosticServer.on("/diag/tyre-sync", HTTP_GET, sendTyreSyncDiagnostics);
  diagnosticServer.on("/diag/tyre-sync/config", HTTP_POST, configureTyreSync);
  diagnosticServer.on("/diag/select-can", HTTP_POST, reassertCanSelector);
  diagnosticServer.on("/diag/reset-can", HTTP_POST, resetCanController);
  // Bind before any SD work when saved Wi-Fi has started its network stack.
  // WebServer::begin() closes a prior listener, so do not rebind on connection.
  if (WiFi.getMode() != WIFI_OFF) {
    diagnosticServer.begin();
    diagnosticServerStarted = true;
    Serial.printf("HTTP bind attempted before SD: internal heap %lu\n",
                  static_cast<unsigned long>(heap_caps_get_free_size(MALLOC_CAP_INTERNAL)));
  }
  canReady = startCan(TWAI_MODE_LISTEN_ONLY);
  canState = canReady ? TWAI_STATE_RUNNING : TWAI_STATE_STOPPED;
  firstCanMs = millis();
  Serial.println(canReady ? "CAN listen-only 250000" : "CAN init failed");
  drawLive();
  bool backlightReady = !pageNeedsRedraw && backlight && backlight->on();
  if (backlightReady && touch && canReady) ota::markBootHealthy();
  else ota::rollbackOnStartupFailure();
  bool interruptedSdMount = false;
  if (!readSdMountPending(interruptedSdMount) || interruptedSdMount) {
    sdMountSafeMode = true;
    Serial.println("SD automatic mount paused after interrupted check");
  }
  if (!tyre_sync::begin())
    Serial.println("Tyre website sync worker could not start");
}

void loop() {
  uint32_t now = millis();
  if (defIntent.phase == 2) pollDefLog(now);
  if (updatePagePending && tyre_sync::updatePagePauseReady())
    openPage(Page::Update);
  ota::service();
  static uint32_t lastTyreSyncStartMs = 0;
  if (now - lastTyreSyncStartMs >= 5000) {
    lastTyreSyncStartMs = now;
    tyre_sync::begin(); // Retry only if a configured worker could not start.
  }
  serviceDiagnosticServer();
  static bool initialSdCheckScheduled = false;
  if (!initialSdCheckScheduled &&
      (diagnosticServerStarted || now >= 15000)) {
    initialSdCheckScheduled = true;
    if (!sdMountSafeMode) scheduleSdMount();
  }
  now = millis(); // A diagnostic POST may have reasserted the selector.
  if (!ota::installing()) serviceCanSelector(now);
  if (!ota::installing()) serviceCan(now);
  if (canReady && !ota::installing()) {
    receiveCan();
    now = millis(); // receiveCan timestamps fresh ECM frames after the loop began.
    // Allow broadcast traffic first. Read-only requests fill any missing
    // cumulative or Engine parameter broadcasts after ECM traffic begins.
    if (!activeRequests && !sourceConflict && ecmSeen && now - lastEcmMs <= 3000 &&
        now - firstCanMs >= 3000 &&
        ((!lastDistanceValidMs || now - lastDistanceValidMs > CUMULATIVE_FRESH_MS) ||
         (!lastFuelCounterValidMs || now - lastFuelCounterValidMs > CUMULATIVE_FRESH_MS) ||
         fuelRateVisible() ||
         (engineParamSelected(EngineParam::VehicleSpeed) &&
          (!lastSpeedMs || now - lastSpeedMs > STALE_MS)) ||
         engineNeedsRequests(now) || diagPending.queued ||
         clearJob.phase == ClearPhase::ReadyToSend)) {
      switchToRequests();
    }
    // Wait for a fresh ECM heartbeat after reconnecting. Transmitting into a
    // disconnected bus accumulates ACK errors and puts TWAI back into bus-off.
    bool ecmOnline = ecmSeen && now - lastEcmMs <= 3000;
    bool fastFuel = fuelRateVisible();
    if (fuelRateVisible() && activeRequests && canState == TWAI_STATE_RUNNING && ecmOnline &&
        now - lastFuelRequestMs >= (fastFuel ? FUEL_VISIBLE_REQUEST_MS : REQUEST_MS)) {
      if (!lastFuelMs || now - lastFuelMs >
          (fastFuel ? FUEL_VISIBLE_REQUEST_AGE_MS : 150)) {
        lastFuelRequestMs = now;
        if (requestPgn(FEF2)) ++fuelRequestCount;
      }
    }
    if ((engineParamSelected(EngineParam::VehicleSpeed) ||
         clearJob.phase == ClearPhase::ReadyToSend) &&
        activeRequests && canState == TWAI_STATE_RUNNING && ecmOnline &&
        now - lastSpeedRequestMs >= SPEED_REQUEST_MS) {
      lastSpeedRequestMs = now;
      if (!lastSpeedMs || now - lastSpeedMs > 300) requestPgn(FEF1);
    }
    if (activeRequests && canState == TWAI_STATE_RUNNING && ecmOnline &&
        now - lastDistanceRequestMs >= CUMULATIVE_REQUEST_MS &&
        (!lastDistanceValidMs || now - lastDistanceValidMs > 3000)) {
      lastDistanceRequestMs = now;
      if (requestPgn(FEC1)) ++distanceRequestCount;
    }
    if (activeRequests && canState == TWAI_STATE_RUNNING && ecmOnline &&
        now - lastFuelCounterRequestMs >= CUMULATIVE_REQUEST_MS &&
        (!lastFuelCounterValidMs || now - lastFuelCounterValidMs > 3000)) {
      lastFuelCounterRequestMs = now;
      if (requestPgn(FD09)) ++fuelCounterRequestCount;
    }
    pollEngineRequests(now);
    serviceDiagTimeouts(now);
    serviceDiagRequest(now);
    serviceDiagSweep(now);
    serviceClearJob(now);
  }
  now = millis();
  pollTouch(now);
  now = millis(); // A touch can queue an SD write after the prior timestamp.
  pollTyreLog(now);
  pollTopUpLog(now);
  pollTripArchive(now);
  pollFuelAutoHistory();
  pollDefLog(now);
  pollDefHistory();
  if (currentPage == Page::TripResetChoice) pollTripResetLookup(now);
  advanceKeyFlash(now);
  serviceStorageClock(now);
  if ((tripDirty || tripExtrasDirty || anchorsDirty) && !ota::installing() &&
      now - lastSaveMs > 60000) saveTrip();
  const bool tripFolder = currentPage == Page::TripEconomy ||
                          currentPage == Page::TripDetail ||
                          currentPage == Page::TripLocationKeyboard;
  const bool tyreMapVisible = currentPage == Page::TyreManagement ||
                              currentPage == Page::TyreUnit ||
                              currentPage == Page::TyreDetail;
  const uint32_t drawIntervalMs = tripFolder ? 1000 :
      fuelRateVisible() ? FUEL_VISIBLE_REQUEST_MS :
      tyreMapVisible ? 150 :
      (currentPage == Page::Engine || currentPage == Page::Aftertreatment ||
       currentPage == Page::UdaDetail ||
       currentPage == Page::Diagnostics) ? 200 : 1000;
  if (currentPage == Page::TripResetChoice &&
      tripResetStage == TripResetStage::Ready && now - lastDrawMs >= 1000)
    pageNeedsRedraw = true;
  if (lcd && pixels &&
      (pageNeedsRedraw || keyFlashDirty || now - lastDrawMs >= drawIntervalMs)) {
    lastDrawMs = now;
    drawLive();
  }
  if (now - lastSerialMs >= 1000) {
    lastSerialMs = now;
    Serial.printf("CAN %s state=%u recoveries=%lu page=%s engine_requests=%lu ECM=%u FEF2_age=%lu FEF1_age=%lu FEF2_rx=%lu FEF2_req=%lu rate=%.2f speed=%.2f trip_km=%.3f trip_L=%.3f DEF_est_L=%.4f trip_kmL=%.2f instant=%.2f ecm_average=%.2f\n",
                  activeRequests ? "request" : "listen",
                  (unsigned)canState, (unsigned long)canRecoveryCount,
                  pageTitle(currentPage),
                  (unsigned long)engineRequestCount,
                  ecmSeen && now - lastEcmMs <= 3000 ? 1 : 0,
                  lastFuelMs ? (unsigned long)(now - lastFuelMs) : 999999UL,
                  lastSpeedMs ? (unsigned long)(now - lastSpeedMs) : 999999UL,
                  (unsigned long)fuelRxCount, (unsigned long)fuelRequestCount,
                  fuelLph, speedKmH, trip.km, trip.liters, trip.defEstimatedLiters,
                  trip.liters > 0.00001 ? trip.km / trip.liters : 0.0,
                  instantKmL, averageKmL);
    Serial.printf("TOTALS FEC1_raw=%lu age=%lu rx=%lu req=%lu add=%lu reject=%lu rebase=%lu FD09_raw=%lu age=%lu rx=%lu req=%lu add=%lu reject=%lu rebase=%lu NVS_seq=%lu\n",
                  static_cast<unsigned long>(cumulativeAnchors.distanceRaw),
                  lastDistanceFrameMs ? static_cast<unsigned long>(now - lastDistanceFrameMs) : 999999UL,
                  static_cast<unsigned long>(distanceRxCount),
                  static_cast<unsigned long>(distanceRequestCount),
                  static_cast<unsigned long>(distanceAcceptedCount),
                  static_cast<unsigned long>(distanceRejectedCount),
                  static_cast<unsigned long>(distanceRebaselineCount),
                  static_cast<unsigned long>(cumulativeAnchors.fuelRaw),
                  lastFuelCounterFrameMs ? static_cast<unsigned long>(now - lastFuelCounterFrameMs) : 999999UL,
                  static_cast<unsigned long>(fuelCounterRxCount),
                  static_cast<unsigned long>(fuelCounterRequestCount),
                  static_cast<unsigned long>(fuelCounterAcceptedCount),
                  static_cast<unsigned long>(fuelCounterRejectedCount),
                  static_cast<unsigned long>(fuelCounterRebaselineCount),
                  static_cast<unsigned long>(cumulativeSaveSequence));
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
    if (currentPage == Page::Aftertreatment || currentPage == Page::UdaDetail) {
      Serial.printf("ATS NOx_SA=%02X NOx_age=%lu NOx_valid=%u NOx_ppm=%.1f DEF_req_age=%lu DEF_req_valid=%u DEF_req_ml_min=%.2f UDA_age=%lu UDA_valid=%u UDA_ml_min=%.2f\n",
                    outletNoxSa,
                    outletNox.lastMs ? (unsigned long)(now - outletNox.lastMs) : 999999UL,
                    outletNox.valid ? 1 : 0, outletNox.value,
                    defRequested.lastMs ? (unsigned long)(now - defRequested.lastMs) : 999999UL,
                    defRequested.valid ? 1 : 0, defRequested.value,
                    defEstimated.lastMs ? (unsigned long)(now - defEstimated.lastMs) : 999999UL,
                    defEstimated.valid ? 1 : 0, defEstimated.value);
      char udaSummary[48], dm1Summary[48];
      formatUdaFaultSummary(now, udaSummary, sizeof(udaSummary));
      formatUdaDm1(now, dm1Summary, sizeof(dm1Summary));
      Serial.printf("UDA FFC3_SA=%02X age=%lu valid=%u mode=%s raw_B5_B8=%02X%02X%02X%02X status=%s DM1=%s\n",
                    UDA_SA,
                    udaStatus.lastMs ? (unsigned long)(now - udaStatus.lastMs) : 999999UL,
                    udaStatusFresh(now) ? 1 : 0,
                    udaStatusFresh(now) ? udaModeLabel(udaMode()) : "UNKNOWN",
                    udaStatus.raw[0], udaStatus.raw[1], udaStatus.raw[2], udaStatus.raw[3],
                    udaSummary, dm1Summary);
    }
  }
  delay(2);
}
