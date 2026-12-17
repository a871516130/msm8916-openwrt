# See /LICENSE for more information.
# This is free software, licensed under the GNU General Public License v3.

include $(TOPDIR)/rules.mk

LUCI_TITLE:=LuCI support for music playback to Bluetooth
LUCI_DEPENDS:=+luci-base +mpg123 +bluez-alsa
LUCI_PKGARCH:=all

PKG_LICENSE:=GPL-3.0

include $(TOPDIR)/feeds/luci/luci.mk

# call BuildPackage - OpenWrt buildroot signature
