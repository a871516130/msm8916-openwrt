> 📄 本文件是 [QUALCOMM_MSM8916_BASEBAND_BAND_UNLOCKING_GUIDE.md](QUALCOMM_MSM8916_BASEBAND_BAND_UNLOCKING_GUIDE.md) 的英文原文中文译本，内容以英文版为准。

# 高通 MSM8916 基带频段解锁指南

## 1. 概述与架构

本文档为基于 **高通 Snapdragon 410（MSM8916）**、运行 OpenWrt / Linux 的设备（例如 Generic HMU05、UZ801、UF896、UFI001C 加密狗）解锁额外 LTE 和 WCDMA/GSM 蜂窝频段，提供全面、分步的技术指南。

### 硬件与固件背景
- **SoC**：高通 Snapdragon 410（MSM8916，四核 Cortex-A53）
- **Modem 核心**：高通 Hexagon QDSP6 v5（MSS 子系统）
- **RF 收发器**：高通 WTR2605 / WTR1605 多模 RFIC
- **基带固件**：`HIMI_U01_MODEM_V1.0`（或类似的 AMSS/Modem OS）
- **存储子系统**：eMMC 分区 `modemst1`（`/dev/mmcblk0p4`）、`modemst2`（`/dev/mmcblk0p5`）以及 `fsg`（`/dev/mmcblk0p2`），通过 `rmtfs` 用户态服务提供给 DSP。

### 出厂默认频段 vs. 解锁后频段
| 技术 | 出厂启用频段 | 解锁后可用频段 |
| :--- | :--- | :--- |
| **LTE (FDD)** | B1 (2100)、B3 (1800)、B5 (850)、B8 (900) | B1、B3、B5、**B7 (2600)**、B8、**B20 (800)**、**B28 (700)** |
| **LTE (TDD)** | *无* | **B38 (2600)**、**B40 (2300)**、**B41 (2500 - BSNL/Jio)** |
| **WCDMA/UMTS**| B1 (2100)、B5 (850)、B8 (900) | B1、B5、B8 |

> **已在 MF32LT 实测验证**（`MF32L_CT 20221129`，射频前端 QFE2320/2340 +
> QFE1520/2520）：出厂能力表报告 `1, 3, 5`；持久化
> `NV 6828 = 95 00 00 00 e0 01 00 00` 之后，能力表变为
> **`1, 3, 5, 38, 39, 40, 41`**，且 `eutran-38/39/40/41` 均可成功锁定。
> **无需 patch 固件** —— 能力表只是对已持久化 `NV 6828` 的一个视图（见 §9）。

---

## 2. 安全第一：分区与 NVRAM 备份

在发出任何底层高通 DIAG NV 写入命令之前，请备份 modem EFS 分区，以防止校准数据或 IMEI 永久丢失。

在设备上（或通过 SSH）运行：
```bash
# 1. Dump active modem NVRAM partitions
dd if=/dev/disk/by-partlabel/modemst1 of=/tmp/modemst1_factory.img bs=64k
dd if=/dev/disk/by-partlabel/modemst2 of=/tmp/modemst2_factory.img bs=64k
dd if=/dev/disk/by-partlabel/fsg of=/tmp/fsg_factory.img bs=64k

# 2. Transfer backups to host machine
scp root@192.168.8.1:/tmp/*_factory.img ~/modem_backups/
```

---

## 3. 暴露高通 DIAG 接口

在高通 MSM8916 OpenWrt 中，Hexagon DSP 通过共享内存 rpmsg 通道与应用处理器（AP）通信。DIAG 服务暴露在 modem 端点 `/dev/rpmsg_ctrl*` 上。

### 步骤 3.1：创建 RPMSG DIAG 端点
Linux 内核的 `rpmsg_char` 驱动提供 `RPMSG_CREATE_EPT_IOCTL` 用于创建动态端点。

识别 modem 的 rpmsg 控制节点（通常为 `/dev/rpmsg_ctrl2` 或 `/dev/rpmsg_ctrl3`）：
```bash
ls -l /dev/rpmsg_ctrl*
```

### 步骤 3.2：编译并运行 DIAG 桥接程序
一个轻量级用户态守护进程（`diag_bridge`）建立 RPMSG `DIAG` 端点，并在 `/dev/rpmsg0` 与 USB gadget 串口接口 `/dev/ttyGS0` 之间桥接双向流量：

```c
// diag_bridge.c snippet
int ctrl_fd = open("/dev/rpmsg_ctrl2", O_RDWR);
struct rpmsg_endpoint_info ept_info = { .name = "DIAG", .src = RPMSG_ADDR_ANY, .dst = RPMSG_ADDR_ANY };
ioctl(ctrl_fd, RPMSG_CREATE_EPT_IOCTL, &ept_info);

int rpmsg_fd = open("/dev/rpmsg0", O_RDWR | O_NONBLOCK);
int gs0_fd = open("/dev/ttyGS0", O_RDWR | O_NOCTTY | O_NONBLOCK);

// Bi-directional forwarding loop using select() between gs0_fd and rpmsg_fd
```

在设备上启动桥接程序：
```bash
/usr/sbin/diag_bridge &
```

通过 USB 连接到主机后，主机将检测到一个 CDC ACM 串口：
```bash
# On host Linux machine
ls -l /dev/ttyACM0
```

---

## 4. 高通 DIAG 协议与 NV 项规范

高通 modem 通过 DIAG 使用带 CRC-16 CCITT 的 HDLC 帧进行通信。

### 4.1 HDLC 帧与 CRC-16
- **帧定界符**：`0x7E`
- **转义字符**：`0x7D`（转义后的字节 = `byte ^ 0x20`）
- **CRC-16 多项式**：`0x8408`（CCITT 反向）
- **初始 CRC**：`0xFFFF`，最终异或：`0xFFFF`

### 4.2 数据包长度要求（关键）
许多自定义脚本因省略请求中尾部的 2 字节状态字段而以 `TimeoutError` 或 `DIAG_BAD_LEN_F`（0x15）失败：
- **`CMD_NV_READ`（0x26）**：必须恰好 **133 字节**
  - `uint8 cmd` = `0x26`（1 字节）
  - `uint16 nv_item`（2 字节，小端序）
  - `uint8 data[128]`（128 字节，请求中为零）
  - `uint16 status` = `0x0000`（2 字节）
  - *总负载 = 133 字节 + 2 字节 CRC + 1 字节定界符 = 136 字节。*
- **`CMD_NV_WRITE`（0x27）**：必须恰好 **133 字节**
  - `uint8 cmd` = `0x27`（1 字节）
  - `uint16 nv_item`（2 字节，小端序）
  - `uint8 data[128]`（128 字节，目标值以零填充）
  - `uint16 status` = `0x0000`（2 字节）
  - *总负载 = 133 字节 + 2 字节 CRC + 1 字节定界符 = 136 字节。*

响应中，`status == 0` 表示 `NV_DONE_S`（成功）。

---

## 5. 频段位掩码计算

### 5.1 LTE 频段掩码（NV 6828 - `NV_LTE_BC_CONFIG_I`）
LTE 频段位按 `1 << (Band - 1)` 索引，存储在一个 64 位小端序整数中。

| 字节偏移 | 覆盖的位 | 包含的频段 | 十六进制值 | 已启用频段 |
| :--- | :--- | :--- | :--- | :--- |
| **Byte 0** | Bits 0–7 | B1–B8 | `0xD5` | B1 (`0x01`) + B3 (`0x04`) + B5 (`0x10`) + B7 (`0x40`) + B8 (`0x80`) |
| **Byte 1** | Bits 8–15 | B9–B16 | `0x00` | 无 |
| **Byte 2** | Bits 16–23 | B17–B24 | `0x08` | B20 (`1 << 3` = `0x08`) |
| **Byte 3** | Bits 24–31 | B25–B32 | `0x08` | B28 (`1 << 3` = `0x08`) |
| **Byte 4** | Bits 32–39 | B33–B40 | `0xA0` | B38 (`1 << 5` = `0x20`) + B40 (`1 << 7` = `0x80`) |
| **Byte 5** | Bits 40–47 | B41–B48 | `0x01` | B41 (`1 << 0` = `0x01`) |

**完整的 6 字节十六进制字符串**：
```text
d5 00 08 08 a0 01
```

> **MF32LT 实测值。** MF32LT 上实际持久化的是
> `95 00 00 00 e0 01 00 00` —— 第 0 字节 `0x95` 置位 B1/B3/B5/B8，第 4 字节
> `0xE0` 置位 B38/B39/B40，第 5 字节 `0x01` 置位 B41。得到的能力表报告
> **`1, 3, 5, 38, 39, 40, 41`**（B8 位在掩码中、也出现在 NAS 偏好里，但本
> 固件构建未把它声明为 capability）。上面的 `d5 00 08 08 a0 01` 示例还额外
> 置位了 B7/B20/B28，而 MF32LT 的射频前端并不调谐这些频段。

### 5.2 WCDMA 与 GSM 频段掩码（NV 1877 - `NV_RF_BC_CONFIG_I`）
- Bit 7: GSM DCS 1800
- Bit 8: GSM EGSM 900
- Bit 9: GSM PGSM 900
- Bit 19: GSM 850
- Bit 21: GSM PCS 1900
- Bit 22: WCDMA Band I (2100)
- Bit 26: WCDMA Band V (850)
- Bit 49: WCDMA Band VIII (900)

**完整的 8 字节十六进制字符串**：
```text
80 03 68 04 00 00 02 00
```

---

## 6. 执行：写入 NV 项

保存以下 Python 自动化脚本，并针对主机的 `/dev/ttyACM0` 端口运行：

```python
#!/usr/bin/env python3
import serial, struct, time

def crc16(data: bytes) -> int:
    crc = 0xFFFF
    for b in data:
        crc = (crc >> 8) ^ CRC_TABLE[(crc ^ b) & 0xFF]
    return crc ^ 0xFFFF

# Precompute CRC table
CRC_TABLE = []
for i in range(256):
    crc = i
    for _ in range(8):
        crc = (crc >> 1) ^ 0x8408 if crc & 1 else crc >> 1
    CRC_TABLE.append(crc)

def hdlc_encode(payload: bytes) -> bytes:
    crc = crc16(payload)
    raw = payload + struct.pack('<H', crc)
    out = bytearray()
    for b in raw:
        if b in (0x7E, 0x7D):
            out.append(0x7D)
            out.append(b ^ 0x20)
        else:
            out.append(b)
    out.append(0x7E)
    return bytes(out)

def write_nv(ser, nv_id: int, hex_data: str):
    data = bytes.fromhex(hex_data).ljust(128, b'\x00')
    # Exact 133-byte packet: cmd (1) + nv_id (2) + data (128) + status (2)
    payload = struct.pack('<BH', 0x27, nv_id) + data + struct.pack('<H', 0)
    frame = hdlc_encode(payload)
    ser.reset_input_buffer()
    ser.write(frame)
    ser.flush()
    time.sleep(0.5)
    resp = ser.read(ser.in_waiting or 200)
    target = bytes([0x27]) + struct.pack('<H', nv_id)
    pos = resp.find(target)
    if pos >= 0:
        status = int.from_bytes(resp[pos+131:pos+133], 'little')
        print(f"NV {nv_id} write result: status={status} (0=OK)")
    else:
        print(f"NV {nv_id} write: acknowledgment received ({len(resp)} bytes)")

ser = serial.Serial('/dev/ttyACM0', baudrate=115200, timeout=3)
ser._update_dtr_state = lambda: None
ser._update_rts_state = lambda: None

# 1. Unlock LTE Bands (B1, B3, B5, B7, B8, B20, B28, B38, B40, B41)
write_nv(ser, 6828, "d5000808a001")

# 2. Unlock GSM & WCDMA Bands
write_nv(ser, 1877, "8003680400000200")

ser.close()
```

### 步骤 6.1：将更改提交到 Flash（关键 —— 必读）

> **仅靠 `sync` 不会让 NV 写入持久化。** 这是"解锁在重启前有效、重启后
> 回退"的最常见原因。

#### 为什么 `sync` 不够

DIAG `NV_WRITE_F`（0x27）命令写入的是 **modem 的 RAM 中的 EFS 缓存**，而不是
直接写 eMMC。只有 modem 固件自己的 **EFS sync 定时器**触发、且 `rmtfs` 守护
进程把脏页刷回 `modemst1`/`modemst2` 分区时，写入才真正持久化。

- AP 侧的 `sync` 只刷 **AP 自己**的页缓存，不会触及 modem 的 RAM 缓存。
- MF32LT 实测 sync 延迟：写入后 `/dev/mmcblk0p4`（`modemst1`）的 md5
  **在 120 s 与 150 s 之间**才发生变化（modem 会把写入攒到周期性 sync 窗口）。
  它**不是**即时生效的。

#### 可靠流程

1. **写入 NV 项**（例如 `diag_nv write 6828 ...` 或上面的 Python DIAG 脚本）。
2. **轮询分区 md5 直到它变化。** 在变化之前**不要**重启：

   ```bash
   # 记录基线
   P4_BEFORE=$(ssh root@192.168.8.1 "md5sum /dev/mmcblk0p4 | cut -d' ' -f1")
   P5_BEFORE=$(ssh root@192.168.8.1 "md5sum /dev/mmcblk0p5 | cut -d' ' -f1")

   # 等待 modem 刷盘（每 10 s 轮询一次，最多 5 分钟）
   for i in $(seq 1 30); do
       sleep 10
       P4=$(ssh root@192.168.8.1 "md5sum /dev/mmcblk0p4 | cut -d' ' -f1")
       if [ "$P4" != "$P4_BEFORE" ]; then
           echo "在约 $((i*10)) s 观测到 EFS sync（p4 已变化）"
           break
       fi
   done
   ```

3. **只有在 md5 变化之后**才重启：
   ```bash
   ssh root@192.168.8.1 "sync; reboot"
   ```

4. **重启后验证** NV 项确实保留，**并且**能力表反映了它：
   ```bash
   ssh root@192.168.8.1 "diag_nv read 6828"            # 必须显示 e0 01 ...
   ssh root@192.168.8.1 "qmicli -p -d /dev/wwan0qmi0 --dms-get-band-capabilities"
   # 期望: LTE bands: '1, 3, 5, 38, 39, 40, 41'
   ```

#### MF32LT 实测数据（固件 `MF32L_CT 20221129`）

| 写入后时间 | `/dev/mmcblk0p4` md5 | `diag_nv read 6828`（RAM） | 已持久？ |
| :--- | :--- | :--- | :--- |
| 0 s | 未变 | 新值 | 否 |
| 30 s | 未变 | 新值 | 否 |
| 120 s | 未变 | 新值 | 否 |
| **150 s** | **已变** | 新值 | **是** |
| 重启后 | 已变 | **新值** | **是** |

> **经验法则：** 任何 `NV_WRITE_F` 之后，等到 `modemst1` 的 md5 变化（通常
> 2–3 分钟）再重启。若提前重启，modem 会从分区重新加载旧 NV，你的写入会被
> 静默丢弃。
>
> **捷径：** 这段等待可以换成一次显式同步请求，见 §10.2——大约一秒即可持久。

#### 为什么 `rmtfs` 以读写模式运行（不要加 `-r`）

`/etc/init.d/rmtfs` 有意以 `rmtfs -P -s`（共享内存后端、读写模式）启动。modem
固件会周期性做 EFS sync；如果 `rmtfs` 拒绝写入，modem 会以致命 SSR 崩溃。
原厂 Android 的 `rmt_storage` 同样是全读写模式。

#### 重启 ModemManager（可选，仅用于获得一次干净查询）

```bash
ssh root@192.168.8.1 "/etc/init.d/modemmanager restart"
```

---

## 7. 关键修复：防止脚本回退

默认情况下，OpenWrt 中现有的运营商自动配置脚本可能会在非 Jio 网络处于活动状态时，或在 LTE 搜索检测到附近的 Jio/Loop 导频时，尝试将频段锁定回出厂默认值。

### 7.1 根本原因
在 `/usr/sbin/modem-led-monitor` 中：
```bash
# BUGGY ORIGINAL CODE:
case "$op_name" in
    *[Jj]io*|*[Rr]eliance*|*"IN Loop"*) is_jio=1 ;;
esac
if [ "$is_jio" = "1" ]; then
    mmcli -m "$m_idx" --set-current-bands="eutran-1|eutran-3|eutran-5|eutran-8"
fi
```
1. 在自动网络搜索期间，非 Jio SIM 卡（例如 BSNL `40471`）会监听到 Jio（`405861` / "IN Loop"）的邻区基站导频。
2. 脚本错误地将该运营商识别为 Jio。
3. 它执行了 `mmcli --set-current-bands="eutran-1|eutran-3|eutran-5|eutran-8"`。
4. ModemManager 将此调用转换为 QMI DMS 命令，**把 NV 6828 覆盖回出厂值 `0x95`**。

### 7.2 永久修复
在 `msm89xx/base-files/usr/sbin/modem-led-monitor` 和 `openwrt/target/linux/msm89xx/base-files/usr/sbin/modem-led-monitor` 两处：

1. 将 `is_jio` 检查严格限制为运营商 MCC/MNC（`4058xx`），当存在非 Jio 运营商代码时显式忽略邻区基站名称：
   ```bash
   case "$op_code" in
       4058[4-7][0-9]) is_jio=1 ;;
       404*|405*) is_jio=0 ;;
       *)
           case "$op_name" in
               *[Jj]io*|*[Rr]eliance*) is_jio=1 ;;
           esac
           ;;
   esac
   ```

2. 如果为了避免在较旧的 modem 固件上发生 IRAT 2G/3G 崩溃而需要限制 Jio 频段，则**动态查询支持的频段**，而不是硬编码出厂频段：
   ```bash
   if [ "$is_jio" = "1" ]; then
       local sup_bands="$(mmcli -m "$m_idx" --output-keyvalue 2>/dev/null | awk -F': ' '/modem.generic.supported-bands.value/ {print $2}')"
       local lte_bands=""
       for b in $(echo "$sup_bands" | tr -s ', ' '\n'); do
           case "$b" in
               eutran-*) lte_bands="${lte_bands:+${lte_bands}|}$b" ;;
           esac
       done
       if [ -n "$lte_bands" ]; then
           mmcli -m "$m_idx" --set-current-bands="$lte_bands" >/dev/null 2>&1 || true
       fi
   fi
   ```

---

## 8. 验证与运行测试

### 步骤 8.1：验证支持的频段与当前频段
查询 modem 状态：
```bash
mmcli -m 0
```

预期输出：
```text
  ----------------------------------
  Bands    |              supported: utran-1, utran-5, utran-8, eutran-1, eutran-3, eutran-5, 
           |                         eutran-7, eutran-8, eutran-38, eutran-40, eutran-41
           |                current: utran-1, utran-5, utran-8, eutran-1, eutran-3, eutran-5, 
           |                         eutran-7, eutran-8, eutran-38, eutran-40, eutran-41
```

### 步骤 8.2：通过 QMI 验证活动 RF 调谐
验证 modem 射频确实已调谐到扩展后的频率：
```bash
qmicli -d /dev/wwan0qmi0 --nas-get-rf-band-info
```

预期输出：
```text
[/dev/wwan0qmi0] Successfully got RF band info
Band Information:
	Radio Interface:   'lte'
	Active Band Class: 'eutran-1'
	Active Channel:    '465'
```

检查系统选择偏好：
```bash
qmicli -d /dev/wwan0qmi0 --nas-get-system-selection-preference
```

预期输出：
```text
[/dev/wwan0qmi0] Successfully got system selection preference
	LTE band preference: '1, 3, 5, 7, 8, 38, 40, 41'
```

### 步骤 8.3：将解锁的频段应用于 netifd / 网络
配置 `/etc/config/network` 以使用多模并优先 4G：
```bash
uci set network.modem.allowedmode='3g|4g'
uci set network.modem.preferredmode='4g'
uci commit network
/etc/init.d/network reload
```

---

## 9. 能力表来自 NV 6828，而非固件

> **本节纠正一个流传甚广的误解。** 在 MSM8916 `MPSS.DPM.1.0` 固件上，
> `DMS GetBandCapabilities` **不是**编译期常量，而是由 **已持久化的**
> `NV 6828`（`NV_LTE_BC_CONFIG_I`）推导而来。这一点已在 MF32LT
> （固件 `MF32L_CT 20221129`）上实测证明。

### 9.1 误导所有人的症状

如果你写入 `NV 6828 = 95 00 00 00 e0 01 00 00`（B1/3/5/8/38/39/40/41）后
立即尝试锁定某个 TDD 频段，会得到：

```text
$ mmcli -m 0 --set-current-bands="eutran-40"
error: ... QMI protocol error (25): 'DeviceUnsupported'
```

……而且能力表仍只显示 `1, 3, 5`。看起来像是固件把 B1/3/5 写死了。
**并非如此。**

### 9.2 实际发生了什么

`DMS GetBandCapabilities` 读取的是**已持久化分区**（`modemst1`）中的
`NV 6828`，而不是 modem 的 RAM 副本。如果你的写入还停留在 RAM 缓存里
（尚未被 modem 的 EFS sync 定时器刷出），查询返回的就是**旧值** —— 于是
只有 `1, 3, 5`，并且 `DeviceUnsupported`。

一旦写入被刷出（见 §6.1）且 modem 重启，**同一个查询**就会返回完整的 TDD
集合，锁定频段也成功：

```text
# EFS sync + 重启后，NV 6828 = 95 00 00 00 e0 01 00 00:
$ qmicli -p -d /dev/wwan0qmi0 --dms-get-band-capabilities
    LTE bands: '1, 3, 5, 38, 39, 40, 41'

$ mmcli -m 0 --set-current-bands="eutran-40"
successfully set current bands in the modem

$ mmcli -m 0 --set-current-bands="eutran-38"
successfully set current bands in the modem
```

### 9.3 实测证明（MF32LT，`MF32L_CT 20221129`）

| 阶段 | `diag_nv read 6828`（RAM） | `modemst1` md5 | `DMS GetBandCapabilities` | 锁 B40 |
| :--- | :--- | :--- | :--- | :--- |
| 出厂 | `95 00 00 00` | 基线 | `1, 3, 5` | `DeviceUnsupported` |
| 写全掩码 | `95 00 00 00 e0 01 00 00` | **未变** | `1, 3, 5` | `DeviceUnsupported` |
| 等 150 s（EFS sync） | `95 00 00 00 e0 01 00 00` | **已变** | `1, 3, 5` | `DeviceUnsupported` |
| 重启后 | `95 00 00 00 e0 01 00 00` | 已变 | **`1, 3, 5, 38, 39, 40, 41`** | **成功** |

> **要点：** 能力表是对**已持久化 NV 6828** 的**视图**。仅停留在 RAM 的
> 写入不会改变固件报告的任何内容。先持久化，TDD 频段才会既可见*又*可锁。

### 9.4 为什么这很重要

- **无需 patch 固件**即可在射频前端支持的 MSM8916 设备上启用 LTE TDD
  （例如 QFE2320/2340 MMMB PA + QFE1520/2520）。
- 唯一要求是 **`NV 6828` 的写入真正到达分区**（见 §6.1）。
- 这也解释了为什么早前"固件写死 B1/3/5"的报告是错的：它们观测到的是一次
  **未持久化**的写入。

### 9.5 注意事项

- 在 `NV 6828` 中持久化某个频段，只是让它**被声明且可锁定**，本身并不保证
  能在该频段注册 —— 还需要有效的 RF 校准（`/nv/item_files/rfnv/*`）和
  运营商 provisioning。
- 某些射频通路需要逐频段校准数据。如果某频段已声明但设备无法附着，请检查
  对应的 `rfnv` 项（见 §9.6）。

### 9.6 从 QCN 备份恢复 RF 校准

QCN 文件是一个 **OLE 复合文档**，包含：
- `NV_NUMBERED_ITEMS/NV_ITEM_ARRAY` —— 编号 NV 项（NV 550、6828、1877、…）
- `EFS_Backup/EFS_Dir` + `EFS_Data` —— EFS 文件树，包括
  `/nv/item_files/rfnv/*`（RF 校准）

本项目备份卷中的 QCN 文件：

| 文件 | NV 项 | EFS 文件 | IMEI | NV 6828 |
| :--- | :--- | :--- | :--- | :--- |
| `mf32.qcn` | 529 | **0** | 无 | `0x95` |
| `868408030580779.qcn` | 1294 | **1179** | `868408030580779`（本机） | `0x95` |
| `base.qcn` | 1294 | 1179 | 通用出厂 | `0x95` |

`868408030580779.qcn` 是**本机的原厂完整备份**，也是唯一带有完整 RF 校准集的
文件。它的 `EFS_Data` 与 `base.qcn` **逐字节相同**；只有 NV 数组（IMEI）不同。

恢复缺失的 `rfnv` 项用 `diag_efs put`，随后**同样适用 §6.1 的持久化等待**：

```bash
# 对每个缺失的 /nv/item_files/rfnv/<id>：
scp <id>.bin root@192.168.8.1:/root/
ssh root@192.168.8.1 "diag_efs put /root/<id>.bin /nv/item_files/rfnv/<id> --force"
# -> "<path>: wrote N bytes; read-back N bytes -> MATCH"
```

然后按 §6.1 轮询 `modemst1` 的 md5，确认后再重启。

> **注意：** `diag_efs put` 与 `NV_WRITE_F` 写入的是同一个 RAM EFS 缓存。
> 读回 `MATCH` 只确认 RAM 副本正确；分区会在下一次 modem EFS sync 时更新。
> 在此之前重启会丢失该改动。

## 10. 现在的工具链：nvitem、强制 EFS 同步、LuCI 卡片

上面的流程依然有效，但下面三点已在硬件上实测，并且已经进了固件。

### 10.1 `nvitem`：读写编号 NV 项

`packages/imei-tool/src/nvitem.c` 安装为 `/usr/sbin/nvitem`：

```bash
nvitem get 6828                    # NV 6828: 95 00 00 00 e0 01 00 00 ...
nvitem set 6828 95000000e0010000   # NV 6828 written (8 bytes)
```

它走的就是 DIAG 的 `NV_READ_F`/`NV_WRITE_F`（0x26/0x27），设备节点
`/dev/rpmsg0`（由 `diag-bind` 创建），不需要 Python 脚本或手工 HDLC 组帧。

### 10.2 强制 EFS 同步，不必等 2–3 分钟

§6.1 是等 modem 的周期性 EFS sync 定时器。modem 也接受显式的同步请求，
发一次就不用等了：

```bash
flock /var/lock/himi-ok-diag.lock \
    diag_logtool req 4b13300001002f00 0x4b
```

在 MF32LT（`MF32L_CT 20221129`）上把 `NV 6828` 从
`95 00 00 00 00 00 00 00` 写成 `95 00 00 00 e0 01 00 00` 的实测：

| 步骤 | `nvitem get 6828` | 是否持久 |
| :--- | :--- | :--- |
| `nvitem set` 之后 | `95 00 00 00 e0 01 00 00` | 否（仅在 RAM） |
| 发出同步请求后 | 同上 | 是 |
| modem stop/start 后 | 同上 | 是 |
| 整机重启后 | 同上 | **是** |
| `--dms-get-band-capabilities` | `1, 3, 5, 8, 38, 39, 40, 41` | — |

`flock` 是给 `himi-ok-diag` 让路用的——它也在占用 DIAG 口，不加锁时同步请求
和 IMEI 守卫会互相踩。

### 10.3 LuCI 卡片

`系统 → 蜂窝网络 → 频段能力 (NV 6828)` 会显示掩码、解码成频段号，并允许勾选
B1/3/5/8/38/39/40/41。点“应用”会执行 `cellular-bandcap set <16 位 hex>`：
写 NV → 发同步请求 → 回读校验 → 重启 modem。底层脚本是
`/usr/sbin/cellular-bandcap`（`get` / `set <16 位 hex>`），命令行同样可用。

### 10.4 不要跨设备拷 `modemst1`/`modemst2`

实测：把一台报告 `1, 3, 5, 8, 38, 39, 40, 41` 的设备的 EFS 分区刷到一台
只报告 `1, 3, 5, 8` 的设备上，**频段能力不会跟着过去**。

```
# 刷入另一台的 p4/p5 并重启之后
LTE bands: '1, 3, 5'        # band 8 丢了
IMEI: 读不到
p4/p5 已被 modem 重写（0f1c02de / 5d4179d9）
```

modem 启动时会重新初始化 EFS，外来镜像会被替换成一份新的、不完整的集合。
恢复只能靠操作前做的分区备份（操作时先停 modem）：

```bash
echo stop > /sys/class/remoteproc/remoteproc0/state
dd if=/root/p4-before.img of=/dev/mmcblk0p4 bs=64K conv=fsync
dd if=/root/p5-before.img of=/dev/mmcblk0p5 bs=64K conv=fsync
sync; reboot
```

目前见过的每一台设备 `fsg`（`/dev/mmcblk0p2`）都逐字节相同，只有
`modemst1`/`modemst2` 不同，而它们不可移植。
