# Open8030 images

Open8030 is an open radio firmware for the AR8030 (Zephyr, MIT). These images are built from source alone:
no stock firmware goes into them.

Source: Open8030 branch `open8030` at 97dc927 = gehee/Open8030 `next` 6efc12c plus two commits
(`AR_EXPLICIT_IO_DOMAINS`; port and ring sizes at build time). Our video uses port 2, so port 2 is the
big port.

| file | profile | md5 |
|---|---|---|
| betafpv-p1-goggle.img | profiles/betafpv-p1-goggle.c (VR04) | da26e1f00b2d9974be5f8a37d651c0da |

Rebuild (identical output):

    ./open8030 image --profile profiles/betafpv-p1-goggle.c --output betafpv-p1-goggle.img \
      --cflags='-DAR_FACTORY_OPTIONAL -DAR_PINS_BEFORE_FACTORY -DAR_EXPLICIT_IO_DOMAINS
      -DAR_SOCKET_BIG_PORT=2u -DAR_SOCKET_RX_CAPACITY=65536u'

LICENSE is Open8030's (MIT).
