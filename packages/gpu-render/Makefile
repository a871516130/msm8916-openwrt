#
# gpu-render: headless GPU test-card renderer with JPEG / multipart output.
#
# The renderer is deliberately a short-lived process: it renders one frame (or
# a short stream) and exits, so the ~23 MB of driver mappings never become a
# permanent cost on a 379 MB device.
#

include $(TOPDIR)/rules.mk

PKG_NAME:=gpu-render
PKG_VERSION:=1.0
PKG_RELEASE:=1

PKG_LICENSE:=MIT
PKG_MAINTAINER:=msm8916-openwrt

include $(INCLUDE_DIR)/package.mk

define Package/gpu-render
  SECTION:=utils
  CATEGORY:=Utilities
  TITLE:=Headless GPU test-card renderer (JPEG / MJPEG output)
  DEPENDS:=+libmesa-freedreno +libjpeg-turbo +libdrm
endef

define Package/gpu-render/description
 Renders a test card on the Adreno GPU through EGL and GBM, then emits it as
 JPEG: to a file, to stdout, or as a multipart/x-mixed-replace stream that an
 <img> tag can animate.  Also reports the GL vendor/renderer string.
endef

define Build/Prepare
	mkdir -p $(PKG_BUILD_DIR)
	$(CP) ./src/. $(PKG_BUILD_DIR)/
	$(CP) ./tools/gpu-stream.c $(PKG_BUILD_DIR)/
endef

define Build/Configure
endef

define Build/Compile
	$(TARGET_CC) $(TARGET_CPPFLAGS) $(TARGET_CFLAGS) \
		-I$(STAGING_DIR)/usr/include \
		-o $(PKG_BUILD_DIR)/gpu-jpeg $(PKG_BUILD_DIR)/gpu-jpeg.c \
		$(TARGET_LDFLAGS) -lEGL -lgbm -lGLESv2 -ljpeg -lm
	$(TARGET_CC) $(TARGET_CPPFLAGS) $(TARGET_CFLAGS) \
		-I$(STAGING_DIR)/usr/include -I$(STAGING_DIR)/usr/include/libdrm \
		-o $(PKG_BUILD_DIR)/gpu-stream $(PKG_BUILD_DIR)/gpu-stream.c \
		$(TARGET_LDFLAGS) -lEGL -lgbm -lGLESv2 -ldrm -lm
endef

define Package/gpu-render/install
	$(INSTALL_DIR) $(1)/usr/bin
	$(INSTALL_BIN) $(PKG_BUILD_DIR)/gpu-jpeg $(1)/usr/bin/gpu-jpeg
	$(INSTALL_BIN) $(PKG_BUILD_DIR)/gpu-stream $(1)/usr/bin/gpu-stream
	$(INSTALL_DIR) $(1)/www/cgi-bin
	$(INSTALL_BIN) ./files/gpu-jpeg.cgi $(1)/www/cgi-bin/gpu-jpeg
	$(INSTALL_BIN) ./files/gpu-stream.cgi $(1)/www/cgi-bin/gpu-stream
endef

$(eval $(call BuildPackage,gpu-render))
