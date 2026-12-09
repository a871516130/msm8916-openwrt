#!/bin/sh
# imei-nv-restore - 直接从 NV 分区备份文件恢复（fsg/modemst1/modemst2）。
# 由 LuCI 的 restore 动作后台启动；页面轮询 /tmp/imei-progress 看每步进度。
#
# 备份格式（imei-nv-backup 生成）：tar.gz 内含
#   fsg.img modemst1.img modemst2.img manifest.txt
# manifest.txt 记录每个文件的 sha256+字节数、备份时的 imei、时间。
# 恢复先严格校验（文件存在、大小 1572864、sha256 与清单一致）才写回，
# 避免用损坏/错包覆盖 NV 导致 modem 无法启动。
#
# 流程：
#   step1: 解包并校验清单（sha256+大小，失败即停）
#   step2: 停 ModemManager + 停 modem + 停 rmtfs（EFS 守护，避免覆盖写回）
#   step3: dd 写回三个分区
#   step4: sync 确认落盘
#   step5: 重启 rmtfs + ModemManager + 软复位 modem（remoteproc0）
#   step6: 等 modem 起来，读 IMEI（NV 550 + QMI DMS + mmcli 三处）
#   done: 三处验证结果
PROG=/tmp/imei-progress
PIDF=/var/run/imei-flow.pid
ARCHIVE="$1"

# 单实例锁：与 imei-write-flow 共用，避免并发写 NV/复位 modem。
if [ -e "$PIDF" ] && kill -0 "$(cat "$PIDF" 2>/dev/null)" 2>/dev/null; then
	echo "busy: $(cat "$PIDF")" > "$PROG"
	exit 1
fi
echo $$ > "$PIDF"
trap 'rm -f "$PIDF"' EXIT

set_step() { echo "$1" > "$PROG"; }

fail() { set_step "error: $1"; exit 1; }

# 三个 NV 分区（与 rmtfs.init 的 efs 同步、imei-tool NV 550 所在一致）
NV_PARTS="fsg modemst1 modemst2"
NV_SIZE=1572864

[ -n "$ARCHIVE" ] || fail "未指定备份文件"

set_step "step1: 解包并校验备份文件 (manifest 大小+sha256)..."
TMPD=$(mktemp -d /tmp/nvrestore.XXXXXX)
trap 'rm -rf "$TMPD"; rm -f "$PIDF"' EXIT
tar xzf "$ARCHIVE" -C "$TMPD" 2>/dev/null || fail "备份文件不是有效的 tar.gz 归档"
# 清单文件必须存在
[ -f "$TMPD/manifest.txt" ] || fail "备份缺少 manifest.txt（不是 NV 备份包）"
# 逐一校验：文件存在、大小正确、sha256 与清单一致
for p in $NV_PARTS; do
	f="$TMPD/$p.img"
	[ -f "$f" ] || fail "备份缺少 $p.img"
	sz=$(wc -c < "$f")
	[ "$sz" = "$NV_SIZE" ] || fail "$p.img 大小异常: $sz (期望 $NV_SIZE)"
	want=$(awk -v f="$p.img" '$1==f{print $2}' "$TMPD/manifest.txt")
	[ -n "$want" ] || fail "$p.img 不在 manifest.txt 中"
	got=$(sha256sum "$f" | cut -d' ' -f1)
	[ "$got" = "$want" ] || fail "$p.img sha256 不匹配（包可能损坏或被篡改）"
done
set_step "step1-done: ✅ 备份校验通过（fsg/modemst1/modemst2 大小+sha256 均一致）"

# 停 ModemManager + 停 modem + 停 rmtfs（EFS 守护进程）。
# 关键：rmtfs 是 procd 托管并带 respawn，直接用 init 脚本 stop 干净停掉，
# 避免它在我们写回期间用缓存状态覆盖分区；写回后再 start。
set_step "step2: 停 ModemManager/modem/rmtfs（准备写回）..."
timeout 30 /etc/init.d/modemmanager stop >/dev/null 2>&1
sleep 2
timeout 5 sh -c 'echo stop > /sys/class/remoteproc/remoteproc0/state' >/dev/null 2>&1
sleep 3
timeout 30 /etc/init.d/rmtfs stop >/dev/null 2>&1
sleep 2
# 确认 rmtfs 真停了（respawn 可能延迟），轮询最多 10s
for i in 1 2 3 4 5; do
	killall -0 rmtfs 2>/dev/null || break
	sleep 2
done
killall -0 rmtfs 2>/dev/null && fail "rmtfs 未能在写回前停止"

set_step "step3: 写回 NV 分区 (fsg/modemst1/modemst2)..."
for p in $NV_PARTS; do
	[ -b "/dev/disk/by-partlabel/$p" ] || fail "$p 分区设备不存在"
	if ! dd if="$TMPD/$p.img" of="/dev/disk/by-partlabel/$p" bs=512 conv=fsync 2>/dev/null; then
		fail "写入 $p 失败"
	fi
done
sync
set_step "step3-done: ✅ 三个 NV 分区已写回"

set_step "step4: sync 落盘确认..."
sync
set_step "step4-done: ✅ NV 写回已持久化"

# 重启 rmtfs（modem 固件依赖它提供 EFS 存储），再重启 modem。
set_step "step5: 重启 rmtfs + ModemManager + 软复位 modem..."
timeout 30 /etc/init.d/rmtfs start >/dev/null 2>&1
sleep 3
timeout 30 /etc/init.d/modemmanager restart >/dev/null 2>&1
sleep 4
timeout 5 sh -c 'echo start > /sys/class/remoteproc/remoteproc0/state' >/dev/null 2>&1

# 等 modem 起来并读三处 IMEI。
set_step "step6: 等待 modem 起来并读取 IMEI (NV550/QMI/mmcli)..."
NVV=""; QMI=""; MMV=""
for i in $(seq 1 36); do
	sleep 5
	V=$(timeout 45 imei-tool verify 2>&1)
	NVV=$(echo "$V" | sed -n 's/^NV 550: *\([0-9]*\).*/\1/p')
	QMI=$(echo "$V" | sed -n 's/^QMI: *\([0-9]*\).*/\1/p')
	MMV=$(timeout 8 mmcli -m any 2>/dev/null | sed -n 's/.*imei: *\([0-9]*\).*/\1/p' | head -1)
	if [ -n "$NVV" ] && [ -n "$QMI" ] && [ -n "$MMV" ]; then
		break
	fi
done

# 恢复的目标 IMEI = 备份时的 imei（manifest 记录）；三处一致即成功。
BKIMEI=$(awk -F= '$1=="imei"{print $2}' "$TMPD/manifest.txt")
if [ -z "$NVV" ] || [ -z "$QMI" ] || [ -z "$MMV" ]; then
	set_step "error: 恢复后读取 IMEI 失败（NV550=$NVV QMI=$QMI mmcli=$MMV）"
	exit 1
fi
if [ "$NVV" = "$QMI" ] && [ "$QMI" = "$MMV" ]; then
	set_step "done: ✅ NV 已恢复；验证: NV550=$NVV QMI=$QMI mmcli=$MMV（三处一致）"
	exit 0
fi
set_step "error: 恢复后三处 IMEI 不一致（NV550=$NVV QMI=$QMI mmcli=$MMV）"
exit 1