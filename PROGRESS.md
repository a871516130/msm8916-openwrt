# MF32LT 移植进度记录

## 2026-12-18 会话（6）：从上游挑补丁 + 同步在途工作

### 上游关系（重要）

`akbar-npj/msm8916-openwrt` 与我们是**两条独立历史**（`git merge-base` 返回 1），
它 1683 个提交我们没有、我们 530 个它没有 → **不能 merge**，只能按提交挑。
上游最新 2026-12-17（PR #236）。

### 挑过来的（`msm89xx/patches/`）

| 上游提交 | 内容 | 说明 |
|---|---|---|
| `576e842e` | `888-asoc-qcom-q6asm-dai-fix-stream-teardown-race` | 通话路径 stream 拆除竞态；我们 `CONFIG_SND_SOC_QDSP6=m`，`q6asm-dai.ko` 在镜像里。上游先编为 884、后重编号 888，按最终号收 |
| `30e1fa8f` | firstboot 可重入 + `tests/firstboot-guard/` | base-files 升级后 `99-msm89xx-firstboot` 会重跑，加了 guard |
| `60734df1` | ufi-voice 关闭 PCM 前 `voicectl quiesce` | 修 AFE close 超时 -110 导致的 Q6 音频卡死。移植时 `PKG_RELEASE` 取 28（上游 30→31） |
| `886`（并入 `873`） | bms `last_ocv` 非零守卫 | 上游单独一个补丁号，但我们 `873` 改的是同一个函数，合并后重新生成 hunk，`patch -p1 --fuzz=0` 通过 |

### 没要的

- `882` jz08c-v50 / `883` mf800b-lcd DTS：板子我们没有
- `884`/`885` st7735r：`CONFIG_DRM_TINY_ST7735R` 未启用，驱动没编
- `887` qcom_smd bounce buffer：`CONFIG_QCOM_SMD` 未启用（只有 `SMD_RPM=y`）
- power-button 5 个提交：上游仍保留双击重启、松手触发，与用户要求的语义相反；
  而且**上游的 813 补丁仍只有 `PON_PSHOLD_WARM_RESET`，没修 `data->mode` 的关机 bug**
- `5050ff26` 默认 SIP 账号：上游演示配置，和我们的 `ufi-voice-asterisk-apply` 不同

### 同步踩坑（两次）

- `openwrt/` 是构建树，**直接 `make` 不会同步真源**：
  - `packages/` → `openwrt/package/msm8916/`（只有 `./build.sh` 的 `sync_project_packages()` 会做）
  - `msm89xx/` → `openwrt/target/linux/msm89xx/`（`install_target()` 的 `cp -a`）
  - 不同步的后果：改了补丁/脚本，编出来的镜像里还是旧内容（`luci-app-music` 的
    `[object HTMLButtonElement]` 就是这么来的）
- 同步时用「先 `rm -rf` 再 `cp -a`」，否则真源已删除的旧文件会残留在包里
  （`ufi-voice` 的 `ufi-voice-call`/`calllog` 就残留过）

## 2026-12-16 会话（5）：按键语义纠正 + 关机 bug（poweroff 其实是重启）

### 按键语义（用户纠正）
- **GPIO34（原厂 `key_freset`）是「复位键」，电源键是 PMIC 的 `pm8941_pwrkey`
  （PON），两者独立。** 我们此前把 GPIO34 映射成 `KEY_POWER` 是错的。
- DTS 已改为 `KEY_RESTART` + `label = "Reset"`（`9671dc46`），procd 会走
  `/etc/rc.button/reset`（长按 5 s 恢复出厂，短按无动作）；开机按住仍是 recovery
  （lk2nd 直接采样 GPIO34，与 linux,code 无关）。
- **未刷机前的用户态桥接**（旧 DTB 仍报 `KEY_POWER`）：
  - `pwrkey-monitor` 调 handler 时带 `PWRKEY_SRC=pmic`；
  - `/etc/rc.button/power` 见到「没有 `PWRKEY_SRC`」就 `exec /etc/rc.button/reset`
    → 旧镜像上按复位键不再变成「双击重启 / 长按关机」。
  - 两份文件已直接下发到设备 overlay（`/sbin/pwrkey-monitor`、
    `/etc/rc.button/power`），重启 pwrkey-monitor 后实测：复位键 SEEN=0/2 无动作，
    电源键 SEEN=1 仍进双击窗口。

### 「关机后按电源键开不了机」的根因
- `msm-poweroff.c` 对 **restart 和 poweroff 都编程 PS_HOLD_RESET_CTL = 0x1
  （warm reset）**。PS_HOLD 拉低后 PMIC 按这个值动作，0x1 = **复位 AP**，
  所以 `poweroff` 实际是「重启」，PMIC 从未断电 → 不存在「按电源键唤醒」这一步。
- lk2nd 的参照（`platform/msm_shared/reboot.c`）：
  `shutdown_device()` → `PON_PSHOLD_SHUTDOWN (0x4)`；
  `reboot_device()` → `PON_PSHOLD_HARD_RESET (0x7)`，warm reset 只给 dload/EDL。
  （`dev/pmic/pm8x41/include/pm8x41.h`：`WARM_RESET 0x1 / SHUTDOWN 0x4 / HARD_RESET 0x7`）
- 修复（`813-msm8916-reboot-to-edl-support.patch`）：回调改成 `fn(u32 type)`，
  `do_msm_poweroff()` 按 `data->mode` 选择——`SYS_OFF_MODE_POWER_OFF → 0x4`，
  其余仍 `0x1`（保持已验证的重启行为不变）。真关机后 KPDPWR / VBUS 才能唤醒。

### 启动/关机日志（区分「PMIC 没醒」与「醒了但启动链挂了」）
- 新增 `/etc/init.d/boot-journal`（START=99）：每次启动向
  `/root/boot-journal.txt` 追加 `boot uptime=…`；
  `/etc/rc.button/power` 在 `exec /sbin/poweroff` 前追加一行 `poweroff hold=…s`。
- 判断：关机行之后出现新的 boot 行 = PMIC 醒了、SoC 跑了；没有新行 = PMIC 没醒。
- 已 enable（`S99boot-journal`）并在设备上产生第一条记录。

### 双击重启已移除 + 「长按 5 秒」改用 procd 定时器
- 用户要求：**不要双击重启**。`/etc/rc.button/power` 删掉 `SHORT_MAX`/`DBL_WINDOW`/`STATE`
  与双击分支，短按（包括连按两下）一律无动作；长按 ≥4 s 的行为不变。
- 顺带修掉「长按 5 秒永远触发不了」：`gpio-button-hotplug` 上报的 `SEEN` 是
  `(jiffies 差)/HZ` 的**整数截断**，人手"5 秒"常测成 4 → `SEEN >= 5` 永远不成立。
  改为走 procd 的定时器：`pressed` 返回 5 → 5 秒到点时 procd 发 `ACTION=timeout`
  （此时键还按着）→ 立即恢复出厂；`released` 只作兜底，并用 `/tmp/.reset-fired`
  去重，避免定时器与松手各触发一次。旧 DTB 路径（GPIO34 报成 `KEY_POWER`）在
  `power` 里同样把 `pressed` 转发出去（`exit 5`）来启动这个定时器。
- 设备实测（`factoryreset`/`reboot` 用桩替换）：`pressed` → exit 5；`timeout` → 恢复出厂；
  其后 `released SEEN=5` 被去重；短按 `SEEN=2` 无动作；电源键 `SEEN=1` 无动作。
- 文档同步：`POWER_BUTTON.md`、`POWER_BUTTON.zh-CN.md`、`POWER_BUTTON.md.zh-CN.md`、
  `README(.zh-CN).md`、`Docs/Boards/JZ02(.zh-CN).md` 去掉双击描述。

### 镜像重建（关机修复 + 复位键 DTS + fullcone）
- 构建方式：宿主机直接 `make -j8 world`（docker 需要 sudo 密码，当前不可用）。
- **卡点 1 · fullcone**：`kmod-nft-fullcone`（turboacc 的 out-of-tree 模块，2023 年）
  的 `nft_fullcone_validate()` 还带着 pre-6.13 的第三个参数
  `const struct nft_data **data`，而 6.12 的 `nft_expr_ops.validate` 只要两个参数；
  GCC 14 把 `-Wincompatible-pointer-types` 当错误。函数体没用到该参数，删掉即可。
  因 `package/turboacc` 是 `feeds install` 出来的目录（每次 prepare 重建），补丁由
  `scripts/openwrt-prepare.sh` 的 `apply_compatibility_fixes()` 生成
  `patches/001-nft-validate-kernel-6.12.patch`（跑在 `update_feeds` 之后）。
- **卡点 2 · testdisk**：`openwrt/package/disk_restore/`（12-10 建、仓库里没有、
  12-09 出货镜像里也没有）的 testdisk 7.2 缺 `#include <libgen.h>`，
  `basename()` 隐式声明在 GCC 14 下是错误。该目录连同 ddrescue 挪到
  `openwrt/disk_restore.parked/`（未删），`.config` 里关掉这两个包。
- **注意**：`make world` 会遍历**所有**包目录（含 `.config` 未选中的），
  所以构建树里任何编不过的本地包都会卡住整个镜像。
- 结果：`EXIT=0`，镜像 09:07 重出。逐项验证：
  - `boot.img` 内追加的 DTB：`label = "Reset"`、`linux,code = <0x198>`
  - `boot.img` 内核里含 `cmp w2,#1 / mov w0,#4 / csinc`（POWER_OFF→0x4，其余→0x1）
  - rootfs 的 `rc.button/power`、`rc.button/reset`、`pwrkey-monitor`、
    `boot-journal` 与 `msm89xx/base-files/` 逐字节一致
  - `lib/modules/6.12.112/nft_fullcone.ko` 在镜像里，manifest 含 `kmod-nft-fullcone`

### 判断"设备上到底是哪版内核"的正确方法
- **`uname -a` 的日期没用**：内核版本串来自 `SOURCE_DATE_EPOCH`（可复现构建），
  旧镜像和新镜像都打印 `Sat Oct 17 21:45:38 2026`。
- 可靠判据（按可靠性排序）：
  1. `tr -d '\0' < /proc/device-tree/gpio-keys/button-restart/label`
     → `Reset` = 新 DTB，`Power` = 旧 DTB
  2. `head -c 7075840 /dev/mmcblk0p13 | sha256sum`
     → 新 boot 镜像的 kernel 成员哈希 `05b95cca…d1aba1`（7075840 B）
  3. rootfs 侧：`/lib/modules/6.12.112/nft_fullcone.ko` 存在 = 新 rootfs
- `sysupgrade` 确实会写 boot：`/lib/upgrade/platform.sh` 的 `platform_do_upgrade()`
  把 tar 里的 `sysupgrade-<board>/kernel`（就是 boot.img 去掉 metadata 签名，
  7075840 B，`ANDROID!` 头）`dd` 到 `find_mmc_part boot`（`/dev/mmcblk0p13`），
  再写 `root` 到 `/dev/mmcblk0p14`。

### 真关机没生效（新内核实测）：日志加 RTC 计时
- 实测（电池，`lbc-chgr=0`、`Discharging`）：LED 闪 6 次 → 约 40-50 s 后自己回来了。
  处理程序确实走了 poweroff 分支（日志有 `poweroff hold=4s`），但 PMIC 没保持断电。
- `uname`/墙钟都不可用（`SOURCE_DATE_EPOCH` 固定 + `sysfixtime` 每次开机把时间
  重置成固件文件时间）。**改用 PMIC RTC**：`/sys/class/rtc/rtc0/since_epoch`
  在常电域里连续走（实测 5 s 差 5 s），跨关机也能继续计数，只是不能写（`RTC_SET_TIME: ENODEV`）。
- 日志现在每条都带 `rtc=<秒>`，于是关机前后两个 rtc 之差就是**真实关机时长**：
  - 差 ≈ 50 s（= 启动耗时）→ PMIC 复位了 AP（PS_HOLD 动作没生效）
  - 差 ≫ 50 s → 真的断电了，是之后被某个唤醒源叫醒
  - boot 行 rtc 归零/大幅回退 → RTC 也断电了
- 已核实 PON 侧不是"回调没注册"：`pm8916-pon` 内建并已绑定
  （`/sys/bus/platform/drivers/pm8916-pon/200f000.spmi:pmic@0:pon@800`），
  `pon@800` 的 `reg=0x800`、`compatible=qcom,pm8916-pon` 都正常。

### 根因确认：`data->mode` 在这个内核里恒为 0（poweroff 从未写 0x4）

- `sys_off_notify()`（`kernel/reboot.c`）里是 **`data.mode = mode`**——notifier 传进来的值，
  而不是 `handler->mode`（mainline 是后者）。而 `do_kernel_power_off()` 调
  `atomic_notifier_call_chain(&power_off_handler_list, 0, NULL)`，传的就是 **0**。
  于是 poweroff 时 `data->mode == 0 != SYS_OFF_MODE_POWER_OFF`，`do_msm_poweroff()`
  **永远走 warm reset 分支**：写 `0x1` → PS_HOLD 拉低 → PMIC 立即复位 AP
  （`mdelay(10000)` 根本轮不到，IMEM 也不写）。
- 这解释了此前全部观测：IMEM 标记存活、`bootstatus=32`(CARDRESET)、
  poweroff→内核启动只有 14 s（= 引导器耗时，没有 10 s mdelay）。
- 对照 u-boot 2026-06 的 `pm8916_pon` 系列补丁：`SHUTDOWN 0x4 / WARM_RESET 0x1 /
  HARD_RESET 0x7`，enable 位在 `CTL2` bit7，序列也是"清 enable → 延时 → 写 type → 置 enable"，
  与我们一致 → 值没错、序列没错，只是**从来没被调用**。
- 修复（`297a9938`）：拆成 `do_msm_sys_off(data, bool poweroff)` +
  `do_msm_restart()` / `do_msm_poweroff()` 两个包装器，RESTART/POWER_OFF 各注册一个，
  不再看 `data->mode`。
- 顺带修补丁本身：`813` 的 `msm-poweroff.c` hunk 以**新增行结尾**，GNU patch 2.7.6
  对这类 hunk 一律 `Hunk #1 FAILED`（`--fuzz=0` 必失败，默认 fuzz 也救不了）。
  已用 `diff -u` 重新生成整段，现在 `patch -p1 --fuzz=0` 干净通过。
- 诊断位置也纠正：IMEM `0xff4` 以上**会被 bootloader 覆盖**（实测写 `0x33334444`
  重启后变成别的值）；真正跨复位保留的是 `0xef0`–`0xfc0`。所以
  `0xef0`=PS_HOLD_RESET_CTL 回读、`0xef4`=PS_HOLD 值、`0xef8`=`"POFF"` magic。
  断电才丢 → 下次启动读 `0xef0` 就能知道"到底写了什么、PMIC 有没有真断电"。

### 已验证：真断电成功（2026-12-16 13:36，USB 供电）

`make target/linux/clean` → `make -j8 world` → 刷 `boot.img`（`sha256 66cab8df…`）。
`poweroff` 走完整用户态路径（busybox → SIGUSR2 → procd 停服务 → `reboot(RB_POWER_OFF)`），
开机日志：

```
boot uptime=51.98 rtc=142995 bootstatus=0 imem=0x82100098 ctl=0xC8024850 hold=0xAFD3EFFA magic=0x0D0802C4
```

- `bootstatus=0`（冷启动），此前一直是 `32` = `WDIOF_CARDRESET` → **这次不是复位**。
- `imem`/`ctl`/`hold`/`magic` 全是随机值（而不是标记 `0x5A5A1234`、也不是内核写的
  `0x4`/`0xdead`）→ SRAM 掉电，**PMIC 真的断电了**。
- 设备约 3 s 后自己回来，是 **USB 的 VBUS 作为唤醒源**（`lbc-chgr online=1`）。
  电池供电时不会这样，需要拔掉 USB 复测"关机后按电源键开机"。

顺带确认的两件事：
- `poweroff`（不带 `-f`）**只是给 procd 发信号**，busybox 立刻返回 0，真正的关机在
  procd 里做，整个过程要 30–50 s（停服务 + sync）才拉低 PS_HOLD —— 长按电源键后
  LED 闪完设备还会活一会儿是正常的。
- 之前 `dmesg` 里查不到 `Power down` 会误导：那次根本没进内核；现在断电成功后
  日志也随 RAM 一起没了，**判据只能用 `bootstatus` + IMEM**，已固化进 `boot-journal`。

### 仍待办
- 电池供电复测（拔 USB）：关机后应保持断电，按电源键能开机。

## 2026-12-09 会话（4）：r18 —— 上游挑取（Wi-Fi/build.sh/内核修复/flash.sh）+ mf32lt 开机按键进 recovery

### 上游特性挑取（只动我们用到的）
- 策略：**特性挑取，不 `git merge`**（盲合并会在 ~25-30 个文件冲突，全是我们的 MF32LT 定制）。
  上游浅克隆 `/tmp/opencode/upstream-msm8916`（HEAD `522a834` = PR #202，落后 ~100+ 提交）。
- **Wi-Fi（wcn36xx）**：`451` 替换为上游 MFP/WPA3 v2；新增 `470-477` 八个补丁
  （tx-pwr-ctrl 闭环参数 / AP 组密钥留软件侧 / RX 解密标志仅在已解密时设置 /
  HAL 消息长度校验 / platform 取资源补 smem 引用 / 错误路径释放 / 不强制 IRQ 触发类型 /
  移除时不再等死固件）。
- **build.sh**：3-way 后与上游**逐字节一致**（1556 行，`bash -n` 通过）：
  `sync_project_packages()`（每次构建重同步 `packages/`→`package/msm8916`）+
  `select_package_symbols()`（CONFIG_PACKAGE 符号选择）。
- **flash.sh #173**：`backup_belongs_to_this_unit()` 把 `saved/modemst1.bin`、`saved/sec.bin`
  与设备实时读回的**逐字节 `cmp`**；`RADIO_RESTORE_MARKER`（`saved/.restore-in-progress`）
  记录上次还原被中断；不匹配的备份**移开**（`saved.other-unit-<id>.<ts>`）不删。
- **无序列号可用**：`edl getstorageinfo` 只返回 `prod_name`（eMMC 芯片型号，每台一样）；
  故归属靠 modemst1/sec 分区内容（每台唯一的 NV/校准数据），比序列号更可靠。
- **内核修复**：`880`（net_sched act_mirred 守卫 l3 pull）、`881`（net: ifb 不拉未压入的
  mac header）——防御 `skb_under_panic` 崩溃。纯新增零冲突，需清内核 build_dir 重编。
- **跳过**（用不到）：LCD/DRM/lcd-dashboard、打印栈、俄语、uz801v3 7.4M GPT、
  Makefile 默认包、leds.sh。
- **ufi-voice 不动**：`files/imsdcm` 我们已与上游**完全相同**（VoLTE IMS PDN QMI 770 over
  QRTR 已在固件里）；`qcom-carrier-autocfg` 共享包也含 `china/cmcc/.../volte_co` 等
  VoLTE MCFG → **VoLTE 基础设施已就位，可用**。

### mf32lt 开机按电源键进 recovery（原版方案回归）
- 原版方案：MF32LT 的 **GPIO34 在出厂固件里叫 `key_freset`**（dts 补丁注释实证），
  Qualcomm 标准 recovery 键方案 = 开机按住 → 报 `KEY_VOLUMEUP` → aboot 进 recovery。
- 我们 dts 把它改成了 `KEY_POWER`（短按 LCD / 双击重启 / 长按关机），
  但 `generate_firmware.sh` 的按板 recovery 键自动检测**只有** `mifib-v12/mf800b`（GPIO102），
  mf32lt 不在列表 → 我们出货的 aboot **从未编入 `RECOVERY_KEY_GPIO`** → 该功能丢失。
  - **【2026-12-16 用户纠正】GPIO34 是「复位键」，不是电源键；电源键是 PMIC 的 `pm8941_pwrkey`（PON），两者独立。**
    此前把 GPIO34 映射成 `KEY_POWER` 是错的：按复位键会走 `/etc/rc.button/power`（双击重启、长按关机），
    `/etc/rc.button/reset` 永远不会触发。已改为 `KEY_RESTART` + `label = "Reset"`，恢复复位键语义
    （长按 5 s 恢复出厂；开机按住仍是 recovery，由 lk2nd 直接采样 GPIO34，不受影响）。
- 改动：`case "$FW_NAME" in *mf32lt*) _auto_gpio=34; _auto_low=1 ;; esac`。
- **上机验证前提**：`/sys/kernel/debug/gpio` 读得 `gpio34 : in high func0 2mA pull up`
  → 空闲高 + 上拉 + active-low → 未按时读高（不触发），仅按住时读低。
- lk2nd 补丁 001 语义：`gpio_tlmm_config(..., GPIO_INPUT, GPIO_PULL_UP, ...)` +
  `udelay(10000)` 等配置生效 + active-low 时 `!gpio_status()` 才判为按下 → 发 `KEY_VOLUMEUP`。
- 与用户态电源键**不冲突**：recovery 键只在 lk2nd 开机采样，用户态仍走 `rc.button/power`。
- **回退办法**：若开机发现每次进 rec（引脚读取与预期相反），把 `RECOVERY_KEY_ACTIVE_LOW=0`
  重编即可。

### r18 构建与校验
- 0 错误、0 补丁失败、无 `.rej`；system.img 78,328,177 B（r17 为 78,328,097）。
- `wcn36xx.ko`（内核 6.12.112）重编通过；470 的 `tx_pwr_ctrl`/`enable_close_loop`、
  471 的 GTK 组密钥软件侧符号在位；451 已应用。
- firmware.zip 单独重建（`make world` 已过该步，r18 的 zip 建于改动之前）：
  删缓存 `emmc_appsboot.mbn` → 源从 `dl/msm8916-firmware/lk2nd` 干净缓存重拷 →
  两补丁干净应用 → `DEFINES += RECOVERY_KEY_GPIO=34 / RECOVERY_KEY_ACTIVE_LOW=1 /
  BOOT_FAILOVER_COUNT=3` 注入 `project/lk1st-msm8916.mk`，stamp 变 `gpio=34 active_low=1`；
  新 aboot 含 `recovery key pressed` 字符串（zip 内 `aboot.mbn` 同样含）。
- **手动跑 `generate_firmware.sh` 的坑**：它找 `$STAGING_DIR/../toolchain-*`（=
  `openwrt/toolchain-*`，不存在），真实位置是
  `staging_dir/toolchain-aarch64_generic_gcc-14.3.0_musl`；不设 `STAGING_DIR`、
  直接把该 `bin` 加进 `PATH` 即可（走 L82 默认名 `aarch64-openwrt-linux-gcc`）。
- **脚本结构坑**：`if [ ! -f .../emmc_appsboot.mbn ]`（L192）把**整个** lk2nd 构建块
  （含按板 key 选择、stamp 检测）都包进去了 → mbn 存在时整块跳过，块内的 stamp 变更检测
  **永不触发**。换板/换 key 必须**手动删 mbn** 强制重跑（L148 每次都会从干净缓存重拷源，
  不会重复打补丁，`patch --forward` 安全）。

### r18 交付包
- `/tmp/opencode/mf32lt-flash-final.tar.gz`，183MB，
  sha256 `948f9a37f4d88786dabaf7193a21d96f70099da86311cddeaf686819b0750c69`。
- 15 项；包内 firmware.zip = 新版（`a0eb6f9a…`），flash.sh #173 在位
  （`backup_belongs_to_this_unit` ×2、`RADIO_RESTORE_MARKER` ×4）。
- **recovery 键要刷进 firmware.zip（= 重刷 aboot）才生效**；aboot 是唯一可能砖引导链的写。

### 提交
- overlay 真源 `1fc64c9`（17 文件，+704/−57）。
- **openwrt 树不提交**：`target/linux/msm89xx/` 在树里 0 个跟踪文件（build.sh 从 overlay 注入），
  `openwrt/` 在 overlay 里也不纳入；树另有 74+ 条在途改动。真源全在 overlay。

## 2026-12-09 会话（3）：重启到 EDL/Recovery 页中文（r16）+ 发现 packages/ 漂移

### 重启到 EDL / Recovery 页汉化（r16）
- 根因：这两页的 controller/view 在 **target base-files**（非 LuCI 包），
  `msm89xx/base-files/usr/lib/lua/luci/{controller/reboot-modes.lua,view/reboot_mode*.htm}`。
  11 条英文串中 `title`/`what`/`reason` 未用 `_()` 包裹（硬编码），故必然英文。
- 改动：
  1. `reboot-modes.lua`：`title`/`what`/`reason` 共 6 处包进 `_()`（全文件 8 处 `_()`）。
  2. 新增 `luci-app-cellular/po/zh_Hans/reboot-mode.po`（11 条 zh-Hans）。
     PKG_RELEASE 13 → 14。
- 关键机制（实证，非推测）：
  - `feeds/luci/luci.mk` L348-351：`po2lmo po/<lang>/<name>.po` →
    `/usr/lib/lua/luci/i18n/<name>.<lang>.lmo`，**basename 任意**。
  - 设备实测 `luci.i18n.setlanguage("zh-CN")` 一次加载 **4275 条**（全量合并所有 lmo），
    与 lmo 文件名无关 → 翻译可放在任一已选中的 LuCI 包。
  - **`i18n.dump()` 不可信**（不含该 catalog），必须用 `i18n.translate(k)` 判断是否已译。
    本次 11 条经 `translate()` 复核**确实全缺**。
- 校验：po2lmo 编译 656 B；设备 `translate()` 返回中文；`loadfile()` 语法通过；
  system.img 内 lmo 与本地编译 sha256 一致；固件 controller 与源码 sha256 一致。

### 顺带发现并修复：packages/ 与构建树漂移
- `build.sh` L474-481：`rm -rf target/linux/msm89xx && cp -a msm89xx target/linux/`，
  以及 `rm -rf package/msm8916 && cp -a packages package/msm8916` ——
  **`msm89xx/` 与 `packages/` 才是真源**，构建树会被覆盖。
- 实测漂移：r14/r15 的 `cellular.lua`/`status.htm`/`cellular.po`（含 `rate_dl`）**只改在
  openwrt 树里**，`packages/` 侧仍是旧版（`rate_dl` 计数 0 vs 1）。
  若走 `./build.sh` 会**静默丢失 r14/r15**。
- 已把 r15 的 4 个文件回灌 `packages/`，现两侧 `diff -rq` 差异数 0。

### 另查明：LuCI 显示"制造商 0 / 型号 0"的根因
- 与固件/翻译无关：`dmesg` 每 60s 刷
  `bam-dmux 4080000.remoteproc: RX watchdog: quiesced 23640s (pc_state=0, rx=held, ring disarmed)`
  → **modem 处理器（remoteproc1，片上基带核）已挂 ~6.6 小时**，系统 uptime 17.9h。
- 连带表现：AT 口连 `AT` 都不回；QMI `endpoint hangup` / `CID allocation failed`；
  netifd 的 modem 接口每 ~63s 换 PID 重试；ModemManager 识别不到 → vendor/model = 0。
- 恢复需重启片上基带核（整机重启/断电），remoteproc1 state 显示 running 但 ring 已 disarmed。

### r16 刷机包
- 全量 make（BUILD_EXIT=0，跑到 checksum 收尾，0 error），system.img 78,328,137 B。
- 校验通过：tar 13 项、sha256sums 12/12 OK、recovery 12367872 B、
  flash.sh 可执行、`/usr/sbin/imei-tool`、`/usr/sbin/imei-nv-restore.sh`、
  `/sbin/reboot-mode-raw`、`/sbin/reboot-edl`、`/sbin/reboot-recovery` 均在位、
  无 fullcone 残留、`/sbin` → `usr/sbin` 软链正常。
- `/tmp/opencode/mf32lt-flash-final.tar.gz`（183,636,429 B）
  sha256 `f58f01b7a10c9c37cbae494bb965e7eee0c2ceec0e3ce0fc31fd59b93f1f3731`
  （r15 旧值 `b3b22846d631d979cea609935e815fb1426aa95146aae9e7fa0e55b70c9c89ac`）

## 2026-12-09 会话（2）：数据速率查询 + 中文翻译 + 频段/小区锁定固件限制

### 数据速率查询（已加入高级蜂窝网络页）
- 根因背景：modem 能报的是**无线信道实际速率**（qmicli `--wds-get-channel-rates`），
  无连接时返回 `OutOfCall`；**运营商"签约速率"精确值 QMI/SIM 均不暴露**
  （SIM 无速率字段；信令里只有 EPS QoS=QCI/MBR/GBR，用户态拿不到 NAS 明文）。
- 新增 `cellular.lua` `collect_signal`：`--wds-get-channel-rates` → `d.cell.rate_dl/rate_ul`
  （kbps，无连接/出错时跳过不报错）。
- 新增 `status.htm` "Data rate" 段：当前下行/上行（实测）+ 理论峰值
  （按 LTE 频段给 Cat4 20MHz 150/50 Mbps）+ 理论依据。
- `po/zh_Hans/cellular.po` 补 7 条中文：数据速率 / 当前下行(实测) / 当前上行(实测) /
  理论下行 / 理论上行 / 理论依据 / "LTE Cat4，20 MHz（理论）"。
- 验证：桩测试 5/5（Uplink/Downlink 大小写、TX/RX 变体、千分位逗号、OutOfCall 跳过）；
  真机页面（浏览器）渲染中文正确。

### 频段/小区手动指定：固件不支持（实测）
- 需求：手动指定 LTE 频段（如 band 3）或小区（EARFCN+PCI）优先。
- 实测（AT 通道正常：`AT+CGMR`→`MF32L_CT 20221129`、`AT+CPIN?`→READY、`AT+CSQ`→31/99）：
  高通专有扩展命令**全部 ERROR**：`AT+QNWINFO`、`AT+QCFG="band"`、`AT+QCBAND?`、
  `AT+QNWLOCK?`、`AT+QCELLLOCK?`、`AT+QENG?`。
- 根因：modem 固件 `MF32L_CT 20221129`（2015-09-09 构建，老 MDM9x07）**无频段选择/
  小区锁定扩展**，固件级限制，无法配置绕过。
- **可替代的"优先"**：页面已有"Network mode"制式强制下拉（auto/any/2G/3G/4G/
  3G|4G prefer 4G/4G|3G prefer 3G，经 `qcom-carrier-autocfg` 的 allowed_mode）——
  制式级优先已具备；频段/小区级需支持该命令的新 modem 固件（风险大，未动）。

### r15 刷机包
- 全量 make + 增量重编 luci-app-cellular（po → lmo）+ 清 rootfs 重打包，BUILD_EXIT=0。
- 12 项校验通过（tar 14 条=13 文件+目录项、sha256sums 全过、hsqs/ANDROID!、
  固件 controller 含 rate_dl 且与源码 sha256 一致、中文 lmo 在位、无 fullcone、
  flash.sh 可执行、recovery 12367872、imei-nv-restore.sh/imei-tool 在位）。
- `/tmp/opencode/mf32lt-flash-final.tar.gz`（183,636,693 B）
  sha256 `b3b22846d631d979cea609935e815fb1426aa95146aae9e7fa0e55b70c9c89ac`
  （r14 旧值 `adbcdb4f0763caad0c5b8142516959e5e7e4b411d4f920a5fca1049e478312dd`）。

## 2026-12-09 会话：NV 还原上传 Bad Gateway 修复（r14，流式落盘）+ 放弃 Fullcone

### 现象：另一台设备（ucode 版 LuCI）点"还原" → Bad Gateway / The process did not produce any response
- 不是 r13 已修的 `formvalue("backup")` 返回表那个错（那会显示 Runtime error 页），
  而是 **LuCI 后端在处理 ~2MB multipart 上传时直接崩溃/无响应**，uhttpd 收不到响应 → 502。
- 根因：旧 `action_status` 在 `setfilehandler` 回调里把整包**累积成一个 Lua 字符串**
  （`upload_data = (upload_data or "") .. tostring(chunk)`），再一次性 `io.write`。
  备份归档 1.9~4.7MB，字符串逐次拼接是 O(n²) 且峰值内存翻倍，在 ucode 桥接层把后端压崩。

### 修复（r14）：分块流式落盘
`openwrt/package/msm8916/luci-app-cellular/root/usr/lib/lua/luci/controller/cellular.lua`
- `setfilehandler` 回调里**逐块 `io.write`** 到 `/tmp/luci-nv-restore.tar.gz`，
  内存峰值只剩**一块**；`eof` 时关闭句柄。
- `upload_received` 置位后走流式分支；未回调的版本回退到 `formvalue("backup")`
  （兼容 string / 表 `.data`/`.value`/`.content` / `.file`/`.tmpfile` 路径）。
- 落盘后统一校验 gzip magic `1f 8b` 才启动 `imei-nv-restore.sh`，否则提示"不是 NV 备份归档"。
- 删除了原 `upload_data` 变量（全文件 0 处残留）。

### 验证（两级）
1. **Lua 桩测试 9/9 通过**：流式 3 块落盘内容完整、启动还原、回退 formvalue=string /
   表{data} / 表{file}、无文件拦截、非 gzip 拦截（回退与流式各一条）。
2. **真实浏览器端到端（Chromium 真实点击上传，非桩）**：
   - 表单确认 `input[name=backup]` + 隐藏 `act=restore` + `enctype=multipart/form-data`，
     action `/cgi-bin/luci/admin/status/cellular`。
   - POST `content-type: multipart/form-data; boundary=----WebKitFormBoundary…`，
     `content-length=1985392` → **HTTP 302**（`Location: …?msg=NV 备份还原已启动…`），**非 502**。
   - 落盘 `/tmp/luci-nv-restore.tar.gz` = **1,985,082 B**，sha256
     `d866f090b21ef138a1f3eb2e9efb7ab7781a78517a5dc830a2ade1c18950c77b` **与源文件逐字节一致**；
     gzip magic `1f8b`，`tar tzf` 列出 `fsg.img modemst1.img modemst2.img manifest.txt`。
   - 还原脚本被触发（验证时以 stub 屏蔽真实写 NV），uhttpd/rpcd 后端存活。
   - 验证后已恢复设备原始 `imei-nv-restore.sh`、清除全部测试文件与 Lua 索引缓存，IMEI 未受影响。

### 排查坑
- 设备 1 的 uhttpd `rfc1918_filter=1` 会拦截来自局域网的 curl（返回 403），
  浏览器/SSH 隧道走 loopback 才通；且 LuCI 未登录时本来就返回 403 + `x-luci-login-required: yes`
  （是登录页，不是被拦）。
- LuCI 的 CSRF token 在这台设备取不到（响应无 `Set-Cookie`），故改用**浏览器原生
  `form.submit()`** 提交——仍走完整 uhttpd → LuCI 后端链路，等价于用户点击。

### 已重建：r14 刷机包
- 全量 `make` → `BUILD_EXIT=0`，无真实编译错误。
- 从 `system.img`（squashfs）提取 `/usr/lib/lua/luci/controller/cellular.lua`：
  `RESTORE_TMP` × 6、`ufh:write` × 1、`upload_data` × 0，sha256 `91aaeab5b8318641176c…`
  **与源码完全一致**（r14 确实进固件）。
- 12 项校验通过：tar 清单 14 条（13 文件 + recovery，与 r13 同结构）、`sha256sums` 全通过、
  system.img 头 `hsqs`、boot.img 头 `ANDROID!`、rootfs 8770 文件、无 fullcone 模块残留、
  `flash.sh` 可执行、`recovery-mf32lt.img` 12,367,872 B、`imei-nv-restore.sh` 与 `imei-tool` 在位。
- `/tmp/opencode/mf32lt-flash-final.tar.gz`（183,634,856 B）
  sha256 `adbcdb4f0763caad0c5b8142516959e5e7e4b411d4f920a5fca1049e478312dd`
  （r13 旧值 `132d4f0723415e5266a23c44392e4f83d8896d2794720a9a8901e599406a734b`）
- 重打包脚本：`/tmp/opencode/pack-flash-r14.sh`（recovery 暂存 `/tmp/opencode/recovery-mf32lt.img`）。

### 放弃：Full cone NAT（按用户指示回退）
- 走 firewall4/nftables 路径需同时改内核模块 + libnftnl + nftables + firewall4 四处，
  且互相牵连的坑多：host 缺 `automake-1.17` 触发 libnftnl `Makefile.in` 重生成失败；
  6.12 的 `nft_expr_ops.validate` 已移除 `data` 参数；用户态 `nft_fullcone_attributes`
  枚举顺序与内核模块不一致；`am_libnftnl_la_OBJECTS` 还要补 `.lo` 才能让 `fullcone.c`
  真正链进 `.so`（否则 `libnftnl.so` 带未定义符号 `expr_ops_fullcone`，nftables 链接失败）。
- 已全部回退：删 7 个补丁 + 3 个新建 `patches/` 目录、`git checkout` 还原
  `luci-app-turboacc/Makefile`、`.config` 三项改回 `is not set`、删 `kmod-nft-fullcone` apk，
  并干净重编 libnftnl/nftables/firewall4（`BUILD_EXIT=0`，`git status` 无 fullcone 残留）。
- 若日后仍要 fullcone，可考虑 firewall3 + `iptables-mod-fullconenat`（`xt_FULLCONENAT.ko`），
  但需放弃 firewall4，改动更大。

## 2026-11-28 会话：SIP 账号 100 注册打通 + Registered 列 3 个 bug

### 结论：WSS 不支持，当前只有 UDP 5060
- 设备 `pjsip.conf` 仅 `[transport-udp]` → `protocol=udp`, `0.0.0.0:5060`。
- `res_pjsip_tls.so` **不存在**；asterisk 23.1.0 源码树里 **没有 `res/res_pjsip_tls.c`**（48 个 `res_pjsip_*.c` 无 tls）；`res_pjsip.c` 不处理 `protocol=tls`。
- pjproject 带 `--with-ssl`，但 asterisk 侧未启用 TLS 传输。
- **网页软电话（SIP.js/WebRTC，强制 WSS）当前用不了**；原生客户端（Zoiper/Linphone/baresip）用 UDP 即可。

### SIP Digest 算法（asterisk 23 pjsip 实测）
- `HA2 = MD5("REGISTER:" + 请求行 URI)`，URI = `sip:192.168.1.1:5060`（**请求行**，不是 Aor）。
- `response = MD5(HA1:nonce:HA2)`，**不带 qop**；带 `qop=auth` 会被 401 拒绝。
- 用此算法实测：`SIP/2.0 200 OK`，asterisk 记录 `Contact: 100/sip:100@192.168.1.174:55238 ... Avail`。
- 客户端密码：100 = `e27cf99746069e9505`，101 = `fb34c798365fd1134d`（见 `/etc/asterisk/ufi-voice-phones.txt`）。

### Registered 列恒显 "—" 的三个 bug（全部已修）
1. **`sip_entry` awk 取错字段**：asterisk 23 的 contact 数据行形如
   `Contact:  100/sip:100@192.168.1.174:55238;rinstance=d339  ab779a67c1  Avail  136.966`，
   即 `$1="Contact:"`、`$2=联系名`、`$3=Hash`、`$4=Status`。旧代码用 `$1` 当联系名 → `^100/` 永不匹配 → 恒报 `down`。改为 `$2`。
2. **前端取错 Promise.all 索引**（主因）：`load()` 是
   `[uci.load('ufivoice'), uci.load('network'), fs.exec(...)]`，状态在 **`data[2]`**；
   旧代码读 `data[1].stdout`（`uci.load('network')` 的返回值，无 `.stdout`）→ `st` 恒为 `null` → 两列恒 "—"。
3. **匿名 GridSection 兜底**：`section_id` 可能不是 uci 名，加按索引兜底取 `number`。

### 诊断手段（可复用）
- rpcd `file.exec` 的正确 ubus 参数名是 `command`/`params`/`env`（不是 `cmd`/`args`）：
  `ubus call file exec '{"command":"/usr/sbin/ufi-voice-status","params":[],"env":[]}'`
  → 返回 `{code, stdout}` 对象，`stdout` 为 JSON 字符串。
- `ufi-voice-status` 加了 `/tmp/ufi-status.log` 调用日志（含 `ppid`），`ppid=1400`=rpcd 即 LuCI 调用的证据。
- modem 探针超时 8s→3s（`mmcli`/`qmicli`/`--voice-list-calls`），避免顶出 rpcd 超时。
- 前端 `Registered` 列区分两种情况：`st` 为空 → "状态不可用"（脚本没跑通），否则 "—"。

### 已重建（本次）
- `ufi-voice-1.0-r26.apk`（awk `$2` + 日志 + 超时 3s）
- `luci-app-ufi-voice-1.0-r3.apk`（`data[2]` + section_id 兜底）
- `luci-i18n-ufi-voice-zh-cn-0.apk`（+「状态不可用」，共 62 条中文）
- 增量 `make` 重打镜像（`IMG_EXIT=0`）：
  `system.img` 72,216,921 B / `sysupgrade.bin` 79,298,838 B / `boot.img` 7,067,926 B / `gpt_both0.bin` 34,304 B / `firmware.zip` 632,480 B
- **刷机包**：`/tmp/opencode/mf32lt-flash-final.tar.gz`（171,344,755 B，
  sha256 `b488bcb7f09f5395668ad38a88bf0f497e7523369d09534e74506cc4d3362392`）
  staging `/tmp/opencode/flash-staging-v2/`，`flash.sh` 的 4 个 glob 全部命中，`BOARD_TOKEN=mf32lt`。
- 已提交 `22672cb` 并 push 到 fork `a871516130/msm8916-openwrt` main。
  （注：push 要用 `fork` 远端（SSH）；`origin` 走 HTTPS 代理需凭据，会失败。）

### 剩余待办
- 设备 kernel 仍 `6.12.112`（旧固件），新 system.img 未刷。
- 实际通话验收：验证音频链 `ufi_voiced` → `hfp_ag` → `voicebridge` → 软电话
  （`voicebridge` 平时 `stopped`，通话时才起）。

## 2026-11-27 会话：回退 modemmanager 到上游 + 重写 cellular 页

### 用户决策（最终）：回退上游 + 重写 cellular
- modemmanager 页 = **纯上游原版**（前端 JS 视图 `status.js`，mmcli-only，无 QMI 射频层）+ 中文 i18n。
- `luci-app-cellular` **从零重新设计**，承担 modemmanager 页**没有**的内容（QMI 射频层/频段/基站信令/SIM 卡槽+切卡/IMEI）。
- 硬件 WCN3620（2.4GHz 单频）；LAN IP=192.168.1.1；ModemManager 用上游原版不 patch MM 源码。

### 回退 luci-proto-modemmanager 到上游（已完成）
- 恢复上游 `menu.json`（`admin/status/modemmanager` 标题 "Cellular Network"，`action.type=view` 指向 `modemmanager/status`）。
- 删除项目新增的 `root/usr/lib/`（`modemstatus.lua` + `status.htm` Lua controller），`status.js` 恢复为唯一视图。
- 回退后 feed 版与上游 HEAD **完全一致**（`git status` 干净）；上游 `acl.json` 仅授权 mmcli（无 qmicli）。
- 镜像内验证：menu.json="Cellular Network" ✓、`status.js`(4421 B) 在 ✓、无 modemmanager Lua controller ✓。

### modemmanager 中文 i18n（新增）
- 上游 `status.js` 已用 `_()`（32 个唯一字符串），新增 `po/zh_Hans/modemmanager.po` 全量翻译。
- `luci.mk` 自动生成 `luci-i18n-modemmanager-zh-cn`；`.config` 已启用（`CONFIG_PACKAGE_luci-i18n-modemmanager-zh-cn=y`，依赖 `CONFIG_LUCI_LANG_zh_Hans=y`）。
- 构建产物 `modemmanager.zh-cn.lmo`(912 B) 含 UTF-8 中文 ✓。

### cellular 页重写（从零设计）
- **保留 modemmanager 没有的**：QMI 射频层（`--nas-get-serving-system` 服务注册状态/漫游）、Radio bands（`--nas-get-rf-band-info` 频段/信道 + MM `current/supported-bands`）、基站信令（GCI/EARFCN/LTE band/服务小区/RSRP/RSRQ/SNR/邻区）、SIM 卡（活动卡槽+卡槽状态+切卡）、IMEI 修改、运营商配置。
- **删除与上游重复的**：PLMN/TAC（上游 Cell Location 已有 MCC/MNC/TAC）、ICCID/IMSI（上游 SIMs 已有）；不再重复 Modem/Status/Network registration/Network rejection 区块。
- 仍用 `DEVICE="qcom-soc"`（真机 MM 枚举 /Modem/7 有 IMEI、/Modem/13 无 IMEI；`any` 读到幽灵 modem）。
- `cellular.lua`/`status.htm` 均过 `luac5.1` 语法校验；`packages/` 已同步。

### 两个真实 bug（已修，本次重建入镜像）
- **cellular 邻区信令**：`collect_signal()` 退出小区块判断 `^%s+[A-Z]...`（1+ 空白）误判 2-tab 子字段 → 已改 `^%s[A-Z]...`（恰好 1 空白），RSRP/RSRQ/RSSI 恢复。
- **ufi-voice SIP 注册**：`sip_entry` 用 awk `/^[[:space:]]*Contact:/` 且取 `$2` 导致 Registered 恒 "down"、host 恒空 → 已改匹配 `/\/sip:/`、取 `$1`/`$4`；**本次已确认重建入镜像**。

### 重建产物（本次）
- 重编 `luci-proto-modemmanager-26.288.56989~75a306d.apk` + `luci-i18n-modemmanager-zh-cn-0.apk` + `luci-app-cellular-1.0-r1.apk` + `luci-i18n-cellular-zh-cn-0.apk`。
- 增量 `make` 重打：`squashfs-system.img` 69,667,791 B（16:01）、`boot.img`、`sysupgrade.bin`、`firmware.zip`。
- 镜像内验证：modemmanager 回退版 ✓、`modemmanager.zh-cn.lmo` ✓、cellular 重写版（controller 含 serving_reg/roaming/rf-band-info、status.htm 含 QMI/基站信令/SIM 卡槽）✓、ufi-voice sip_entry 修复 ✓、cellular 菜单标题 "Cellular Network (Advanced)"→"蜂窝网络(高级)" ✓。
- **新刷机包**：`/tmp/opencode/mf32lt-flash-final.tar.gz`（166,246,038 B，sha256 `160c39b48f449c5e18b281508b5a38470fc8c64ac60a5d0359b2548461dcc326`）。

### 菜单命名（用户决策）
- 两个页面原同名同序 "Cellular Network"（Status 菜单）。已改 cellular 标题为 **"Cellular Network (Advanced)"**（中文"蜂窝网络(高级)"），与 modemmanager 页（上游 "Cellular Network"）区分。

### ufi-voice SIP LAN IP 动态化（用户决策：只做前端）
- 背景：ufi-voice SIP 功能本身不依赖 LAN IP（asterisk 传输绑 `0.0.0.0:5060`、AMI 绑 `127.0.0.1`）；192.168.1.1 只出现在 LuCI 页面提示/示例（ntfy_click placeholder + 文案）。
- 已改 `config.js`：`load()` 加 `uci.load('network')`，`render()` 动态读 `network.lan.ipaddr`（回退 `192.168.1.1`），ntfy_click 的 placeholder 与示例文案动态插入实际 IP（`sip:100@<实际IP>`）。
- 同步更新 `ufi-voice.po`：ntfy_click 文案拆分为两段 msgid/msgstr（因动态插入 IP）。
- 镜像内验证：config.js 含 `uci.load('network')` + `lanip=uci.get(...)` ✓；lmo 含拆分后中文 ✓。
- **新刷机包**：`/tmp/opencode/mf32lt-flash-final.tar.gz`（166,246,086 B，sha256 `5bb4d87e1cb9c18c039b9499064a754b971f93271bb33c478bfcccc70e337020`）。

## 2026-11-26 会话：Asterisk / 全量编译 / 刷机包

### Asterisk 未运行根因（已定位）
- 设备当前固件（旧，kernel Oct 17）**根本未安装 ufi-voice / asterisk**（`apk` 无 asterisk、无 ufi-voice，`/etc/init.d` 无 asterisk，`ufi-voice-status` 用 `pidof asterisk` 判"运行中/已停止"→ 恒为"已停止"）。
- 新构建的 system.img 也**未含 asterisk**：`.config` 里 `CONFIG_PACKAGE_ufi-voice=y` 但 `# CONFIG_PACKAGE_ufi-voice-asterisk is not set`、`# CONFIG_PACKAGE_asterisk is not set`。
- **根因**：`ufi-voice` 只是控制端；Asterisk 来自独立包 `ufi-voice-asterisk`（DEPENDS `+asterisk +asterisk-pjsip +asterisk-res-rtp-asterisk +...`），从未被启用。

### 已修复（config 变更 + 构建成功）
- 启用 `CONFIG_PACKAGE_ufi-voice-asterisk=y` → 自动拉起 `asterisk`、`asterisk-pjsip`、`asterisk-res-rtp-asterisk`、`asterisk-bridge-simple`、`asterisk-codec-ulaw/alaw`、`asterisk-app-audiosocket`、`asterisk-res-audiosocket`、`asterisk-func-shell`、`asterisk-res-timing-timerfd`、`libpj*`（pjproject feed）。
- 用户确认复用 sqlite：`libsqlite3` 已启用且是 asterisk 硬依赖（`--with-sqlite3` 系统库，非捆绑）。追加启用 `asterisk-cdr-sqlite3`、`asterisk-cel-sqlite3-custom`、`asterisk-res-config-sqlite3`（均复用现有 libsqlite3，零新增依赖）。
- **构建成功（BUILD_EXIT=0）**：asterisk 重配+重编完成，`HAVE_PJPROJECT=1`，`res_pjsip.so`(413K)/`chan_pjsip.so`(126K)/`cdr_sqlite3_custom.so`/`cel_sqlite3_custom.so`/`res_config_sqlite3.so` 均在镜像内；73 个模块；`/etc/init.d/asterisk`+`S99asterisk`、`91-ufi-voice-asterisk` 就位。
- **新 system.img** = 68,947,959 B（65.7 MiB，旧 63.2 → +2.5 MiB 压缩），rootfs 分区 128 MiB，余量充足；LAN IP 仍 192.168.1.1，无 192.168.8.1 残留。
- **新刷机包**：`/tmp/opencode/mf32lt-flash-final.tar.gz`（164,806,164 B，sha256 `26d4716bb8edafdd9ea4d5de2482c2255aa3b71643cc2ce11ef3853ef8ac10af`）。

### 集成链（刷机后）
- `ufi-voice-asterisk` 装 `91-ufi-voice-asterisk`（uci-defaults）→ 首次启动跑 `ufi-voice-asterisk-apply`：生成 `pjsip.conf`/`extensions.conf`/`manager.conf`，建 `asterisk` 用户，`uci set asterisk.general.enabled=1`。
- `S99asterisk`（START 99，先于 S99ufi-voiced）→ asterisk 运行 → `ufi-voice-status` 的 `pidof asterisk` = running → 页面显示"运行中"。

### 其余已确认（前次会话）
- iris `compatible = "qcom,wcn3620"`（硬件 WCN3620，2.4GHz 单频；`use_48mhz_xo=false`），非 wcn3680。
- LAN IP `192.168.1.1`（99-msm89xx-firstboot），全部硬编码 192.168.8.1 已清（含 `packages/` 副本）。
- 已集成：`imei-tool`、`luci-app-cellular`(+zh-cn)、`qmi-modem-410-init`、`qmi_auto_activate`；启动链 115 链接 0 dangling。
- Qt5 侧移除 `qt5base-gui`/`eglfs` 的 `libmesa` 依赖（Qt5 未启用），保留无头 `libmesa-freedreno`。
- 刷机包：`/tmp/opencode/mf32lt-flash-final.tar.gz`（旧，sha256 `3143b380...`）—— **需在本次构建后重打**。
- **2026-12-08 重打**：IMEI 写入修复（resp 匹配 cmd/cmd^1）+ 竞态安全分步流程（每步成功标志/回读二次确认/防假超时/自愈防丢写）+ LuCI 逐步进度显示。新包 `sha256 125fa923ba595bf9019ee6b7e4a272addb26c6bdd7efbc12ef4be9c212f12ce6`，包内 system.img sha256 `526e4be41ffad808563e1fb6c01d634434df958e20110ed65298aea3bfd2e3af`（含新版 imei-tool r2/imei-write-flow/进度页面，sha256sums 全 OK）。
- **2026-12-09 重打**：修复 LuCI 高级蜂窝网络页崩溃（`attempt to index global 'kv'`，collect() 局部变量跨作用域引用）→ 改为 `d.imei_mm`。新包 `sha256 609a17187186b746a3b86a556f4e79a9e70b442c2f89e5517faa46e057f54a9a`，包内 system.img sha256 `39418bac7356322647aa708670bf2b373d3f2f4d34cc17644f47c2c67a30203d`（luci-app-cellular r8，sha256sums 全 OK）。
- **2026-12-09 LuCI 端到端验证**：在设备 LuCI 页面提交新 IMEI，`imei-write-flow` 后台执行并在进度文件报 `done: ✅ IMEI 868408030580779 写入并生效，网络已注册，NV/QMI 一致(二次确认)` —— 页面提交 → 后台竞态安全流程 → 写入 → attach → 多位置验证整条链路打通。事后已用同一流程回写原值 `868408030580001`（NV 550 / QMI DMS / mmcli 三处一致）。
- **2026-12-09 发现（重要，归因已修正）**：写 IMEI 后网络注册被拒（`network rejection access technology: lte`、`registration-denied`），本会话曾推测为"多次复位触发运营商限速"，**用户澄清真实原因是 eSIM 未激活**（被拒属预期结果，非故障）。故 `imei-write-flow` step6 超时的提示文案改为如实列出观测值（拒绝频段/qmi 状态/运营商）与多种可能原因（SIM/eSIM 未激活或无服务、信号弱或小区不可用、短时间内多次写入触发网络侧限制），不武断归因。step6 同时增强：上限 180s→240s、超时后回读二次确认（防假超时）、回读 verify 确认写入本身完好（区分"IMEI 已写入但注册未完成"）。
- **2026-12-09 排查结论（本板 RAT 限制，重要）**：msm8916/mf32lt 的 QMI 插件**把 capability 锁死为 LTE-only**（`mmcli --set-current-capabilities="gsm-umts|lte"` 一律返回 `Unsupported: The given combination of capabilities is not supported`），载波表虽写 `3g|4g`，实际只能跑 LTE；因此 LTE 被拒时**无 3G 回落可用**。另：本板 mmcli 1.24 无 `--set-mode`/`--preferred-mode`（报 `no actions specified`），AT 口 `/dev/wwan0at1` 被 ModemManager 独占、原始 AT 无回显。被拒时 modem camped 在 46011（数据 PLMN、漫游）；注册成功时 camped 在 46001（本 PLMN、CHN-UNICOM）——注册成败取决于能否落回 46001 小区。
- **2026-12-09 新增：LuCI 手动下载/上传 IMEI 备份与还原**：新增"IMEI 备份与还原"区。备份文件为纯文本 key=value（`imei=`/`nv_item=550`/`imei_nv=`/`imei_qmi=`/`imei_mmcli=`/`created_utc=`/`board=`），三处来源（NV 550 经 imei-tool、QMI DMS、mmcli）交叉记录，存于 `/root/imei-backups/`（掉电不丢），只留最近 5 份 + `latest.txt`。下载走新端点 `admin/status/cellular_imei_backup`（GET，带 `Content-Disposition` 另存，`?act=regen` 强制重生成）；还原用同一页表单上传（multipart 字段 `backup`，本版本 `luci.http.formvalue()` 对文件字段直接返回文件内容，无需 `setfilehandler`），解析出 15 位 IMEI 后交 `imei-write-flow` 后台写入，进度沿用 `cellular_imei_progress` 轮询。非法内容（无合法 15 位 IMEI）直接拦截、不启动流程。设备桩验证三阶段全通过（备份内容正确 / 还原解析并启动流程且无副作用 / 非法内容被拦截）。
- **2026-12-09 重打（luci-app-cellular r9）**：含 LuCI 备份/还原功能 + `imei-write-flow` step6 增强（240s、回读二次确认、如实列出可能原因）。新包 `sha256 3e47e2f16f8f962ccb34317a5f3bc5dbf40db1fe77fff1ade61cafb44b1f0f19`，包内 system.img sha256 `6c967ae4675d5a6f9ad6b31ea712fc40afbec4ca2fff66aecc9b25eccc9ffeab`（sha256sums 12 项全 OK）。已核对：镜像内 `cellular.lua`(27247B)/`status.htm`/`imei-write-flow`(9225B) 与源码字节一致；新增中文条目已编入 `cellular.zh-cn.lmo`(3168B)。
- **2026-12-09 IMEI 写入流程复测（通过）**：在设备上部署进镜像的新版流程(9225B)，跑完整循环：基线三源一致(`868408030580001`, verify OK) → 写入测试值 `868408030580779` → `done: ✅ ... 网络已注册，NV/QMI 一致(二次确认)`，阶段验证 NV550=QMI=mmcli=`868408030580779`、verify OK、mmcli.state=registered → 按备份文件解析出的原值还原 → 同样 `done: ✅` → 最终三源回落到 `868408030580001`、verify OK。两轮均 rc=0、无残留进程。注册状态随时间波动（step6 二次确认时 registered，随后又变 enabled/registration-denied），与"eSIM 未激活"一致，属预期。
- **2026-12-09 踩坑（Lua 模式，重要）**：Lua 模式中**裸 `-` 不是字面量**，而是"最短匹配"修饰符 —— `"imei-write"` 作为模式匹配不到字符串 `"imei-write-flow ..."`（实测 `find` 返回 nil），必须写成 `imei%-write%-flow`。写正则/模式时凡含连字符的字面量一律用 `%-` 转义，或改用 `find(s, p, 1, true)` 纯文本匹配。
- **2026-12-09（二）用户反馈重设计 IMEI 备份/还原**：用户指出"2 个备份按钮多余，只留 1 个；备份直接打包 NV 文件下载；恢复直接恢复文件；写入进度末尾要显示 3 处验证结果"。已重做：
  - **备份 = 打包 NV 分区**：`make_nv_backup` 用 dd 导出 `fsg/modemst1/modemst2`（各 1.5MB，NV 550 所在，与 rmtfs EFS 同步集合一致）成 tar.gz，内含 `manifest.txt`（每文件 sha256+字节数 + 备份时 `imei=` + `created_utc=`）。下载走 `cellular_imei_backup` 端点（GET，`?act=regen` 强制生成新鲜归档，`Content-Disposition` 另存，分块流式 64KB）。归档存 `/root/imei-backups/`，只留 5 份。页面**单个**"下载 NV 分区备份"按钮。
  - **还原 = 直接写回分区**：multipart 字段 `backup` 上传，先校验 gzip magic（`1f 8b`，非法即拦），交新脚本 `/usr/sbin/imei-nv-restore.sh` 后台执行。step1 校验 manifest（大小 1572864 + sha256 与清单一致，任一不符即 `error` 拦截、不写 NV）；step2 停 ModemManager + 停 modem + **停 rmtfs**（rmtfs 是 procd 托管带 respawn，`killall` 会 5s 后自动重启覆盖写回，必须 `/etc/init.d/rmtfs stop` 干净停）；step3 `dd conv=fsync` 写回三分区；step5 重启 rmtfs + MM + 软复位 modem；step6 等 modem 起来读 NV550/QMI/mmcli 三处，一致即 `done`。
  - **imei-write-flow step7**：最终验证从 NV/QMI 两处改为 **NV550+QMI+mmcli 三处一致**（二次确认），`done` 行列出三处观测值。
  - **页面**：备份/还原区改为单备份+单还原按钮，提示显示"最新备份：<归档名>（IMEI <xxx>）"；新增 po 条目（下载 NV 分区备份/还原 NV 备份/两段提示），补 `Cellular Network` 标题与去括号的 `idle - ...` 空闲文案（此二串此前漏翻显示英文）。
  - **设备端到端测试全通过**：①备份端点桩测试生成正确 gzip 归档（manifest 三处 sha256 一致、imei=868408030580001）；②非法归档拦截（非 tar.gz / 缺 manifest / 大小不符 三种均 `error` 且 NV 未动）；③写测试值 `868408030580779` → `done: ✅ ... 验证: NV550=QMI=mmcli=868408030580779（三处一致, 二次确认）`；④恢复备份 → `done: ✅ NV 已恢复；验证: NV550=QMI=mmcli=868408030580001（三处一致）`，rmtfs 重启、modem running、无残留进程、mmcli state=registered。⑤页面 `setlanguage("zh-cn")` 桩渲染全中文，单备份+单还原按钮正确。
  - 构建 r11（含以上），重打包刷机包 `/tmp/opencode/mf32lt-flash-final.tar.gz`（183,610,393 B，sha256 `e9f51d9b2b059fff8f666ca5841add5111cbf293f9771c9da49b971187461ee7`，包内 system.img sha256 `83a1047cdb99476a694228cb522375724a049dee6bdab67d3306662c7b00d2c1`，sha256sums 12 项全 OK）；提交 openwrt `3a9323b`、父 `4b62001`（i18n 修复另提交 `74c49a4`/`9b4621f`）。
- **2026-12-09（三）用户反馈"新 IMEI 不再默认 868408030580779"+"写入前有校验吗"**：
  - placeholder 原为测试值 `868408030580779` → 改为 `translate("Enter 15-digit IMEI")`（中文"输入 15 位 IMEI"），不再显示具体测试值。
  - 写入前校验：原只有"恰好 15 位数字"（控制器 `%d{15}` + flow `case [0-9]{15}`），**无 Luhn 校验位检查**。用户确认加 Luhn → 控制器新增 `luhn_ok()`（Lua），flow 加 `luhn_ok`（awk），均：从最右校验位（不翻倍）起、右数第 2/4/6...位翻倍（>=10 减 9）、求和 mod 10 == 0。`act=="imei"` 改为 `15位数字 AND luhn_ok`，失败提示"IMEI 必须为 15 位数字，且第 15 位校验位(Luhn)需合法"。
  - 单元测试：Lua/awk 两版对 `868408030580779`/`868408030580001`/`490154203237518` 均合法（Python 复核，手算易错——两个设备 IMEI 均满足 Luhn），校验位差 1（`...772`）均拦截。设备实测：非法/14 位均 `error` 退出码 1、NV 未被动（仍 `868408030580001`）。
  - 提交 openwrt `17a5709`、父 `823cb6d`（另含 placeholder 改动）。
  - 构建 r12，重打包刷机包 `/tmp/opencode/mf32lt-flash-final.tar.gz`（183,611,634 B，sha256 `4e4ca3b6679966a3ca291c070837615d87469dc2bf888eacad5ac88b0a7e7b9b`，包内 system.img sha256 `a45c37c04e29365d989c550bd4f23b8dfc6dd0879aee4e6442bfc473274cf024`，sha256sums 12 项全 OK）；镜像内 controller/flow 含 luhn_ok、status.htm 无测试值、lmo 含"输入 15 位 IMEI"。
- **2026-12-09（四）用户报告另一台设备还原 NV 分区 Runtime error**：`cellular.lua:562 attempt to call method 'sub' (a nil value)`。根因：**另一台设备是 ucode 版 LuCI**（错误堆栈含 `dispatcher.uc`/`runtime.uc`/`ucodebridge.lua`），其 `luci.http.formvalue("backup")` 对 multipart 文件字段返回**表**（文件对象）而非字符串内容，`data:sub(1,2)` 报 nil（表无 sub 方法；非 nil 因此 `not data` 未拦截）。
  - 修复（跨版本兼容）：`action_status` 开头先注册 `luci.http.setfilehandler` 捕获 `backup` 内容（multipart 惰性解析——act 等普通字段先读、backup 文件字段后读，故须在 `formvalue("act")` 前注册）；restore 分支取值优先级：setfilehandler 捕获内容 > formvalue 返回 string（本版）> formvalue 返回表（提取 `.data/.value/.content` 或读 `.file/.tmpfile`）> formvalue 触发惰性解析后再取捕获内容。任一来源都先校验 gzip magic（`1f 8b`）才写文件并启动恢复脚本。
  - 桩测试 7/7：string / 表{data} / 表{file} / 表无内容+回调填充 / 无文件拦截 / 非 gzip 拦截 全通过（设备1 上用 Lua 桩模拟三种 formvalue 返回 + setfilehandler 惰性触发）。
  - 构建 r13；提交 openwrt `2ddceb3`、父 `59f6c20`。

## 2026-12-15 会话：LTE TDD 频段解锁（决定性突破 —— 能力表来自持久化 NV 6828）

### 结论（推翻此前"固件写死 B1/3/5"的判断）

- **`DMS GetBandCapabilities` 不是编译期常量，而是对已持久化 `NV 6828` 的视图。**
- 之前 `mmcli --set-current-bands=eutran-40` → `DeviceUnsupported (25)` 的真正原因：
  `NV 6828` 的写入只停留在 **modem 的 RAM EFS 缓存**，未刷到 `modemst1` 分区；固件查询的是**分区里的旧值**。
- 持久化并重启后，同一查询返回 **`1, 3, 5, 38, 39, 40, 41`**，`eutran-38/39/40/41` 全部可锁定成功。
- **无需 patch 固件二进制**。

### 持久化机制（关键工程结论）

- DIAG `NV_WRITE_F (0x27)` 与 `diag_efs put` 都写入 **modem RAM EFS 缓存**，read-back `MATCH` 只证明 RAM 副本正确。
- 落盘由 **modem 固件自己的 EFS sync 定时器** 触发，`rmtfs`（`-P -s`，读写模式）随后把脏页刷回 `modemst1`/`modemst2`。
- AP 侧 `sync` **不**会刷 modem 的 RAM 缓存。
- **实测 sync 延迟（MF32LT / `MF32L_CT 20221129`）**：写后 0/30/120 s `modemst1` md5 均不变，**120→150 s 之间变化**。
- **正确流程**：写入 → 轮询 `md5sum /dev/mmcblk0p4` 直到变化（典型 2–3 min，上限 5 min）→ 再 `sync; reboot` → 复查 `diag_nv read 6828` + `--dms-get-band-capabilities`。
- 早重启 = 固件从分区重载旧 NV，写入静默丢失（这正是前几次"写了不生效/重启回退"的原因）。

### 实测数据（MF32LT）

| 阶段 | `diag_nv read 6828` (RAM) | `modemst1` md5 | `DMS GetBandCapabilities` | 锁 B40 |
| :--- | :--- | :--- | :--- | :--- |
| 出厂 | `95 00 00 00` | baseline | `1, 3, 5` | `DeviceUnsupported` |
| 写全掩码 | `95 00 00 00 e0 01 00 00` | 未变 | `1, 3, 5` | `DeviceUnsupported` |
| 等 150 s（EFS sync） | 同上 | **变化** | `1, 3, 5` | `DeviceUnsupported` |
| 重启后 | 同上 | 已变 | **`1, 3, 5, 38, 39, 40, 41`** | **success** |

- `NV 6828` 最终持久值：`95 00 00 00 e0 01 00 00`（B1/B3/B5/B8 + B38/B39/B40/B41）。
- 能力表报告 `1, 3, 5, 38, 39, 40, 41`（B8 位在掩码中、NAS 偏好里可见，但本固件构建未把它列为 capability）。
- `mmcli -m 0 --set-current-bands="eutran-40"` / `eutran-38` / `eutran-39` / `eutran-41` 均 `successfully set current bands`。

### QCN 备份盘点（`备份/*.qcn`）

QCN = OLE 复合文档：`NV_NUMBERED_ITEMS/NV_ITEM_ARRAY`（编号 NV 项）+ `EFS_Backup/EFS_Dir|EFS_Data`（EFS 文件树，含 `/nv/item_files/rfnv/*` RF 校准）。

| 文件 | NV 项 | EFS 文件 | IMEI | NV 6828 |
| :--- | ---: | ---: | :--- | :--- |
| `mf32.qcn`（78 KB） | 529 | **0** | 无 | `0x95` |
| `868408030580779.qcn`（912 KB） | 1294 | **1179** | `868408030580779`（本机） | `0x95` |
| `base.qcn`（912 KB） | 1294 | 1179 | 通用出厂 | `0x95` |

- `868408030580779.qcn` 的 `EFS_Data` 与 `base.qcn` **逐字节相同**，只有 NV 数组（IMEI）不同 → 即本机原厂完整备份。
- 三个 QCN 的 `NV 6828` 都是 `0x95`（B1/3/5/8），**都不含 TDD 位**；且 `NV 946` 在 `mf32.qcn` 为 `0x00044000`、另两个为 0。
- 设备曾缺 **69 项 `/nv/item_files/rfnv/*`**（QCN 有、设备无）；用 `diag_efs put` 全部写入（read-back MATCH）后，**同样必须按上面的 §sync 等待**才持久，否则重启丢失。

### 文档

- `Docs/QUALCOMM_MSM8916_BASEBAND_BAND_UNLOCKING_GUIDE.md`：
  - §1 补 MF32LT 实测（能力表 `1,3,5,38,39,40,41`，无需 patch 固件）。
  - §5.1 补 MF32LT 实测掩码 `95 00 00 00 e0 01 00 00`。
  - §6.1 重写为**持久化关键章节**（`sync` 不够 → 轮询 modemst1 md5 → 再重启；含实测时间表）。
  - 新增 **§9「能力表来自持久化 NV 6828，不是固件常量」**（症状、机制、实测证明、QCN 恢复与 `rfnv` 说明）。

### QCN 刷入功能（高级蜂窝网络页）

新增「QCN 刷入」：上传 `.qcn` 即把 QPST QCN 备份刷入 modem（NV 项 + 可选 EFS 校准），与「备份 NV 分区」同样**逐步执行、每步成功才进下一步、页面显示进度**。

- **设备端解析器** `packages/luci-app-cellular/root/usr/libexec/qcn-parse.lua`（纯 Lua 5.1，无新依赖）：
  - 自实现 OLE2/CFB 读取（FAT/DIFAT/miniFAT/ministream/目录红黑树）。
  - `NV_ITEM_ARRAY` = 136 字节/项：`88 00 01 00` + u32 item_id + 128B 数据。
  - EFS = `EFS_Dir`/`EFS_Data` 存储成对；子流名（如 `0000007F`）为文件 ID，`EFS_Dir/<id>` 存路径（部分含 8 字节头），`EFS_Data/<id>` 存数据。
  - 实测 `868408030580779.qcn`：NV 1294 项、rfnv 1169 个、跳过非 rfnv 310 个；解析 1.5s。
  - `meta.txt` 的字符串值（`origin`/`tool`）做 shell 引用（`shq()`），因为 `qcn-flash` 要读取它；`tool=QMSL 6.1.314 (Backup_AllNVs_NoNVDefXML)` 这种带括号空格的值未引用会让 `sh` 语法错误并**静默退出**（见下方"打包/安装验证"）。
    - **来源元数据**（`Mobile_Property_Info`）：`MF32L_CT 20221129` + `QMSL 6.1.314 (Backup_AllNVs_NoNVDefXML)` → 由 QMSL 以「备份全部 NV、不带 NV 定义 XML」模式导出，是**工具侧 NV 定义超集**，不是本机实际 NV/EFS 子集。`868` 与 `base` 的 **EFS 1479 个文件逐字节相同**，NV 仅 550 不同；`mf32.qcn` 为更老的 QMSL 6.1.124（529 NV、无 EFS）。
- **刷入脚本** `packages/luci-app-cellular/root/usr/sbin/qcn-flash`（sh，进度写 `/tmp/qcn-progress`，与 `imei-write-flow`/`imei-nv-restore.sh` 共用 `/var/run/imei-flow.pid` 单实例锁）：
  1. 校验 OLE 签名/大小
  2. `qcn-parse.lua` 解析 → NV/EFS（不做自动备份：需要回滚时先用页面「备份 NV 分区」）
  3. 写 NV（逐项 `diag_nv write`，依赖其内置 `VERIFY: MATCH`）
  4. 写 EFS（`diag_efs put --force`，逐项 read-back MATCH；在 `/tmp/qcn-work` 内执行，使 diag_efs 的 `.bak` 预写备份随工作目录清理，不污染 EFS）
  5. **等 EFS 同步落盘**（轮询 modemst1/2 md5，最长 300s；这是本会话确认的持久化关键，早重启会丢写）
  6. 复位 modem（先 `remoteproc stop/start` 再 `modemmanager restart`，否则 MM 可能一直 "No modems were found"），然后**逐项 stat 校验 EFS 持久化**（modem 重启后 stat 读的是分区持久值）；若有未持久化项，补写→等一次同步→再复位→再校验（一轮）
- **选项**（页面复选框）：`保留当前 LTE 频段偏好（跳过 NV 6828）`、`保留当前 IMEI（跳过 NV 550）`，EFS 范围 = **全部 EFS（全量，默认）** / 仅 rfnv / 仅 NV。默认保留频段偏好与 IMEI。
- **控制器** `cellular.lua`：新增 `cellular_qcn_progress` 端点；`setfilehandler` 改为按字段名路由（`backup`/`qcn`）流式落盘；新增 `act=qcnflash`（校验 OLE 签名后后台启动）。
- **视图** `status.htm`：新增 QCN 段 + 进度框；轮询 JS 泛化为 `pollBox()`，同时驱动 IMEI 与 QCN 两个进度框。另显示**上次刷入摘要**（`qcn-flash` 成功/失败时写 `/root/qcn-last.txt`，跨重启保留，含时间/结果/来源/计数），刷新页面即可确认上次结果。
- **实测（MF32LT）**：
  - `mf32.qcn`：NV 496/529 成功（32 项只读/受限项失败，1 项跳过），同步 65s，IMEI/频段保留。
  - `868408030580779.qcn --rfnv`：NV 1239/1294、EFS **1169/1169** 全部 MATCH，同步 20s；此前设备缺失的 **69 项 rfnv 全部恢复**（1169/1169 与 QCN 一致）。
  - `868408030580779.qcn`（默认全量 `--all-efs`）：NV 1240/1294（52 项失败）、EFS **1461/1479** 写入成功 + **18 项跳过**（QCN 有、本固件无此目录/文件）、0 失败、**0 未持久化**，同步 50s；IMEI/频段保留，能力表 `1,3,5,8,38,39,40,41`。
    - **NV 52 项"失败"的真相：0 项真失败**（名称取自公开 Qualcomm NV 项表，并用值内容交叉验证：550=UE IMEI、6828=LTE BC Config、910=PPP User ID=`ctnet@mycdma.cn`、579=xEV(HDR) CHAP NAI=`IMSI@mycdma`、303=Roaming Messages=12 个空格、5454=DS SIP NAI Info）：
      - **根因：`diag_nv` 的 `VERIFY` 直接比线路字节，而 SMD DIAG 通道对 NV 载荷做 PPP/HDLC 式转义**（`0x7d → 7d 5d`、`0x7e → 7d 5e`），部分项读回还会多一个 1 字节头（长度/类型）。modem 存的是**原值**，所以含 `0x7e` 的项（射频校准表里大量信道号）全部被误判 MISMATCH。
        受控实验（NV 107 备用项）：写 `7e` → 读回 `7d 5e`；写 `7e 7d` → 读回 `7d 5e 7d 5d`。把读回**反转义**后与 QCN 逐字节相同；重复写入结果不变（幂等）。
      - **实测分类**（修复后一次 `--rfnv` 全流程）：`NV 1270/1294（跳过 2，订阅副本 18，本固件无 4，失败 0）`，其中 **30 项读回需反转义/含长度头**。
        - **30 项数据一致但读回有格式差异**：转义（9 项射频校准表，如 1648/6596/6683）、1 字节长度头（1149/3710/4478/4734/5245/5246/1917/1918/6781/6782/855）、尾部因转义膨胀被截断 1 字节（933/4206/5080，末字节为 0 填充，无影响）。
        - **18 项多订阅副本**（`ID = base + 0x10000×k`）：实测本固件按 `id & 0xFFFF` 返回 base 项，18 组读回与 base 逐字节相同；QCN 副本首字节是订阅号 1–4，单卡固件归一化成 0。base 项：10 Digital/Analog Mode Preference、24 NAM Checksum、39 MIN Checksum、57 Speed Dial Number、303 Roaming Messages、5451 DS SIP Profile、5454 DS SIP NAI Info、5455 DS SIP PPP SS Info。
        - **4 项本固件无此 NV**（写入无 0x27 回复且读不到）：85 Security Code、219 One Time Keypad Subsidy Lock、579 xEV(HDR) CHAP NAI、910 PPP User ID。
        - **15 项射频校准全部写入成功**：1648/1649/1686（BC1 TX/RX 校准信道）、5207（BC10）、5245/5246（BC10 LNA）、1149/1973/3710/4049/4478/4734（WCDMA 1900/900/BC4）、6596/6644（LTE B17 RX）、6683（LTE B40 HDET）。注意：**QCN 里的是另一台设备的校准**，本机原始校准已不可恢复（除非有丢失前的 modemst 镜像）。
      - **工具修复**：新增 `usr/libexec/nv-cmp.lua`（反转义 + 1 字节头 + 尾部截断容错比较），`qcn-flash` 在 `VERIFY` 未通过时读回自行判定；分类改为 成功 / 订阅副本 / 本固件无 / 失败，并在 step3-done 与最终行显示。
      - **EFS 18 项跳过的用途**（全部因**父目录不存在**而跳过，`opendir` ENOENT）：
        - CDMA/EVDO 8 项：`modem/1x/zz2_2_sel_parms`（1x 系统选择）、`data/1x/707/ds707_ehrpd_mtu`（eHRPD MTU）、`modem/hdr/srch/hdr_acq_div_enable`（EVDO 搜索分集）、`data/3gpp2/3gpp2_back_pressure_removal`（反压移除）、`data/3gpp2/internal_auth`（内部鉴权）、`data/3gpp2/mip_fail_do_sess_close`（MIP 失败关会话）、`data/3gpp2/max_fb_pdn_failure_count`（最大 fallback PDN 失败次数）、`data/3gpp2/ehrpd_partial_context`（eHRPD 部分上下文）。
        - LTE 7 项：`lte/rrc/cap/diff_fdd_tdd_fgi_enable`（FDD/TDD 能力差异化上报）、`lte/rrc/csp/band_priority_list`（频段优先级，值 `03 01 05`）、`lte/ML1/update_band_range`（20B 频段范围）、`data/3gpp/lteps/disable_apn_matching`、`lteps/profile_pdn_type_override`、`lteps/attach_profile`、`data/3gpp/ps/remove_unused_pdn`（后 4 项属 LTE PS 数据栈）。
        - 策略管理 3 项：`policyman/ue_mode`（02）、`policyman/device_config`（14B）、`policyman/rat_mask`（28B）—— 本固件没有 policyman 分区，RAT 用固件默认（`gsm-umts, lte, tds`）。
        - 这些路径在本固件 EFS 树里没有对应目录（`diag_efs` 建不出来），属"目标不存在"，不是写入失败。

  - HTTP 端到端（multipart 上传 → 后台启动 → 进度轮询）与非法文件拒绝均验证通过。
  - **打包/安装验证**（本次）：
    - `make package/msm8916/luci-app-cellular/compile` 通过，产出 `luci-app-cellular-1.0-r17.apk`（依赖含 `diag-efs`），并在设备上 `apk add --allow-untrusted` 从 r14 升级到 r17，`qcn-flash`/`qcn-parse.lua`/`zh-cn.lmo` 均按预期落位。
    - **发现并修复一个静默失败**：`meta.txt` 新增的 `tool=QMSL 6.1.314 (Backup_AllNVs_NoNVDefXML)` 带空格/括号，`qcn-flash` 用 `. meta.txt` 加载时 `sh` 语法错误直接退出 → 页面永远停在 "step2 解析中"，无任何报错。修复：解析器对字符串值做 shell 引用；`qcn-flash` 改用白名单 `load_meta()`（不再 `.` source），未引用值也按字面量赋值，两类写法都不会再终止脚本。
    - 修复后实测 `--rfnv`：`step2-done` 正常显示来源，全流程 2 分 50 秒完成，`/root/qcn-last.txt` 写入成功摘要，页面显示"上次 QCN 刷入"行。

### 遗留

- 实际注册仍受 eSIM 未激活 + `sim-pin2`/`fixed-dialing` + PLMN 不匹配影响（与频段无关，属预期）。
- `manufacturer`/`model` 仍是 `'0'`（固件回退常量，NV/EFS 不影响；见 §9 之外的历史记录）。

## 2026-11-21 会话摘要（历史）

### WiFi / WCNSS 根因
- dtb iris `compatible` 曾为 `qcom,wcn368`（缺 0）→ WCNSS `start timed out`；已改 `qcom,wcn3620`（匹配硬件）。

### modem 待机根因
- WCNSS 失败 → modem/WiFi 共址未就绪 → modem 固件 `low-power`（DMS online → DeviceNotReady）。
- 新 `boot.img`(wcn3620) 应解决；modem 硬件无损坏。

### 本机网络（防阻塞）
- 设备 DHCP 关闭（`dhcp.lan.ignore=1`）；本机 NM unmanaged 仅 `mac:02:00:01:e8:28:dd`。
- 设备 USB 网卡 MAC 每次插拔会变，不能依赖固定 MAC；gadget VID:PID `0x1d6b:0x0104`。

## 2026-11-28 会话：语音留言 / *98 IVR 提示音静音修复

### 根因：缺 `asterisk-codec-gsm`（提示音转码链断了一环）
- 设备提示音**只有 `.gsm`**（358 个），`.ulaw`/`.wav` 为 0；feed 的 sounds 安装规则从 `sounds/en/` 只复制 gsm。
- 软电话（Zoiper/Linphone/baresip）协商 `ulaw`，通道 native format = ulaw。
- 播放 `.gsm` 到 ulaw 通道需 translator 链 `gsm→slin→ulaw`：
  - `codec_gsm` 提供 `gsmtolin`（gsm→slin）——**原先未装**
  - `codec_ulaw` 提供 `lintoulaw`（slin→ulaw）——已装
- asterisk 23.1.0 源码树**无** `res/res_transcode.c`、`res_format_sel*.c`、`res_nativefile.c`（20+ 已删老转码层），转码唯一途径是 codec 模块注册的 translator。
- 缺 `codec-gsm` 时 `ast_translator_build_path` 找不到路径 →
  `Unable to find a codec translation path: (gsm) -> (ulaw)` →
  `Unable to open vm-intro (format (ulaw)): Function not implemented` → 全程静音后挂断。

### 关键排查坑
- `codec_gsm` 用 **`ast_register_translator`**（非 `ast_translator_register`）；grep 写错函数名会误判"无人注册 translator"。
- `main/translate.c` **已静态编进主程序**（导出 `__ast_register_translator`/`ast_translator_build_path` 等 7 个符号）。
- 设备 `/usr/sbin/asterisk` 是 stripped，`nm -D` 全空属正常，不能据此判断符号不存在。
- 设备上 `nm -D codec_gsm.so` 报 `ast_format_slin: symbol not found` 是 ldd 脱离主程序的假象，`module load` 实测成功。
- **translator 的 src/dst 是 `slin` 而非 `ulaw`**，所以必须两跳，只装 codec_ulaw 不够。

### 实测验证（决定性）
用 AMI `Originate` 到 `Local/s@voicetest`（`Local` 无需对端注册），另一端 `testanswer/s` 接听；测试上下文里 `Set(CODEC=ulaw)` 强制 ulaw 通道，依次播 `vm-intro`、`demo-congrats`、`IVRDemo(ufi-phones)`：
- `Response: Success`、`DialStatus: ANSWER`
- **转码错误 0、文件打开错误 0、文件找不到 0**
- 全部历史 `codec translation path` 错误时间戳（03:35–05:41）均**早于** codec_gsm 加载（06:07）

### AMI 用法坑
- `Originate` 必须用 **`Exten`**（不是 `Extension`），否则 `Extension does not exist`。
- 加 `Async: true` + `ActionID` 才能拿到响应。
- `Channel: Local/s@ctx` 可自建通道，不受端点未注册影响。

### 修复与持久化
- `.config` 启用 `CONFIG_PACKAGE_asterisk-codec-gsm=y`，编译产出 `asterisk-codec-gsm-23.1.0-r1.apk`（在 `telephony/` 目录，非 `base/`）。
- **`ufi-voice/Makefile` 的 `ufi-voice-asterisk` DEPENDS 补上** `asterisk-codec-gsm`、`asterisk-app-voicemail`、`asterisk-app-ivrdemo` —— 否则只靠 `.config` 漂移，重打镜像可能不带（commit `9076271`）。
- 设备上 `apk add --allow-untrusted` 可临时验证，但重刷会丢；必须进镜像。
- `modules.conf` 仅 `autoload=yes` + 少量 `noload`，`codec_gsm` 为 `AST_MODFLAG_DEFAULT` 会自动加载。

### 固件构建系统的坑：`make target/install` 不刷新 root.orig
- 镜像 rootfs **不是**来自 `staging_dir/.../root-msm89xx`，而是 `build_dir/.../root.orig-msm89xx`（`TARGET_DIR_ORIG`）。
- `include/image.mk` 的 `target-dir-%` 规则：`rm -rf` → `$(CP) $(TARGET_DIR_ORIG)` → `apk add $(mkfs_packages_add)`，即**每次从 root.orig 全新复制**再装 `PACKAGES_<profile>`（= DEVICE_PACKAGES）。
- 症状：改了 `.config` 加包后只跑 `make target/install`，system.img **大小/内容完全不变**（本次 72,216,921 B 与之前逐字节一致），因为 root.orig 是旧的。
- **正确顺序：先 `make package/install`（刷新 root.orig），再 `make target/install`**。
- 验证镜像内容：`unsquashfs -d /tmp/x <system.img>` 后 `ls usr/lib/asterisk/modules/`（squashfs 压缩流里 grep 明文无效）。

### voicemail 相关既有结论（前次会话确认）
- `voicemail()` 参数：`argv0`=mailbox、`argv1`=options → 正确写法 `voicemail(101@main)`。
- 只注册了 `VoiceMail`（留言）与 `VoiceMailMain`（查收），**无 `vmmain` 别名**。
- `voicemail reload` 才刷新 mailbox（`core reload` 无效，`load_config()` 仅模块加载时调一次）。
- ~~`IVRDemo` 必须带参数（上下文名），播 `demo-congrats`/`demo-instruct`。~~
  **已推翻**：asterisk 23 的 `IVRDemo` 是骨架应用，**忽略** filename 参数，硬编码播
  `demo-congrats`/`demo-instruct`（本构建无此二文件）→ 菜单必静默。见下方 2026-11-28 第二章。
- 录音 `format` 只能 `gsm`（只编了 `format_gsm.so`）。

## 2026-11-28（二）：*98 IVR 静默的第二个根因 —— IVRDemo 是骨架应用

> 上文第一根因（缺 `asterisk-codec-gsm`）修好后，用户仍报"拨通没声音"。
> 排查后发现是**完全独立的第二个 bug**，与 codec 无关。

### 根因：`IVRDemo` 在 asterisk 23 已被删成骨架

读 `apps/app_ivrdemo.c` 全文，`skel_exec()` 只做一件事：

```c
ast_ivr_menu_run(chan, &ivr_demo, tmp);   /* tmp = 传入的 filename */
```

而菜单 `ivr_demo` 的项是**硬编码**的：

```c
{ "s", AST_ACTION_BACKGROUND, "demo-congrats" },   /* 问候语 */
{ "g", AST_ACTION_BACKGROUND, "demo-instruct" },
{ "1", AST_ACTION_PLAYBACK, "digits/1" },
{ "2", AST_ACTION_MENU, &ivr_submenu },
...
```

结论：
- 传给 `IVRDemo(ufi-phones)` 的 `ufi-phones` **根本不作问候语用**；
- 问候语固定是 `demo-congrats` / `demo-instruct`；
- 设备上 `ls /usr/share/asterisk/sounds/demo-*.gsm | wc -l` = **0**；
- 所以拨 `*98` **必然全程静默**，无论 codec 是否修好。

设备日志铁证（修 codec 之前）：
```
NOTICE app.c: Unable to find file 'demo-congrats'!
NOTICE app.c: Unable to find file 'demo-instruct'!
```

### 修复：改用 `Playback` + `WaitExten`

在 `packages/ufi-voice/files/ufi-voice-asterisk-apply` 里重写 `[ivr-menu]`：

```
exten => *98,1,Answer()
 same => n(top),Playback(ufi-phones)
  same => n,WaitExten(30)
  same => n,GotoIf($["${EXTEN}" = "*"]?top)
  same => n,GotoIf($["${EXTEN}" = "*98"]?end)
  same => n,GotoIf($["${EXTEN}" = "s"]?end)
  same => n,Goto(ufi-phones,${EXTEN},1)
 same => n(end),Hangup()
```

按号码路由进 `ufi-phones`：`100`/`101` 转分机（离线则落信箱），其它号码走移动外呼，`*` 重复菜单。

**`WaitExten` 的坑**：呼叫者不输入时它**不改 `EXTEN`**，仍是入口扩展号（`*98` 或 `s`）。
若不显式把这两个值路由到挂断，呼叫会 `Goto(ufi-phones,*98,1)` **无限循环回菜单**。

### 第二个缺失文件：`ufi-phones` 从未被创建

即使 `IVRDemo` 的参数生效也无处可播——这个录音文件**从来没被创建过**。
新增 `install_ivr_greeting()`：从 stock 提示音复制出 `ufi-phones.gsm`，
优先级 `basic-pbx-ivr-main` → `vm-starmain` → `vm-intro`（本机只有 `.gsm`）。
已存在的文件不覆盖，允许用户替换成自己的录音。

### 决定性验证方法（本构建缺 Record/MixMonitor）

本 asterisk 只装了 9 个 app（无 `Record`、无 `MixMonitor`，实测
`No application 'MixMonitor'/'Record'`）。无法录音取证。

改用 **`AudioSocket`**（`app_audiosocket.so` 已装，且正是移动外呼的生产通路）：
起本地 TCP 监听器 `127.0.0.1:9093`，让 `AudioSocket(uuid,127.0.0.1:9093)` 把通道音频
送过来数字节。**抓到 200,279 字节 ≈ 31 秒有声内容** → 问候语确实在发声、
`gsm→slin→ulaw` 转码链有效。

### 排查中暴露的其它事实
- 提示音**不在语言子目录**：`/usr/share/asterisk/sounds/en/` 是**空的**，
  实际全在 `/usr/share/asterisk/sounds/*.gsm`（358 个）。按 `en/` 查会误判"文件不存在"。
- `messages.log` 默认只记 `notice,warning,error`。**成功的播放/转码不产生任何日志**，
  因此"没有日志 ≠ 没有播放"。
- 开 verbose：改 `logger.conf` 的 `[logfiles]` 行加 `verbose,debug,dtmf`，
  但 **`logger reload` 不生效**，必须重启 asterisk。
- asterisk 23 **无** `logger enable <file> <level>`、无 `pjsip set bsd`、无 `core show logging`；
  只能 `logger add channel`、`core set verbose N`、`pjsip set logger`。
- `logger.conf` **不能**出现 `(!)`（那是 asterisk.conf 的类别引用），
  否则报 `No '=' (equal sign) in line 2`。
- `Set(TIMEOUT(soft)=30)` 非法：`func_timeout.c: Unknown timeout type specified.`
  （合法类型：all/ring/proceed/warm/progress/alerting/confirm）。

### 构建/部署注意
- 本机构建目录 `build_dir/.../asterisk-23.1.0/` 里**没有** `main/ivr.c`（asterisk 23 已删），
  想查 `ast_ivr_menu_run` 源码需另找上游。
- `packages/ufi-voice/`（顶层跟踪）与 `openwrt/package/msm8916/ufi-voice/` 是**两份副本**，
  改动必须两边同步，否则只进 git 不进镜像。

## 2026-11-28（四）：中文（zh-CN）语音提示音替换英文，只装用到的

### 需求
- 拨 `*98` IVR、`*97100` 信箱、以及拨 100/101 转语音留言时，提示音要是**中文**；
- 网上中文包有 593 条，**只要我们用到的**，多余的不要（减小镜像体积）。

### 中文提示音来源
GitHub `Mrcoolfuyu/asterisk-freepbx-chinese-pack`（593 条中文 WAV，
edge-tts 微软中文合成）。官方 downloads.asterisk.org 只有 en/fr/de/es/...，
**没有 zh-cn**。

### 转换工具（本机无 sox/ffmpeg）
构建机上没有 sox/ffmpeg/astconvt，asterisk 源码树自带 **libgsm**
（`codecs/gsm/`）。用 gcc 在 host 上编译 `libgsm.a`（18 个对象），
再写一个 ~90 行 `wav2gsm.c`（读 8000Hz/16bit/单声道 WAV，每 160 样本
`gsm_encode` 成 33 字节帧），即可 WAV→GSM。工具在
`/tmp/opencode/gsmtool/`（wav2gsm 已实测：beep 22 帧=726B 逐帧对齐）。

### 只装用到的 104 个
中文包 vm-* 共 119 个，但 **app_voicemail.c 只引用其中一部分**。
取交集（中文包有 ∩ app_voicemail.c 引用）：
- **102 个 vm-\*.gsm**（语音留言全部流程用到的提示音）
- **basic-pbx-ivr-main.gsm**（`*98` IVR 主菜单引导，`install_ivr_greeting`
  把它复制成 `ufi-phones.gsm`）
- **beep.gsm**（留言录音前的哔声）
共 **104 个，624KB**。其余 489 条（confbridge/queue/agent/dir/demo 等
没用到的功能）不装。

### 集成方式：同名覆盖
`ufi-voice-asterisk` 包的 `install` 新增 `./files/sounds/*.gsm` →
`/usr/share/asterisk/sounds/`，与 asterisk-app-voicemail 装的英文
同名文件**覆盖**（英文 vm-intro.gsm=9339B，中文=7194B，中文更小）。
asterisk 的提示音查找默认在 `/usr/share/asterisk/sounds/` 根目录
（非语言子目录），所以同名覆盖即生效，无需 `Set(CHANNEL(language))`
（本 build 甚至没装 `func_channel.so`，`CHANNEL()` 函数不可用）。

### 关键验证点
- 镜像里 `/usr/share/asterisk/sounds/vm-intro.gsm` 大小应为 **7194B**（非 9339B）；
- `basic-pbx-ivr-main.gsm` 应为中文版（非 41910B 英文）；
- `beep.gsm` 726B；
- 播放时能听到中文（AudioSocket 抓包看能量，或实听）。

## 2026-11-28（三）：* 键被手机转发成 #，且语音留言 spool 在 tmpfs

### `*` 键被 Zoiper 发成 `#`（设备实测铁证）

用户报 `*98` 仍无声挂断。抓 pjsip 日志，发现 INVITE 是：

```
INVITE sip:%2397101@192.168.1.1:5060;transport=UDP SIP/2.0
```

- `%23` = `#`，即电话发的是 **`#97101`**，不是 `*97100`；
- 全日志里 `%2A`（`*`）出现 **0 次** —— 手机从没发过 `*`；
- `#97101` 命中 `_[0-9+*#].` 通配 → 走移动外呼（`ufi-voice-dial`）→ 无声挂断。

**结论：不是 asterisk 的错，是电话把 `*` 键映射成 `#`**（Zoiper 常见行为）。
修复：dialplan 同时接受两种前缀：
- `#98` 与 `*98` 都 `Goto(ivr-menu,*98,1)`；
- `_#97[0-9].` 与 `_*97[0-9].` 都进 `voicemail-in`（`VoiceMailMain(${EXTEN:3}@main)`）；
- ivr-menu 里 `#` 与 `*` 一样重播菜单。

实测：`AMI Originate Local/#98@ufi-phones` → `Playback(ufi-phones)`，未误走外呼。

### 语音留言 spool 在 tmpfs（重启丢留言）

`/var -> tmp`（OpenWrt 惯例），所以 `/var/spool/asterisk/vm` 在 tmpfs，
留言**重启即丢**。`voicemail.conf` 的 `directory=` 已改为 `/etc/asterisk/vm`
（overlay 持久），apply 脚本 `mkdir -p /etc/asterisk/vm/main` + chown。

### 排查提示
- asterisk 的 `pjsip set logger on` 会把 SIP 报文灌进 messages.log（REGISTER/
  OPTIONS 每 10s 一条），**查呼叫要用 `grep INVITE`**，不要用 `tail`。
- 判断电话发了什么：`grep -oE "INVITE sip:[^ ]+" messages.log`，`*`=`%2A`、`#`=`%23`。

## 关键文件
- `openwrt/target/linux/msm89xx/patches/869-arm64-dts-qcom-add-msm8916-generic-mf32lt.patch`（iris wcn3620）
- `openwrt/package/msm8916/qcom-firmware/`（mf32 固件，md5 与 ImmortalWrt 一致）
- `openwrt/package/msm8916/ufi-voice/`（ufi-voice + ufi-voice-asterisk，`ufi-voice-asterisk-apply` 生成 asterisk 配置）
- `openwrt/package/msm8916/imei-tool/`、`luci-app-cellular/`、`qmi-modem-410-init/`（已移植）
