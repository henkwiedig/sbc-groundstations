#!/bin/sh
# live3.c -> live3.bin; the program with its data must end below 0x172000 (saved headers)
cd "$(dirname "$0")" || exit 1; X=${CROSS:-arm-none-eabi-}
"${X}gcc" -mcpu=cortex-m4 -mthumb -O2 -ffreestanding -nostdlib -fno-toplevel-reorder -Wall -Wno-misleading-indentation -T live3.ld -o live3.elf live3.c &&
"${X}objcopy" -O binary live3.elf live3.bin && "${X}nm" -n live3.elf | tail -1; rm -f live3.elf
