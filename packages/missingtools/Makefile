include $(TOPDIR)/rules.mk

PKG_NAME:=missingtools
PKG_VERSION:=0.3.0
PKG_RELEASE:=1

PKG_LICENSE:=Apache-2.0
PKG_MAINTAINER:=Gabriele Proietti Mattia <pm.gabriele@gmail.com>

include $(INCLUDE_DIR)/package.mk

define Package/missingtools
  SECTION:=net
  CATEGORY:=Network
  TITLE:=WAN line quality and Wi-Fi channel monitor
  DEPENDS:=+ucode +ucode-mod-fs +ucode-mod-ubus +ucode-mod-uloop +ucode-mod-uci +ucode-mod-math +fping
  PROVIDES:=linequality
  CONFLICTS:=linequality
  URL:=https://github.com/gabrielepmattia/luci-app-missingtools
  PKGARCH:=all
endef

define Package/missingtools/description
  Collector daemon that records WAN traffic, packet loss, latency, jitter,
  outages and optional speed tests, plus the occupancy of the Wi-Fi channels,
  and exposes them over ubus.
endef

define Package/missingtools/conffiles
/etc/config/missingtools
endef

define Build/Compile
endef

define Package/missingtools/install
	$(INSTALL_DIR) $(1)/usr/share/missingtools
	$(INSTALL_BIN) ./files/missingtoolsd.uc $(1)/usr/share/missingtools/missingtoolsd.uc
	$(INSTALL_DATA) ./files/wifi.uc $(1)/usr/share/missingtools/wifi.uc
	$(INSTALL_CONF) ./files/missingtools.config $(1)/usr/share/missingtools/missingtools.default
	$(INSTALL_DIR) $(1)/etc/uci-defaults
	$(INSTALL_BIN) ./files/missingtools.migrate $(1)/etc/uci-defaults/90-missingtools-migrate
	$(INSTALL_DIR) $(1)/etc/init.d
	$(INSTALL_BIN) ./files/missingtools.init $(1)/etc/init.d/missingtools
	$(INSTALL_DIR) $(1)/etc/config
	$(INSTALL_CONF) ./files/missingtools.config $(1)/etc/config/missingtools
	$(INSTALL_DIR) $(1)/lib/upgrade/keep.d
	$(INSTALL_DATA) ./files/missingtools.keep $(1)/lib/upgrade/keep.d/missingtools
endef

$(eval $(call BuildPackage,missingtools))
