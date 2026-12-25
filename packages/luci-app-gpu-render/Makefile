#
# LuCI page for the headless GPU: renders a frame on the Adreno and shows it.
#

include $(TOPDIR)/rules.mk

LUCI_TITLE:=GPU render test page (Adreno / freedreno)
LUCI_DESCRIPTION:=Shows a frame rendered by the GPU through the gpu-jpeg CGI, with resolution and quality controls plus an animated mode.
LUCI_PKGARCH:=all
LUCI_DEPENDS:=+luci-lua-runtime +gpu-render

PKG_VERSION:=1.0
PKG_RELEASE:=1
PKG_LICENSE:=Apache-2.0

include $(TOPDIR)/feeds/luci/luci.mk

# call BuildPackage - OpenWrt buildroot signature
