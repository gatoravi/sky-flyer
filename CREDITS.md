# Credits

## Map data in `src/bay_map_data.h`

The Bay Area map is built by `tools/make_baymap.py` from:

- **Land cover:** USGS / MRLC National Land Cover Database 2021 (public domain).
  https://www.mrlc.gov/
- **Elevation (hill shading):** Terrain Tiles on AWS (Mapzen terrarium tiles). They are built from
  USGS 3DEP (formerly NED) and other sources, see https://github.com/tilezen/joerd/blob/master/docs/attribution.md
- **Freeways, bridges, airports, runways, taxiways:** © OpenStreetMap contributors.
  https://www.openstreetmap.org/copyright

Because it contains data derived from OpenStreetMap, the map data in `src/bay_map_data.h` is available
under the Open Database License (ODbL) 1.0: https://opendatacommons.org/licenses/odbl/

Landmark positions and heights (bridge towers, skyscrapers, Sutro Tower and others) were typed in from
public figures and snapped to the OpenStreetMap bridge lines.

## Code

MIT, see LICENSE. The New York map, the flight model and the renderer come from the KidGames project
(github.com/gatoravi/chain-captain-fun).
