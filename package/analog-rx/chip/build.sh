#!/bin/sh
# live.c -> live.bin; the program with its data must end below 0x171800 (lookup table)
cd "$(dirname "$0")" || exit 1; X=${CROSS:-arm-none-eabi-}
"${X}gcc" -mcpu=cortex-m4 -mthumb -O2 -ffreestanding -nostdlib -fno-toplevel-reorder -Wall -Wno-misleading-indentation -T live.ld -o live.elf live.c &&
"${X}objcopy" -O binary live.elf live.bin && "${X}nm" -n live.elf | tail -1; rm -f live.elf
