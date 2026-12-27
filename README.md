# Sky Flyer

A tilt-to-fly plane game for the **M5Stack Chain Captain** (ESP32-S3, 240×240 screen, motion sensor).
Take off, fly anywhere, fly through rings, dodge birds, and land back on a runway.

Two maps:

- **New York**: a cartoon Manhattan with the Empire State, Central Park, the bridges and the Statue of Liberty.
- **San Francisco Bay Area**: built from real map data, from Bodega Bay to Gilroy and from the Pacific to
  Livermore. It has the Golden Gate and Bay bridges (with towers and cables), the other bay bridges, the
  San Francisco skyline, Sutro Tower poking through the fog, Alcatraz, freeways, and about 20 airports you can
  land at, with SFO, OAK and SJC drawn down to their taxiways.

All screenshots below were taken on the device.

| | | |
|:-:|:-:|:-:|
| <img src="docs/screens/picker_bay.png" width="240"> | <img src="docs/screens/golden_gate.png" width="240"> | <img src="docs/screens/downtown_sf.png" width="240"> |
| Pick a map | Golden Gate Bridge | San Francisco from the bay |
| <img src="docs/screens/bay_bridge.png" width="240"> | <img src="docs/screens/sutro_fog.png" width="240"> | <img src="docs/screens/sfo_takeoff.png" width="240"> |
| Bay Bridge | Sutro Tower in the fog | Take-off from SFO 28R |
| <img src="docs/screens/picker_nyc.png" width="240"> | <img src="docs/screens/nyc_takeoff.png" width="240"> | <img src="docs/bay_map_preview_mini.png" width="240"> |
| New York map | Take-off from Queens | The Bay Area map |

## How to play

| Do this | And this happens |
|---|---|
| Tilt left / right | Bank and turn |
| Tilt forward / back | Climb / dive |
| Hold **OK** | Boost |
| **◀** (PREV) | Re-level: "straight and level" becomes however you hold it now |
| **▶** (NEXT) | Show or hide the mini-map |
| Hold **◀ + ▶** | Back to the map picker (from the picker: sleep) |

On screen: score (top left), compass with a yellow arrow to the nearest airport (top), lives (top right),
speed and altitude dials (bottom left), and the mini-map (bottom right).

**Landing:** come in low and slow, lined up with a runway, and touch down gently. On the runway you get
+100 and a life back. On the airport grass it's a bumpy landing for +50. Anywhere else you crash.

**Sounds:** the engine is synthesized like a real piston engine, with exhaust pops at the firing rate and
a propeller buzz. It revs up when you climb and throttles back when you dive, while the wind rushes louder.

## Build and flash

You need [arduino-cli](https://arduino.github.io/arduino-cli/) with the M5Stack ESP32 core (3.3.x) and
M5Unified installed.

```sh
./build.sh            # compile
./build.sh upload     # compile and flash the Captain over USB
```

The game is an Arduino library (`src/`), so other firmware can include it. [KidGames](https://github.com/gatoravi/chain-captain-fun)
uses it as a git submodule. `SkyFlyer/SkyFlyer.ino` is the standalone sketch: it sets up the Captain and
handles sleep. Hold ◀ + ▶ on the map picker to sleep; any front button wakes it.

## Screenshots from the device

While the game runs, the Captain answers simple commands over USB serial:

```sh
./build.sh shot NAME                                  # save docs/screens/NAME.png
python3 tools/screenshot.py PORT out.png 1            # jump to viewpoint 1..6 first (paused), then shoot
python3 tools/screenshot.py PORT --info               # map, position, frame rate, free PSRAM
python3 tools/screenshot.py PORT --send b             # b / n = fly Bay Area / New York, x = back
```

## Rebuilding the Bay Area map

`src/bay_map_data.h` is generated and checked in, so you only need this to change the map.

```sh
tools/fetch_data.sh             # download land cover, elevation and OpenStreetMap data (~25 MB) into tools/cache
python3 tools/make_baymap.py    # build src/bay_map_data.h and docs/bay_map_preview*.png
python3 tools/preview_topdown.py 37.6195 -122.378 32 sfo.png   # check an area with the firmware's exact lookup
```

How the map works:

- **Coarse map.** A 2048×2048 grid (about 73 m per texel) of land classes from USGS land cover:
  downtown, city, suburb, park, forest, oak woodland, chaparral, golden grass, farms, marsh, water.
  Each class is lit by hill shading from the elevation data, so the hills read as hills.
- **Fine detail.** Each class has a 32×32 pattern of streets, roofs, trees or fields at 10 m per texel.
  The edges between coarse texels are roughened so they don't look like blocks.
- **Sharp tiles.** Airports (runways with markings, taxiways, aprons, terminals) and bridges are drawn at
  10 m per texel from OpenStreetMap.
- **3-D landmarks.** Bridge towers, suspension cables and skyscrapers are drawn on top.
- **Storage.** It's zlib-compressed (about 0.9 MB in flash) and inflated into PSRAM by the ESP32-S3's ROM
  when you pick the map, and freed when you leave.

Scale: 1 unit = 0.1 mile, so SFO to the Golden Gate is about a minute of flying.

## Credits and license

Code: MIT (see `LICENSE`). Map data: USGS NLCD (public domain), Terrain Tiles (Mapzen / USGS 3DEP and
others) and © OpenStreetMap contributors (ODbL). See `CREDITS.md`.
