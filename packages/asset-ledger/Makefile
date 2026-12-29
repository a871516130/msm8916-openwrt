# SPDX-License-Identifier: MIT
#
# asset-ledger —— 弱电资产台账 (C + SQLite, 前端内嵌, 单二进制)
# 编译进固件 / 单独出 ipk。源码由 tools/install-into-openwrt.sh 从仓库 src/ web/ third_party/ 同步进本目录。
#
include $(TOPDIR)/rules.mk

PKG_NAME:=asset-ledger
PKG_VERSION:=2.0
PKG_RELEASE:=1

PKG_LICENSE:=MIT
PKG_MAINTAINER:=asset-ledger

include $(INCLUDE_DIR)/package.mk

define Package/asset-ledger
  SECTION:=utils
  CATEGORY:=Utilities
  TITLE:=弱电资产台账 (asset ledger, C + SQLite, embedded web UI)
  URL:=https://localhost/
  DEPENDS:=+libsqlite3 +libjson-c +zlib +libpthread
endef

define Package/asset-ledger/description
轻量资产管理台账(Snipe-IT 风格),C + SQLite 实现,前端 HTML/CSS/JS 全部内嵌进单个
二进制,面向嵌入式路由(aarch64/musl)。提供系统图、数据台账、机柜 U 位、端口链路、
CSV 导入导出、备份恢复与 /api/health 探活。
endef

define Package/asset-ledger/conffiles
/etc/config/asset-ledger
endef

# 源码同步: install-into-openwrt.sh 会把仓库 src/ web/ third_party/ 与 embed.py 拷到本目录。
define Build/Prepare
	mkdir -p $(PKG_BUILD_DIR)
	$(CP) ./src $(PKG_BUILD_DIR)/src
	$(CP) ./web $(PKG_BUILD_DIR)/web
	$(CP) ./third_party $(PKG_BUILD_DIR)/third_party
	$(CP) ./embed.py $(PKG_BUILD_DIR)/embed.py
endef

define Build/Compile
	( cd $(PKG_BUILD_DIR) && python3 embed.py web > src/embedded.c )
	$(TARGET_CC) $(TARGET_CFLAGS) $(TARGET_LDFLAGS) -O2 -std=gnu11 -D_GNU_SOURCE \
		-DBUILD_ID='"opkg"' \
		-I$(PKG_BUILD_DIR)/src -I$(PKG_BUILD_DIR)/third_party \
		-o $(PKG_BUILD_DIR)/asset-ledger \
		$(PKG_BUILD_DIR)/src/util.c $(PKG_BUILD_DIR)/src/db.c \
		$(PKG_BUILD_DIR)/src/api.c $(PKG_BUILD_DIR)/src/import.c \
		$(PKG_BUILD_DIR)/src/main.c $(PKG_BUILD_DIR)/src/embedded.c \
		$(PKG_BUILD_DIR)/third_party/mongoose.c \
		-lsqlite3 -ljson-c -lpthread -ldl -lm -lz
endef

define Package/asset-ledger/install
	$(INSTALL_DIR) $(1)/usr/sbin
	$(INSTALL_BIN) $(PKG_BUILD_DIR)/asset-ledger $(1)/usr/sbin/asset-ledger
	$(INSTALL_DIR) $(1)/etc/init.d
	$(INSTALL_BIN) ./files/asset-ledger.init $(1)/etc/init.d/asset-ledger
	$(INSTALL_DIR) $(1)/etc/config
	$(INSTALL_CONF) ./files/asset-ledger.config $(1)/etc/config/asset-ledger
	$(INSTALL_DIR) $(1)/etc/asset-ledger
	$(INSTALL_DIR) $(1)/etc/rc.d
	ln -sf ../init.d/asset-ledger $(1)/etc/rc.d/S99asset-ledger
endef

define Package/asset-ledger/postinst
#!/bin/sh
[ -n "$${IPKG_INSTROOT}" ] || {
	/etc/init.d/asset-ledger enable
	/etc/init.d/asset-ledger restart
}
endef

define Package/asset-ledger/prerm
#!/bin/sh
[ -n "$${IPKG_INSTROOT}" ] || /etc/init.d/asset-ledger stop
endef

$(eval $(call BuildPackage,asset-ledger))
