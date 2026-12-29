include $(TOPDIR)/rules.mk

LUCI_TITLE:=LuCI support for USB redirect (reverse USB/IP)
LUCI_DESCRIPTION:=Web interface for the reverse USB-over-IP redirect: op-server status, vhci port table, imported devices and control.
LUCI_PKGARCH:=all
LUCI_DEPENDS:=+usbredirect-op +usbip +kmod-usbip-client

PKG_VERSION:=1.0
PKG_RELEASE:=6
PKG_LICENSE:=GPL-2.0

include $(TOPDIR)/feeds/luci/luci.mk

# call BuildPackage - OpenWrt buildroot signature
