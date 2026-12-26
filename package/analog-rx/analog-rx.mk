################################################################################
# analog-rx: analog FPV video on the internal AIC8800D80 (experimental)
################################################################################

ANALOG_RX_VERSION = 0.1
ANALOG_RX_SITE = $(ANALOG_RX_PKGDIR)/src
ANALOG_RX_SITE_METHOD = local
ANALOG_RX_DEPENDENCIES = libdrm host-pkgconf

define ANALOG_RX_BUILD_CMDS
	$(TARGET_CC) $(TARGET_CFLAGS) -O3 -ffast-math -mcpu=cortex-a55 \
		`$(PKG_CONFIG_HOST_BINARY) --cflags libdrm` \
		-o $(@D)/aicview $(@D)/aicview.c $(TARGET_LDFLAGS) \
		`$(PKG_CONFIG_HOST_BINARY) --libs libdrm` -lm -lpthread
endef

define ANALOG_RX_INSTALL_TARGET_CMDS
	$(INSTALL) -D -m 0755 $(@D)/aicview $(TARGET_DIR)/usr/bin/aicview
	$(INSTALL) -D -m 0755 $(ANALOG_RX_PKGDIR)/files/analog-rx $(TARGET_DIR)/usr/bin/analog-rx
	$(INSTALL) -D -m 0644 $(ANALOG_RX_PKGDIR)/files/start.py $(TARGET_DIR)/usr/share/analog-rx/start.py
	$(INSTALL) -D -m 0644 $(ANALOG_RX_PKGDIR)/chip/live.bin $(TARGET_DIR)/usr/share/analog-rx/live.bin
endef

$(eval $(generic-package))
