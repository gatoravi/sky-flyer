// Sky Flyer on its own for the M5Stack Chain Captain. The game lives in src/ (an Arduino library, also
// used by KidGames); this sketch only sets up the Captain and handles buttons and sleep.
// Buttons (as printed on the case): OK (G1), PREV (G4), NEXT (G5). Hold PREV+NEXT on the map picker =
// sleep; any front button wakes it. 2 min idle on battery = sleep. The red button is not used.
#include <M5Unified.h>
#include <driver/rtc_io.h>
#include <SkyFlyer.h>

#define BtnOk   M5.BtnA
#define BtnPrev M5.BtnB
#define BtnNext M5.BtnC

static M5Canvas canvas(&M5.Display);
static const uint32_t IDLE_SLEEP_MS = 120000;
static uint32_t lastActivity = 0;

static void beep(float f, uint32_t ms) { M5.Speaker.tone(f, ms); }
static void readAccel(float &x, float &y, float &z) { if (!M5.Imu.getAccel(&x, &y, &z)) { x = y = 0; z = 1; } }
static void waitRelease() { do { M5.update(); delay(10); } while (BtnPrev.isPressed() || BtnOk.isPressed() || BtnNext.isPressed()); }

// Deep sleep that any front button (G1/G4/G5, active low) wakes; waking restarts the sketch. Never the
// M5PM1 software shutdown: after it the Captain can't be started again with the red button.
static void goSleep() {
  canvas.fillScreen(TFT_BLACK);
  canvas.setTextDatum(middle_center);
  canvas.setFont(&fonts::FreeSansBold18pt7b);
  canvas.setTextColor(TFT_SKYBLUE);
  canvas.drawString("Zzz...", canvas.width() / 2, canvas.height() / 2 - 15);
  canvas.setFont(&fonts::FreeSans9pt7b);
  canvas.setTextColor(TFT_WHITE);
  canvas.drawString("Press a button to wake", canvas.width() / 2, canvas.height() / 2 + 25);
  canvas.pushSprite(0, 0);
  M5.Speaker.tone(660, 80); delay(100); M5.Speaker.tone(440, 160); delay(1200);
  waitRelease();
  M5.Speaker.end();
  M5.Display.setBrightness(0);
  M5.Display.sleep();
  M5.Power.setExtOutput(false);
  M5.Power.setLed(0);
  const uint64_t mask = (1ULL << GPIO_NUM_1) | (1ULL << GPIO_NUM_4) | (1ULL << GPIO_NUM_5);
  for (gpio_num_t g : {GPIO_NUM_1, GPIO_NUM_4, GPIO_NUM_5}) { rtc_gpio_pullup_en(g); rtc_gpio_pulldown_dis(g); }
  esp_sleep_enable_ext1_wakeup(mask, ESP_EXT1_WAKEUP_ANY_LOW);
  esp_deep_sleep_start();
}

// Every frame: notice activity (buttons or movement), sleep after 2 idle minutes on battery,
// and report PREV+NEXT held (= back).
static bool holdBack() {
  static float px, py, pz;
  float x, y, z;
  readAccel(x, y, z);
  bool moved = fabsf(x - px) + fabsf(y - py) + fabsf(z - pz) > 0.08f;
  px = x; py = y; pz = z;
  if (moved || BtnOk.isPressed() || BtnPrev.isPressed() || BtnNext.isPressed()) lastActivity = millis();
  static uint32_t lastVbusCheck = 0; static bool onUsb = false;
  if (millis() - lastVbusCheck > 5000) { onUsb = M5.Power.getVBUSVoltage() > 4000; lastVbusCheck = millis(); }
  if (!onUsb && millis() - lastActivity > IDLE_SLEEP_MS) goSleep();
  if (BtnPrev.pressedFor(500) && BtnNext.pressedFor(500)) { beep(500, 60); return true; }
  return false;
}

static const SkyHost host = {&canvas, &BtnOk, &BtnPrev, &BtnNext, holdBack, waitRelease, beep, readAccel, "skyflyer"};

void setup() {
  // After a cold power-on the Captain's display can come up dark; one plain restart always fixes it.
  if (esp_reset_reason() == ESP_RST_POWERON) { delay(300); esp_restart(); }
  auto cfg = M5.config();
  cfg.pmic_button = false;
  M5.begin(cfg);
  M5.Display.setBrightness(160);
  M5.Speaker.setVolume(70);
  canvas.setPsram(true);
  canvas.createSprite(M5.Display.width(), M5.Display.height());
  waitRelease();
  lastActivity = millis();
}

void loop() {
  skyFlyerRun(host);   // returns when PREV+NEXT is held on the map picker
  goSleep();
}
