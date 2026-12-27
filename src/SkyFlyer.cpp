// Sky Flyer: free flight over New York or the San Francisco Bay Area. See SkyFlyer.h and README.md.
//
// Controls: tilt left/right = bank (the bank turns the plane, the view rolls with it), tilt forward = nose
// up (climb), back = nose down (dive). OK held = boost. PREV = re-level (sets "straight and level" to how
// you hold it now), NEXT = show / hide the mini-map. Hold PREV+NEXT = back.
// Take off from the runway, fly anywhere, and land on a runway: low, slow, lined up and gentle.
//
// Rendering: every ground pixel is un-rolled, projected to a ground distance z and looked up in a map
// texture in PSRAM (mode-7 style), written straight into the sprite buffer. New York is a 512x512
// texture made in code. The Bay Area is a 2048x2048 texture of land classes from real map data
// (tools/make_baymap.py), plus fine detail patterns per class and sharp 16-texel-per-unit tiles for
// airports and bridges. 1 unit = 0.1 mile across the ground (Bay) and 1,000 ft on the altimeter.
#include "SkyFlyer.h"
#include <Preferences.h>
#include <miniz.h>          // the ESP32-S3 ROM's inflate (tinfl)
#include <algorithm>
#include "bay_map_data.h"

static const SkyHost *host = nullptr;
static M5Canvas *gCanvas = nullptr;
static M5Canvas *hostCanvas(const SkyHost &h) { return h.canvas; }  // before the macro below
#define canvas (*gCanvas)
#define BtnOk (*host->ok)
#define BtnPrev (*host->prev)
#define BtnNext (*host->next)
static int W = 240, H = 240;
static void beep(float f, uint32_t ms) { host->beep(f, ms); }
static void readAccel(float &x, float &y, float &z) { host->readAccel(x, y, z); }
static bool holdBack() { return host->holdBack(); }
static void waitRelease() { host->waitRelease(); }

static const float FLY_FAR = 16.0f, CAM_UP = 0.35f, PLANE_Z = 1.1f;
static const float GROUND_H = 0.15f, CEILING = 7.0f, CLOUD_LO = 2.4f, CLOUD_HI = 2.9f;  // cloud deck ~2,400-2,900 ft
static const float PITCH_SIGN = 1.0f;     // +1 = tilt forward to climb; -1 = tilt back to climb
struct FlyObj { float u, v, h; uint8_t kind; bool done; };  // kind 0 = ring, 1 = star, 2 = bird, 3 = cloud

enum MapId { MAP_NYC = 0, MAP_BAY = 1, NMAPS = 2 };
static const char *const MAP_NAME[NMAPS] = {"New York", "Bay Area"};
static int gMap = MAP_NYC;
static float spanU = 32, spanV = 40;      // map size in units
static bool wrapMap = true;               // New York repeats forever; the Bay Area has edges
enum { G_LAND, G_WATER, G_RUNWAY, G_FIELD };  // what is under the plane

// ======================================================================= New York (made in code)
static const float RWY_U = 5.95f, RWY_V0 = 23.5f, RWY_V1 = 32.5f, RWY_HALF = 0.35f;  // the runway in Queens
static const float U_SPAN = 32.0f, V_SPAN = 40.0f;  // map covers u -16..16, v 0..40, then repeats
static const int TEX = 512;                          // texture is TEX x TEX
static const float TU = TEX / U_SPAN, TV = TEX / V_SPAN;
enum { M_WATER, M_WAVE, M_BORO, M_STREET, M_BLOCK_A, M_BLOCK_B, M_PARK, M_TREE, M_BRIDGE, M_SHORE,
       M_GRASS, M_RUNWAY, M_LINE, M_LAKE, M_AVENUE, M_STATUE, M_NCOL };
static const uint8_t MAP_RGB[M_NCOL][3] = {
  {40, 90, 170}, {62, 116, 196}, {168, 158, 140}, {92, 92, 98}, {204, 194, 172}, {184, 174, 160},
  {64, 150, 62}, {34, 108, 40}, {170, 64, 44}, {218, 206, 160}, {92, 160, 72}, {70, 70, 76},
  {240, 240, 240}, {54, 124, 196}, {124, 124, 130}, {96, 196, 170}};
static const uint8_t HAZE_RGB[3] = {172, 200, 232};
static uint16_t mapPal[3][M_NCOL];        // 3 haze levels, byte-swapped for the sprite buffer
static uint8_t *nycMap = nullptr;         // TEX x TEX, in PSRAM
static uint16_t nycMini[64 * 64];         // mini-map (RGB565, row 0 = north)

static float lerpTable(const float (*t)[2], int n, float v) {
  if (v <= t[0][0]) return t[0][1];
  for (int i = 1; i < n; i++)
    if (v <= t[i][0]) return t[i - 1][1] + (t[i][1] - t[i - 1][1]) * (v - t[i - 1][0]) / (t[i][0] - t[i - 1][0]);
  return t[n - 1][1];
}
static float mhCenter(float v) { return 0.25f * sinf(v * 0.15f); }  // Manhattan's gentle wiggle
static float mhHalf(float v) {                                       // Manhattan half-width along its length
  static const float t[][2] = {{6, 0}, {7.5f, 0.9f}, {10, 1.5f}, {14, 1.9f}, {30, 2.0f}, {35, 1.3f}, {37.5f, 0.6f}, {38.5f, 0}};
  return lerpTable(t, 8, v);
}

static uint8_t mapCell(float u, float v) {
  auto inCircle = [](float u, float v, float cu, float cv, float r) { return (u - cu) * (u - cu) + (v - cv) * (v - cv) < r * r; };
  uint32_t hsh = (uint32_t)((int)(u * 7.3f + 999) * 73856093) ^ (uint32_t)((int)(v * 9.1f) * 19349663);
  if (u > 5.0f && u < 6.9f && v > 23.0f && v < 33.0f) {             // the airport in Queens
    float au = fabsf(u - RWY_U);
    if (au < RWY_HALF && v > RWY_V0 && v < RWY_V1)
      return (au > RWY_HALF - 0.04f || (au < 0.03f && fmodf(v, 1.0f) < 0.5f)) ? M_LINE : M_RUNWAY;
    return M_GRASS;
  }
  float cu = mhCenter(v), hw = mhHalf(v);
  bool manhattan = fabsf(u - cu) < hw;
  float njEdge = -4.6f + 0.4f * sinf(v * 0.2f);
  float eastEdge = v < 7 ? 2.6f + 0.2f * sinf(v) : 3.5f + 0.5f * sinf(v * 0.17f + 1);
  if (inCircle(u, v, -2.8f, 1.6f, 0.12f)) return M_STATUE;           // Statue of Liberty
  if (inCircle(u, v, -2.8f, 1.6f, 0.38f) || inCircle(u, v, -3.4f, 2.7f, 0.26f)) return M_SHORE;  // Liberty, Ellis
  if (inCircle(u, v, 1.7f, 3.3f, 0.7f)) return (hsh % 5) ? M_PARK : M_TREE;  // Governors Island
  bool water = !manhattan && u > njEdge && u < eastEdge;
  if (water) {
    const float east[] = {8.6f, 9.6f, 12.2f, 20.0f};                 // Brooklyn, Manhattan, Williamsburg, Queensboro
    for (float bv : east) if (fabsf(v - bv) < 0.07f && u > cu) return M_BRIDGE;
    if (fabsf(v - 34.0f) < 0.08f && u < cu) return M_BRIDGE;         // George Washington
    if (u > 2.45f && u < 2.75f && v > 17 && v < 23) return M_BORO;    // Roosevelt Island
    return (hsh % 23 == 0) ? M_WAVE : M_WATER;
  }
  if (manhattan) {
    float pu = u - cu;
    if (v > 22 && v < 29 && fabsf(pu) < 0.55f) {                      // Central Park and the Reservoir
      float dx = pu / 0.32f, dv = (v - 26.2f) / 0.75f;
      if (dx * dx + dv * dv < 1) return M_LAKE;
      return (hsh % 4) ? M_PARK : M_TREE;
    }
    if (v > 8 && v < 30 && fabsf(pu - (-1.3f + (v - 8) * 0.06f)) < 0.05f) return M_AVENUE;  // Broadway
    if (fmodf(pu + 20.0f, 0.6f) < 0.07f) return M_AVENUE;            // avenues run up the island
    if (fmodf(v, 0.22f) < 0.05f) return M_STREET;                    // cross streets
    return ((int)((pu + 20) / 0.6f) + (int)(v / 0.22f)) % 3 ? M_BLOCK_A : M_BLOCK_B;
  }
  if (fmodf(u + 40.0f, 0.5f) < 0.06f || fmodf(v, 0.5f) < 0.06f) return M_STREET;  // NJ, Brooklyn, Queens
  return M_BORO;
}

static void loadingScreen(const char *msg) {
  canvas.fillScreen(TFT_BLACK);
  canvas.setTextDatum(middle_center);
  canvas.setFont(&fonts::FreeSansBold12pt7b);
  canvas.setTextColor(TFT_WHITE);
  canvas.drawString(msg, W / 2, H / 2);
  canvas.pushSprite(0, 0);
}

static void buildNycMap() {
  if (nycMap) return;
  loadingScreen("Loading New York...");
  nycMap = (uint8_t *)ps_malloc(TEX * TEX);
  if (!nycMap) return;
  for (int ty = 0; ty < TEX; ty++)
    for (int tx = 0; tx < TEX; tx++)
      nycMap[ty * TEX + tx] = mapCell(-U_SPAN / 2 + (tx + 0.5f) / TU, (ty + 0.5f) / TV);
  for (int ty = 1; ty < TEX - 1; ty++)                // sandy shoreline: land next to water
    for (int tx = 1; tx < TEX - 1; tx++) {
      uint8_t &c = nycMap[ty * TEX + tx];
      if (c != M_BORO && c != M_BLOCK_A && c != M_BLOCK_B && c != M_STREET) continue;
      for (int d : {-1, 1, -TEX, TEX}) {
        uint8_t n = nycMap[ty * TEX + tx + d];
        if (n == M_WATER || n == M_WAVE) { c = M_SHORE; break; }
      }
    }
  for (int lv = 0; lv < 3; lv++)
    for (int i = 0; i < M_NCOL; i++) {
      float f = lv * 0.25f;
      uint8_t r = MAP_RGB[i][0] + (HAZE_RGB[0] - MAP_RGB[i][0]) * f, g = MAP_RGB[i][1] + (HAZE_RGB[1] - MAP_RGB[i][1]) * f,
              b = MAP_RGB[i][2] + (HAZE_RGB[2] - MAP_RGB[i][2]) * f;
      mapPal[lv][i] = __builtin_bswap16(lgfx::color565(r, g, b));
    }
  for (int y = 0; y < 64; y++)                        // mini-map: one texel per 8x8 block, north up
    for (int x = 0; x < 64; x++) {
      const uint8_t *c = MAP_RGB[nycMap[((63 - y) * 8 + 4) * TEX + x * 8 + 4]];
      nycMini[y * 64 + x] = lgfx::color565(c[0], c[1], c[2]);
    }
}

// ======================================================================= Bay Area (from bay_map_data.h)
static uint8_t *bayMap = nullptr;         // BAY_N x BAY_N codes (row 0 = south), PSRAM
static uint8_t *bayTiles = nullptr;       // BAY_NTILES x 64 x 64 palette indices, 255 = see-through
static uint16_t *bayOtab = nullptr;       // which overlay tile covers each 4x4-unit block (0 = none)
static uint16_t bayPal[3][256];           // palette index -> colour, 3 haze levels, byte-swapped
static const uint8_t *bayDetailOf[64];    // 32x32 detail pattern for each code
static const int BAY_NDETAIL = sizeof bay_detail / 1024;
static uint8_t bayDetailRam[BAY_NDETAIL * 1024];        // detail patterns and jitter, copied to fast internal RAM
static uint8_t bayJitRam[1024];
static uint8_t bayHasTile[(BAY_OBW * BAY_OBH + 7) / 8];  // 1 bit per 4x4-unit block: is there an overlay tile?
static const int BAY_KXF = (int)(BAY_N / BAY_SPAN_U / 16 * 65536), BAY_KYF = (int)(BAY_N / BAY_SPAN_V / 16 * 65536);

static bool inflateTo(const uint8_t *src, size_t srcLen, uint8_t *dst, size_t dstLen) {
  tinfl_decompressor *d = (tinfl_decompressor *)malloc(sizeof(tinfl_decompressor));  // ~11 KB: too big for the stack
  if (!d) return false;
  tinfl_init(d);
  size_t inSz = srcLen, outSz = dstLen;
  tinfl_status st = tinfl_decompress(d, src, &inSz, dst, dst, &outSz,
                                     TINFL_FLAG_PARSE_ZLIB_HEADER | TINFL_FLAG_USING_NON_WRAPPING_OUTPUT_BUF);
  free(d);
  return st == TINFL_STATUS_DONE && outSz == dstLen;
}

static void freeBayMap() {
  free(bayMap); bayMap = nullptr;
  free(bayTiles); bayTiles = nullptr;
  free(bayOtab); bayOtab = nullptr;
}

static bool loadBayMap() {
  if (bayMap) return true;
  loadingScreen("Loading Bay Area...");
  bayMap = (uint8_t *)ps_malloc(BAY_N * BAY_N);
  bayTiles = (uint8_t *)ps_malloc(BAY_NTILES * 4096);
  bayOtab = (uint16_t *)ps_calloc(BAY_OBW * BAY_OBH, 2);
  if (!bayMap || !bayTiles || !bayOtab ||
      !inflateTo(bay_coarse_z, sizeof bay_coarse_z, bayMap, BAY_N * BAY_N) ||
      !inflateTo(bay_overlay_z, sizeof bay_overlay_z, bayTiles, BAY_NTILES * 4096)) {
    freeBayMap();
    return false;
  }
  memset(bayHasTile, 0, sizeof bayHasTile);
  for (const BayTileRef &r : bay_tile_refs) if (r.id) {
    int i = r.by * BAY_OBW + r.bx;
    bayOtab[i] = r.id; bayHasTile[i >> 3] |= 1 << (i & 7);
  }
  memcpy(bayDetailRam, bay_detail, sizeof bayDetailRam);
  memcpy(bayJitRam, bay_jitter, sizeof bayJitRam);
  for (int lv = 0; lv < 3; lv++)
    for (int i = 0; i < 256; i++) {
      float f = lv * 0.25f;
      const uint8_t *c = bay_pal[i];
      bayPal[lv][i] = __builtin_bswap16(lgfx::color565(c[0] + (HAZE_RGB[0] - c[0]) * f, c[1] + (HAZE_RGB[1] - c[1]) * f,
                                                       c[2] + (HAZE_RGB[2] - c[2]) * f));
    }
  for (int c = 0; c < 64; c++) bayDetailOf[c] = bayDetailRam + (c < BAY_NCODE ? bay_tile_of_code[c] : 0) * 1024;
  return true;
}

// Palette index of the Bay map at (u, v): sharp overlay tile if there is one, else the coarse map with
// rough edges (jitter) and the fine detail pattern of its class. far = skip the detail (it would shimmer).
static inline uint8_t baySample(float u, float v, bool far) {
  int FU = (int)(u * 16.0f), FV = (int)(v * 16.0f);
  int bx = FU >> 6, by = FV >> 6;
  int bi = by * BAY_OBW + bx;
  if ((unsigned)bx < BAY_OBW && (unsigned)by < BAY_OBH && (bayHasTile[bi >> 3] & (1 << (bi & 7)))) {
    uint16_t t = bayOtab[bi];
    if (t) {
      uint8_t i = bayTiles[((uint32_t)(t - 1) << 12) + ((FV & 63) << 6) + (FU & 63)];
      if (i != 255) return i;
    }
  }
  uint8_t j = bayJitRam[((FV & 31) << 5) + (FU & 31)];
  int jx = ((int8_t)(j << 4)) >> 4, jy = ((int8_t)j) >> 4;
  int cx = ((FU + jx) * BAY_KXF) >> 16, cy = ((FV + jy) * BAY_KYF) >> 16;
  cx = cx < 0 ? 0 : cx > BAY_N - 1 ? BAY_N - 1 : cx;
  cy = cy < 0 ? 0 : cy > BAY_N - 1 ? BAY_N - 1 : cy;
  uint8_t c = bayMap[cy * BAY_N + cx];
  return (c << 2) | (far ? 0 : bayDetailOf[c][((FV & 31) << 5) + (FU & 31)]);
}

// ======================================================================= clouds
// Cloud deck pattern: 64x64 cells of 0.25 units (tiles every 16), soft blobs from smoothed value noise.
static uint8_t cloudTex[64 * 64];
static void buildClouds() {
  static bool done = false;
  if (done) return;
  done = true;
  float g[8][8];
  uint32_t r = 777;
  for (auto &row : g) for (float &c : row) { r = r * 1103515245 + 12345; c = (r >> 16 & 1023) / 1023.0f; }
  for (int y = 0; y < 64; y++)
    for (int x = 0; x < 64; x++) {
      float fx = x / 8.0f, fy = y / 8.0f;
      int i = (int)fx, j = (int)fy;
      float tx = fx - i, ty = fy - j;
      tx = tx * tx * (3 - 2 * tx); ty = ty * ty * (3 - 2 * ty);
      float v = (g[j & 7][i & 7] * (1 - tx) + g[j & 7][(i + 1) & 7] * tx) * (1 - ty) +
                (g[(j + 1) & 7][i & 7] * (1 - tx) + g[(j + 1) & 7][(i + 1) & 7] * tx) * ty;
      r = r * 1103515245 + 12345;
      v += ((r >> 16 & 255) / 255.0f - 0.5f) * 0.12f;   // ragged edges
      cloudTex[y * 64 + x] = v > 0.52f;
    }
}
static inline bool cloudAt(float u, float v) {
  return cloudTex[(((int)(v * 4 + 16384)) & 63) * 64 + (((int)(u * 4 + 16384)) & 63)];
}

// ======================================================================= map helpers
static float wrapU(float u) { return wrapMap ? u - spanU * floorf((u + spanU / 2) / spanU) : u; }
static float wrapV(float v) { return wrapMap ? v - spanV * floorf(v / spanV) : v; }
static float deltaU(float d) { return wrapMap ? d - spanU * roundf(d / spanU) : d; }
static float deltaV(float d) { return wrapMap ? d - spanV * roundf(d / spanV) : d; }

static uint8_t groundKind(float u, float v) {
  if (gMap == MAP_NYC) {
    if (!nycMap) return G_LAND;
    int tx = ((int)((u + U_SPAN / 2) * TU + 16384)) & (TEX - 1), ty = ((int)(v * TV + 16384)) & (TEX - 1);
    uint8_t c = nycMap[ty * TEX + tx];
    return c == M_RUNWAY || c == M_LINE ? G_RUNWAY : c == M_GRASS ? G_FIELD : (c <= M_WAVE || c == M_LAKE) ? G_WATER : G_LAND;
  }
  if (!bayMap) return G_LAND;
  uint8_t c = baySample(u, v, true) >> 2;
  if (c == BAY_CODE_RUNWAY || c == BAY_CODE_RWYLINE) return G_RUNWAY;
  if (c == BAY_CODE_AIRFIELD || c == BAY_CODE_APRON || c == BAY_CODE_TAXILINE) return G_FIELD;
  if (c == BAY_CODE_WATER || c == BAY_CODE_LAKE) return G_WATER;
  return G_LAND;
}

// Runway direction nearest to (u, v), as a heading (0 = north / +v, clockwise).
static float runwayHeadingNear(float u, float v) {
  if (gMap == MAP_NYC) return 0;
  float best = 1e9f, hdg = 0;
  for (const BayRunway &r : bay_runways) {
    float du = r.u1 - r.u0, dv = r.v1 - r.v0, L2 = du * du + dv * dv;
    float t = constrain(((u - r.u0) * du + (v - r.v0) * dv) / L2, 0.0f, 1.0f);
    float eu = r.u0 + du * t - u, ev = r.v0 + dv * t - v, d = eu * eu + ev * ev;
    if (d < best) { best = d; hdg = atan2f(du, dv); }
  }
  return hdg;
}

static int nearestAirport(float u, float v) {
  int best = 0; float bd = 1e18f;
  for (int i = 0; i < BAY_NAIRPORT; i++) {
    float du = bay_airports[i].u - u, dv = bay_airports[i].v - v, d = du * du + dv * dv;
    if (d < bd) { bd = d; best = i; }
  }
  return best;
}

// ======================================================================= buildings and landmarks
// kind 0 = box, 1 = box + spire, 2 = pyramid, 3 = bridge tower, 4 = mast. u, v = centre, s = half-width,
// h = height (1 unit = 1,000 ft on the altimeter).
struct Bldg { float u, v, s, h; uint16_t c; uint8_t kind; };
static const int NB_MAX = 112;
static Bldg city[NB_MAX];
static int nCity = 0;
static void addBldg(float u, float v, float s, float h, uint16_t c, uint8_t kind) {
  if (nCity < NB_MAX) city[nCity++] = {u, v, s, h, c, kind};
}
static void buildCityNyc() {
  nCity = 0;
  addBldg(mhCenter(7.9f) - 0.7f, 7.9f, 0.2f, 3.3f, 0x5D7F, 1);    // One World Trade Center, above the clouds
  addBldg(mhCenter(17.6f) + 0.15f, 17.6f, 0.2f, 2.7f, 0xD6B5, 1); // Empire State Building
  addBldg(mhCenter(19.4f) + 0.7f, 19.4f, 0.16f, 2.1f, 0xC618, 1); // Chrysler Building
  addBldg(mhCenter(21.3f) + 0.35f, 21.3f, 0.1f, 2.9f, 0xEF7D, 0); // 432 Park Avenue: slim and white
  uint32_t r = 4242;
  auto rnd = [&](float a, float b) { r = r * 1103515245 + 12345; return a + (b - a) * ((r >> 16) & 1023) / 1023.0f; };
  const uint16_t cols[] = {0x8C71, 0x6B6D, 0xA514, 0x7BEF, 0x94B2, 0x5AEB, 0x9CD3};
  auto cluster = [&](int n, float v0, float v1, float hmin, float hmax, bool manh, float uC, float uW) {
    for (int i = 0; i < n; i++)
      for (int tries = 0; tries < 25; tries++) {
        float v = rnd(v0, v1);
        float u = manh ? mhCenter(v) + rnd(-1, 1) * max(0.1f, mhHalf(v) - 0.35f) : uC + rnd(-uW, uW);
        if (manh && v > 21.6f && v < 29.4f && fabsf(u - mhCenter(v)) < 0.75f) continue;  // keep Central Park open
        bool clash = false;
        for (int j = 0; j < nCity; j++)
          if (fabsf(city[j].u - u) < city[j].s + 0.32f && fabsf(city[j].v - v) < city[j].s + 0.32f) clash = true;
        if (clash) continue;
        addBldg(u, v, rnd(0.1f, 0.18f), rnd(hmin, hmax), cols[(r >> 8) % 7], 0);
        break;
      }
  };
  cluster(12, 7.0f, 10.5f, 0.8f, 2.0f, true, 0, 0);       // Financial District
  cluster(16, 15.0f, 22.0f, 0.9f, 2.2f, true, 0, 0);      // Midtown
  cluster(7, 10.5f, 15.0f, 0.5f, 1.1f, true, 0, 0);       // Village and Chelsea, lower
  cluster(5, 29.5f, 36.0f, 0.4f, 0.9f, true, 0, 0);       // uptown, low
  cluster(6, 7.0f, 11.0f, 0.6f, 1.5f, false, -5.7f, 0.6f);  // Jersey City
  cluster(4, 8.0f, 11.0f, 0.5f, 1.2f, false, 4.5f, 0.4f);   // Downtown Brooklyn
}
static void buildCityBay() {
  nCity = 0;
  for (const BayMark &m : bay_marks) addBldg(m.u, m.v, m.s, m.h, m.c, m.kind);
}

static uint16_t shade565(uint16_t c, float f) {
  int r = min(31, (int)(((c >> 11) & 31) * f)), g = min(63, (int)(((c >> 5) & 63) * f)), b = min(31, (int)((c & 31) * f));
  return (uint16_t)((r << 11) | (g << 5) | b);
}
static uint16_t mix565(uint16_t a, uint16_t b, float t) {
  int r = ((a >> 11) & 31) * (1 - t) + ((b >> 11) & 31) * t, g = ((a >> 5) & 63) * (1 - t) + ((b >> 5) & 63) * t,
      bl = (a & 31) * (1 - t) + (b & 31) * t;
  return (uint16_t)((r << 11) | (g << 5) | bl);
}

static void fillBar(float cx, float cy, float len, float th, float a, uint16_t c) {  // rotated rectangle
  float ca = cosf(a), sa = sinf(a), ox = -sa * th, oy = ca * th;
  float x1 = cx - ca * len, y1 = cy - sa * len, x2 = cx + ca * len, y2 = cy + sa * len;
  canvas.fillTriangle(x1 + ox, y1 + oy, x2 + ox, y2 + oy, x2 - ox, y2 - oy, c);
  canvas.fillTriangle(x1 + ox, y1 + oy, x2 - ox, y2 - oy, x1 - ox, y1 - oy, c);
}

static void drawStar(int cx, int cy, int r, uint16_t c) {
  for (int i = 0; i < 5; i++) {  // 5 triangles from the centre to each tip
    float a = -PI / 2 + i * 2 * PI / 5, b1 = a - PI / 5, b2 = a + PI / 5;
    canvas.fillTriangle(cx + r * cosf(a), cy + r * sinf(a),
                        cx + r * 0.45f * cosf(b1), cy + r * 0.45f * sinf(b1),
                        cx + r * 0.45f * cosf(b2), cy + r * 0.45f * sinf(b2), c);
  }
  canvas.fillCircle(cx, cy, r * 0.45f, c);
}

// The plane from behind. (cx, cy) = tail cone. pitch -1..1: + = nose up (we see the belly and the nose
// end rises), - = nose down (we see the top of the wings and the cockpit, the nose end drops).
static void drawPlane(int cx, int cy, float bank, float pitch, bool gear, bool flame) {
  float ca = cosf(bank), sa = sinf(bank);
  auto X = [&](float dx, float dy) { return (int)(cx + dx * ca - dy * sa); };
  auto Y = [&](float dx, float dy) { return (int)(cy + dx * sa + dy * ca); };
  float L = 11 + pitch * 15;
  float wy = -L * 0.6f - 2;
  bool top = pitch < -0.1f;
  uint16_t body = 0xD000, wing = top ? 0xF9E7 : 0x9000;
  float wth = 2.5f + fabsf(pitch) * 3.5f;
  if (gear) for (int s : {-1, 1}) {
    canvas.drawLine(X(s * 12, wy), Y(s * 12, wy), X(s * 12, wy + 9), Y(s * 12, wy + 9), TFT_BLACK);
    canvas.fillCircle(X(s * 12, wy + 9), Y(s * 12, wy + 9), 3, TFT_BLACK);
  }
  if (!top) canvas.fillCircle(X(0, -L - 6), Y(0, -L - 6), 6, (uint16_t)0x18E3);
  fillBar(X(0, wy), Y(0, wy), 44, wth, bank, wing);
  canvas.fillCircle(X(-44, wy), Y(-44, wy), 3, TFT_RED);
  canvas.fillCircle(X(44, wy), Y(44, wy), 3, TFT_GREEN);
  canvas.fillTriangle(X(-5, 0), Y(-5, 0), X(5, 0), Y(5, 0), X(9, -L), Y(9, -L), body);
  canvas.fillTriangle(X(-5, 0), Y(-5, 0), X(9, -L), Y(9, -L), X(-9, -L), Y(-9, -L), body);
  canvas.fillCircle(X(0, -L), Y(0, -L), 9, TFT_RED);
  if (top) canvas.fillCircle(X(0, -L - 2), Y(0, -L - 2), 6, (uint16_t)0x5D7F);
  fillBar(X(0, -3 + pitch * 2), Y(0, -3 + pitch * 2), 17, 2, bank, (uint16_t)0xB000);
  canvas.fillTriangle(X(-3, -1), Y(-3, -1), X(3, -1), Y(3, -1), X(0, -27), Y(0, -27), body);
  canvas.fillCircle(X(0, 0), Y(0, 0), 5, (uint16_t)0x8000);
  canvas.fillCircle(X(0, 0), Y(0, 0), 2, TFT_BLACK);
  if (flame) {
    int f = 10 + esp_random() % 6;
    canvas.fillTriangle(X(-4, 3), Y(-4, 3), X(4, 3), Y(4, 3), X(0, f), Y(0, f), TFT_ORANGE);
    canvas.fillTriangle(X(-2, 3), Y(-2, 3), X(2, 3), Y(2, 3), X(0, f - 4), Y(0, f - 4), TFT_YELLOW);
  }
}

// ======================================================================= sound
// The engine is synthesized like a real piston engine: every cylinder firing is a short exhaust "pop"
// (a decaying burst of noise and a low thump) with a little random variation in timing and strength,
// layered with the propeller's blade buzz, then low-pass filtered so it rumbles instead of hissing.
// The firing rate glides smoothly inside every buffer, so changes never click. Climbing = full power
// (faster and louder), diving = throttled back while the wind rushes louder (the wind channel).
// Buffers are 64 ms with up to two queued, and the game tops them up several times per frame.
static const int CH_ENGINE = 7, CH_WIND = 6, CH_FX = 5;
static const int SYN_RATE = 16000, SYN_N = 1024;
static int16_t synBuf[3][SYN_N];
static int synNext = 0;
static float synPh = 0, synProp = 0, synThump = 0;      // firing and propeller phases (cycles)
static float synEnv = 0, synPop = 1, synLp1 = 0, synLp2 = 0, synRum = 0;
static uint32_t synRnd = 22222;
static float synF = 50, synA = 0, synW = 0;             // current firing rate (Hz), loudness, air rush
static float tgtF = 50, tgtA = 0, tgtW = 0;             // where they are heading
static int16_t sineLut[256];
static int16_t windNoise[1600];
static int16_t *crashSnd = nullptr;
static const size_t CRASH_LEN = 14000;

static inline float lsin(float cycles) {                 // sine from a table, input in cycles
  float x = (cycles - floorf(cycles)) * 256.0f;
  int i = (int)x; float f = x - i;
  return (sineLut[i & 255] + (sineLut[(i + 1) & 255] - sineLut[i & 255]) * f) * (1.0f / 32767);
}

static void initFlySounds() {
  for (int i = 0; i < 256; i++) sineLut[i] = (int16_t)(32767 * sinf(2 * PI * i / 256));
  uint32_t r = 12345; float lp = 0;
  for (auto &s : windNoise) {                            // soft, low-passed noise: a whoosh, not a hiss
    r = r * 1103515245 + 12345; lp += 0.1f * ((int)(r >> 16 & 0x7FFF) - 16384 - lp); s = (int16_t)(lp * 1.6f);
  }
  if (!crashSnd) crashSnd = (int16_t *)ps_malloc(CRASH_LEN * 2);
  if (crashSnd) {
    float ph = 0; lp = 0;
    for (size_t i = 0; i < CRASH_LEN; i++) {
      float t = i / 16000.0f, env = expf(-t * 3.2f);
      r = r * 1103515245 + 12345; lp += 0.35f * ((int)(r >> 16 & 0x7FFF) - 16384 - lp);
      ph += 2 * PI * (110 - 70 * t) / 16000; crashSnd[i] = (int16_t)constrain((lp * 1.4f + 9000 * sinf(ph)) * env, -32000.0f, 32000.0f);
    }
  }
  synA = 0; synF = 45;
  M5.Speaker.setChannelVolume(CH_ENGINE, 200);
  M5.Speaker.setChannelVolume(CH_WIND, 0);
  M5.Speaker.setChannelVolume(CH_FX, 220);
}

static void setEngine(float hz, float amp, float whistle) { tgtF = hz; tgtA = amp; tgtW = whistle; }

static void feedEngine() {
  const float lpA = 0.33f;                                  // ~1.1 kHz low-pass, two poles
  while (M5.Speaker.isPlaying(CH_ENGINE) < 2) {
    int16_t *b = synBuf[synNext];
    synNext = (synNext + 1) % 3;
    float f0 = synF, a0 = synA;
    float f1 = synF + (tgtF - synF) * 0.5f, a1 = synA + (tgtA - synA) * 0.5f;
    for (int i = 0; i < SYN_N; i++) {
      float t = (float)i / SYN_N;
      float f = f0 + (f1 - f0) * t, a = a0 + (a1 - a0) * t;
      synRnd = synRnd * 1664525 + 1013904223;
      float noise = (int32_t)synRnd * (1.0f / 2147483648.0f);
      synPh += f / SYN_RATE;
      if (synPh >= 1) {                                     // next cylinder fires
        synPh -= 1 + noise * 0.035f;                        // slightly uneven, like a real engine
        synEnv = 1; synPop = 0.82f + 0.3f * fabsf(noise); synThump = 0;
      }
      float decay = 1 - f * 3.2f / SYN_RATE;                // each pop dies away before the next one
      synEnv *= decay;
      synThump += 2.6f * f / SYN_RATE;
      float pop = synEnv * synPop * (0.55f * noise + 0.9f * lsin(synThump));
      synProp += f * 0.5f / SYN_RATE; if (synProp >= 1) synProp -= 1;   // 2-blade prop at half the firing rate
      float prop = 0.32f * lsin(synProp) + 0.16f * lsin(2 * synProp + 0.3f) + 0.08f * lsin(3 * synProp + 0.7f);
      synRum += 0.02f * (noise - synRum);                   // low rumble
      float x = pop + prop + synRum * 0.6f;
      synLp1 += lpA * (x - synLp1);
      synLp2 += lpA * (synLp1 - synLp2);
      b[i] = (int16_t)constrain(synLp2 * a * 16000, -30000.0f, 30000.0f);
    }
    synF = f1; synA = a1; synW = tgtW;
    M5.Speaker.playRaw(b, SYN_N, SYN_RATE, false, 1, CH_ENGINE, false);
  }
}
static void feedWind(float level) {
  M5.Speaker.setChannelVolume(CH_WIND, (uint8_t)(constrain(level, 0.0f, 1.0f) * 110));
  while (M5.Speaker.isPlaying(CH_WIND) < 2) M5.Speaker.playRaw(windNoise, 1600, 16000, false, 1, CH_WIND, false);
}
static void stopFlySounds() { M5.Speaker.stop(CH_ENGINE); M5.Speaker.stop(CH_WIND); M5.Speaker.stop(CH_FX); }

// ======================================================================= HUD: gauges and mini-map
static void drawDial(int cx, int cy, int r, float frac, const char *label, const String &val) {
  canvas.fillCircle(cx, cy, r, (uint16_t)0x2945);
  canvas.drawCircle(cx, cy, r, TFT_WHITE);
  for (int i = 0; i <= 6; i++) {
    float a = (-135 + i * 45) * DEG_TO_RAD;
    canvas.drawLine(cx + sinf(a) * (r - 4), cy - cosf(a) * (r - 4), cx + sinf(a) * (r - 1), cy - cosf(a) * (r - 1), TFT_WHITE);
  }
  canvas.setFont(&fonts::Font0);
  canvas.setTextDatum(middle_center);
  canvas.setTextColor(TFT_LIGHTGREY);
  canvas.drawString(label, cx, cy - r / 2 + 1);
  canvas.setTextColor(TFT_WHITE);
  canvas.drawString(val, cx, cy + r / 2);
  float a = (-135 + 270 * constrain(frac, 0.0f, 1.0f)) * DEG_TO_RAD;
  canvas.drawWideLine(cx, cy, cx + sinf(a) * (r - 5), cy - cosf(a) * (r - 5), 1.2f, (uint16_t)0xFBE0);
  canvas.fillCircle(cx, cy, 2, TFT_WHITE);
}

// Mini-map in the bottom-right corner: the whole map, north up, the plane as an arrow, home as a dot.
static void drawMiniMap(float pu, float pv, float th, float homeU, float homeV) {
  const int S = 64, X0 = W - S - 4, Y0 = H - S - 4;
  const uint16_t *img = gMap == MAP_BAY ? bay_minimap : nycMini;
  uint16_t *fb = (uint16_t *)canvas.getBuffer();
  for (int y = 0; y < S; y++) {
    uint16_t *row = fb + (Y0 + y) * W + X0;
    for (int x = 0; x < S; x++) row[x] = __builtin_bswap16(img[y * S + x]);
  }
  canvas.drawRect(X0 - 1, Y0 - 1, S + 2, S + 2, TFT_WHITE);
  auto toMini = [&](float u, float v, float &mx, float &my) {
    if (gMap == MAP_NYC) { u = wrapU(u) + U_SPAN / 2; v = wrapV(v); }
    mx = X0 + constrain(u / spanU, 0.0f, 1.0f) * (S - 1);
    my = Y0 + (1 - constrain(v / spanV, 0.0f, 1.0f)) * (S - 1);
  };
  float hx, hy; toMini(homeU, homeV, hx, hy);
  canvas.fillCircle(hx, hy, 2, TFT_YELLOW);
  float mx, my; toMini(pu, pv, mx, my);
  float s = sinf(th), c = cosf(th);
  canvas.fillTriangle(mx + s * 5, my - c * 5, mx - s * 3 + c * 3, my + c * 3 + s * 3, mx - s * 3 - c * 3, my + c * 3 - s * 3, TFT_RED);
  canvas.drawTriangle(mx + s * 5, my - c * 5, mx - s * 3 + c * 3, my + c * 3 + s * 3, mx - s * 3 - c * 3, my + c * 3 - s * 3, TFT_WHITE);
}

// ======================================================================= USB commands (screenshots, testing)
// Over the USB serial port (tools/screenshot.py): 'S' = send the screen (header "SHOT", width, height,
// then RGB565 big-endian pixels), 'I' = one line of info, '1'..'6' = jump to a viewpoint, 'P' = pause,
// 'n' / 'b' = start New York / Bay Area from the picker, 'x' = back to the picker.
static float fpsNow = 0;
struct ViewPoint { float u, v, h, th; };
static ViewPoint pendingView; static bool viewPending = false, paused = false;
static int serialStart = -1; static bool serialExit = false;   // 'n' / 'b' = fly New York / Bay Area, 'x' = back
static void sendScreen() {
  Serial.write((const uint8_t *)"SHOT", 4);
  uint16_t wh[2] = {(uint16_t)W, (uint16_t)H};
  Serial.write((const uint8_t *)wh, 4);
  Serial.write((const uint8_t *)canvas.getBuffer(), W * H * 2);
  Serial.flush();
}
static void viewPoint(int n) {                           // handy places for screenshots
  struct LL { float lat, lon, ft, hdg; };
  // lat, lon, altitude in units x 1000, heading
  static const LL bay[] = {{37.8093f, -122.4863f, 500, 70}, {37.8030f, -122.3880f, 800, 225}, {37.6101f, -122.3490f, 400, 298},
                           {37.7911f, -122.3731f, 600, 315}, {37.7540f, -122.4382f, 1000, 270}, {37.8350f, -122.4150f, 1200, 200}};
  static const LL nyc[] = {{0, 1.0f, 900, 0}, {0, 12, 1600, 10}, {0, 20, 700, 160}, {0, 30, 600, 180}, {0, 4, 3800, 20}, {0, 26, 1200, 90}};
  n = constrain(n, 1, 6) - 1;
  if (gMap == MAP_BAY) {
    const float KX = BAY_SPAN_U / (-121.5f + 123.2f), KY = BAY_SPAN_V / (38.36f - 36.98f);
    const LL &p = bay[n];
    pendingView = {(p.lon + 123.2f) * KX, (p.lat - 36.98f) * KY, p.ft / 1000.0f, p.hdg * DEG_TO_RAD};  // p.ft = units x 1000
  } else {
    const LL &p = nyc[n];
    pendingView = {p.lat - 2.5f, p.lon, p.ft / 1000.0f, p.hdg * DEG_TO_RAD};
  }
  viewPending = true;
}
static void pollSerial(float pu = 0, float pv = 0, float ph = 0, float th = 0) {
  while (Serial.available()) {
    int c = Serial.read();
    if (c == 'S') sendScreen();
    else if (c == 'I') Serial.printf("map=%s u=%.2f v=%.2f alt=%.2f hdg=%.0f fps=%.1f psram_free=%u\n", MAP_NAME[gMap], pu, pv,
                                     ph, th * RAD_TO_DEG, fpsNow, (unsigned)ESP.getFreePsram());
    else if (c >= '1' && c <= '6') viewPoint(c - '0');
    else if (c == 'P') paused = !paused;
    else if (c == 'n') serialStart = MAP_NYC;
    else if (c == 'b') serialStart = MAP_BAY;
    else if (c == 'x') serialExit = true;
  }
}

// ======================================================================= the flight

static void runFlight(Preferences &prefs) {
  const bool bay = gMap == MAP_BAY;
  const char *bestKey = bay ? "fly_best_bay" : "fly_best";
  int best = prefs.getInt(bestKey, 0);
  bool showMini = prefs.getBool("fly_mini", true);
  if (bay) { spanU = BAY_SPAN_U; spanV = BAY_SPAN_V; wrapMap = false; buildCityBay(); }
  else { spanU = U_SPAN; spanV = V_SPAN; wrapMap = true; buildCityNyc(); }
  initFlySounds();
  waitRelease();
  auto rnd = [](float a, float b) { return a + (b - a) * (esp_random() % 1000) / 1000.0f; };
  static uint16_t skyLut[240 + 160];

  // where the flight starts: the Queens runway, or SFO's longest runway (28R), east end, facing west
  float startU = RWY_U, startV = RWY_V0 + 0.6f - PLANE_Z, startTh = 0;
  if (bay) {
    const BayAirport *sfo = nullptr;
    for (const BayAirport &a : bay_airports) if (!strcmp(a.code, "SFO")) sfo = &a;
    if (sfo) {
      const BayRunway *rw = &bay_runways[sfo->r0];
      for (int i = 0; i < sfo->nr; i++) {
        const BayRunway &r = bay_runways[sfo->r0 + i];
        auto len = [](const BayRunway &x) { return hypotf(x.u1 - x.u0, x.v1 - x.v0); };
        if (len(r) > len(*rw)) rw = &r;
      }
      bool east0 = rw->u0 > rw->u1;
      float su = east0 ? rw->u0 : rw->u1, sv = east0 ? rw->v0 : rw->v1, eu = east0 ? rw->u1 : rw->u0, ev = east0 ? rw->v1 : rw->v0;
      startTh = atan2f(eu - su, ev - sv);
      startU = su + sinf(startTh) * (0.6f - PLANE_Z); startV = sv + cosf(startTh) * (0.6f - PLANE_Z);
    }
  }

  while (true) {
    // camera position (pu, pv), heading th (0 = north / up the map, clockwise), altitude ph
    float th = startTh, pu = startU, pv = startV, ph = GROUND_H, climb = 0, bank = 0, speed = 0, dist = 0;
    float ringX = 0, ringH = 1.2f;
    int lives = 3, bonus = 0, rings = 0, landings = 0;
    int phase = 0;                                    // 0 = takeoff roll, 1 = flying, 2 = landed, rolling out
    uint32_t hurtUntil = 0, start = millis(), readySince = 0, lastWarn = 0, stoppedAt = 0, msgUntil = 0, puffUntil = 0;
    uint32_t frames = 0, fpsT0 = millis();
    int home = bay ? nearestAirport(pu, pv) : 0;
    const char *msg = nullptr;
    const int NO = 10;
    FlyObj obj[NO];
    auto spawn = [&](FlyObj &o, float z, float x) {
      float fu = sinf(th), fv = cosf(th), ru = cosf(th), rv = -sinf(th);
      o.u = wrapU(pu + fu * z + ru * x); o.v = wrapV(pv + fv * z + rv * x); o.done = false;
    };
    for (int i = 0; i < NO; i++) {
      obj[i].kind = i < 3 ? 0 : i == 3 ? 1 : i < 6 ? 2 : 3;
      if (obj[i].kind == 0) { spawn(obj[i], 14 + i * 4.5f, 0); obj[i].h = 1.2f; }
      else if (obj[i].kind == 1) { spawn(obj[i], 22, rnd(-1, 1)); obj[i].h = rnd(0.6f, 2.5f); }
      else if (obj[i].kind == 2) { spawn(obj[i], rnd(16, 26), rnd(-2, 2)); obj[i].h = rnd(0.5f, 2.4f); }
      else { spawn(obj[i], rnd(-8, 16), rnd(-12, 12)); obj[i].h = rnd(CLOUD_LO, CLOUD_HI); }
    }
    auto doCrash = [&](bool splash) {                // fireball (or splash), lose a life, respawn in the air
      M5.Speaker.stop(CH_ENGINE); M5.Speaker.stop(CH_WIND);
      if (crashSnd) M5.Speaker.playRaw(crashSnd, CRASH_LEN, splash ? 24000 : 16000, false, 1, CH_FX, true);
      int cx = W / 2, cy = H - 50;
      for (int f = 0; f < 28; f++) {
        int r = 6 + f * 3;
        if (splash) {
          canvas.fillCircle(cx, cy, r, f % 2 ? (uint16_t)0xFFFF : (uint16_t)0x9EDF);
          for (int d = 0; d < 6; d++) canvas.fillCircle(cx + (int)(cosf(d + f * 0.1f) * r * 1.2f), cy - (int)(fabsf(sinf(d * 1.7f)) * r * 1.4f), 4, TFT_WHITE);
        } else {
          canvas.fillCircle(cx, cy, r, (uint16_t)0x4208);
          canvas.fillCircle(cx, cy, r * 3 / 4, TFT_RED);
          canvas.fillCircle(cx, cy, r / 2, TFT_ORANGE);
          canvas.fillCircle(cx, cy, r / 4, TFT_YELLOW);
        }
        canvas.pushSprite(0, 0);
        delay(30);
      }
      lives--;
      ph = 2.3f; climb = 0; bank = 0; speed = 1.0f; hurtUntil = millis() + 2000;  // above the ordinary towers
      synA = 0;
    };
    float nx, ny, nz;
    readAccel(nx, ny, nz);
    while (lives > 0) {
      M5.update();
      if (holdBack() || serialExit) { serialExit = false; stopFlySounds(); return; }
      feedEngine();
      if (BtnPrev.wasClicked()) { readAccel(nx, ny, nz); beep(660, 40); }  // re-level
      if (BtnNext.wasClicked()) { showMini = !showMini; prefs.putBool("fly_mini", showMini); beep(880, 30); }
      if (viewPending) {                              // jump to a viewpoint (USB command)
        viewPending = false; pu = pendingView.u; pv = pendingView.v; ph = pendingView.h; th = pendingView.th;
        phase = 1; climb = 0; bank = 0; speed = 1.2f; hurtUntil = millis() + 3000;
        readAccel(nx, ny, nz);
      }
      bool boost = BtnOk.isPressed() && phase == 1;
      float ax, ay, az;
      readAccel(ax, ay, az);
      float steer = constrain((ax - nx) * -2.2f, -1.0f, 1.0f);              // same sign as Road Racer
      // Forward/back tilt as an angle around the screen's x axis, relative to how it was held at the start
      // (or at the last re-level), so it works the same held flat, upright or anywhere in between.
      float dAng = atan2f(ay, az) - atan2f(ny, nz);
      if (dAng > PI) dAng -= 2 * PI; else if (dAng < -PI) dAng += 2 * PI;
      float pitch = constrain(dAng * 1.8f * PITCH_SIGN, -1.0f, 1.0f);       // + = nose up (tilt forward)
      if (paused) { steer = 0; pitch = climb; }
      float fu = sinf(th), fv = cosf(th), ru = cosf(th), rv = -sinf(th);
      float planeU = pu + fu * PLANE_Z, planeV = pv + fv * PLANE_Z;
      uint8_t under = groundKind(planeU, planeV);
      bool overAirport = under == G_RUNWAY || under == G_FIELD;

      // --- flight model ---
      const char *hint = nullptr;
      if (paused) {
      } else if (phase == 0) {                        // takeoff roll
        speed = min(0.85f, speed + 0.007f);
        climb += (0 - climb) * 0.2f; bank += (0 - bank) * 0.2f;
        th += steer * 0.012f * speed;                 // a little nose-wheel steering
        if (speed >= 0.8f) {
          if (!readySince) readySince = millis();
          hint = "Tilt forward to take off!";
          float want = millis() - readySince > 4000 ? 0.6f : pitch;
          if (want > 0.25f) { phase = 1; climb = want; readySince = 0; beep(523, 60); delay(20); beep(659, 60); delay(20); beep(784, 90); }
        } else hint = landings ? "Here we go again..." : "Engine on...";
      } else if (phase == 1) {
        climb += (pitch - climb) * 0.15f;
        bank += (steer - bank) * 0.12f;
        th += bank * 0.035f * (0.5f + speed * 0.5f);  // banking turns the plane
        float cruise = min(2.0f, 1.0f + (millis() - start) / 90000.0f);
        float target = cruise + (boost ? 0.7f : 0) - climb * 0.35f;
        speed += (target - speed) * 0.03f;
        float strain = (ph > CEILING - 0.6f && climb > 0) ? (CEILING - ph) / 0.6f : 1.0f;  // thin air up high
        ph = min(CEILING, ph + climb * 0.035f * (0.4f + speed * 0.6f) * strain);
        if (ph > CEILING - 0.4f) hint = "Too high!";
        if (ph <= GROUND_H) {                         // touchdown: landing or crash?
          bool aligned = fabsf(sinf(th - runwayHeadingNear(planeU, planeV))) < 0.7f;  // within ~45 degrees of a runway
          bool gentle = climb > -0.5f;
          if (overAirport && aligned && gentle) {
            bool onRunway = under == G_RUNWAY;
            phase = 2; ph = GROUND_H; climb = 0; landings++;
            bonus += onRunway ? 100 : 50; lives = min(3, lives + 1);
            msg = onRunway ? "Perfect landing! +100" : "Bumpy landing! +50"; msgUntil = millis() + 3000;
            const float n[] = {659, 784, 1047, 1319}; for (float f : n) { beep(f, 70); delay(80); }
          } else if (millis() > hurtUntil) {
            doCrash(under == G_WATER);
          } else ph = GROUND_H + 0.01f;
        }
        if (!wrapMap) {                               // the Bay Area has edges: turn back towards it
          float out = max(max(-planeU, planeU - spanU), max(-planeV, planeV - spanV));
          if (out > 0) {
            if (!hint) hint = "Turn back!";
            if (out > 6) {
              float want = atan2f(spanU / 2 - planeU, spanV / 2 - planeV), d = want - th;
              d -= 2 * PI * roundf(d / (2 * PI));
              th += constrain(d, -0.03f, 0.03f);
            }
          }
        }
      } else {                                        // landed: roll out, then take off again
        speed = max(0.0f, speed - 0.012f);
        bank += (0 - bank) * 0.2f; climb += (0 - climb) * 0.2f;
        th += steer * 0.012f * speed;
        if (speed == 0 && !stoppedAt) stoppedAt = millis();
        if (stoppedAt && millis() - stoppedAt > 1500) { phase = 0; stoppedAt = 0; }
      }
      if (phase == 1 && !paused) {
        for (int i = 0; i < nCity; i++) {
          const Bldg &bd = city[i];
          if (ph >= bd.h) continue;
          float bu = deltaU(bd.u - planeU), bv = deltaV(bd.v - planeV);
          if (fabsf(bu) < bd.s + 0.06f && fabsf(bv) < bd.s + 0.06f) {
            if (millis() > hurtUntil) { doCrash(false); break; }
          } else if (!hint) {
            float zb = bu * fu + bv * fv, xb = bu * ru + bv * rv;
            if (zb > 0 && zb < 2.5f && fabsf(xb) < bd.s + 0.35f) hint = "Watch out!";
          }
        }
      }
      float step = paused ? 0 : speed * (bay ? 0.145f : 0.09f);  // Bay: SFO to the Golden Gate in about a minute
      pu = wrapU(pu + fu * step); pv = wrapV(pv + fv * step);
      dist += step;
      if (bay && (frames % 20) == 0) home = nearestAirport(pu, pv);
      float homeU = bay ? bay_airports[home].u : RWY_U, homeV = bay ? bay_airports[home].v : (RWY_V0 + RWY_V1) / 2;

      // --- sounds ---
      float fog = max(0.0f, 1 - fabsf(ph - (CLOUD_LO + CLOUD_HI) / 2) / ((CLOUD_HI - CLOUD_LO) / 2));
      if (phase == 1) {
        float up = max(0.0f, climb), down = max(0.0f, -climb);
        // firing rate in Hz (4 cylinders: 2,400 rpm = 80 Hz): full power climbing, throttled back diving
        float hz = 72 + speed * 12 + (boost ? 12 : 0) + up * 30 - down * 22 - (ph > CEILING - 0.6f ? 6 : 0);
        float amp = 0.55f + speed * 0.08f + up * 0.3f + (boost ? 0.15f : 0) - down * 0.25f;
        float rush = constrain((down - 0.1f) * speed * 0.9f, 0.0f, 1.0f);  // air rushing past in a dive
        setEngine(hz, amp, rush);
      } else setEngine(38 + speed * 40, 0.4f + speed * 0.35f, 0);         // idle putter -> take-off power
      feedEngine();
      feedWind(phase == 1 ? synW * 0.9f + (boost ? 0.2f : 0) + ph / CEILING * 0.2f + fog * 0.5f + (millis() < puffUntil ? 0.6f : 0) : 0);
      bool lowWarn = phase == 1 && ph < 0.45f && !overAirport;
      if (lowWarn && millis() - lastWarn > 350) { beep(1200, 50); lastWarn = millis(); }
      if (phase == 1 && overAirport && ph < 0.8f && !hint) hint = "Landing... gently!";

      // --- rings, stars, birds, clouds (positions relative to the camera, in its frame) ---
      float farRing = 0;
      for (auto &o : obj) if (o.kind == 0) {
        float du = deltaU(o.u - pu), dv = deltaV(o.v - pv);
        farRing = max(farRing, du * fu + dv * fv);
      }
      for (auto &o : obj) {
        float du = deltaU(o.u - pu), dv = deltaV(o.v - pv);
        float zf = du * fu + dv * fv, xr = du * ru + dv * rv;
        float dx = fabsf(xr), dh = fabsf(o.h - ph);
        if (phase == 1 && !o.done && zf < PLANE_Z + 0.2f && zf > PLANE_Z - 0.2f) {
          if (o.kind == 0 && dx < 0.34f && dh < 0.34f) {
            o.done = true; rings++; bonus += 10; beep(1319, 50); delay(20); beep(1760, 80);
          } else if (o.kind == 1 && dx < 0.3f && dh < 0.3f) {
            o.done = true; o.h = -10; bonus += 25; beep(1568, 60);
          } else if (o.kind == 2 && dx < 0.25f && dh < 0.25f && millis() > hurtUntil) {
            o.done = true; lives--; hurtUntil = millis() + 1200; beep(110, 300);
          }
        }
        if (o.kind == 3 && phase == 1 && fabsf(zf - PLANE_Z) < 0.5f && dx < 0.8f && dh < 0.35f && millis() > puffUntil + 400)
          puffUntil = millis() + 250;                 // flew through a cloud puff: white flash + whoosh
        bool gone = o.kind == 3 ? (du * du + dv * dv > 20 * 20) : (zf < 0.6f || zf > FLY_FAR + 14 || dx > 14);
        if (gone && phase != 0) {
          if (o.kind == 0) {        // rings follow a gentle path ahead of you
            ringX = constrain(ringX + rnd(-0.7f, 0.7f), -1.2f, 1.2f);
            ringH = constrain(ringH + rnd(-0.6f, 0.6f), 0.5f, 5.0f);
            float z = max(FLY_FAR, farRing + 4.5f); spawn(o, z, ringX); o.h = ringH; farRing = z;
          } else if (o.kind == 1) { spawn(o, FLY_FAR + rnd(0, 8), rnd(-1.2f, 1.2f)); o.h = rnd(0.5f, 5.5f); }
          else if (o.kind == 2) { spawn(o, FLY_FAR + rnd(0, 10), rnd(-1.5f, 1.5f)); o.h = rnd(0.4f, 2.5f); }
          else { spawn(o, rnd(10, 18), rnd(-12, 12)); o.h = rnd(CLOUD_LO, CLOUD_HI); }
        }
      }

      // --- draw ---
      float B = bank * 0.9f, roll = -B * 0.6f, cr = cosf(roll), sr = sinf(roll);
      float cx = W / 2.0f, cy = H / 2.0f;
      float hy = H * 0.42f + climb * 35;                                     // nose up = horizon drops
      float camH = ph + CAM_UP, k = W * 0.45f, invk = 1 / k, camHk = camH * k;
      float z1 = 6 + ph * 1.5f, z2 = 10 + ph * 2.5f;                         // hazier further away / higher
      float z3 = bay ? 30 + ph * 8 : FLY_FAR + 4 + ph * 3;
      float alt = ph / CEILING;
      for (int i = 0; i < 400; i++) {                                         // sky gets deeper blue up high
        int y = i - 160;
        float t = constrain((y - (hy - 140)) / 140.0f, 0.0f, 1.0f);
        uint8_t r = (uint8_t)((60 + 140 * t) * (1 - 0.55f * alt)), g = (uint8_t)((130 + 90 * t) * (1 - 0.35f * alt)), b = (uint8_t)(255 * (1 - 0.15f * alt));
        skyLut[i] = __builtin_bswap16(lgfx::color565(r, g, b));
      }
      uint16_t hazeC = __builtin_bswap16(lgfx::color565(180, 205, 232));
      uint16_t cloudTop = 0xFFFF, cloudUnder = __builtin_bswap16(lgfx::color565(196, 202, 214)),
               cloudFar = __builtin_bswap16(lgfx::color565(214, 224, 240));
      bool belowDeck = camH < CLOUD_LO - 0.05f, aboveDeck = camH > CLOUD_HI + 0.05f;
      float hcl = CLOUD_LO - camH, topRatio = (camH - CLOUD_HI) / camH, zCloudMax = z3 * 1.3f;
      uint16_t *fb = (uint16_t *)canvas.getBuffer();
      for (int y = 0; y < H; y++) {
        if (y == H / 2) feedEngine();                                      // keep the engine sound fed mid-frame
        float xp = -cx * cr + (y - cy) * sr, yp = cx * sr + (y - cy) * cr + cy;  // un-rolled coords at x = 0
        uint16_t *row = fb + y * W;
        for (int x = 0; x < W; x++, xp += cr, yp -= sr) {
          float dy = yp - hy;
          if (dy < 0.5f) {
            int i = (int)yp + 160;
            uint16_t c = skyLut[i < 0 ? 0 : i > 399 ? 399 : i];
            if (belowDeck && dy < -0.5f) {                                 // cloud ceiling overhead
              float zc = hcl * k / -dy;
              if (zc < zCloudMax) {
                float lat = xp * zc * invk;
                if (cloudAt(pu + fu * zc + ru * lat, pv + fv * zc + rv * lat)) c = zc > z2 ? cloudFar : cloudUnder;
              }
            }
            row[x] = c; continue;
          }
          float z = camHk / dy;
          if (aboveDeck) {                                                 // sea of clouds below you
            float zc = z * topRatio;
            if (zc < zCloudMax) {
              float lat = xp * zc * invk;
              if (cloudAt(pu + fu * zc + ru * lat, pv + fv * zc + rv * lat)) { row[x] = zc > z2 ? cloudFar : cloudTop; continue; }
            }
          }
          if (z > z3) { row[x] = hazeC; continue; }
          float lat = xp * z * invk;
          float u = pu + fu * z + ru * lat, v = pv + fv * z + rv * lat;
          int lv = z > z2 ? 2 : z > z1 ? 1 : 0;
          if (bay) {
            row[x] = bayPal[lv][baySample(u, v, lv == 2)];
          } else {
            int tx = ((int)((u + U_SPAN / 2) * TU + 16384)) & (TEX - 1), ty = ((int)(v * TV + 16384)) & (TEX - 1);
            row[x] = mapPal[lv][nycMap ? nycMap[ty * TEX + tx] : M_BORO];
          }
        }
      }
      feedEngine();
      auto toScreen = [&](float sxu, float syu, int &X, int &Y) {             // un-rolled -> rolled screen
        X = (int)(cx + (sxu - cx) * cr - (syu - cy) * sr);
        Y = (int)(cy + (sxu - cx) * sr + (syu - cy) * cr);
      };
      { int X, Y; toScreen(cx, hy + camHk / PLANE_Z, X, Y);                   // shadow shows your height
        int sw = max(5, (int)(40 - ph * 6));
        if (Y < H + 10) canvas.fillEllipse(X, Y, sw, max(2, sw / 5), (uint16_t)0x2104); }
      auto proj = [&](float du, float dv, float hh, int &X, int &Y) {       // world offset -> screen
        float z = du * fu + dv * fv;
        if (z < 0.2f) return false;
        float sc = k / z;
        toScreen(cx + (du * ru + dv * rv) * sc, hy + (camH - hh) * sc, X, Y);
        return true;
      };
      if (bay) {                                                             // suspension bridge cables
        for (const BayCable &cb : bay_cables) {
          float du0 = bay_cable_pts[cb.p0].u - pu, dv0 = bay_cable_pts[cb.p0].v - pv;
          if (du0 * du0 + dv0 * dv0 > (FLY_FAR + 20) * (FLY_FAR + 20)) continue;
          for (int s = 0; s + 1 < cb.n; s++) {
            const BayCablePt &a = bay_cable_pts[cb.p0 + s], &b = bay_cable_pts[cb.p0 + s + 1];
            bool sag = a.h > BAY_DECK_H * 1.6f && b.h > BAY_DECK_H * 1.6f; // between two towers: hangs low
            const int NS = sag ? 12 : 1;
            int px = 0, py = 0; bool pok = false;
            for (int q = 0; q <= NS; q++) {
              float t = (float)q / NS, u = a.u + (b.u - a.u) * t, v = a.v + (b.v - a.v) * t;
              float hh = a.h + (b.h - a.h) * t;
              if (sag) hh = BAY_DECK_H * 1.1f + (hh - BAY_DECK_H * 1.1f) * (2 * t - 1) * (2 * t - 1);
              int X, Y; bool ok = proj(u - pu, v - pv, hh, X, Y);
              if (ok && pok) {
                canvas.drawLine(px, py, X, Y, cb.c);
                float zq = (u - pu) * fu + (v - pv) * fv;
                if (zq < 5) canvas.drawLine(px + 1, py, X + 1, Y, cb.c);   // thicker up close
                if (sag && zq < 8 && (q & 1)) {                            // hangers down to the deck
                  int X2, Y2; if (proj(u - pu, v - pv, BAY_DECK_H, X2, Y2)) canvas.drawLine(X, Y, X2, Y2, cb.c);
                }
              }
              px = X; py = Y; pok = ok;
            }
          }
        }
      }
      int order[NO + NB_MAX]; float zs[NO + NB_MAX], xs[NO + NB_MAX], us[NB_MAX], vs[NB_MAX];
      int nv = 0;
      for (int i = 0; i < NO; i++) {
        float du = deltaU(obj[i].u - pu), dv = deltaV(obj[i].v - pv);
        zs[i] = du * fu + dv * fv; xs[i] = du * ru + dv * rv; order[nv++] = i;
      }
      for (int i = 0; i < nCity; i++) {
        float du = deltaU(city[i].u - pu), dv = deltaV(city[i].v - pv), z = du * fu + dv * fv, x = du * ru + dv * rv;
        if (z < -0.5f || z > (bay ? z3 + 4 : FLY_FAR + 8) || fabsf(x) > z * 1.4f + 1.5f) continue;
        us[i] = du; vs[i] = dv; zs[NO + i] = z; xs[NO + i] = x; order[nv++] = NO + i;
      }
      std::sort(order, order + nv, [&](int a, int b) { return zs[a] > zs[b]; });
      uint16_t haze565 = lgfx::color565(180, 205, 232);
      for (int oi = 0; oi < nv; oi++) {
        int i = order[oi];
        if (i >= NO) {                                                       // a building or landmark
          const Bldg &bd = city[i - NO];
          float du = us[i - NO], dv = vs[i - NO], sz = bd.s, hh = bd.h;
          float hz = zs[i] > z2 ? min(0.6f, (zs[i] - z2) / (z3 - z2)) : 0;
          uint16_t side = mix565(shade565(bd.c, 0.7f), haze565, hz), front = mix565(bd.c, haze565, hz),
                   roof = mix565(shade565(bd.c, 1.25f), haze565, hz), lines = shade565(front, 0.8f);
          if (bd.kind == 2) {                                                // pyramid (Transamerica)
            int ax, ay; if (!proj(du, dv, hh, ax, ay)) continue;
            auto tri = [&](float u1, float v1, float u2, float v2, uint16_t col) {
              int x1, y1, x2, y2;
              if (proj(u1, v1, 0, x1, y1) && proj(u2, v2, 0, x2, y2)) canvas.fillTriangle(x1, y1, x2, y2, ax, ay, col);
            };
            if (du + sz < 0) tri(du + sz, dv - sz, du + sz, dv + sz, side);
            if (du - sz > 0) tri(du - sz, dv + sz, du - sz, dv - sz, side);
            if (dv + sz < 0) tri(du - sz, dv + sz, du + sz, dv + sz, front);
            if (dv - sz > 0) tri(du + sz, dv - sz, du - sz, dv - sz, front);
            int x1, y1; if (proj(du, dv, hh + 0.06f, x1, y1)) canvas.drawLine(ax, ay, x1, y1, front);
            continue;
          }
          auto face = [&](float u1, float v1, float u2, float v2, uint16_t col) {
            int x1, y1, x2, y2, x3, y3, x4, y4;
            if (!proj(u1, v1, 0, x1, y1) || !proj(u2, v2, 0, x2, y2) || !proj(u2, v2, hh, x3, y3) || !proj(u1, v1, hh, x4, y4)) return;
            canvas.fillTriangle(x1, y1, x2, y2, x3, y3, col);
            canvas.fillTriangle(x1, y1, x3, y3, x4, y4, col);
            int floors = bd.kind >= 3 ? 0 : abs(y1 - y4) / 7;                // floor lines on the near ones
            if (floors >= 4) for (int f = 1; f < min(floors, 24); f++) {
              float t = f / (float)min(floors, 24);
              canvas.drawLine(x1 + (x4 - x1) * t, y1 + (y4 - y1) * t, x2 + (x3 - x2) * t, y2 + (y3 - y2) * t, lines);
            }
          };
          if (du + sz < 0) face(du + sz, dv - sz, du + sz, dv + sz, side);
          if (du - sz > 0) face(du - sz, dv + sz, du - sz, dv - sz, side);
          if (dv + sz < 0) face(du - sz, dv + sz, du + sz, dv + sz, front);
          if (dv - sz > 0) face(du + sz, dv - sz, du - sz, dv - sz, front);
          if (camH > hh) {
            int x1, y1, x2, y2, x3, y3, x4, y4;
            if (proj(du - sz, dv - sz, hh, x1, y1) && proj(du + sz, dv - sz, hh, x2, y2) &&
                proj(du + sz, dv + sz, hh, x3, y3) && proj(du - sz, dv + sz, hh, x4, y4)) {
              canvas.fillTriangle(x1, y1, x2, y2, x3, y3, roof);
              canvas.fillTriangle(x1, y1, x3, y3, x4, y4, roof);
            }
          }
          if (bd.kind == 3) {                                                // bridge tower: cross beams
            for (float f : {0.45f, 0.75f, 0.97f}) {
              int x1, y1, x2, y2;
              if (proj(du - sz * 1.6f * ru, dv - sz * 1.6f * rv, hh * f, x1, y1) && proj(du + sz * 1.6f * ru, dv + sz * 1.6f * rv, hh * f, x2, y2))
                canvas.drawLine(x1, y1, x2, y2, front);
            }
          }
          if (bd.kind == 1 || bd.kind == 4) {                                // spire / antenna mast
            int x1, y1, x2, y2;
            float sp = bd.kind == 4 ? 0.25f : 0.4f;
            if (proj(du, dv, hh, x1, y1) && proj(du, dv, hh + sp, x2, y2)) {
              uint16_t c = bd.kind == 4 ? (uint16_t)0xFFFF : front;
              canvas.drawLine(x1, y1, x2, y2, c); canvas.drawLine(x1 + 1, y1, x2 + 1, y2, c);
            }
          }
          continue;
        }
        auto &o = obj[i];
        if (zs[i] < 0.7f || zs[i] > FLY_FAR + 10 || o.h < 0) continue;
        float sc = k / zs[i];
        int sx, sy; toScreen(cx + xs[i] * sc, hy + (camH - o.h) * sc, sx, sy);
        if (sx < -90 || sx > W + 90 || sy < -90 || sy > H + 90) continue;
        if (o.kind == 0) {
          int r = (int)(0.38f * sc), t = max(1, (int)(0.05f * sc));
          for (int j = 0; j < t; j++) canvas.drawCircle(sx, sy, r - j, o.done ? TFT_GREEN : TFT_ORANGE);
        } else if (o.kind == 1) {
          drawStar(sx, sy, max(2, (int)(0.12f * sc)), TFT_GOLD);
        } else if (o.kind == 2) {
          float flap = sinf(millis() / 90.0f + i) * 0.5f, s = 0.14f * sc;
          fillBar(sx - s * 0.5f, sy, s * 0.5f, max(1.0f, s * 0.12f), 0.4f + flap + roll, 0x2104);
          fillBar(sx + s * 0.5f, sy, s * 0.5f, max(1.0f, s * 0.12f), -0.4f - flap + roll, 0x2104);
        } else {
          int r = max(2, (int)(0.45f * sc));
          canvas.fillCircle(sx - r, sy, r, TFT_WHITE); canvas.fillCircle(sx + r, sy, r, TFT_WHITE);
          canvas.fillCircle(sx, sy - r / 2, r + r / 3, TFT_WHITE);
        }
      }
      if (millis() < puffUntil) fog = 1;                                      // inside a cloud puff
      if (fog > 0.15f) {                                                      // inside the cloud layer
        int stepY = fog > 0.75f ? 1 : fog > 0.45f ? 2 : 3;
        for (int y = (millis() / 40) % stepY; y < H; y += stepY) canvas.drawFastHLine(0, y, W, TFT_WHITE);
      }
      bool blink = millis() < hurtUntil && (millis() / 100) % 2;
      if (!blink) {
        int X, Y; toScreen(cx, hy + CAM_UP * k / PLANE_Z - 4, X, Y);
        drawPlane(X, Y, B * 0.4f, phase == 1 ? climb : 0, phase != 1 || ph < 0.6f, boost);
      }

      // --- HUD: score, lives, compass with an arrow home, speed and altitude dials, mini-map ---
      int score = (int)(dist * 2) + bonus;
      canvas.setFont(&fonts::FreeSansBold9pt7b);
      canvas.setTextDatum(top_left);
      canvas.setTextColor(TFT_WHITE);
      canvas.drawString(String(score), 6, 4);
      for (int i = 0; i < lives; i++) canvas.fillCircle(W - 12 - i * 16, 12, 5, TFT_RED);
      {
        int ccx = W / 2, ccy = 17, cr2 = 13;
        canvas.fillCircle(ccx, ccy, cr2, (uint16_t)0x2945);
        canvas.drawCircle(ccx, ccy, cr2, TFT_WHITE);
        float na = -th;                                                       // north relative to the nose
        canvas.setFont(&fonts::Font0);
        canvas.setTextDatum(middle_center);
        canvas.drawString("N", ccx + (int)(sinf(na) * (cr2 - 5)), ccy - (int)(cosf(na) * (cr2 - 5)));
        float du = deltaU(homeU - pu), dv = deltaV(homeV - pv);
        float ha = atan2f(du * ru + dv * rv, du * fu + dv * fv);              // home, relative to the nose
        int hx = ccx + (int)(sinf(ha) * (cr2 + 6)), hy2 = ccy - (int)(cosf(ha) * (cr2 + 6));
        canvas.fillTriangle(hx + (int)(sinf(ha) * 5), hy2 - (int)(cosf(ha) * 5),
                            hx + (int)(cosf(ha) * 4), hy2 + (int)(sinf(ha) * 4),
                            hx - (int)(cosf(ha) * 4), hy2 - (int)(sinf(ha) * 4), TFT_YELLOW);
        if (bay) {                                                            // which airport the arrow points to
          canvas.setTextColor(TFT_YELLOW);
          canvas.drawString(*bay_airports[home].code ? bay_airports[home].code : "Airport", ccx + 34, ccy);
        }
      }
      const float ftPerUnit = bay ? BAY_FT_PER_UNIT : 1000.0f;
      int mph = (int)(speed * 100 + 0.5f), ft = max(0, (int)((ph - GROUND_H) * ftPerUnit / 50) * 50);
      drawDial(25, H - 25, 21, mph / 300.0f, "MPH", String(mph));
      drawDial(25, H - 72, 21, ft / ((CEILING - GROUND_H) * ftPerUnit), "FT", String(ft));
      if (showMini) drawMiniMap(pu + fu * PLANE_Z, pv + fv * PLANE_Z, th, homeU, homeV);
      if (lowWarn && (millis() / 250) % 2) hint = "PULL UP!";
      if (msg && millis() < msgUntil) hint = msg;
      if (hint) {
        canvas.setFont(&fonts::FreeSansBold9pt7b);
        canvas.setTextDatum(top_center);
        canvas.setTextColor(TFT_BLACK); canvas.drawString(hint, W / 2 + 1, 41);
        canvas.setTextColor(TFT_WHITE); canvas.drawString(hint, W / 2, 40);
      }
      canvas.pushSprite(0, 0);
      pollSerial(pu, pv, ph, th);
      frames++;
      if (millis() - fpsT0 > 2000) { fpsNow = frames * 1000.0f / (millis() - fpsT0); frames = 0; fpsT0 = millis(); }
      if (lives == 0) {
        stopFlySounds();
        bool record = score > best;
        if (record) { best = score; prefs.putInt(bestKey, best); }
        canvas.fillScreen(TFT_BLACK);
        canvas.setTextDatum(middle_center);
        canvas.setFont(&fonts::FreeSansBold18pt7b);
        canvas.setTextColor(record ? TFT_GOLD : TFT_WHITE);
        if (canvas.textWidth(record ? "NEW RECORD!" : "Game over") > W - 8) canvas.setFont(&fonts::FreeSansBold12pt7b);
        canvas.drawString(record ? "NEW RECORD!" : "Game over", W / 2, H / 2 - 45);
        canvas.setFont(&fonts::FreeSansBold12pt7b);
        canvas.setTextColor(TFT_WHITE);
        canvas.drawString(String("Score: ") + score, W / 2, H / 2);
        canvas.setFont(&fonts::FreeSans9pt7b);
        canvas.drawString(String("Rings: ") + rings + "  Landings: " + landings, W / 2, H / 2 + 28);
        canvas.drawString(String("Best: ") + best, W / 2, H / 2 + 50);
        canvas.drawString("OK: again   hold < + >: maps", W / 2, H - 16);
        canvas.pushSprite(0, 0);
        if (record) { const float n[] = {784, 988, 1175, 1568}; for (float f : n) { beep(f, 110); delay(130); } }
        else { beep(392, 150); delay(170); beep(262, 300); }
      }
    }
    waitRelease();
    while (true) {
      M5.update();
      if (holdBack()) return;
      pollSerial();
      if (serialExit) { serialExit = false; return; }
      if (BtnOk.wasReleased()) break;
      delay(10);
    }
  }
}

// ======================================================================= map picker
static void drawPicker(int sel, Preferences &prefs) {
  canvas.fillScreen((uint32_t)0x2B6CB0);
  canvas.setTextDatum(top_center);
  canvas.setFont(&fonts::FreeSansBold12pt7b);
  canvas.setTextColor(TFT_WHITE);
  canvas.drawString("Sky Flyer", W / 2, 6);
  const int S = 128, X0 = (W - S) / 2, Y0 = 38;            // the map itself, at 2x
  const uint16_t *img = sel == MAP_BAY ? bay_minimap : nycMini;
  uint16_t *fb = (uint16_t *)canvas.getBuffer();
  for (int y = 0; y < S; y++)
    for (int x = 0; x < S; x++) fb[(Y0 + y) * W + X0 + x] = __builtin_bswap16(img[(y / 2) * 64 + x / 2]);
  canvas.drawRect(X0 - 2, Y0 - 2, S + 4, S + 4, TFT_WHITE);
  canvas.drawRect(X0 - 3, Y0 - 3, S + 6, S + 6, TFT_WHITE);
  for (int s : {-1, 1}) {                                    // arrows
    int ax = W / 2 + s * (S / 2 + 22), ay = Y0 + S / 2;
    canvas.fillTriangle(ax + s * 10, ay, ax - s * 6, ay - 14, ax - s * 6, ay + 14, TFT_WHITE);
  }
  canvas.setFont(&fonts::FreeSansBold12pt7b);
  canvas.drawString(MAP_NAME[sel], W / 2, Y0 + S + 8);
  canvas.setFont(&fonts::FreeSans9pt7b);
  canvas.setTextColor((uint32_t)0xD6E8FF);
  canvas.drawString(String("Best: ") + prefs.getInt(sel == MAP_BAY ? "fly_best_bay" : "fly_best", 0), W / 2, Y0 + S + 34);
  canvas.setFont(&fonts::Font0);
  canvas.setTextDatum(bottom_center);
  canvas.drawString("< > choose map    OK fly", W / 2, H - 4);
  canvas.pushSprite(0, 0);
}

void skyFlyerDrawPlane(M5Canvas &c, int cx, int cy, float bank, float pitch) {
  M5Canvas *old = gCanvas;
  gCanvas = &c;
  drawPlane(cx, cy, bank, pitch, false, false);
  gCanvas = old;
}

void skyFlyerRun(const SkyHost &h) {
  host = &h;
  gCanvas = hostCanvas(h);
  W = canvas.width(); H = canvas.height();
  Serial.begin(115200);
  Preferences prefs;
  prefs.begin(h.prefsNamespace ? h.prefsNamespace : "skyflyer");
  int sel = constrain(prefs.getInt("fly_map", MAP_NYC), 0, NMAPS - 1);
  buildNycMap();                                             // also makes the New York mini-map
  buildClouds();
  waitRelease();
  bool redraw = true;
  while (true) {
    M5.update();
    if (holdBack()) break;
    if (BtnPrev.wasClicked() || BtnNext.wasClicked()) { sel = (sel + 1) % NMAPS; beep(700, 30); redraw = true; }
    if (serialStart >= 0) { sel = serialStart; }
    if (BtnOk.wasClicked() || serialStart >= 0) {
      serialStart = -1;
      beep(1000, 60);
      prefs.putInt("fly_map", sel);
      gMap = sel;
      if (sel == MAP_BAY && !loadBayMap()) {
        loadingScreen("Not enough memory");
        delay(1500);
      } else {
        runFlight(prefs);
      }
      freeBayMap();                                          // 5 MB of PSRAM back for the other games
      M5.update();
      waitRelease();
      redraw = true;
    }
    if (redraw) { drawPicker(sel, prefs); redraw = false; }
    pollSerial();
    delay(15);
  }
  stopFlySounds();
  freeBayMap();
  prefs.end();
  waitRelease();
}
