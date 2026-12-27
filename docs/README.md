# Sky Flyer: project notes

What was built, the decisions behind it, and how to use and change it. Covers the Sky Flyer plane game
for the M5Stack Chain Captain and the KidGames changes made in the same session.
Updated 2026-12-27.

The repo's top-level `README.md` is the player and builder guide. These notes add the history and the
reasoning.

## Where things are

| What | Where |
|---|---|
| Sky Flyer code (public) | GitHub **gatoravi/sky-flyer**, checked out at `~/projects/sky-flyer` on the MacBook Pro |
| KidGames (public) | GitHub **gatoravi/chain-captain-fun**, at `~/projects/m5stack`. Sky Flyer is the git submodule `lib/sky-flyer` |
| Game code | `src/SkyFlyer.cpp`, `src/SkyFlyer.h` (an Arduino library) |
| Standalone firmware | `SkyFlyer/SkyFlyer.ino` |
| Bay Area map (generated, checked in) | `src/bay_map_data.h`, about 3.4 MB of C source, about 0.9 MB in flash |
| Map builder | `tools/make_baymap.py`, `tools/fetch_data.sh`, `tools/preview_topdown.py` |
| Downloaded map data (not in git) | `tools/cache/`: re-download with `tools/fetch_data.sh` |
| Screenshot tool | `tools/screenshot.py` (talks to the Captain over USB) |
| Screenshots | `docs/screens/` |

## What was built (2026-12-26/27)

| Change | Details |
|---|---|
| **Bay Area map** | Real geography from Bodega Bay to Gilroy and from a few miles off the Pacific to Livermore (the box reaches past Dublin because Gilroy is further east). It has hill shading, freeways, the Golden Gate, Bay, Richmond-San Rafael, San Mateo, Dumbarton, Carquinez and Benicia bridges, and about 20 airports. SFO, OAK, SJC, Moffett, Palo Alto, San Carlos, Hayward, Half Moon Bay, Livermore, Buchanan, Reid-Hillview, Napa and Gnoss Field are drawn with runway markings, and the big three with taxiways and terminals |
| **3-D landmarks** | Golden Gate towers and cables, Bay Bridge towers and cables (west span and the new east span tower), Salesforce Tower, Transamerica Pyramid, 181 Fremont, 555 California, Millennium Tower, Coit Tower, Sutro Tower, Alcatraz, Hoover Tower, Oracle Park, Levi's Stadium, the SFO control tower, and skyline clusters for SF, Oakland, San Jose, Berkeley and San Mateo |
| **Map picker** | When Sky Flyer starts, ◀ ▶ choose New York or Bay Area and OK flies. It remembers the last map and keeps a best score for each |
| **Start** | Bay Area: SFO runway 28R, east end, facing west. New York: the Queens runway, as before |
| **Landing** | Any runway on the map counts. "Lined up" is now checked against the nearest runway's real direction |
| **Dials** | Speed (mph) and altitude (ft) in the bottom-left corner |
| **Mini-map** | Bottom right: the whole map, your plane as a red arrow, the nearest airport as a yellow dot. ▶ hides or shows it, and the choice is saved. ◀ still re-levels |
| **Compass** | The yellow arrow points to the nearest airport, and on the Bay map the airport's code (SFO, OAK…) is shown beside it |
| **Engine sound** | Was a recorded propeller loop fed in slices, which sounded choppy and staticky. It's now synthesized: exhaust pops at the cylinder firing rate with small random variations, a propeller buzz, and a low-pass filter. It revs up when climbing, throttles back when diving, and the wind rushes louder in a dive. **The user hasn't heard this version yet** |
| **Screenshots from the device** | USB serial commands (see below). Every screenshot in the README came from the Captain |
| **Separate repo** | Sky Flyer moved out of KidGames into gatoravi/sky-flyer (public) as an Arduino library with a standalone sketch. KidGames includes it as a submodule, so both always run the same game |
| **KidGames voice meters** | Echo and Parrot show a live green/yellow/red level bar while listening. Parrot's bar has a white tick at the loudness needed to start listening, and a small bar sits in the corner of the phrase card |

## Decisions and why

| Decision | Why |
|---|---|
| Map picker screen (not hold-OK) | The user's choice; clearest for a kid |
| Real map data (not hand-drawn) | The user's choice. It looks like the real Bay Area from the air |
| Scale: 1 unit = 0.1 mile, flight 1.6× faster than New York | The user wanted SFO to the Golden Gate in about a minute. The game runs at about 11–12 frames per second on both maps |
| Heights use the same unit as the ground (528 ft) on the Bay map | At New York's 1,000 ft per unit, the bridge towers and skyscrapers looked half their real height. Now they're in proportion, and Sutro Tower (1,811 ft at the top) pokes through the cloud layer like real fog. The altimeter shows real feet |
| No mountain obstacles | The ground is drawn flat (mode-7). Hills are shown by shading only, and the two summit markers looked like strange pillars, so they were removed |
| Land cover from USGS NLCD, elevation from AWS Terrain Tiles, features from OpenStreetMap | Free, accurate, and downloadable for a single box. NLCD already says city, suburb, forest, grass, farm or marsh |
| zlib compression, inflated by the ESP32-S3 ROM | Run-length coding needed 2 MB; zlib needs 0.85 MB, and the ROM already has the decompressor |
| Map freed when leaving the game | It takes about 5 MB of PSRAM, which Parrot and Echo need too |
| Public repo, MIT code, ODbL map data | The user chose public. OpenStreetMap-derived data must stay under ODbL with credit |
| Shared library plus submodule | The user chose a standalone repo that stays in KidGames. One copy of the code; KidGames pins a commit |
| Screenshots from the Captain, not a simulator | The user's choice. They show the exact pixels |

## How to use

Build and flash the standalone game, or KidGames:

```sh
cd ~/projects/sky-flyer && ./build.sh upload        # Sky Flyer only
cd ~/projects/m5stack && ./build.sh upload           # KidGames, with Sky Flyer as one tile
```

Flashing either one leaves the Parrot data (ffat partition at 0x610000) alone. Both use the
`app3M_fat9M_16MB` partition scheme.

Update KidGames after changing Sky Flyer:

```sh
cd ~/projects/sky-flyer && git commit -am "..." && git push
cd ~/projects/m5stack/lib/sky-flyer && git pull
cd ~/projects/m5stack && git commit -am "Update Sky Flyer" && git push
```

Take screenshots while Sky Flyer runs (the Captain plugged in by USB):

```sh
P=/dev/cu.usbmodem14101
python3 tools/screenshot.py $P --send b          # start the Bay Area (n = New York, x = back to the picker)
python3 tools/screenshot.py $P docs/screens/golden_gate.png 1    # jump to viewpoint 1 (paused), shoot, resume
python3 tools/screenshot.py $P --info            # map, position, altitude, heading, frame rate, free PSRAM
```

The viewpoints are:

| # | Bay Area | New York (not yet checked with screenshots) |
|---|---|---|
| 1 | Golden Gate Bridge from the ocean side | lower Manhattan |
| 2 | San Francisco skyline from over the bay | Midtown |
| 3 | Final approach to SFO 28R | Midtown facing south |
| 4 | Bay Bridge west span | uptown |
| 5 | Sutro Tower and the fog | high over the harbor |
| 6 | The city from near Alcatraz | across the park |

Change the Bay Area map:

```sh
tools/fetch_data.sh                 # about 25 MB into tools/cache (only once)
python3 tools/make_baymap.py        # writes src/bay_map_data.h and docs/bay_map_preview*.png
python3 tools/preview_topdown.py 37.818 -122.478 24 ggb.png      # top-down check of one area
```

Landmarks, skyline clusters and bridge cables are lists near the middle of `make_baymap.py` (`LANDMARKS`,
`CLUSTERS`, `CABLES`). Bridge towers and cables snap to the OpenStreetMap bridge lines by themselves.

## Troubleshooting

| Problem | Fix |
|---|---|
| `screenshot.py` hangs or saves nothing | Sky Flyer must be running (the map picker or a flight). The KidGames menu doesn't answer serial commands |
| Overpass returns `406 Not Acceptable` | It refuses clients with no User-Agent. `fetch_data.sh` sends one |
| A bridge is missing from the map | The builder keeps only bridges that are mostly over water, sampled along the deck. Lower the `0.35` threshold in `build_bridge_overlay` |
| "Not enough memory" when picking Bay Area | Another app left PSRAM in use. Restart the Captain |
| KidGames build can't find `SkyFlyer.h` | Run `git submodule update --init` (build.sh tries this itself) |

## Not done yet / to check on the device

- The new engine sound: the user should listen and say if it's right.
- Flying the whole Bay map by hand: speed, landing at OAK/SJC and the smaller fields, the edge turn-back.
- Sky Flyer inside KidGames was compiled and flashed, but only the standalone build was tested with
  screenshots.
