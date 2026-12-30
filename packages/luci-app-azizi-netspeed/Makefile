include $(TOPDIR)/rules.mk

LUCI_TITLE:=LuCI per-device nftables speed and bandwidth monitor
LUCI_DESCRIPTION:=Lightweight real-time per-device speed/usage monitor using nftables counters, with IP bandwidth limits.
LUCI_PKGARCH:=all
LUCI_DEPENDS:=+luci-base +nftables-json

PKG_VERSION:=3.0
PKG_RELEASE:=1
PKG_LICENSE:=Apache-2.0

include $(TOPDIR)/feeds/luci/luci.mk

# call BuildPackage - OpenWrt buildroot signature
