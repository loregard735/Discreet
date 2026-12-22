#!/usr/bin/env bash
set -euo pipefail
root="$(cd "$(dirname "$0")/../.." && pwd)"
elf="$root/.build/esp32/Discreet.ino.elf"
map="$root/.build/esp32/Discreet.ino.map"
readelf="$(find "$root/.tools/firmware-linux" -name xtensa-esp32-elf-readelf -type f | head -n1)"
size="$(find "$root/.tools/firmware-linux" -name xtensa-esp32-elf-size -type f | head -n1)"
[ -f "$elf" ] || { echo "no $elf; build first" >&2; exit 1; }
[ -x "$size" ] || { echo "xtensa-esp32-elf-size not found" >&2; exit 1; }
data=$("$size" -A "$elf" | awk '$1==".dram0.data"{print $2}')
bss=$("$size" -A "$elf" | awk '$1==".dram0.bss"{print $2}')
read -r origin length < <(awk '$1=="dram0_0_seg"{print $2, $3; exit}' "$map")
bss_end=$("$readelf" -s "$elf" | awk '$8=="_bss_end"{print $2}')
free=$((origin + length - 0x$bss_end))
echo ".dram0.data  $data"
echo ".dram0.bss   $bss"
printf 'bss end      0x%s, segment end 0x%x\n' "$bss_end" $((origin + length))
echo "free         $free"
