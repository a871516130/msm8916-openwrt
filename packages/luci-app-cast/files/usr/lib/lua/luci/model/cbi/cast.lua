m = Map("cast", translate("投屏接收 (castd)"))

s = m:section(TypedSection, "cast", "")
s.anonymous = true

s:tab("basic", translate("基本设置"))

enabled = s:taboption("basic", Flag, "enabled", translate("启用"))
enabled.default = "1"
enabled.rmempty = false

friendly = s:taboption("basic", Value, "friendly_name", translate("投屏名称"))
friendly.placeholder = translate("留空使用主机名")
friendly.rmempty = true

port = s:taboption("basic", Value, "http_port", translate("HTTP/DLNA 端口"))
port.datatype = "port"
port.default = "49152"
port.rmempty = false
port.description = translate("局域网内手机通过该端口访问设备描述和播放流")

dir = s:taboption("basic", Value, "download_dir", translate("下载目录"))
dir.default = "/mnt/sda1/cast"
dir.placeholder = "/mnt/sda1/cast"
dir.rmempty = false
dir.description = translate("建议放在 U 盘/SD 卡；不要用 /tmp")

s:tab("advanced", translate("高级"))

maxc = s:taboption("advanced", Value, "max_concurrent", translate("最大并发任务"))
maxc.datatype = "range(1,16)"
maxc.default = "2"
maxc.rmempty = false

ua = s:taboption("advanced", Value, "user_agent", translate("User-Agent"))
ua.default = "Mozilla/5.0 (Linux; Android 12) AppleWebKit/537.36 (KHTML, like Gecko) Chrome/120.0 Mobile Safari/537.36"
ua.rmempty = false

ref = s:taboption("advanced", Value, "referer", translate("Referer"))
ref.placeholder = translate("可选，部分源站需要")
ref.rmempty = true

bw = s:taboption("advanced", Value, "max_bandwidth", translate("最大码率 (bps)"))
bw.datatype = "uinteger"
bw.default = "4000000"
bw.rmempty = false
bw.description = translate("master playlist 选路上限，0 表示不限制")

prefetch = s:taboption("advanced", Value, "prefetch", translate("预取分片数"))
prefetch.datatype = "range(0,32)"
prefetch.default = "3"
prefetch.rmempty = false
prefetch.description = translate("（预留项，当前版本暂未生效）")

lw = s:taboption("advanced", Value, "live_window", translate("直播窗口分片数"))
lw.datatype = "range(2,60)"
lw.default = "6"
lw.rmempty = false
lw.description = translate("（预留项，当前版本暂未生效）")

pub = s:taboption("advanced", Flag, "allow_public", translate("允许非内网访问"))
pub.default = "0"
pub.description = translate("默认只允许 RFC1918/回环地址访问 API 与 DLNA")

pp = s:taboption("advanced", Flag, "private_protocol", translate("启用私有协议 (CPP1)"))
pp.default = "1"
pp.description = translate("TCP/UDP JSON 控制协议，供配套客户端/脚本使用")

pport = s:taboption("advanced", Value, "private_port", translate("私有协议端口"))
pport.datatype = "port"
pport.default = "49153"
pport:depends("private_protocol", "1")
pport.description = translate("TCP 控制 + UDP 发现，默认 49153")

ls = s:taboption("advanced", Flag, "log_syslog", translate("日志同时写入 syslog"))
ls.default = "0"
ls.description = translate("stderr 始终带时间戳输出；procd 运行时 stderr 已自动进入 syslog（logread 可查），此项仅在前台手动运行 castd 时需要")

function m.on_after_save()
	luci.sys.call("/etc/init.d/cast restart >/dev/null 2>&1")
end

return m
