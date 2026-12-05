#
# bt-autopair - event-driven Bluetooth auto-pair / auto-connect daemon.
#
# A single GDBus connection to BlueZ replaces the polling shell watchdog:
# it reacts to InterfacesAdded / PropertiesChanged signals instead of
# spawning bluetoothctl every few seconds, which churned the D-Bus
# connection and could accumulate wedged clients.

include $(TOPDIR)/rules.mk

PKG_NAME:=bt-autopair
PKG_RELEASE:=1
PKG_LICENSE:=GPL-2.0
PKG_LICENSE_FILES:=

PKG_BUILD_DIR:=$(BUILD_DIR)/$(PKG_NAME)

include $(INCLUDE_DIR)/package.mk

define Package/bt-autopair
  SECTION:=net
  CATEGORY:=Network
  DEPENDS:=+glib2 +bluez-daemon +dbus
  TITLE:=Event-driven Bluetooth auto-pair/auto-connect daemon
  URL:=https://github.com/bluez/bluez
endef

define Package/bt-autopair/description
  Daemon that keeps a known Bluetooth headset paired and connected.
  Replaces a polling shell watchdog with an event-driven GDBus client that
  subscribes to BlueZ signals, so it reacts the moment the headset appears
  and does not churn the D-Bus connection.
endef

define Build/Prepare
	mkdir -p $(PKG_BUILD_DIR)
	$(CP) ./src/* $(PKG_BUILD_DIR)/
endef

define Build/Compile
	PKG_CONFIG_SYSROOT_DIR=$(STAGING_DIR) \
	PKG_CONFIG_LIBDIR=$(STAGING_DIR)/usr/lib/pkgconfig \
		$(STAGING_DIR_HOST)/bin/pkg-config.real --exists gio-2.0 || { \
		echo "gio-2.0 not found in staging dir"; exit 1; }
	$(TARGET_CC) $(TARGET_CFLAGS) -Wall -O2 \
		$$(PKG_CONFIG_SYSROOT_DIR=$(STAGING_DIR) \
			PKG_CONFIG_LIBDIR=$(STAGING_DIR)/usr/lib/pkgconfig \
			$(STAGING_DIR_HOST)/bin/pkg-config.real --cflags gio-2.0) \
		-Wl,-rpath-link,$(STAGING_DIR)/usr/lib \
		-o $(PKG_BUILD_DIR)/bt-autopaird \
		$(PKG_BUILD_DIR)/bt-autopaird.c \
		$$(PKG_CONFIG_SYSROOT_DIR=$(STAGING_DIR) \
			PKG_CONFIG_LIBDIR=$(STAGING_DIR)/usr/lib/pkgconfig \
			$(STAGING_DIR_HOST)/bin/pkg-config.real --libs gio-2.0)
endef

define Package/bt-autopair/install
	$(INSTALL_DIR) $(1)/usr/bin
	$(INSTALL_BIN) $(PKG_BUILD_DIR)/bt-autopaird $(1)/usr/bin/bt-autopaird

	$(INSTALL_DIR) $(1)/etc/init.d
	$(INSTALL_BIN) ./files/bt-autopair.init $(1)/etc/init.d/bt-autopair

	$(INSTALL_DIR) $(1)/etc
	$(INSTALL_DATA) ./files/bt-autopair.conf $(1)/etc/bt-autopair.conf
endef

$(eval $(call BuildPackage,bt-autopair))
