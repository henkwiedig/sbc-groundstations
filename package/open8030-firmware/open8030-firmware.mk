################################################################################
#
# open8030-firmware
#
################################################################################

# Prebuilt images (files/README.md says from which source and how): building
# Open8030 needs a Zephyr workspace and toolchain this tree does not have.
OPEN8030_FIRMWARE_SITE_METHOD = local
OPEN8030_FIRMWARE_SITE = $(patsubst %/,%,$(OPEN8030_FIRMWARE_PKGDIR))/files
OPEN8030_FIRMWARE_LICENSE = MIT
OPEN8030_FIRMWARE_LICENSE_FILES = LICENSE
OPEN8030_FIRMWARE_PROFILE = $(call qstrip,$(BR2_PACKAGE_OPEN8030_FIRMWARE_PROFILE))

define OPEN8030_FIRMWARE_INSTALL_TARGET_CMDS
	$(INSTALL) -D -m 0644 $(@D)/$(OPEN8030_FIRMWARE_PROFILE).img \
		$(TARGET_DIR)/lib/firmware/ar8030/open8030.img
endef

$(eval $(generic-package))
