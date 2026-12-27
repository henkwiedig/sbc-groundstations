#!/bin/sh
# live3.c, live4.c -> .bin; a program with its data must end below 0x172000 (saved headers)
cd "$(dirname "$0")" || exit 1; X=${CROSS:-arm-none-eabi-}
for n in live3 live4; do
"${X}gcc" -mcpu=cortex-m4 -mthumb -O2 -ffreestanding -nostdlib -fno-toplevel-reorder -Wall -Wno-misleading-indentation -T live.ld -o $n.elf $n.c &&
"${X}objcopy" -O binary $n.elf $n.bin && "${X}nm" -n $n.elf | tail -1; chmod 644 $n.bin; rm -f $n.elf
done
