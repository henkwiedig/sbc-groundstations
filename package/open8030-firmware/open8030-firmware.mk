################################################################################
#
# open8030-firmware
#
################################################################################

# Open8030 built from source (./open8030 image), cloned from upstream. The
# commit is ours (branch open8030): once it is pushed to the
# henkwiedig/Open8030 fork, GitHub serves it through the upstream URL too,
# as it does every commit of a fork. Until then the download fails; build
# from a checkout instead (no push needed, picks up uncommitted edits):
#
#   OPEN8030_FIRMWARE_OVERRIDE_SRCDIR=/path/to/Open8030   (environment or $(O)/local.mk)
#
# Before configure, prepare.sh sets up what Open8030's own
# "./open8030 build --prepare" would in the build directory's .local, as
# Open8030's toolchain.json pins it: a git checkout of Zephyr, the
# riscv64-zephyr-elf toolchain (x86_64 build hosts) and a Python venv with
# requirements-build.txt. This needs the network (GitHub, PyPI) on the
# first build; the downloads stay in $(OPEN8030_FIRMWARE_DL_DIR). The same
# source, profile and flags give the same image bytes as ./open8030 image
# in Open8030's own checkout.
#
# OPEN8030_FIRMWARE_PYTHON: a Python that already has requirements-build.txt,
# in place of the venv. OPEN8030_FIRMWARE_HOST_PYTHON: the build host's
# python3 the venv is made from.
OPEN8030_FIRMWARE_VERSION = f96b22ee348e16d6bb0d0498b966affd344d63a8
OPEN8030_FIRMWARE_SITE = https://github.com/gehee/Open8030.git
OPEN8030_FIRMWARE_SITE_METHOD = git
OPEN8030_FIRMWARE_LICENSE = MIT
OPEN8030_FIRMWARE_LICENSE_FILES = LICENSE
OPEN8030_FIRMWARE_DEPENDENCIES = \
	host-ninja $(BR2_CMAKE_HOST_DEPENDENCY) $(BR2_XZCAT_HOST_DEPENDENCY)
OPEN8030_FIRMWARE_OVERRIDE_SRCDIR_RSYNC_EXCLUSIONS = --exclude .local
OPEN8030_FIRMWARE_PROFILE = $(call qstrip,$(BR2_PACKAGE_OPEN8030_FIRMWARE_PROFILE))
OPEN8030_FIRMWARE_CFLAGS = $(call qstrip,$(BR2_PACKAGE_OPEN8030_FIRMWARE_CFLAGS))
OPEN8030_FIRMWARE_HOST_PYTHON ?= /usr/bin/python3
OPEN8030_FIRMWARE_BUILD_PYTHON = \
	$(or $(OPEN8030_FIRMWARE_PYTHON),$(@D)/.local/zephyr-venv/bin/python)

# Buildroot's PATH, not all of HOST_MAKE_ENV: its GIT_DIR=. would break the
# Zephyr checkout, and Zephyr's git describe with it.
define OPEN8030_FIRMWARE_PREPARE
	PATH=$(BR_PATH) sh $(OPEN8030_FIRMWARE_PKGDIR)/prepare.sh $(@D) \
		$(OPEN8030_FIRMWARE_DL_DIR) $(OPEN8030_FIRMWARE_HOST_PYTHON) \
		$(OPEN8030_FIRMWARE_PYTHON)
endef
OPEN8030_FIRMWARE_PRE_CONFIGURE_HOOKS += OPEN8030_FIRMWARE_PREPARE

# Zephyr's cache (compiler checks) in the build directory, not ~/.cache.
define OPEN8030_FIRMWARE_BUILD_CMDS
	mkdir -p $(@D)/build/cache
	cd $(@D) && PATH=$(BR_PATH) XDG_CACHE_HOME=$(@D)/build/cache \
		$(OPEN8030_FIRMWARE_BUILD_PYTHON) ./open8030 image \
		--profile profiles/$(OPEN8030_FIRMWARE_PROFILE).c \
		--cflags='$(OPEN8030_FIRMWARE_CFLAGS)' \
		--zephyr $(@D)/.local/zephyr \
		--toolchain $(@D)/.local/tools/riscv64-zephyr-elf \
		--python $(OPEN8030_FIRMWARE_BUILD_PYTHON) \
		--build-dir $(@D)/build \
		--output $(@D)/build/open8030.img
endef

define OPEN8030_FIRMWARE_INSTALL_TARGET_CMDS
	$(INSTALL) -D -m 0644 $(@D)/build/open8030.img \
		$(TARGET_DIR)/lib/firmware/ar8030/open8030.img
endef

$(eval $(generic-package))
