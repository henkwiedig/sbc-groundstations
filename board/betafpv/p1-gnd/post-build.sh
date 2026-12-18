#!/bin/sh
#
# Post-build of the BetaFPV P1 ground units (betafpv_vr04, betafpv_p1_vrx),
# after board/common/post-build-script.sh: drops what the common overlay
# brings for the Rockchip boards' U-Boot/display, and stops the build if what
# the unit needs to come up is missing. $2 (BR2_ROOTFS_POST_SCRIPT_ARGS) is
# the unit's board directory, whose device.env names its display drivers
# and whether PixelPilot's vsync lock is on (VSYNC_LOCK).

set -e
DEVICE_DIR=$2
[ -f "${DEVICE_DIR}/device.env" ] ||
	{ echo "post-build: no device.env in '${DEVICE_DIR}' (BR2_ROOTFS_POST_SCRIPT_ARGS)"; exit 1; }
. "${DEVICE_DIR}/device.env"
[ -n "${VSYNC_LOCK+set}" ] ||
	{ echo "post-build: no VSYNC_LOCK in '${DEVICE_DIR}/device.env' (\"--vsync-lock ...\" or \"\")"; exit 1; }
cd "${TARGET_DIR}"

rm -rf boot/extlinux boot/uboot-menu.env usr/share/splash.bmp usr/share/splash-bg.bmp \
	etc/network/interfaces.d/eth0

# eudev's hardware database (17 MB, nothing here looks names up in it):
# a RAM boot unpacks the rootfs into a tmpfs of half the RAM, about 30 MB.
# Also when BR2_PACKAGE_EUDEV_ENABLE_HWDB was switched off in an existing
# output tree, which keeps the files.
rm -rf etc/udev/hwdb.d lib/udev/hwdb.d lib/udev/hwdb.bin etc/udev/hwdb.bin

# The rootfs volume is 28 MiB. Nothing here links libgfortran or libgomp,
# the toolchain installs its libraries into /lib and /usr/lib as two copies
# each, and msposd's cairo and sqlite bring their command line tools.
rm -f lib/libgfortran.so* usr/lib/libgfortran.so* lib/libgomp.so* usr/lib/libgomp.so* \
	lib/libstdc++.so.*-gdb.py usr/lib/libstdc++.so.*-gdb.py usr/bin/fc-* usr/bin/sqlite3
# OpenSSH is here for the menu's ssh/scp to the air unit only
rm -f usr/bin/sftp usr/bin/ssh-add usr/bin/ssh-agent usr/bin/ssh-copy-id \
	usr/libexec/ssh-keysign usr/libexec/ssh-pkcs11-helper usr/libexec/sftp-server
# The common overlay's Samba config: the DVR share is ksmbd's here (S91smb)
rm -rf etc/samba
for f in lib/*.so*; do
	[ -f "$f" ] && [ ! -L "$f" ] && [ -f "usr/$f" ] && [ ! -L "usr/$f" ] &&
		cmp -s "$f" "usr/$f" && ln -sf "../usr/$f" "$f"
done

# DVR: raw by default, the received stream as it is (no codec time or memory
# taken from the live picture). Re-encoding (menu: Mode reencode or both) has
# the OSD burnt in (GE2D) at 60 fps, 20 Mbit/s (stock records at 8 or 20): the
# package's 50 with the OSD running saturates both cores and the recording
# stays empty. 60 fps holds up (11-20, H.264 20 Mbit/s: live latency +2-5 ms,
# no drops, a full 60 fps file); only with the menu open during a recording
# the live latency rises to ~160 ms, as the live picture's decoder shares the
# one wave5 core with the re-encoder (30 fps, a developer setting, avoids it).
# And H.264: the wave5 encoder's H.265 is not reliable at the 500 MHz codec
# clock these grounds run (coloured specks that drift until the next keyframe;
# its H.264 encodes bit-exact there).
# The link is the AR8030 (no WiFi): the menu's link pages and the link
# widgets come from lifecycled.
# Vsync lock: per unit, VSYNC_LOCK in device.env ("--vsync-lock" and its
# options, or empty).
[ ! -f etc/default/pixelpilot ] ||
	sed -i -e 's/^PIXELPILOT_DVR_BITRATE=.*/PIXELPILOT_DVR_BITRATE="20000"/' \
		-e 's/^PIXELPILOT_DVR_FPS=.*/PIXELPILOT_DVR_FPS="60"/' \
		-e 's/^PIXELPILOT_DVR_CODEC=.*/PIXELPILOT_DVR_CODEC="h264"/' \
		-e 's/^PIXELPILOT_DVR_OSD=.*/PIXELPILOT_DVR_OSD="--dvr-osd"/' \
		-e 's/^PIXELPILOT_DVR_MODE=.*/PIXELPILOT_DVR_MODE="raw"/' \
		-e 's/^PIXELPILOT_RX_MODE=.*/PIXELPILOT_RX_MODE="artosyn"/' \
		-e "s/^PIXELPILOT_VSYNC_LOCK=.*/PIXELPILOT_VSYNC_LOCK=\"${VSYNC_LOCK}\"/" etc/default/pixelpilot
grep -q "^PIXELPILOT_VSYNC_LOCK=\"${VSYNC_LOCK}\"\$" etc/default/pixelpilot ||
	{ echo "post-build: PIXELPILOT_VSYNC_LOCK is not '${VSYNC_LOCK}' in etc/default/pixelpilot"; exit 1; }
grep -q '^PIXELPILOT_DVR_MODE="raw"' etc/default/pixelpilot &&
	grep -q '^PIXELPILOT_DVR_OSD="--dvr-osd"' etc/default/pixelpilot ||
	{ echo "post-build: DVR defaults not set in etc/default/pixelpilot"; exit 1; }

# The OSD is PixelPilot's own MSP DisplayPort renderer, not msposd. On this
# board msposd holds 41 MB (31.8 MB of its own, full-frame buffers, and the
# 8 MB surface it shares with PixelPilot) and 24% of a core, with ~21 MB free
# and a thrash cliff ~12 MB below that; the widget costs 12 MB in PixelPilot
# and no process. Both listen on UDP 14551, so msposd stays installed (its
# fonts are the widget's) but is not started, and the widget that shows its
# surface is disabled the way this config disables a widget: --- in front of
# its type. The widget draws a fixed 53x20 grid in the font osd.json names
# (Betaflight HD); msposd's --matrix 11, font detection and --subtitle
# recording are gone. Both layouts: the default and the one developer mode
# shows (board/common/artosyn-osd).
for osd in etc/pixelpilot/osd.json etc/pixelpilot/osd-developer.json; do
	# osd-developer.json is optional; a missing osd.json fails the grep below
	[ -f "$osd" ] || [ "$osd" = etc/pixelpilot/osd.json ] || continue
	[ ! -f "$osd" ] || sed -i -e 's/"type": "---MspDisplayPortWidget"/"type": "MspDisplayPortWidget"/' \
		-e 's/"type": "ExternalSurfaceWidget"/"type": "---ExternalSurfaceWidget"/' "$osd"
	grep -q '"type": "MspDisplayPortWidget"' "$osd" &&
		grep -q '"type": "---ExternalSurfaceWidget"' "$osd" ||
		{ echo "post-build: $osd does not use the built-in MSP renderer"; exit 1; }
done
[ ! -f etc/default/msposd ] || sed -i 's/^MSPOSD_ENABLED=.*/MSPOSD_ENABLED=false/' etc/default/msposd
grep -q '^MSPOSD_ENABLED=false' etc/default/msposd ||
	{ echo "post-build: msposd is not disabled in etc/default/msposd"; exit 1; }

# Artosyn is the receiver mode at boot: wfb-ng (this board's own lean
# S98wifibroadcast) starts only once the menu switches to wfb.
[ ! -f etc/default/wifibroadcast ] ||
	sed -i 's/^WIFIBROADCAST_ENABLED=.*/WIFIBROADCAST_ENABLED=false/' etc/default/wifibroadcast

grep -q "betafpv p1-gnd /init" init || { echo "post-build: /init is not the P1 ground units' one"; exit 1; }
[ -f etc/default/p1-gnd ] || { echo "post-build: no etc/default/p1-gnd (the unit's overlay)"; exit 1; }
[ ! -e boot/Image ] || { echo "post-build: the kernel Image is in the rootfs"; exit 1; }

missing=
for m in artosyn_gpio dw_mci-artosyn artosyn_adc artosyn_protemp artosyn_pwm \
	${DISPLAY_KMODS} fat vfat wave5 artosyn_drv ksmbd; do
	find lib/modules -name "$m.ko*" | grep -q . || missing="$missing $m"
done
[ -z "$missing" ] || { echo "post-build: kernel modules missing:$missing"; exit 1; }
