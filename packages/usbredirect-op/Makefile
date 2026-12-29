include $(TOPDIR)/rules.mk

PKG_NAME:=usbredirect-op
PKG_VERSION:=1.0
PKG_RELEASE:=2
PKG_LICENSE:=GPL-2.0
PKG_MAINTAINER:=syb999

include $(INCLUDE_DIR)/package.mk

define Package/usbredirect-op
  SECTION:=utils
  CATEGORY:=Utilities
  SUBMENU:=Disk restore
  TITLE:=Reverse USB/IP redirect server (op-server)
  DEPENDS:=+usbip +kmod-usbip-client
endef

define Package/usbredirect-op/description
  op-server runs on the recovery appliance: it receives reverse USB/IP attach
  requests from a PC (PC is the initiator) and bridges them to a local vhci
  port, so the redirected device appears as a real USB device on the appliance.
  Kernel modules usbip / vhci are used unmodified.
endef

define Build/Prepare
	mkdir -p $(PKG_BUILD_DIR)
	$(CP) ./src/* $(PKG_BUILD_DIR)/
endef

define Build/Compile
	$(TARGET_CC) -O2 -Wall -o $(PKG_BUILD_DIR)/op-server $(PKG_BUILD_DIR)/op-server.c
endef

define Package/usbredirect-op/install
	$(INSTALL_DIR) $(1)/usr/sbin
	$(INSTALL_BIN) $(PKG_BUILD_DIR)/op-server $(1)/usr/sbin/
	$(INSTALL_DIR) $(1)/etc/init.d
	$(INSTALL_BIN) ./files/etc/init.d/usbredirect $(1)/etc/init.d/
	$(INSTALL_DIR) $(1)/etc/config
	$(INSTALL_CONF) ./files/etc/config/usbredirect $(1)/etc/config/
endef

$(eval $(call BuildPackage,usbredirect-op))