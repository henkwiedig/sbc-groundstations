################################################################################
#
# ar8030-transport-rx
#
################################################################################

# ar8030-transport is not pushed yet, so this download will 404 until
# `git push origin master` to https://github.com/henkwiedig/ar8030-transport.
# To build against a working tree instead (no push needed, picks up
# uncommitted edits), same OVERRIDE_SRCDIR mechanism builder's waybeam
# package uses:
#
#   echo 'AR8030_TRANSPORT_RX_OVERRIDE_SRCDIR = /home/henk/Dokumente/fpv/OpenIPC/ar8030-transport' \
#       >> $(O)/local.mk
#
# or as a plain environment variable to make.
# ar8030-transport's open8030 branch (lifecycled --firmware open8030,
# --write-open8030-cfg and frame modes 0/1/2; artosyn_drv net_datagram).
AR8030_TRANSPORT_RX_VERSION = c569db7362bc3c27d8e19d63663172b7c4f4a5c0
AR8030_TRANSPORT_RX_SITE = https://github.com/henkwiedig/ar8030-transport.git
AR8030_TRANSPORT_RX_SITE_METHOD = git
AR8030_TRANSPORT_RX_LICENSE = MIT
AR8030_TRANSPORT_RX_LICENSE_FILES = LICENSE

# Needs the ar8030 package's already-built libar8030_client.so + headers
# (staged to $(STAGING_DIR)/usr/include/ar8030 and .../usr/lib -- see
# package/ar8030/ar8030.mk's AR8030_INSTALL_STAGING_CMDS) and its 0008
# datagram-mode-symmetry patch (see this package's Config.in help).
# cjson: lifecycled/ (pairing/tuning persistence, lifecycle_pair.c/
# lifecycle_tuning.c) links it directly, same as ar8030's own bb_pair.
AR8030_TRANSPORT_RX_DEPENDENCIES = ar8030 cjson

# rx/Makefile is a standalone Makefile (also usable outside Buildroot --
# see ar8030-transport's own README), so this just invokes it with the
# cross compiler and the ar8030 package's staging paths instead of
# folding the build into Buildroot's own machinery. linkctl/ and
# lifecycled/ (see their own README sections) are built the same way --
# neither is tied to rx specifically, but this package is the natural
# place to build+install the ground-side copies since it already stages
# against this same ar8030 dependency. lifecycled itself is not started
# by this package's own S98ar8030-transport-rx (see that script's own
# comment) -- installed and buildable so a future dedicated verification
# pass on this board's role/interface/reset-backend differences (DEV
# role, USB transport, gpio-sysfs reset vs. air's AP/SDIO/devmem) can
# start without a separate patch round first.
#
# `make clean` before each: when built via AR8030_TRANSPORT_RX_OVERRIDE_
# SRCDIR (see this file's header comment), $(@D) is an `rsync -au` copy of
# the *live* ar8030-transport working tree, mtimes preserved -- and that
# same tree is also the OVERRIDE_SRCDIR for builder's ar8030-transport-tx
# package (ARM air unit, a different repo), built from the same
# linkctl/lifecycled directories with the same default build/ and
# ar8030-linkctl/ar8030-lifecycled output names. Without a clean first, a
# binary/object left over from whichever side built more recently rsyncs
# in looking newer than its .c source, and Make silently reuses it
# unrebuilt for the wrong architecture -- confirmed: an AArch64
# ar8030-linkctl built here survived into an ARM build over there and
# failed Buildroot's post-install arch check.
define AR8030_TRANSPORT_RX_BUILD_CMDS
	$(MAKE) -C $(@D)/rx clean
	$(MAKE) -C $(@D)/rx \
		CC="$(TARGET_CC)" \
		CFLAGS="$(TARGET_CFLAGS)" \
		AR8030_SDK_INC=$(STAGING_DIR)/usr/include/ar8030 \
		AR8030_SDK_LIB=$(STAGING_DIR)/usr/lib
	$(MAKE) -C $(@D)/linkctl clean
	$(MAKE) -C $(@D)/linkctl \
		CC="$(TARGET_CC)" \
		CFLAGS="$(TARGET_CFLAGS)" \
		AR8030_SDK_INC=$(STAGING_DIR)/usr/include/ar8030 \
		AR8030_SDK_LIB=$(STAGING_DIR)/usr/lib
	$(MAKE) -C $(@D)/lifecycled clean
	$(MAKE) -C $(@D)/lifecycled \
		CC="$(TARGET_CC)" \
		CFLAGS="$(TARGET_CFLAGS)" \
		AR8030_SDK_INC=$(STAGING_DIR)/usr/include/ar8030 \
		AR8030_SDK_LIB=$(STAGING_DIR)/usr/lib
	$(MAKE) -C $(@D)/xdata clean
	$(MAKE) -C $(@D)/xdata \
		CC="$(TARGET_CC)" \
		CFLAGS="$(TARGET_CFLAGS)" \
		AR8030_SDK_INC=$(STAGING_DIR)/usr/include/ar8030 \
		AR8030_SDK_LIB=$(STAGING_DIR)/usr/lib
endef

define AR8030_TRANSPORT_RX_INSTALL_TARGET_CMDS
	$(INSTALL) -D -m 0755 $(@D)/rx/ar8030-transport-rx \
		$(TARGET_DIR)/usr/bin/ar8030-transport-rx
	$(INSTALL) -D -m 0755 $(@D)/linkctl/ar8030-linkctl \
		$(TARGET_DIR)/usr/bin/ar8030-linkctl
	$(INSTALL) -D -m 0755 $(@D)/lifecycled/ar8030-lifecycled \
		$(TARGET_DIR)/usr/bin/ar8030-lifecycled
	$(INSTALL) -D -m 0755 $(@D)/lifecycled/ar8030-pair \
		$(TARGET_DIR)/usr/bin/ar8030-pair
	$(INSTALL) -D -m 0755 $(@D)/xdata/ar8030-xdata \
		$(TARGET_DIR)/usr/bin/ar8030-xdata
	$(INSTALL) -D -m 0755 $(AR8030_TRANSPORT_RX_PKGDIR)/files/etc/ar8030/hooks.d/connected/30-ifup.sh \
		$(TARGET_DIR)/etc/ar8030/hooks.d/connected/30-ifup.sh
	$(INSTALL) -D -m 0755 $(AR8030_TRANSPORT_RX_PKGDIR)/files/etc/ar8030/hooks.d/connected/40-bw-auto.sh \
		$(TARGET_DIR)/etc/ar8030/hooks.d/connected/40-bw-auto.sh
	$(INSTALL) -D -m 0755 $(AR8030_TRANSPORT_RX_PKGDIR)/files/etc/ar8030/hooks.d/dropped/30-ifdown.sh \
		$(TARGET_DIR)/etc/ar8030/hooks.d/dropped/30-ifdown.sh
	$(INSTALL) -D -m 0755 $(AR8030_TRANSPORT_RX_PKGDIR)/files/etc/ar8030/hooks.d/connected/10-beep.sh \
		$(TARGET_DIR)/etc/ar8030/hooks.d/connected/10-beep.sh
	$(INSTALL) -D -m 0755 $(AR8030_TRANSPORT_RX_PKGDIR)/files/etc/ar8030/hooks.d/dropped/10-beep.sh \
		$(TARGET_DIR)/etc/ar8030/hooks.d/dropped/10-beep.sh
	$(INSTALL) -D -m 0755 $(AR8030_TRANSPORT_RX_PKGDIR)/files/etc/init.d/S98ar8030-transport-rx \
		$(TARGET_DIR)/etc/init.d/S98ar8030-transport-rx
	$(INSTALL) -D -m 0644 $(AR8030_TRANSPORT_RX_PKGDIR)/files/etc/default/ar8030-transport-rx \
		$(TARGET_DIR)/etc/default/ar8030-transport-rx
	$(INSTALL) -D -m 0755 $(AR8030_TRANSPORT_RX_PKGDIR)/files/etc/init.d/S99ar8030-flightlog \
		$(TARGET_DIR)/etc/init.d/S99ar8030-flightlog
	$(INSTALL) -D -m 0755 $(AR8030_TRANSPORT_RX_PKGDIR)/files/usr/bin/ar8030-flightlog \
		$(TARGET_DIR)/usr/bin/ar8030-flightlog
	$(INSTALL) -D -m 0755 $(AR8030_TRANSPORT_RX_PKGDIR)/files/usr/bin/flightlog \
		$(TARGET_DIR)/usr/bin/flightlog
	$(INSTALL) -D -m 0755 $(AR8030_TRANSPORT_RX_PKGDIR)/files/usr/bin/ascent-ota \
		$(TARGET_DIR)/usr/bin/ascent-ota
	$(INSTALL) -D -m 0755 $(AR8030_TRANSPORT_RX_PKGDIR)/files/usr/bin/p1-ota \
		$(TARGET_DIR)/usr/bin/p1-ota
	$(INSTALL) -D -m 0755 $(AR8030_TRANSPORT_RX_PKGDIR)/files/usr/bin/air-ota \
		$(TARGET_DIR)/usr/bin/air-ota
	$(INSTALL) -D -m 0755 $(AR8030_TRANSPORT_RX_PKGDIR)/files/usr/bin/ar8030-firmware \
		$(TARGET_DIR)/usr/bin/ar8030-firmware
	$(INSTALL) -D -m 0644 $(AR8030_TRANSPORT_RX_PKGDIR)/files/usr/share/ar8030/collect_air_logs \
		$(TARGET_DIR)/usr/share/ar8030/collect_air_logs
endef

ifeq ($(BR2_PACKAGE_AR8030_TRANSPORT_RX_KMOD),y)
# kmod/ (out-of-tree, the kernel's own kbuild): artosyn_drv.ko, built the
# way OpenIPC/builder's ar8030-transport-tx does. AR8030_SDK_DRIVER_INC
# reaches into the ar8030 package's extracted+patched SDK tree for the
# shared ioctl/protocol header (driver/linux/bus/sdio.h); ar8030 is a
# dependency, so it is there before this builds.
AR8030_TRANSPORT_RX_MODULE_SUBDIRS = kmod
AR8030_TRANSPORT_RX_MODULE_MAKE_OPTS = \
	AR8030_SDK_DRIVER_INC=$(AR8030_DIR)/driver/linux/bus

# request_firmware() for the boot-ROM push, the SDIO bus, ar_net0.
define AR8030_TRANSPORT_RX_LINUX_CONFIG_FIXUPS
	$(call KCONFIG_SET_OPT,CONFIG_FW_LOADER,y)
	$(call KCONFIG_SET_OPT,CONFIG_MMC,y)
	$(call KCONFIG_SET_OPT,CONFIG_NET,y)
endef

# kernel-module before generic-package: its eval adds "linux" to
# DEPENDENCIES, which generic-package fixes into the rule when it runs.
$(eval $(kernel-module))
endif
$(eval $(generic-package))
