// Sky Flyer: tilt-to-fly plane game for the M5Stack Chain Captain (ESP32-S3, 240x240, IMU, PSRAM).
// Two maps: a cartoon New York and the real San Francisco Bay Area (built from open map data).
//
// The game is a library so the same code runs in two places:
//   * SkyFlyer/SkyFlyer.ino in this repo: Sky Flyer on its own
//   * KidGames (github.com/gatoravi/chain-captain-fun): one of the games in its launcher
// The host passes in its screen sprite, buttons and a few helpers.
#pragma once
#include <M5Unified.h>

struct SkyHost {
  M5Canvas *canvas;                                  // full-screen sprite (PSRAM), pushed to the display
  m5::Button_Class *ok, *prev, *next;                // OK = boost / select, PREV / NEXT = re-level, map, choose
  bool (*holdBack)();                                // called every frame: true = leave the game (PREV+NEXT held)
  void (*waitRelease)();                             // wait until no button is pressed
  void (*beep)(float freq, uint32_t ms);
  void (*readAccel)(float &x, float &y, float &z);   // accelerometer in g
  const char *prefsNamespace;                        // NVS namespace for best scores and the chosen map
};

// Runs the map picker and the game until the player leaves (holdBack() returns true on the picker).
void skyFlyerRun(const SkyHost &host);

// The red plane seen from behind, for a launcher icon. (cx, cy) = tail; bank in radians, pitch -1..1.
void skyFlyerDrawPlane(M5Canvas &canvas, int cx, int cy, float bank, float pitch);
