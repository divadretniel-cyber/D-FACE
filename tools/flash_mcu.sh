#!/usr/bin/env bash
# Recovery: flash CH32H417 images through a WCH-LinkE (RISC-V mode) on SWD with MounRiver 3's OpenOCD.
# Usage: tools/flash_mcu.sh [hex ...]
#   default: USB bootloader (flash 0x0) + V3F application (0x8000), both in ONE session (programming images in
#   separate sessions erased the other one). The V3F app only starts through the bootloader, so never flash it
#   alone. Writing the V5F image over OpenOCD fails ("Read-Protect"): after recovery, install V5F + RP2354 over
#   USB-C (updater.html or python tools/usbflash.py all).
# Power the board from a USB charger, not a PC: the SWD pins PB8/PB9 are also the USB data lines.
set -e
D="${MRS_ROOT:-/c/MounRiver/MounRiver_Studio3}/resources/app/resources/win32/components/WCH/OpenOCD/OpenOCD/bin"
ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
if [ $# -eq 0 ]; then
  set -- "$ROOT/Boot/obj/AIF_Boot.hex" "$ROOT/V3F/obj/CH32H417QEU_V3F.hex"
fi
ARGS=(-c init -c "targets wch_riscv.cpu.0" -c halt)
for h in "$@"; do ARGS+=(-c "program $(cygpath -m "$h") verify"); done
ARGS+=(-c "reset run" -c shutdown)
"$D/openocd.exe" -s "$(cygpath -w "$D")" -f "$(cygpath -w "$D/wch-dual-core.cfg")" "${ARGS[@]}" 2>&1 \
  | grep -E "Programming|Verif|Error|error|wlink" | grep -v "Unsupported register"
