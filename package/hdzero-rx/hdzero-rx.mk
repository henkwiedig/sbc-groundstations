################################################################################
# hdzero-rx: HDZero FPV video on the internal AIC8800D80 (experimental)
################################################################################

HDZERO_RX_VERSION = 0.1
HDZERO_RX_SITE = $(HDZERO_RX_PKGDIR)/src
HDZERO_RX_SITE_METHOD = local
HDZERO_RX_DEPENDENCIES = libdrm host-pkgconf

define HDZERO_RX_BUILD_CMDS
	$(TARGET_CC) $(TARGET_CFLAGS) -O3 -ffast-math -mcpu=cortex-a55 \
		`$(PKG_CONFIG_HOST_BINARY) --cflags libdrm` \
		-o $(@D)/hzview $(@D)/hzview.c $(TARGET_LDFLAGS) \
		`$(PKG_CONFIG_HOST_BINARY) --libs libdrm` -lm -lpthread
endef

define HDZERO_RX_INSTALL_TARGET_CMDS
	$(INSTALL) -D -m 0755 $(@D)/hzview $(TARGET_DIR)/usr/bin/hzview
	$(INSTALL) -D -m 0755 $(HDZERO_RX_PKGDIR)/files/hdzero-rx $(TARGET_DIR)/usr/bin/hdzero-rx
	$(INSTALL) -D -m 0644 $(HDZERO_RX_PKGDIR)/files/start.py $(TARGET_DIR)/usr/share/hdzero-rx/start.py
	$(INSTALL) -D -m 0644 $(HDZERO_RX_PKGDIR)/chip/live3.bin $(TARGET_DIR)/usr/share/hdzero-rx/live3.bin
	$(INSTALL) -D -m 0644 $(HDZERO_RX_PKGDIR)/chip/live4.bin $(TARGET_DIR)/usr/share/hdzero-rx/live4.bin
endef

$(eval $(generic-package))
