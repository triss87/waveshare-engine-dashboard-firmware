#include <Arduino.h>
#include <esp_display_panel.hpp>
#include <driver/twai.h>
#include <esp_heap_caps.h>
#include <Preferences.h>
#include "font5x7.h"

// Waveshare ESP32-S3-Touch-LCD-7. CAN is connected to the truck's 250 kbps
// engine backbone. This firmware transmits only PGN EA00 requests for FEF2/FEF1.
// It never transmits actuator, calibration, or diagnostic-control commands.
using namespace esp_panel::board;
using namespace esp_panel::drivers;

static constexpr int W = 800;
static constexpr int H = 480;
static constexpr char APP_VERSION[] = "0.2.0";
enum class Page : uint8_t { Home, TripEconomy, Engine, Aftertreatment, Diagnostics };
static Page currentPage = Page::Home;
static bool pageNeedsRedraw = true;
static constexpr uint8_t ECM_SA = 0x00;
static constexpr uint8_t OUR_SA = 0xF8; // COM4 fuel monitor uses F9.
static constexpr uint32_t FEF2 = 0xFEF2;
static constexpr uint32_t FEF1 = 0xFEF1;
static constexpr uint32_t REQUEST_ID = 0x18EA00F8;
static constexpr uint32_t REQUEST_MS = 200;
static constexpr uint32_t SPEED_REQUEST_MS = 500;
static constexpr uint32_t STALE_MS = 1600;

static Board *board = nullptr;
static LCD *lcd = nullptr;
static Touch *touch = nullptr;
static Backlight *backlight = nullptr;
static uint16_t *pixels = nullptr;
static Preferences prefs;
struct TripData { uint32_t version; double km; double liters; };
static TripData trip = {1, 0, 0};
static bool tripDirty = false;
static bool canReady = false;
static bool activeRequests = false;
static bool sourceConflict = false;
static bool ecmSeen = false;
static uint32_t firstCanMs = 0;
static uint32_t lastFuelMs = 0;
static uint32_t lastSpeedMs = 0;
static uint32_t lastEcmMs = 0;
static uint32_t lastFuelRequestMs = 0;
static uint32_t lastSpeedRequestMs = 0;
static uint32_t lastIntegrationMs = 0;
static uint32_t lastSaveMs = 0;
static uint32_t lastTouchPollMs = 0;
static uint32_t resetHoldMs = 0;
static uint32_t lastTouchHitMs = 0;
static uint32_t resetFeedbackMs = 0;
static bool resetLatched = false;
static bool backlightOff = false;
static bool wakeArmed = false;
static bool ignoreTouchUntilRelease = false;
static uint32_t lastAnyTouchMs = 0;
static uint32_t lastDrawMs = 0;
static uint32_t lastSerialMs = 0;
static uint32_t frameCount = 0;
static float fuelLph = 0;
static float speedKmH = 0;
static float instantKmL = 0;
static float averageKmL = 0;
static bool instantValid = false;
static bool averageValid = false;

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

static const char *pageTitle(Page page) {
  switch (page) {
    case Page::Home: return "ENGINE DASHBOARD";
    case Page::TripEconomy: return "TRIP & ECONOMY";
    case Page::Engine: return "ENGINE";
    case Page::Aftertreatment: return "AFTERTREATMENT";
    case Page::Diagnostics: return "DIAGNOSTICS";
  }
  return "DASHBOARD";
}

static void drawHeader() {
  drawText(24, 19, pageTitle(currentPage), 3, WHITE);
  drawText(24, 57, currentPage == Page::TripEconomy ?
           "J1939 250 KBPS / PGN FEF2 / ECM 00" : "SELECT AN AREA / CAN 250 KBPS", 2, MUTED);
  if (currentPage != Page::Home) {
    fillRect(490, 15, 118, 70, GREEN);
    fillRect(493, 18, 112, 64, CARD);
    drawText(513, 32, "HOME", 3, WHITE);
  }
  // DIM is part of the shared header, so it appears on every page.
  fillRect(620, 15, 160, 70, CYAN);
  fillRect(623, 18, 154, 64, CARD);
  drawText(673, 32, "DIM", 3, WHITE);
  drawText(735, 90, "V0.2.0", 1, MUTED);
}

static void drawFolderCard(int x, int y, const char *title, const char *description,
                           uint16_t accent) {
  fillRect(x + 18, y, 102, 12, accent);
  fillRect(x, y + 10, 370, 110, CARD);
  drawText(x + 20, y + 29, title, 3, accent);
  drawText(x + 20, y + 81, description, 2, MUTED);
  drawText(x + 332, y + 75, ">", 3, accent);
}

static void drawHomeStatic() {
  drawFolderCard(20, 107, "TRIP & ECONOMY", "FUEL / DISTANCE / KM PER L", CYAN);
  drawFolderCard(410, 107, "ENGINE", "LIVE ENGINE DATA", GREEN);
  drawFolderCard(20, 243, "AFTERTREATMENT", "DEF / NOX DATA", AMBER);
  drawFolderCard(410, 243, "DIAGNOSTICS", "FAULTS / SERVICE", WHITE);
}

static void drawTripStatic() {
  const int xs[3] = {20, 280, 540};
  for (int x : xs) fillRect(x, 101, 240, 270, CARD);
  drawText(38, 124, "FUEL RATE", 2, CYAN);
  drawText(298, 124, "INSTANT", 2, GREEN);
  drawText(558, 124, "TRIP ECONOMY", 2, AMBER);
  drawText(38, 285, "L/H", 3, MUTED);
  drawText(298, 285, "KM/L", 3, MUTED);
  drawText(558, 285, "KM/L", 3, MUTED);
}

static void drawEmptyFolderStatic() {
  fillRect(20, 110, 760, 260, CARD);
  drawText(48, 165, pageTitle(currentPage), 3, WHITE);
  drawText(48, 236, "NO GAUGES IN THIS FOLDER YET", 2, MUTED);
}

static void drawPageStatic() {
  fillRect(0, 0, W, H, BG);
  drawHeader();
  if (currentPage == Page::Home) drawHomeStatic();
  else if (currentPage == Page::TripEconomy) drawTripStatic();
  else drawEmptyFolderStatic();
  fillRect(20, 388, 760, 2, rgb565(50, 66, 87));
}

static void drawTripLive(uint32_t now) {
  char buf[32];
  bool fresh = lastFuelMs && (now - lastFuelMs <= STALE_MS);
  fillRect(38, 195, 210, 58, CARD);
  fillRect(298, 195, 210, 58, CARD);
  fillRect(558, 195, 210, 58, CARD);
  if (fresh) {
    snprintf(buf, sizeof(buf), "%.2f", fuelLph);
    drawText(38, 198, buf, 5, WHITE);
    if (instantValid) {
      snprintf(buf, sizeof(buf), "%.2f", instantKmL);
      drawText(298, 198, buf, 5, WHITE);
    } else drawText(298, 198, "--.--", 5, MUTED);
  } else {
    drawText(38, 198, "--.--", 5, MUTED);
    drawText(298, 198, "--.--", 5, MUTED);
  }
  if (trip.liters > 0.00001) {
    snprintf(buf, sizeof(buf), "%.2f", trip.km / trip.liters);
    drawText(558, 198, buf, 5, WHITE);
  } else drawText(558, 198, "--.--", 5, MUTED);
  // The trip value is independent of the instant fuel-economy SPN.
  fillRect(554, 318, 212, 45, resetHoldMs ? AMBER : rgb565(67, 81, 106));
  if (resetFeedbackMs && now - resetFeedbackMs < 2500) {
    drawText(582, 329, "TRIP RESET", 2, BG);
  } else {
    drawText(572, 329, "HOLD TO RESET", 2, BG);
  }
}

static void drawFooter(uint32_t now) {
  char buf[32];
  bool fresh = lastFuelMs && (now - lastFuelMs <= STALE_MS);
  bool speedFresh = lastSpeedMs && (now - lastSpeedMs <= STALE_MS);
  fillRect(20, 399, 760, 74, BG);
  if (sourceConflict) drawText(24, 403, "SOURCE F8 IN USE - PASSIVE ONLY", 2, AMBER);
  else if (!canReady) drawText(24, 403, "CAN INIT FAILED", 2, AMBER);
  else if (!ecmSeen || now - lastEcmMs > 3000) drawText(24, 403, "WAITING FOR ECM TRAFFIC", 2, AMBER);
  else if (!fresh && activeRequests) drawText(24, 403, "REQUESTING FEF2 - WAITING FOR REPLY", 2, AMBER);
  else if (!fresh) drawText(24, 403, "LISTENING FOR FEF2", 2, AMBER);
  else if (!speedFresh) drawText(24, 403, "WAITING FOR VEHICLE SPEED FEF1", 2, AMBER);
  else drawText(24, 403, activeRequests ? "LIVE - READ REQUESTS 5 HZ" : "LIVE - PASSIVE BROADCAST", 2, GREEN);
  snprintf(buf, sizeof(buf), "FRAMES %lu", (unsigned long)frameCount);
  drawText(24, 442, buf, 2, MUTED);
  snprintf(buf, sizeof(buf), "TRIP %.2f KM", trip.km);
  drawText(200, 442, buf, 2, MUTED);
  snprintf(buf, sizeof(buf), "FUEL %.2f L", trip.liters);
  drawText(430, 442, buf, 2, MUTED);
  drawText(645, 442, "CAN 250K", 2, MUTED);
}

static void drawLive() {
  if (pageNeedsRedraw) {
    drawPageStatic();
    pageNeedsRedraw = false;
  }
  uint32_t now = millis();
  if (currentPage == Page::TripEconomy) drawTripLive(now);
  drawFooter(now);
  lcd->drawBitmap(0, 0, W, H, reinterpret_cast<const uint8_t *>(pixels), 1000);
}

static bool startCan(twai_mode_t mode) {
  twai_general_config_t general = TWAI_GENERAL_CONFIG_DEFAULT(GPIO_NUM_20, GPIO_NUM_19, mode);
  twai_timing_config_t timing = TWAI_TIMING_CONFIG_250KBITS();
  twai_filter_config_t filter = TWAI_FILTER_CONFIG_ACCEPT_ALL();
  if (twai_driver_install(&general, &timing, &filter) != ESP_OK) return false;
  if (twai_start() != ESP_OK) {
    twai_driver_uninstall();
    return false;
  }
  return true;
}

static bool switchToRequests() {
  twai_stop();
  twai_driver_uninstall();
  canReady = startCan(TWAI_MODE_NORMAL);
  activeRequests = canReady;
  lastFuelRequestMs = millis() - REQUEST_MS;
  lastSpeedRequestMs = millis() - SPEED_REQUEST_MS;
  Serial.println(activeRequests ? "CAN request mode" : "CAN restart failed");
  return activeRequests;
}

static void receiveCan() {
  twai_message_t msg;
  int count = 0;
  while (count++ < 120 && twai_receive(&msg, 0) == ESP_OK) {
    ++frameCount;
    if (!msg.extd) continue;
    uint8_t sa = msg.identifier & 0xFF;
    uint32_t pgn = (msg.identifier >> 8) & 0x3FFFF;
    if (sa == OUR_SA && !activeRequests) sourceConflict = true;
    if (sa != ECM_SA) continue;
    if (pgn == 0xF004) {
      ecmSeen = true;
      lastEcmMs = millis();
    }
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

static void requestPgn(uint32_t pgn) {
  if (!activeRequests || sourceConflict) return;
  twai_message_t msg = {};
  msg.identifier = REQUEST_ID;
  msg.extd = 1;
  msg.data_length_code = 3;
  msg.data[0] = pgn & 0xFF;
  msg.data[1] = (pgn >> 8) & 0xFF;
  msg.data[2] = (pgn >> 16) & 0xFF;
  if (twai_transmit(&msg, pdMS_TO_TICKS(5)) != ESP_OK) Serial.println("J1939 request failed");
}

static void saveTrip() {
  if (!tripDirty) return;
  trip.version = 1;
  if (prefs.putBytes("state", &trip, sizeof(trip)) == sizeof(trip)) tripDirty = false;
  lastSaveMs = millis();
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

static void openPage(Page page) {
  if (page == currentPage) return;
  currentPage = page;
  pageNeedsRedraw = true;
  ignoreTouchUntilRelease = true;
  resetHoldMs = 0;
  resetLatched = false;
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
    Serial.printf("Backlight off by DIM x=%d y=%d\n", point.x, point.y);
    return;
  }
  if (touched && currentPage != Page::Home && inside(point, 490, 15, 118, 70)) {
    openPage(Page::Home);
    return;
  }
  if (currentPage == Page::Home) {
    if (!touched) return;
    if (inside(point, 20, 107, 370, 120)) openPage(Page::TripEconomy);
    else if (inside(point, 410, 107, 370, 120)) openPage(Page::Engine);
    else if (inside(point, 20, 243, 370, 120)) openPage(Page::Aftertreatment);
    else if (inside(point, 410, 243, 370, 120)) openPage(Page::Diagnostics);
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
  board = new Board();
  if (!board || !board->init()) {
    Serial.println("Board init failed");
    return;
  }
  lcd = board->getLCD();
  if (!lcd) {
    Serial.println("LCD missing");
    return;
  }
  lcd->configFrameBufferNumber(1);
  static_cast<BusRGB *>(lcd->getBus())->configRGB_BounceBufferSize(W * 10);
  if (!board->begin()) {
    Serial.println("Board begin failed");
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
    return;
  }
  if (prefs.begin("fueltrip", false) && prefs.getBytesLength("state") == sizeof(trip)) {
    TripData saved = {};
    prefs.getBytes("state", &saved, sizeof(saved));
    if (saved.version == 1 && isfinite(saved.km) && isfinite(saved.liters) &&
        saved.km >= 0 && saved.km < 10000000 && saved.liters >= 0 && saved.liters < 10000000) {
      trip = saved;
    }
  }
  canReady = startCan(TWAI_MODE_LISTEN_ONLY);
  firstCanMs = millis();
  Serial.println(canReady ? "CAN listen-only 250000" : "CAN init failed");
  drawLive();
}

void loop() {
  uint32_t now = millis();
  if (canReady) {
    receiveCan();
    // Allow broadcast traffic first. If this ECM does not broadcast FEF2,
    // switch to the same read-only request that worked on COM4.
    if (!activeRequests && !sourceConflict && ecmSeen && now - firstCanMs >= 3000 &&
        ((!lastFuelMs || now - lastFuelMs > 2000) ||
         (!lastSpeedMs || now - lastSpeedMs > 2000))) {
      switchToRequests();
    }
    if (activeRequests && now - lastFuelRequestMs >= REQUEST_MS) {
      lastFuelRequestMs = now;
      if (!lastFuelMs || now - lastFuelMs > 150) requestPgn(FEF2);
    }
    if (activeRequests && now - lastSpeedRequestMs >= SPEED_REQUEST_MS) {
      lastSpeedRequestMs = now;
      if (!lastSpeedMs || now - lastSpeedMs > 300) requestPgn(FEF1);
    }
  }
  integrateTrip(now);
  pollTouch(now);
  if (tripDirty && now - lastSaveMs > 60000) saveTrip();
  if (lcd && pixels && now - lastDrawMs >= 200) {
    lastDrawMs = now;
    drawLive();
  }
  if (now - lastSerialMs >= 1000) {
    lastSerialMs = now;
    Serial.printf("CAN %s frames=%lu ECM=%u FEF2_age=%lu FEF1_age=%lu rate=%.2f speed=%.2f trip_km=%.3f trip_L=%.3f trip_kmL=%.2f instant=%.2f ecm_average=%.2f\n",
                  activeRequests ? "request" : "listen", (unsigned long)frameCount,
                  ecmSeen ? 1 : 0, lastFuelMs ? (unsigned long)(now - lastFuelMs) : 999999UL,
                  lastSpeedMs ? (unsigned long)(now - lastSpeedMs) : 999999UL,
                  fuelLph, speedKmH, trip.km, trip.liters,
                  trip.liters > 0.00001 ? trip.km / trip.liters : 0.0,
                  instantKmL, averageKmL);
  }
  delay(2);
}
