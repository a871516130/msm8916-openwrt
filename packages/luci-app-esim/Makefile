include $(TOPDIR)/rules.mk

LUCI_TITLE:=LuCI eUICC profile manager (QMI)
LUCI_DESCRIPTION:=Manage removable eUICC profiles via qmicli UIM APDU on /dev/wwan0qmi0, without lpac.
LUCI_PKGARCH:=aarch64_generic
LUCI_DEPENDS:=+qmi-utils +jsonfilter +rpcd

PKG_VERSION:=0.2.3
PKG_RELEASE:=1
PKG_LICENSE:=MIT

include $(TOPDIR)/feeds/luci/luci.mk

# call BuildPackage - OpenWrt buildroot signature
