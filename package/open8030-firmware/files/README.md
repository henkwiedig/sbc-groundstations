# Open8030 images

Open8030 is an open radio firmware for the AR8030 (Zephyr, MIT). These images are built from source alone:
no stock firmware goes into them.

Source: Open8030 branch `open8030` at ba08186 = gehee/Open8030 `main` 82d8018 plus ten commits
(`AR_EXPLICIT_IO_DOMAINS`; port and ring sizes at build time; host event 13 for retransmissions; the AP
keeps a connected ground on its slot headers; the ground's uplink at MCS 2 or above under the short
frame, set by the AP; the AP's uplink quality to the ground; frame mode 1; a refused socket write
answered once more after 20 ms quiet). Our video uses port 2, so port 2 is the big port.

| file | profile | md5 |
|---|---|---|
| betafpv-p1-gnd.img | profiles/betafpv-p1-gnd.c (all P1 grounds: VR04, VR04 Pro, P1 VRX) | 9e904eec3bc7172f76840aa7b5438218 |

Rebuild (identical output):

    ./open8030 image --profile profiles/betafpv-p1-gnd.c --output betafpv-p1-gnd.img \
      --cflags='-DAR_FACTORY_OPTIONAL -DAR_PINS_BEFORE_FACTORY -DAR_EXPLICIT_IO_DOMAINS
      -DAR_SOCKET_BIG_PORT=2u -DAR_SOCKET_RX_CAPACITY=65536u'

LICENSE is Open8030's (MIT).
