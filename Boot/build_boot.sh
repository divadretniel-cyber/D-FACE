#!/usr/bin/env bash
# Command-line build for the USB bootloader (V3F core, flash 0x0-0x7FFF), derived from V3F/build_v3f.sh.
# Original header of build_v3f.sh: Command-line build for the V3F core project, mirroring the flags MounRiver Studio / the
# wch-vscode extension would use (RISC-V Embedded GCC15, riscv32-wch-elf-*).
# Usage: run from Git Bash: ./build_v3f.sh
set -e

MRS_ROOT="${MRS_ROOT:-/c/MounRiver/MounRiver_Studio3}"   # override: MRS_ROOT=/path/to/MounRiver_Studio3 ./build_xxx.sh
TOOLCHAIN="$MRS_ROOT/resources/app/resources/win32/components/WCH/Toolchain/RISC-V Embedded GCC15/bin"
GCC="$TOOLCHAIN/riscv32-wch-elf-gcc.exe"
OBJCOPY="$TOOLCHAIN/riscv32-wch-elf-objcopy.exe"
SIZE="$TOOLCHAIN/riscv32-wch-elf-size.exe"

PROJ_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
ROOT_DIR="$(cd "$PROJ_DIR/.." && pwd)"
OBJ_DIR="$PROJ_DIR/obj"
OUT="AIF_Boot"
V3F_USER="$ROOT_DIR/V3F/User"

mkdir -p "$OBJ_DIR"

ARCH_FLAGS=(-march=rv32imac_zba_zbb_zbc_zbs_xw -mabi=ilp32)
COMMON_FLAGS=(
	"${ARCH_FLAGS[@]}"
	-msmall-data-limit=8 -msave-restore
	-Os -fmessage-length=0 -fsigned-char -ffunction-sections -fdata-sections -fno-common
	-Wunused -Wuninitialized -g
)
INCLUDES=(
	-I"$ROOT_DIR/Common/Debug"
	-I"$ROOT_DIR/Common/Core"
	-I"$PROJ_DIR/User"
	-I"$V3F_USER"
	-I"$ROOT_DIR/Common/Peripheral/inc"
	-I"$ROOT_DIR/Common/Common"
)
DEFINES=(-DCore_V3F)

SOURCES=(
	"$ROOT_DIR/Common/Startup/startup_ch32h417_v3f.S"
	"$ROOT_DIR/Common/Core/core_riscv.c"
	"$ROOT_DIR/Common/Debug/debug.c"
	"$ROOT_DIR"/Common/Peripheral/src/*.c
	"$PROJ_DIR"/User/*.c
	"$V3F_USER/board.c"
	"$V3F_USER/front.c"
	"$V3F_USER/rp_swd.c"
)

echo "Compiling..."
OBJS=()
for src in "${SOURCES[@]}"; do
	base="$(basename "$src")"
	obj="$OBJ_DIR/${base%.*}.o"
	echo "  CC $base"
	"$GCC" "${COMMON_FLAGS[@]}" "${INCLUDES[@]}" "${DEFINES[@]}" -std=gnu99 -c "$src" -o "$obj"
	OBJS+=("$obj")
done

echo "Linking..."
"$GCC" "${ARCH_FLAGS[@]}" -msave-restore \
	-T"$PROJ_DIR/Ld/Link_boot.ld" -nostartfiles -Wl,--gc-sections \
	--specs=nano.specs --specs=nosys.specs \
	-Wl,-Map="$OBJ_DIR/$OUT.map" \
	-o "$OBJ_DIR/$OUT.elf" "${OBJS[@]}" -lm

"$OBJCOPY" -O ihex "$OBJ_DIR/$OUT.elf" "$OBJ_DIR/$OUT.hex"
"$OBJCOPY" -O binary "$OBJ_DIR/$OUT.elf" "$OBJ_DIR/$OUT.bin"

echo ""
"$SIZE" "$OBJ_DIR/$OUT.elf"
echo ""
echo "Build OK -> $OBJ_DIR/$OUT.hex"
