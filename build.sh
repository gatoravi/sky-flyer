#!/usr/bin/env bash
# Build + flash Sky Flyer on its own.   ./build.sh          compile
#                                        ./build.sh upload   compile + flash
#                                        ./build.sh map      rebuild src/bay_map_data.h from tools/cache
#                                        ./build.sh shot [name]   save a screenshot from the Captain to docs/
set -e
cd "$(dirname "$0")"
FQBN="m5stack:esp32:m5stack_chain_captain:PartitionScheme=app3M_fat9M_16MB,USBMode=hwcdc,CDCOnBoot=cdc"
find_port() {
  if [ -z "$PORT" ]; then
    if [ "$(uname)" = "Darwin" ]; then PORT=$(ls /dev/cu.usbmodem* 2>/dev/null | head -1); else PORT=/dev/ttyACM0; fi
  fi
  [ -n "$PORT" ] && [ -e "$PORT" ] || { echo "Captain not found (plug it in, or set PORT=...)" >&2; exit 1; }
}
if [ "$1" = "map" ]; then python3 tools/make_baymap.py; exit 0; fi
if [ "$1" = "shot" ]; then find_port; python3 tools/screenshot.py "$PORT" "docs/screens/${2:-shot}.png"; exit 0; fi
ARDUINO_CLI=${ARDUINO_CLI:-$(command -v arduino-cli || echo ~/.local/bin/arduino-cli)}
"$ARDUINO_CLI" compile -b "$FQBN" --build-property build.flash_size=16MB --library . --output-dir build SkyFlyer
if [ "$1" = "upload" ]; then
  find_port
  "$ARDUINO_CLI" upload -b "$FQBN" -p "$PORT" --input-dir build SkyFlyer
fi
