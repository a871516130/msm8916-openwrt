#
# Cellular data plan: track monthly usage against the plan and hard-limit
# (drop) the cellular data when the plan is exhausted, to avoid overage.
#
# The usage is measured locally from the cellular interface byte counters and
# accumulated across reboots; there is no operator-side usage API to query.
#

include $(TOPDIR)/rules.mk

LUCI_TITLE:=Cellular data plan usage monitor and hard limit
LUCI_DESCRIPTION:=LuCI page and service that tracks cellular data usage against a monthly plan and drops the data (nft) when the plan is exhausted to avoid overage charges.
LUCI_PKGARCH:=all
LUCI_DEPENDS:=+luci-lua-runtime +nftables

PKG_VERSION:=1.0
PKG_RELEASE:=1
PKG_LICENSE:=GPL-2.0-only

define Package/luci-app-data-plan/conffiles
/etc/config/data-plan
endef

include $(TOPDIR)/feeds/luci/luci.mk

# call BuildPackage - OpenWrt buildroot signature
