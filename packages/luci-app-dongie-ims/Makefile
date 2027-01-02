include $(TOPDIR)/rules.mk

LUCI_TITLE:=LuCI support for dongie-ims (VoLTE + SIP)
LUCI_DESCRIPTION:=Status and UCI configuration for the userspace IMS/VoLTE daemon, including SIP softphone accounts and call/SMS logs.
LUCI_DEPENDS:=+dongie-ims +luci-base +rpcd
# Contains a compiled CGI bridge; src/Makefile sets the package arch.

PKG_VERSION:=1.0
PKG_RELEASE:=1
PKG_LICENSE:=GPL-3.0-only

include $(TOPDIR)/feeds/luci/luci.mk

# call BuildPackage - OpenWrt buildroot signature
