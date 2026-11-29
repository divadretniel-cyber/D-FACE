#!/usr/bin/env bash
# Flash CH32H417 images through the WCH-LinkE (RISC-V mode) with MounRiver 3's OpenOCD.
# Usage: tools/flash_mcu.sh [hex ...]   (default: V3F + V5F images, both in ONE session -
#        programming them in separate sessions erased the other core's image)
set -e
D="${MRS_ROOT:-/c/MounRiver/MounRiver_Studio3}/resources/app/resources/win32/components/WCH/OpenOCD/OpenOCD/bin"
ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
if [ $# -eq 0 ]; then
  set -- "$ROOT/V3F/obj/CH32H417QEU_V3F.hex"
  [ -f "$ROOT/V5F/obj/CH32H417QEU_V5F.hex" ] && set -- "$@" "$ROOT/V5F/obj/CH32H417QEU_V5F.hex"
fi
ARGS=(-c init -c "targets wch_riscv.cpu.0" -c halt)
for h in "$@"; do ARGS+=(-c "program $(cygpath -m "$h") verify"); done
ARGS+=(-c "reset run" -c shutdown)
"$D/openocd.exe" -s "$(cygpath -w "$D")" -f "$(cygpath -w "$D/wch-dual-core.cfg")" "${ARGS[@]}" 2>&1 \
  | grep -E "Programming|Verif|Error|error|wlink" | grep -v "Unsupported register"
