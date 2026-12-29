#
# luci-app-cast: DLNA / screen casting page with the castd daemon.
#
# Reconstructed after the source tree lost the package: castd.c and the
# installed file layout were recovered from the build tree.
#

include $(TOPDIR)/rules.mk

PKG_NAME:=luci-app-cast
PKG_VERSION:=0.1.0
PKG_RELEASE:=1

PKG_LICENSE:=GPL-2.0-only

include $(INCLUDE_DIR)/package.mk

define Package/luci-app-cast
  SECTION:=luci
  CATEGORY:=LuCI
  SUBMENU:=3. Applications
  TITLE:=Cast (DLNA) page with the castd daemon
  DEPENDS:=+libcurl +jansson +libopenssl +zlib +libpthread
endef

define Package/luci-app-cast/description
  LuCI page and castd daemon for casting media to/from the device.
endef

define Build/Prepare
	mkdir -p $(PKG_BUILD_DIR)
	$(CP) ./src/* $(PKG_BUILD_DIR)/
endef

define Build/Compile
	$(TARGET_CC) $(TARGET_CPPFLAGS) $(TARGET_CFLAGS) \
		-o $(PKG_BUILD_DIR)/castd $(PKG_BUILD_DIR)/castd.c \
		$(TARGET_LDFLAGS) -lcurl -ljansson -lssl -lcrypto -lz -lpthread
endef

define Package/luci-app-cast/install
	$(INSTALL_DIR) $(1)/usr/bin
	$(INSTALL_BIN) $(PKG_BUILD_DIR)/castd $(1)/usr/bin/castd
	$(INSTALL_DIR) $(1)/etc/config $(1)/etc/init.d
	$(INSTALL_CONF) ./files/etc/config/cast $(1)/etc/config/cast
	$(INSTALL_BIN) ./files/etc/init.d/cast $(1)/etc/init.d/cast
	$(INSTALL_DIR) $(1)/usr/lib/lua/luci/model/cbi
	$(INSTALL_DATA) ./files/usr/lib/lua/luci/model/cbi/cast.lua $(1)/usr/lib/lua/luci/model/cbi/
	$(INSTALL_DIR) $(1)/usr/lib/lua/luci/controller
	$(INSTALL_DATA) ./files/usr/lib/lua/luci/controller/cast.lua $(1)/usr/lib/lua/luci/controller/
	$(INSTALL_DIR) $(1)/usr/lib/lua/luci/view/cast
	$(INSTALL_DATA) ./files/usr/lib/lua/luci/view/cast/status.htm $(1)/usr/lib/lua/luci/view/cast/
	$(INSTALL_DIR) $(1)/usr/share/cast
	$(INSTALL_DATA) ./files/usr/share/cast/*.js $(1)/usr/share/cast/
endef

$(eval $(call BuildPackage,luci-app-cast))
