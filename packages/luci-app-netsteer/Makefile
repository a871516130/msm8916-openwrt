include $(TOPDIR)/rules.mk

PKG_NAME:=luci-app-netsteer
PKG_VERSION:=1.12.4
PKG_RELEASE:=1
PKG_LICENSE:=MIT
PKG_MAINTAINER:=pm-parker
PKGARCH:=all

include $(INCLUDE_DIR)/package.mk

define Package/luci-app-netsteer
  SECTION:=luci
  CATEGORY:=LuCI
  SUBMENU:=3. Applications
  TITLE:=NetSteer integrated network accelerator
  DEPENDS:=+luci-base +rpcd +nftables-json +sqm-scripts +kmod-sched-cake
endef

define Package/luci-app-netsteer/description
  Integrated network accelerator: cake SQM, multi-core RPS/XPS steering,
  game device priority and P2P passthrough for OpenWrt 25.12.
endef

define Build/Compile
endef

define Package/luci-app-netsteer/install
	$(INSTALL_DIR) $(1)
	$(CP) ./files/. $(1)/
endef

$(eval $(call BuildPackage,luci-app-netsteer))
