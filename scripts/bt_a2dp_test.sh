#!/bin/sh
#
# bt_a2dp_test.sh - 在设备上验证 A2DP source（本机 -> 蓝牙耳机）软件链路
#
# 用法（设备上）:
#   sh /path/to/bt_a2dp_test.sh            # 自动探测 bluealsa 设备并播 3 秒 880Hz 方波
#   sh bt_a2dp_test.sh <耳机MAC>            # 先 connect 该 MAC 再播
#
# 前提: 已刷入含 bluez-alsa 的镜像, /etc/init.d/bluealsa 已 start
#   若手动装包: apk add --allow-untrusted /tmp/bluez-alsa-*.apk
#
# 判定: 耳机能听到 3 秒 ~880Hz 方波 = A2DP 链路通
#   听不到 = 问题在 WCNSS 固件 A2DP 传输层, 或 bluealsa 未注册成 media transport handler

set -u

# --- 1. 依赖检查 ---
echo "=== [1/5] 依赖检查 ==="
for t in aplay bluealsa bluetoothctl; do
    if command -v "$t" >/dev/null 2>&1; then
        echo "  [OK] $t -> $(command -v "$t")"
    else
        echo "  [缺] $t"
    fi
done
command -v bluealsa >/dev/null 2>&1 || {
    echo "  !! 缺 bluealsa: 需先刷含 bluez-alsa 的镜像, 或 apk add /tmp/bluez-alsa-*.apk"
    exit 1
}

# --- 2. 启动 bluealsa ---
echo "=== [2/5] 启动 bluealsa ==="
if /etc/init.d/bluealsa enabled 2>/dev/null; then
    echo "  已 enabled, 仅 start"
else
    /etc/init.d/bluealsa enable 2>/dev/null || true
fi
/etc/init.d/bluealsa restart >/dev/null 2>&1 || /etc/init.d/bluealsa start >/dev/null 2>&1
sleep 2
if ps | grep -v grep | grep -q bluealsa; then
    echo "  [OK] bluealsa 运行中"
    ps | grep -v grep | grep bluealsa | head -2
else
    echo "  [失败] bluealsa 未运行, 检查 /etc/init.d/bluealsa status"
    exit 1
fi

# --- 3. 蓝牙电源 + (可选) 连耳机 ---
echo "=== [3/5] 蓝牙电源 ==="
bluetoothctl power on 2>/dev/null
bluetoothctl info | sed 's/\x1b\[[0-9;]*m//g' | grep -iE "Address|Powered" | head -4

if [ "$#" -ge 1 ] && [ -n "${1:-}" ]; then
    echo "=== 连接耳机 $1 ==="
    bluetoothctl connect "$1"
    sleep 1
fi

# --- 4. 确定 bluealsa 的虚拟 ALSA 设备 ---
# bluez-alsa 4.3 的 ALSA 插件注册的 PCM 设备名固定为 "bluealsa"
#   见 src/asound/20-bluealsa.conf: pcm.bluealsa { type plug; ... }
#   默认 profile = a2dp (defaults.bluealsa.profile "a2dp")
#   默认 device = 最近连接的蓝牙设备 (defaults.bluealsa.device "00:00:00:00:00:00")
# 可指定设备: bluealsa:DEV=XX:XX:XX:XX:XX:XX
echo "=== [4/5] 确定 bluealsa ALSA 设备 ==="
DEVS=$(aplay -L 2>/dev/null | grep -i bluealsa || true)
echo "  aplay -L 中的 bluealsa 条目:"
echo "$DEVS" | sed 's/^/    /'
if [ -z "$DEVS" ]; then
    echo "  [失败] aplay -L 里没有 bluealsa 设备"
    echo "         => bluealsa 未成功向 ALSA 注册虚拟 PCM"
    echo "         排查: dmesg | tail / dbus-send 看 org.bluealsa 是否注册"
    exit 1
fi

# 优先用指定 MAC; 否则用默认设备名 bluealsa (自动选最近连接的设备)
if [ "$#" -ge 1 ] && [ -n "${1:-}" ]; then
    ADEV="bluealsa:DEV=$1"
    echo "  指定设备: $ADEV"
else
    ADEV="bluealsa"
fi
echo "  使用输出设备: $ADEV"

# --- 5. 造 880Hz 方波 PCM 并播放 ---
echo "=== [5/5] 生成 3 秒 880Hz 方波 (48kHz/16bit/立体声) 并播放 ==="
TONE=/tmp/bt_a2dp_tone.raw
# 48000/880 = 54.5 采样/周期; 每 27 采样翻转一次 => ~889Hz 方波
# 16bit 小端: 先低字节后高字节, 两字节各自落在 0..255 供 awk %c 输出
# 立体声: 左右声道同相, 每采样 4 字节
# 必须 LC_ALL=C, 否则 UTF-8 locale 下 awk %c 会把高位字节当码点扩成 2 字节
# 速率/声道必须匹配 bluealsa 协商的 transport (48000/2ch), 该构建不做 SRC
LC_ALL=C awk 'BEGIN{
    n=48000*3
    amp=15000
    for(i=0;i<n;i++){
        v = (int(i/27)%2) ? amp : -amp
        b0 = v % 256
        if (b0 < 0) b0 = b0 + 256       # 低字节归一到 0..255
        # 高字节必须用 b0 反推: int(v/256) 对负数向零截断会差 1
        b1 = int((v - b0) / 256)
        if (b1 < 0) b1 = b1 + 256       # 高字节归一到 0..255
        printf "%c%c%c%c", b0, b1, b0, b1   # 左右声道同相
    }
}' > "$TONE"
SIZE=$(wc -c < "$TONE" 2>/dev/null || echo 0)
EXPECT=$((48000 * 3 * 4))   # 16bit 立体声 = 4 字节/采样
echo "  生成 ${SIZE} 字节 (期望 ${EXPECT})"
if [ "$SIZE" -ne "$EXPECT" ]; then
    echo "  [失败] PCM 字节数不符, awk 字节生成异常 (got ${SIZE} / want ${EXPECT})"
    echo "         改用: 在电脑上造 WAV 再 scp 上来,"
    echo "         ffmpeg -f lavfi -i \"sine=frequency=880:duration=3\" -ac 2 -ar 48000 /tmp/beep.wav"
    exit 1
fi

echo
echo "  >>> 现在播放 3 秒到蓝色耳机, 请戴好耳机 <<<"
# 48kHz/16bit/立体声, 必须匹配 transport 协商的格式 (该 bluealsa 构建不做 SRC)
# 注意: 老版 alsa-utils (1.2.x) 不支持 "S16_LE:48000:2" 扩展格式串, 用 -r/-f/-c
aplay -D "$ADEV" -t raw -r 48000 -f s16_le -c 2 "$TONE"
RC=$?
echo "  aplay 退出码: $RC"

if [ "$RC" -eq 0 ]; then
    echo
    echo "  ===== 结果: 耳机应已听到 3 秒 ~880Hz 方波 ====="
    echo "  听到   => A2DP source 软件链路 + SBC 编码 + WCNSS 传输 全部 OK"
    echo "  听不到 => WCNSS 固件 A2DP 传输未通, 或 bluealsa 未挂为 media handler"
    echo "           (检查: bluetoothctl show 的 UUID 列表是否出现 A2DP source 110a)"
else
    echo "  [失败] aplay 退出码 $RC"
    echo "         常见: 设备名错 / bluealsa 未注册 / 耳机未连接"
fi