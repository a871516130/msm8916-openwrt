#
# Copyright (C) 2026 asset-ledger
#
# This is free software, licensed under the Apache License, Version 2.0.
#

include $(TOPDIR)/rules.mk

LUCI_TITLE:=LuCI 资产管理台账 (asset-ledger)
LUCI_DESCRIPTION:=在 LuCI 中配置/启停弱电资产台账服务，并打开台账 Web 界面。
LUCI_DEPENDS:=+luci-base +asset-ledger
LUCI_PKGARCH:=all

PKG_VERSION:=1.0.0
PKG_RELEASE:=1
PKG_LICENSE:=Apache-2.0
PKG_MAINTAINER:=asset-ledger

include $(TOPDIR)/feeds/luci/luci.mk

# call BuildPackage - OpenWrt buildroot signature
