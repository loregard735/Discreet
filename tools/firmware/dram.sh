#!/usr/bin/env bash
set -euo pipefail
root="$(cd "$(dirname "$0")/../.." && pwd)"
elf="$root/.build/esp32/Discreet.ino.elf"
map="$root/.build/esp32/Discreet.ino.map"
readelf="$(find "$root/.tools/firmware-linux" -name xtensa-esp32-elf-readelf -type f 2>/dev/null | head -n1 || true)"
size="$(find "$root/.tools/firmware-linux" -name xtensa-esp32-elf-size -type f 2>/dev/null | head -n1 || true)"
[ -f "$elf" ] || { echo "no $elf; build first" >&2; exit 1; }
[ -n "$size" ] && [ -x "$size" ] || { echo "xtensa-esp32-elf-size not found under $root/.tools/firmware-linux; install the firmware toolchain" >&2; exit 1; }
[ -n "$readelf" ] && [ -x "$readelf" ] || { echo "xtensa-esp32-elf-readelf not found under $root/.tools/firmware-linux; install the firmware toolchain" >&2; exit 1; }
[ -f "$map" ] || { echo "no $map; build first" >&2; exit 1; }
data=$("$size" -A "$elf" | awk '$1==".dram0.data"{print $2}')
bss=$("$size" -A "$elf" | awk '$1==".dram0.bss"{print $2}')
read -r origin length < <(awk '$1=="dram0_0_seg"{print $2, $3; exit}' "$map") || true
bss_end=$("$readelf" -s "$elf" | awk '$8=="_bss_end"{print $2}')
require() { [ -n "$1" ] || { echo "$2 not found in $3" >&2; exit 1; }; }
require "$data" .dram0.data "$elf"
require "$bss" .dram0.bss "$elf"
require "$origin" "dram0_0_seg origin" "$map"
require "$length" "dram0_0_seg length" "$map"
require "$bss_end" _bss_end "$elf"
free=$((origin + length - 0x$bss_end))
echo ".dram0.data  $data"
echo ".dram0.bss   $bss"
printf 'bss end      0x%s, segment end 0x%x\n' "$bss_end" $((origin + length))
echo "free         $free"
