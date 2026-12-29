#!/usr/bin/env bash
# Build + flash Sky Flyer on its own.   ./build.sh          compile
#                                        ./build.sh upload   compile + flash
#                                        ./build.sh map      rebuild src/bay_map_data.h from tools/cache
#                                        ./build.sh shot [name]   save a screenshot from the Captain to docs/
set -e
cd "$(dirname "$0")"
FQBN="m5stack:esp32:m5stack_chain_captain:PartitionScheme=app3M_fat9M_16MB,USBMode=hwcdc,CDCOnBoot=cdc"
# Never flash the Xteink e-reader: in its normal mode it is an Espressif USB serial port (303a:1001) like
# the Captain. Ports whose USB serial number is listed here are skipped (or refused if named in PORT).
NEVER_FLASH="EC:D6:1B:C3:B9:04"
usb_serial() {  # $1 = /dev/cu.usbmodemXXXX -> USB serial number (macOS ioreg; empty elsewhere)
  [ "$(uname)" = "Darwin" ] || return 0
  /usr/bin/python3 -c 'import plistlib,subprocess,sys
p=sys.argv[1]
def walk(n,s=None):
    s=n.get("USB Serial Number",s)
    if n.get("IOCalloutDevice")==p: print(s or ""); sys.exit()
    for c in n.get("IORegistryEntryChildren",[]): walk(c,s)
for d in plistlib.loads(subprocess.run(["ioreg","-a","-r","-c","IOUSBHostDevice","-l"],capture_output=True).stdout): walk(d)' "$1"
}
find_port() {
  # Serial port: PORT=... overrides; otherwise /dev/ttyACM0 on Linux, the first /dev/cu.usbmodem* on macOS
  # that isn't on the NEVER_FLASH list.
  if [ -n "$PORT" ]; then
    case " $NEVER_FLASH " in *" $(usb_serial "$PORT") "*) echo "$PORT is the Xteink e-reader, not a Captain: refusing" >&2; exit 1 ;; esac
  elif [ "$(uname)" = "Darwin" ]; then
    for p in /dev/cu.usbmodem*; do
      [ -e "$p" ] || continue
      case " $NEVER_FLASH " in *" $(usb_serial "$p") "*) echo "skipping $p (Xteink e-reader)" >&2; continue ;; esac
      PORT=$p; break
    done
  else
    PORT=/dev/ttyACM0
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
