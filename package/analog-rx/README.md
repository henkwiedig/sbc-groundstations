# analog-rx (experimental)

Receives analog 5.8 GHz FPV video with the **internal AIC8800D80 WiFi chip** of the RunCam WiFiLink and shows it on
HDMI. Off by default (`BR2_PACKAGE_ANALOG_RX`). State 2026-12-26: live colour picture with OSD on the bench.

    analog-rx [WiFi channel] [seconds]     # 132 = 5660 MHz, for R1 (5658 MHz). Ctrl-C ends it.

PixelPilot is stopped and wlan0 is not usable as WiFi while it runs; both come back afterwards.
`kill -USR1 $(pidof aicview)` writes the picture to /tmp/snapN.yuv (720x484 NV16). Log: /tmp/analog-rx.log.

## How it works

1. `files/start.py` loads `chip/live.bin` into the chip's RAM through the driver's debugfs register access and starts it
   by redirecting the "read memory" debug command. It checks the firmware build first. Nothing is flashed.
2. `chip/live.s` runs with interrupts off: records IQ at 22.64 MS/s for 128 us out of every 190.67 us (2 of 3 NTSC
   lines, moved by one line per frame), packs to 8+8 bit and sends 23552-byte SDIO packets, 31 MB/s. It quits when the
   host has not read for 190 ms.
3. `driver/*.patch` passes these packets to `/dev/aiciq`. Applied to aic8800 only when this package is selected.
4. `src/aicview.c` demodulates FM, finds sync, decodes luma and colour and writes into a DRM plane without frame buffers.
   Core 2: decoder (70 %), core 3: line fill / deinterlacing (30 %).

Rebuild the chip code:

    arm-none-eabi-as -mcpu=cortex-m4 live.s -o live.o && arm-none-eabi-ld -Ttext=0x171000 live.o -o live.elf
    arm-none-eabi-objcopy -O binary -j .text live.elf live.bin

## Learned the hard way

- The WiFi receive ring (0x100000-0x11fbfc) is the memory the capture writes to. One WiFi frame during a capture crashes
  the firmware, so the receive filter 0x40320060 must be 0 while capturing.
- Needs the CPU at 1416 MHz with the performance governor, and the kernel patch that runs the SDIO interrupt work at
  high priority. Without them captures get lost.
- Decoder and line fill on one core (90 %) fall behind by up to 133 ms.

## Open

- **Moving parts still look interlaced, lines are shifted** (seen on the screen). In a still picture lines match within
  about 0.3 pixels, so motion detection probably misses part of the movement. First things to try: record real movement
  (`REC=file aicview`), replay it with `NODRM=1 DUMP=file aicview rec`, lower `KG` (threshold at hard edges, now 32)
  and `TL`/`TH`. So far only a simulated pan (`PAN=.05`) was measured.
- Latency from camera to screen and range are not measured.
- NTSC only. Changing the channel needs a restart (about 15 s). No menu entry.
- Not built as part of an image yet: the patch step was checked in buildroot, driver and viewer were built by hand and
  tested from RAM on one RunCam.
