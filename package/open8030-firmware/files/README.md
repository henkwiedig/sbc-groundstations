# Open8030 images

Open8030 is an open radio firmware for the AR8030 (Zephyr, MIT). These images are built from source alone:
no stock firmware goes into them.

Source: Open8030 branch `open8030` at 8920956 = gehee/Open8030 `main` 82d8018 plus two commits
(`AR_EXPLICIT_IO_DOMAINS`; port and ring sizes at build time). Our video uses port 2, so port 2 is the
big port.

| file | profile | md5 |
|---|---|---|
| betafpv-p1-gnd.img | profiles/betafpv-p1-gnd.c (all P1 grounds: VR04, VR04 Pro, P1 VRX) | 388332a0c85f9395e2ad8fa2067bd92c |

Rebuild (identical output):

    ./open8030 image --profile profiles/betafpv-p1-gnd.c --output betafpv-p1-gnd.img \
      --cflags='-DAR_FACTORY_OPTIONAL -DAR_PINS_BEFORE_FACTORY -DAR_EXPLICIT_IO_DOMAINS
      -DAR_SOCKET_BIG_PORT=2u -DAR_SOCKET_RX_CAPACITY=65536u'

LICENSE is Open8030's (MIT).
