# analog-rx (experimental)

Receives analog 5.8 GHz FPV video with the **internal AIC8800D80 WiFi chip** of the RunCam WiFiLink and shows it on
HDMI. Off by default (`BR2_PACKAGE_ANALOG_RX`). State 2026-12-27: live colour picture with every line of both fields,
clean in movement, on the bench with one RunCam, one VTX and one camera.

    analog-rx [WiFi channel] [seconds]     # 132 = 5660 MHz, for R1 (5658 MHz). Ctrl-C ends it.

PixelPilot is stopped and wlan0 is not usable as WiFi while it runs; both come back afterwards.
`kill -USR1 $(pidof aicview)` writes the picture to /tmp/snapN.yuv (720x484 NV16). Log: /tmp/analog-rx.log.

## How it works

1. `files/start.py` loads `chip/live.bin` into the chip's RAM through the driver's debugfs register access and starts it
   by redirecting the "read memory" debug command. It checks the firmware build first. Nothing is flashed.
2. `chip/live.c` runs with interrupts off and records IQ without a gap at 22.640 MS/s into the chip's 128 KB ring. While
   one half is recorded it turns the other half into one phase byte per sample (FM needs no more) and sends 23552-byte
   SDIO packets, 23 MB/s. It quits when the host has not read for about 200 ms.
3. `driver/*.patch` passes these packets to `/dev/aiciq`. Applied to aic8800 only when this package is selected.
4. `src/aicview.c`: FM demodulation, sync, luma, colour, deinterlacing, straight into a DRM plane. Two threads on cores 2
   and 3 (about 63 % and 46 %). Still parts show both fields, moving parts are interpolated from the newest field.

Rebuild the chip code with `chip/build.sh` (arm-none-eabi-gcc).

Viewer settings (environment): `REC=file` records the input (`RECN` packets of 1 ms), `aicview file` plays it, `NODRM=1`
without screen, `DUMP=file` writes the fields `DFIRST`.. (`DN` of them), `MODE` 0 weave, 1 adaptive, 2 interpolate,
`PAN` artificial pan, `KG` `TL` `TH` `SG` `CB` motion detector.

## Learned the hard way

- Register 0x40342004: bit 0x100 gives the lower half of the ring to the recorder, 0x200 the upper one; the CPU can only
  read a half the recorder does not own. Idea from [AVATAR-SBC-VRX](https://github.com/Fire18Parrot/AVATAR-SBC-VRX).
  Give both halves back right after reading: switching only after the joint loses samples there.
- One half = 16384 * 3000 / 283 cycles of the 240 MHz counter 0x4032011c. The write pointer reads 0 while recording.
- The WiFi receive ring (0x100000-0x11fbfc) is the memory the capture writes to. One WiFi frame during a capture crashes
  the firmware, so the receive filter 0x40320060 must be 0 while capturing.
- Free chip RAM is only 0x170000-0x175800. The packet pool from 0x1a8000 on can be used if its headers are restored; a
  table at 0x1a4000 hung the chip.
- Needs the CPU at 1416 MHz and the kernel patch that runs the SDIO interrupt work at high priority. 8+8 bit samples
  (46 MB/s) also pass, but lose packets when the decoder runs.

## Open

- Latency from camera to screen, range and weak signals are not measured. The gain is left to the chip.
- The picture is written while it is shown: one tear line is possible in fast movement.
- NTSC only. Changing the channel needs a restart (about 15 s). No menu entry.
- Not built as part of an image yet; tested from RAM on one RunCam.
