# hdzero-rx (experimental)

Receives HDZero digital 5.8 GHz FPV video (720p60) with the **internal AIC8800D80 WiFi chip** of the RunCam WiFiLink and
shows it on HDMI. Off by default (`BR2_PACKAGE_HDZERO_RX`). State 2026-12-27: live colour picture at 60 fps on the bench
with one RunCam and one VTX, 5 minutes without a lost packet.

    hdzero-rx [VTX frequency in MHz] [seconds]     # default 5658 = R1. Ctrl-C ends it.
    BITS=3 hdzero-rx ...                           # 3+3 bit samples: a quarter less data, more wrong blocks

PixelPilot is stopped and wlan0 is not usable as WiFi while it runs; both come back afterwards. Only one of `hdzero-rx`
and `analog-rx` can run at a time. The VTX must be within 4 MHz of a WiFi channel (5660, 5680, ... 5765, 5785, 5805 ...);
only R1 is tested. `kill -USR1 $(pidof hzview)` writes the picture to /tmp/hzsnap.yuv (960x720 NV16).
Log: /tmp/hdzero-rx.log.

## How it works

1. `files/start.py` loads `chip/live4.bin` into the chip's RAM and starts it, as in `../analog-rx`. Nothing is flashed.
2. `chip/live4.c` records IQ without a gap at 45.28 MS/s and sends it as 4+4 bit samples, 46.3 MB/s. It needs 344 of the
   362 us it has per half of the ring. `chip/live3.c` does the same with 3+3 bit, 34.7 MB/s.
3. The driver patch of `../analog-rx` passes the packets to `/dev/aiciq`. While a stream runs it fetches them back to back
   at real-time priority, straight into the buffers; the normal way (one interrupt, two thread switches and two copies per
   packet) lost 0.5 % with 3+3 bit and about 2 % with 4+4 bit under load. Counters: /sys/module/aic8800_fdrv/parameters/aiciq_*.
4. `src/hzview.c` + `src/dec.h`: core 1 resamples to 27 MS/s, core 2 does FFT, sync, channel and bits, core 3 (helped by
   core 0) the picture, which goes to three buffers on a DRM plane. Load about 21/79/82/96 % + 44 % for the helper.

Weak signal: each frame has three special symbols (copies of the training symbol) that carry no picture. They are found by
comparing 224 carriers with the known pattern; missing one shifts the rest of the frame. A basement walk showed that this
and too strict thresholds, not the range, caused most of the dropouts.

The video has no error correction, so doubtful bits are repaired: a block with a doubtful sign bit is also decoded with
that bit turned, and the version that fits its neighbours or the last picture wins; doubtful detail bits count only with
their probability. On a recording: wrong luma blocks 4.8 -> 3.0 %, clearly visible ones 1.6 -> 0.6 %. Live, 7 % of
the block rows skip the repair for lack of CPU time (29 to 37 % with 3+3 bit, which has more to repair).

The receiver adds a constant to I and Q, a tone on one carrier. `hzview` averages and subtracts it (`DCOFF=0`: off): grossly
wrong blocks 15.6 -> 4.6 per frame on a recording, and no spot of the picture that is wrong again and again.

Why 4+4 bit: the same recording cut to 3+3 bit has 4.2 % clearly wrong blocks instead of 1.2 % (SNR 13.2 instead of
15.8 dB, before repair). More bits would not help much, the rest is noise from elsewhere.

Other open HDZero decoders: [fpvDROID](https://github.com/Auburn/fpvDROID) and the history of
[kepyur](https://github.com/gilankpam/kepyur), both for an RTL8812BU as SDR.

Rebuild the chip code with `chip/build.sh` (arm-none-eabi-gcc).

Log: one line every 2 s (`STAT=seconds`); `search` is the signal strength of the last search (about .1 = only noise).
`kill -USR2` writes the last 0.1 s of the signal to /tmp/hzraw.bin, which `hzview file` plays (recordings with 3+3 bit: `BITS=3`).

Viewer settings (environment): `hzview file` plays a recording of the packets, `NODRM=1` without screen, `FAST=1` not in
real time, `DUMP=file` writes the pictures, `REP=0 SOFT=0` without repair, `LATE` `LAGP` when to skip it, `F0` signal
centre in Hz, `A43=1` 4:3 picture.

## Learned the hard way

- The memory clock matters as much as the CPU clock: at 528-780 MHz (`dmc_ondemand`) everything is about 1.4 times
  slower. The launcher sets CPU and memory to full speed, turns deep idle off and restores all of it.
- The driver threads are real-time priority 1 and interrupt the decoder; its two critical stages run at 2. Do not pin the
  driver threads to core 0: 5 % of the packets are lost then.
- Wake the next thread for every 8 symbols, not for each one.

## Open

- Other channels and the delay from camera to screen are not measured. Range: two basement walks only, no distances.
- The SoC reached 84 C on the bench after several minutes with 4+4 bit; it throttles at 85 C. Range with 4+4 bit is not tested.
- Before the priority fix one session was stuck at 53-58 fps with constant restarts; not seen since, cause not found.
- 720p60 only. No OSD, no menu entry, no recording.
- The package builds in Buildroot, but was only run from RAM so far, not from a flashed image.
