#!/usr/bin/env bash
# Build every sketch in examples/ with arduino-cli, the way Arduino IDE users build them: the
# library is this checkout, the board package is Arduino-ESP32 from Espressif's board manager.
#
# Usage: scripts/build-examples-arduino.sh <board>
#
# <board> is one of the PlatformIO environments: esp32dev, esp32-s3-devkitc-1, esp32-c3-devkitm-1.
# arduino-cli must be on the PATH. The board package is installed into arduino-cli's data folder
# (ARDUINO_DIRECTORIES_DATA, ~/.arduino15 by default) when it's missing.
#
# A sketch that asks for `board_build.partitions = min_spiffs.csv` (such as examples/Updates) is
# built with the board's "Minimal SPIFFS" partition scheme, which has two app slots big enough for
# firmware updates. Arduino IDE users pick it under Tools > Partition Scheme.
set -euo pipefail

board="${1:?usage: $0 <board>}"

# The Arduino-ESP32 release PlatformIO builds with: pioarduino's 55.03.312 is Arduino-ESP32 3.3.12.
# Keep the two in step; the check below fails when platformio.ini moves on.
core_version="3.3.12"
pioarduino_release="55.03.312"
index_url="https://espressif.github.io/arduino-esp32/package_esp32_index.json"

case "$board" in
    esp32dev) fqbn="esp32:esp32:esp32" ;;
    esp32-s3-devkitc-1) fqbn="esp32:esp32:esp32s3" ;;
    esp32-c3-devkitm-1) fqbn="esp32:esp32:esp32c3" ;;
    *)
        echo "unknown board $board" >&2
        exit 2
        ;;
esac

cd "$(dirname "$0")/.."

if ! grep -q "download/$pioarduino_release-" platformio.ini; then
    echo "platformio.ini no longer uses pioarduino $pioarduino_release;" \
        "update core_version and pioarduino_release in $0" >&2
    exit 1
fi

if ! arduino-cli core list --additional-urls "$index_url" | grep -q "^esp32:esp32 *$core_version "; then
    echo "==> installing esp32:esp32@$core_version"
    arduino-cli core update-index --additional-urls "$index_url"
    arduino-cli core install "esp32:esp32@$core_version" --additional-urls "$index_url"
fi

build="$(mktemp -d)"
trap 'rm -rf "$build"' EXIT

for dir in examples/*/; do
    name="$(basename "$dir")"
    target="$fqbn"
    if grep -q "board_build.partitions = min_spiffs.csv" "$dir"*.ino; then
        target="$fqbn:PartitionScheme=min_spiffs"
    fi
    echo "==> $name ($target)"
    arduino-cli compile --fqbn "$target" --library "$PWD" --warnings default \
        --build-path "$build/$name" "$dir"
done
