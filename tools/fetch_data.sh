#!/usr/bin/env bash
# Download the open map data that tools/make_baymap.py turns into src/bay_map_data.h (about 25 MB).
# Only needed to change the Bay Area map: the generated header is already in the repo.
set -e
cd "$(dirname "$0")"
mkdir -p cache/dem
UA="sky-flyer-map-builder/1.0"
BBOX_WMS="-123.2,36.98,-121.5,38.36"     # lon/lat box: Bodega Bay to Gilroy, Pacific to Livermore
BBOX_OSM="36.98,-123.2,38.36,-121.5"
echo "Land cover (USGS NLCD 2021, MRLC WMS)..."
curl -sf -m 300 -A "$UA" -o cache/nlcd.png \
  "https://www.mrlc.gov/geoserver/mrlc_display/NLCD_2021_Land_Cover_L48/wms?service=WMS&version=1.1.0&request=GetMap&layers=mrlc_display:NLCD_2021_Land_Cover_L48&bbox=$BBOX_WMS&width=2048&height=2048&srs=EPSG:4326&format=image/png&styles="
echo "Elevation (Terrain Tiles on AWS, zoom 11)..."
python3 - <<'PY' | xargs -n2 -P8 sh -c 'curl -sf -m 60 -A sky-flyer-map-builder/1.0 -o "$1" "$0"'
import math
z = 11; n = 2 ** z
tx = lambda lon: (lon + 180) / 360 * n
ty = lambda lat: (1 - math.log(math.tan(math.radians(lat)) + 1 / math.cos(math.radians(lat))) / math.pi) / 2 * n
for x in range(int(tx(-123.2)), int(tx(-121.5)) + 1):
    for y in range(int(ty(38.36)), int(ty(36.98)) + 1):
        print(f"https://s3.amazonaws.com/elevation-tiles-prod/terrarium/{z}/{x}/{y}.png cache/dem/{x}_{y}.png")
PY
overpass() {  # $1 = output file, $2 = query
  curl -sf -m 300 -A "$UA" -H 'Accept: application/json' -o "$1" --data-urlencode "data=$2" https://overpass-api.de/api/interpreter
}
echo "Freeways, bridges, runways (OpenStreetMap via Overpass)..."
overpass cache/osm.json "[out:json][timeout:180];(way[\"aeroway\"=\"runway\"]($BBOX_OSM);way[\"highway\"~\"^(motorway|trunk)\$\"]($BBOX_OSM);way[\"bridge\"=\"yes\"][\"highway\"~\"^(primary|secondary)\$\"](37.3,-122.6,38.2,-122.0););out geom tags;"
echo "Airports (OpenStreetMap via Overpass)..."
overpass cache/osm_air.json "[out:json][timeout:180];(way[\"aeroway\"~\"^(taxiway|apron|terminal|hangar)\$\"]($BBOX_OSM);way[\"aeroway\"=\"aerodrome\"]($BBOX_OSM);relation[\"aeroway\"=\"aerodrome\"]($BBOX_OSM););out geom tags;"
echo "Done. Now: python3 tools/make_baymap.py"
