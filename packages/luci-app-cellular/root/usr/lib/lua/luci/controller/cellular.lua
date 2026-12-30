module("luci.controller.cellular", package.seeall)

require "luci.dispatcher"
require "luci.http"
require "luci.template"
require "luci.sys"
require "luci.util"
require "luci.model.uci"

local i18n = require "luci.i18n"

function index()
	-- 独立节点路径（不与 luci-proto-modemmanager 的菜单/控制器冲突）
	-- 标题由 _() 提供，经 po/zh_Hans 译为"蜂窝网络"
	entry({"admin", "status", "cellular"}, call("action_status"),
	      _("Cellular Network (Advanced)"), 10)
	-- IMEI 写入进度端点：页面 JS 轮询 /tmp/imei-progress（imei-write-flow
	-- 每步写一条），显示"修改 IMEI"的逐步完成提示，避免竞态假死。
	entry({"admin", "status", "cellular_imei_progress"},
	      call("action_imei_progress"), nil, 11)
	-- IMEI 备份下载端点：直接返回备份文件（Content-Disposition 另存）。
	-- act=regen 时重新生成备份再下载。
	entry({"admin", "status", "cellular_imei_backup"},
	      call("action_imei_backup"), nil, 11)
	-- QCN 刷入进度端点：页面 JS 轮询 /tmp/qcn-progress（qcn-flash 每步写
	-- 一条），显示"校验→解析→备份→写NV→写EFS→等同步→复位验证"的逐步状态。
	entry({"admin", "status", "cellular_qcn_progress"},
	      call("action_qcn_progress"), nil, 11)
	-- 借鉴 RieGan/luci-app-cellular：配置自动回滚状态 + 负载下测速进度
	entry({"admin", "status", "cellular_rollback_status"},
	      call("action_rollback_status"), nil, 11)
	entry({"admin", "status", "cellular_speedtest_progress"},
	      call("action_speedtest_progress"), nil, 11)
end

function action_rollback_status()
	luci.http.prepare_content("text/plain; charset=utf-8")
	local d = luci.sys.exec("/usr/sbin/cellular-rollback status 2>/dev/null") or "idle"
	local s = d:gsub("%s+$", "")
	luci.http.write(s)
end

function action_speedtest_progress()
	luci.http.prepare_content("text/plain; charset=utf-8")
	local f = io.open("/tmp/cellular-speedtest-progress", "r")
	if not f then
		luci.http.write("idle")
		return
	end
	local d = f:read("*a")
	f:close()
	local s = d and d:gsub("%s+$", "") or "idle"
	luci.http.write(s)
end

-- 读取 QCN 刷入流程进度（qcn-flash 写入 /tmp/qcn-progress）。
-- 纯文本返回，供页面 XHR 轮询；无进度时返回 "idle"。
function action_qcn_progress()
	luci.http.prepare_content("text/plain; charset=utf-8")
	local f = io.open("/tmp/qcn-progress", "r")
	if not f then
		luci.http.write("idle")
		return
	end
	local d = f:read("*a")
	f:close()
	local s = d and d:gsub("%s+$", "") or "idle"
	luci.http.write(s)
end

-- 读取 IMEI 写入流程进度（imei-write-flow 写入 /tmp/imei-progress）。
-- 纯文本返回，供页面 XHR 轮询；无进度时返回 "idle"。
function action_imei_progress()
	luci.http.prepare_content("text/plain; charset=utf-8")
	local f = io.open("/tmp/imei-progress", "r")
	if not f then
		luci.http.write("idle")
		return
	end
	local d = f:read("*a")
	f:close()
	local s = d and d:gsub("%s+$", "") or "idle"
	luci.http.write(s)
end

-- modem 设备名：与 luci-proto-modemmanager(modemstatus.lua)、
-- msm89xx modemmanager.sh.hotfix、qcom-carrier-autocfg 保持一致，
-- 都是 "qcom-soc"。不能写 "any"：MM 可能枚举出多个 modem 对象
-- （如 /Modem/7 与 /Modem/13），"any" 会选中第一个任意对象，
-- 导致读到无 IMEI 的"幽灵" modem（IMEI 恒 "--"）、与数据连接/
-- modemmanager 页读到不同 modem。用 qcom-soc 固定读同一个真 modem。
local DEVICE = "qcom-soc"
local SIM_TOOL = "/usr/sbin/sim-select"
local IMEI_TOOL = "/usr/sbin/imei-tool"
local FORCE_CARRIER = "/etc/qcom-carrier-autocfg/force-carrier"

local function tr(s)
	if not s or s == "" or s == "--" or s == "-" then return s end
	return i18n.translate(s)
end

local function run(cmd)
	local f = io.popen(cmd, "r")
	if not f then return nil end
	local d = f:read("*a")
	f:close()
	return d
end

-- 借鉴 RieGan/luci-app-cellular 的 rollback.uc：改 APN/模式/运营商/频段前
-- 先存快照，改完后台等 90 秒确认注册并拿到 IPv4，未恢复则自动回退。
local function guard_begin(tag)
	luci.sys.exec("/usr/sbin/cellular-rollback snapshot " .. tag .. " >/dev/null 2>&1")
end

local function guard_watch(tag)
	luci.sys.exec("nohup /usr/sbin/cellular-rollback watch " .. tag
		.. " >/dev/null 2>&1 &")
end

-- keyval 行: "modem.3gpp.imei            : 8684..."
local function kvparse(out)
	local t = {}
	if not out then return t end
	for line in out:gmatch("[^\n]+") do
		local k, v = line:match("^(%S+)%s*:%s*(.*)$")
		if k then t[k] = v end
	end
	return t
end

-- Luhn 校验位检查：IMEI 第 15 位是校验位。从最右（校验位不翻倍）起，
-- 从右数第 2/4/6...位翻倍（>=10 减 9），全部求和 mod 10 == 0。
-- 所有真实 IMEI 都满足 Luhn；非法即拦截，避免把错误 IMEI 写进 NV。
local function luhn_ok(s)
	local sum, n = 0, #s
	for i = n, 1, -1 do
		local d = tonumber(s:sub(i, i))
		if (n - i) % 2 == 1 then
			d = d * 2
			if d >= 10 then d = d - 9 end
		end
		sum = sum + d
	end
	return sum % 10 == 0
end

-- IMEI 备份 / 还原：直接打包/恢复 NV 分区文件。
-- 备份 = 打包三个 NV 分区（fsg/modemst1/modemst2，各 1.5MB，NV 550 所在）成
-- tar.gz，内含 manifest.txt（每个文件 sha256+字节数 + 备份时 IMEI + 时间）。
-- 下载走 cellular_imei_backup 端点（GET，直接另存）；恢复用 multipart 字段
-- backup 上传，交给 /usr/sbin/imei-nv-restore.sh 后台写回并做三处验证。
-- 归档存 /root/imei-backups/（掉电不丢），只留最近 5 份。
local NV_BACKUP_DIR = "/root/imei-backups"
local NV_BACKUP_KEEP = 5
local NV_PARTS = { "fsg", "modemst1", "modemst2" }
local NV_SIZE = 1572864

-- 生成 NV 备份归档。返回 { ok=bool, path=, err= }。
local function make_nv_backup()
	luci.sys.exec("mkdir -p " .. NV_BACKUP_DIR)
	local ts = os.date("!%Y%m%d-%H%M%S")
	local stage = string.format("/tmp/nvbak.%s", ts)
	luci.sys.exec("rm -rf " .. stage .. "; mkdir -p " .. stage)
	-- 读当前 IMEI（写入 manifest 便于恢复后核对）；失败不阻断备份
	local v = run(IMEI_TOOL .. " verify 2>&1") or ""
	local nvv = v:match("NV[%s ]*%d+:%s*(%d+)")
	local imei = nvv or ""
	-- 逐个 dump 分区；任一失败即整体失败（NV 备份必须完整）
	for _, p in ipairs(NV_PARTS) do
		local dev = string.format("/dev/disk/by-partlabel/%s", p)
		local out = string.format("%s/%s.img", stage, p)
		local rc = luci.sys.exec(string.format(
			"dd if=%s of=%s bs=512 count=%d 2>/dev/null && echo OK",
			dev, out, NV_SIZE / 512))
		if not rc:find("OK", 1, true) then
			luci.sys.exec("rm -rf " .. stage)
			return { ok = false, err = "导出 " .. p .. " 分区失败" }
		end
	end
	-- manifest：每文件 sha256+字节数 + imei + 时间
	local mf = io.open(stage .. "/manifest.txt", "w")
	if not mf then
		luci.sys.exec("rm -rf " .. stage)
		return { ok = false, err = "无法创建 manifest.txt" }
	end
	mf:write("# MF32LT-NV-BACKUP v1\n")
	for _, p in ipairs(NV_PARTS) do
		local h = (luci.sys.exec(string.format(
			"sha256sum %s/%s.img 2>/dev/null", stage, p)) or ""):match("^([0-9a-f]+)")
		mf:write(string.format("%s.img  %s  %d\n", p, h or "?", NV_SIZE))
	end
	mf:write("imei=" .. imei .. "\n")
	mf:write("created_utc=" .. os.date("!%Y-%m-%dT%H:%M:%SZ") .. "\n")
	mf:close()
	-- 打包 + 保留最近 KEEP 份
	local path = string.format("%s/nv-backup-%s.tar.gz", NV_BACKUP_DIR, ts)
	local rc = luci.sys.exec(string.format(
		"tar czf %s -C %s fsg.img modemst1.img modemst2.img manifest.txt 2>/dev/null && echo OK",
		path, stage))
	luci.sys.exec("rm -rf " .. stage)
	if not rc:find("OK", 1, true) then
		return { ok = false, err = "NV 备份打包失败" }
	end
	luci.sys.exec("ls -1t " .. NV_BACKUP_DIR .. "/nv-backup-*.tar.gz 2>/dev/null"
		.. " | tail -n +" .. (NV_BACKUP_KEEP + 1) .. " | xargs -r rm -f")
	return { ok = true, path = path }
end

-- 流式输出归档给浏览器（分块写，避免一次性加载整个归档）。
local function stream_nv_backup(path)
	local f = io.open(path, "rb")
	if not f then
		luci.http.prepare_content("text/plain; charset=utf-8")
		luci.http.write("备份文件不可读: " .. path)
		return
	end
	luci.http.header("Content-Disposition",
		"attachment; filename=\"" .. (path:match("([^/]+)$") or "nv-backup.tar.gz") .. "\"")
	luci.http.prepare_content("application/gzip")
	local chunk = f:read(65536)
	while chunk do
		luci.http.write(chunk)
		chunk = f:read(65536)
	end
	f:close()
end

-- 下载 NV 备份归档（GET）。act=regen 强制重新生成；否则优先下最新一份，
-- 无则生成。页面上的单个"备份"按钮指向 ?act=regen，点一次即新鲜备份并下载。
function action_imei_backup()
	if (luci.http.formvalue("act") or "") ~= "regen" then
		local latest = (luci.sys.exec(
			"ls -1t " .. NV_BACKUP_DIR .. "/nv-backup-*.tar.gz 2>/dev/null | head -1") or ""):gsub("%s+$", "")
		if latest ~= "" then
			stream_nv_backup(latest)
			return
		end
	end
	local b = make_nv_backup()
	if not b.ok then
		luci.http.prepare_content("text/plain; charset=utf-8")
		luci.http.write("备份失败: " .. (b.err or "未知错误"))
		return
	end
	stream_nv_backup(b.path)
end

-- qmicli 必须带 -p（QMI proxy）：直接 open /dev/wwan0qmi0 会从 ModemManager
-- 手里抢走端口，导致 modem 立即重枚举（实测：无 -p 跑 3 条 → Modem/N → N+1）。
-- 即便走 proxy，偶发 endpoint hangup 仍需重试兜底。
-- QMI_FAILED: 一旦某次探测失败（端口阻塞/争用），后续探测直接跳过
-- （用缓存/-- 兜底），避免页面因多个 qmicli 调用串行超时而假死。

-- 改 IMEI（NV 550）后的 re-attach 由 /usr/sbin/imei-write-flow 分步完成
-- （写 -> 持久化 -> 重启 MM + 复位 modem -> 复位后读回自愈 -> 注册 -> 验证），
-- 每步写 /tmp/imei-progress 供页面轮询。这里不再内联 re-attach，避免页面阻塞。

local qmi_failed = false
local function qmicli_retry(cmd, tries)
	if qmi_failed then return nil end
	tries = tries or 2
	for _ = 1, tries do
		local out = run(cmd)
		if out and out:find("Successfully") then
			return out
		end
	end
	qmi_failed = true
	return nil
end

-- 只保留本页仍展示的字段；其余（IMEI/设备标识/制造商/状态/电源/
-- 注册状态/信号质量/接入技术/APN/UE模式/MiCo/DRX/网络拒绝/运营商配置/
-- 本机号码/DBUS 路径）已由 luci-proto-modemmanager 的 "Cellular Modem" 页
-- 展示，本页不再收集（避免两个页面重复、减少 MM 解析开销）。
local FIELDS = {
	{ "modem.generic.current-bands",                  "current_bands" },
	{ "modem.generic.supported-bands",                "supported_bands" },
	-- 飞行模式状态：本页用 modem.generic.state（disabled=飞行模式开启）。
	-- modemmanager 页也展示 state，但这里单独读以驱动本页开关/状态显示。
	{ "modem.generic.state",                          "modem_state" },
}

	local function collect_sim()
	local d = {}
	local cur = run(SIM_TOOL .. " 2>/dev/null")
	d.select = (cur and cur:gsub("%s+$", "")) or "sim"

	-- ICCID / IMSI：用 mmcli 读主 SIM，放在最前（UIM qmicli 之前），
	-- 并带重试：QMI 命令的 endpoint hangup 会让 modem 短暂重枚举、丢失 SIM 路径，
	-- 主 SIM 路径索引也随重枚举变化，故每次重新获取。
	local function get_sim_ident()
		-- 切卡后 MM 会重建 SIM 对象（SIM/0→SIM/1），读 ICCID/IMSI 需要几秒，
		-- 这里等够 30 s，避免刚切完卡就判定“无 SIM”。
		for _ = 1, 30 do
			local mpath = run("timeout 6 mmcli -m " .. DEVICE .. " 2>/dev/null")
			local simidx = mpath and mpath:match("SIM%/(%d+)")
			if simidx then
				local so = run("timeout 6 mmcli -m " .. DEVICE .. " --sim " .. simidx .. " -K 2>/dev/null")
				if so then
					local id = so:match("sim%.properties%.iccid%s*:%s*(%S+)")
					local imsi = so:match("sim%.properties%.imsi%s*:%s*(%S+)")
					if id or imsi then return id, imsi end
				end
			end
			run("sleep 1 2>/dev/null")
		end
		return nil, nil
	end
	local iccid, imsi = get_sim_ident()
	if iccid then d.iccid = iccid end
	if imsi then d.imsi = imsi end
	-- 有 SIM 对象但还没读出 ICCID/IMSI = 正在识别（切卡后常见），
	-- 页面上要和“真的没插卡”区分开。
	if not iccid and not imsi then
		local m = run("timeout 6 mmcli -m " .. DEVICE .. " 2>/dev/null")
		if m and m:match("SIM%/%d+") then d.sim_waiting = true end
	end

	-- 卡槽信息：逐行解析，跟踪当前 Slot，读取 Card state / UPIN state
	local slots = {}
	local cs = qmicli_retry(
		"timeout 2 qmicli -p -d /dev/wwan0qmi0 --uim-get-card-status 2>/dev/null")
	if cs then
		local cur_slot
		for line in cs:gmatch("[^\n]+") do
			local sn = line:match("Slot %[([0-9]+)%]:")
			if sn then
				cur_slot = sn
				slots[#slots + 1] = { num = sn }
			elseif cur_slot then
				local st = line:match("Card state: '([^']*)'")
				if st then
					for _, s in ipairs(slots) do
						if s.num == cur_slot then s.state = st end
					end
				end
				local up = line:match("UPIN state: '([^']*)'")
				if up then
					for _, s in ipairs(slots) do
						if s.num == cur_slot then s.upin = up end
					end
				end
			end
		end
	end
	d.slots = slots

	return d
end

local function collect_signal(has_sim)
	local d = {}

	-- 服务/邻区信令：--nas-get-cell-location-info
	-- 无 SIM 无法注册/驻留，基站/信令读取没意义（qmicli CID 争用，白费）
	local cl
	if has_sim then
		cl = qmicli_retry(
			"timeout 2 qmicli -p -d /dev/wwan0qmi0 --nas-get-cell-location-info 2>/dev/null")
	end
	if cl then
		d.plmn = cl:match("PLMN:%s+'([^']*)'")
		d.tac = cl:match("Tracking Area Code:%s+'([^']*)'")
		d.gci = cl:match("Global Cell ID:%s+'([^']*)'")
		local earfcn = cl:match("EUTRA Absolute RF Channel Number:%s+'([^']*)'")
		if earfcn then d.earfcn = earfcn end
		d.earfcn_band = cl:match("E%-UTRA band ([0-9]+)")
		d.serving_cell = cl:match("Serving Cell ID:%s+'([^']*)'")

		-- 邻区/服务小区信号
		local cells = {}
		local cur
		for line in cl:gmatch("[^\n]+") do
			local cn = line:match("Cell %[([0-9]+)%]:")
			if cn then
				cur = { idx = cn }
				cells[#cells + 1] = cur
			elseif cur then
				local v
				v = line:match("Physical Cell ID:%s+'([^']*)'")
				if v then cur.pci = v end
				v = line:match("RSRP:%s+'([^']*)'")
				if v then cur.rsrp = v end
				v = line:match("RSRQ:%s+'([^']*)'")
				if v then cur.rsrq = v end
				v = line:match("RSSI:%s+'([^']*)'")
				if v then cur.rssi = v end
				v = line:match("EARSFCN:%s+'([^']*)'")
				if v then cur.earfcn = v end
				v = line:match("EARFCN:%s+'([^']*)'")
				if v then cur.earfcn = v end
				-- 退出当前 Cell 块：遇到下一个顶层字段。
				-- qmicli 顶层字段缩进 1 个 tab（\tPLMN:、\tServing Cell ID:），
				-- 小区子字段缩进 2 个 tab（\t\tPhysical Cell ID:、\t\tRSRP:）。
				-- 用恰好 1 个空白字符区分二者，否则 \t\tPhysical Cell ID: 会被
				-- 误判为顶层字段，导致该邻区只解析出 PCI、RSRP/RSRQ/RSSI 全部丢失。
				if line:match("^%s[A-Z][A-Za-z ]+:%s") and not line:match("Cell %[") then
					cur = nil
				end
			end
		end
		d.cells = cells
	end

	-- 信号强度：--nas-get-signal-info
	local si
	if has_sim then
		si = qmicli_retry(
			"timeout 2 qmicli -p -d /dev/wwan0qmi0 --nas-get-signal-info 2>/dev/null")
	end
	if si then
		d.sig_rssi = si:match("RSSI:%s+'([^']*)'")
		d.sig_rsrq = si:match("RSRQ:%s+'([^']*)'")
		d.sig_rsrp = si:match("RSRP:%s+'([^']*)'")
		d.sig_snr = si:match("SNR:%s+'([^']*)'")
	end

	-- 支持频段：优先 MM（已在 FIELDS 的 supported_bands），QMI 作 fallback
	-- 无 SIM 也跳过（0 次 qmicli；supported bands 仍由 MM 的
	-- modem.generic.supported-bands 提供，qmi_bands 只是 fallback）
	local bc
	if has_sim then
		bc = qmicli_retry(
			"timeout 2 qmicli -p -d /dev/wwan0qmi0 --dms-get-band-capabilities 2>/dev/null")
	end
	if bc then
		local bands = {}
		for b in bc:gmatch("Band class:%s+'([^']*)'") do
			bands[#bands + 1] = b
		end
		if #bands > 0 then d.qmi_bands = table.concat(bands, ", ") end
	end

	-- 连接速率。这颗 modem 的 wds-get-channel-rates 只回 n/a 的实时值
	-- （Current TX/RX rate: n/a，只有 Max * rate），所以拿不到就退回
	-- “接口字节计数差分”，即真正测到的吞吐。单位 kbps，页面换算 Mbps。
	local RATE_CACHE = "/tmp/cell_rates.lua"

	local function read_num(path)
		local f = io.open(path, "r")
		if not f then return nil end
		local v = tonumber(((f:read("*l") or ""):gsub("%s", "")))
		f:close()
		return v
	end

	-- 差分的窗口：两次采样间隔超过 10 分钟就丢弃旧值（避免算出离谱的平均）
	local function iface_rates(dev)
		local rx = read_num("/sys/class/net/" .. dev .. "/statistics/rx_bytes")
		local tx = read_num("/sys/class/net/" .. dev .. "/statistics/tx_bytes")
		if not rx or not tx then return nil end
		local now = os.time()
		local prev
		local f = io.open(RATE_CACHE, "r")
		if f then
			local s = f:read("*a") or ""
			f:close()
			local prx, ptx, pts = s:match("rx=(%d+)%s+tx=(%d+)%s+ts=(%d+)")
			if prx then prev = { rx = tonumber(prx), tx = tonumber(ptx), ts = tonumber(pts) } end
		end
		local out
		if prev and prev.ts and now > prev.ts and now - prev.ts <= 600
			and rx >= prev.rx and tx >= prev.tx then
			local dt = now - prev.ts
			-- bytes/s -> kbps：*8/1000
			out = {
				dl = tostring(math.floor((rx - prev.rx) * 8 / dt / 1000 + 0.5)),
				ul = tostring(math.floor((tx - prev.tx) * 8 / dt / 1000 + 0.5)),
			}
		end
		f = io.open(RATE_CACHE, "w")
		if f then
			f:write(("rx=%d tx=%d ts=%d\n"):format(rx, tx, now))
			f:close()
		end
		return out
	end

	if has_sim then
		-- 数据口是 wwan0；没有时退回第一个 up 的 wwan*
		local dev = "wwan0"
		if not read_num("/sys/class/net/wwan0/statistics/rx_bytes") then
			local names = run("ls /sys/class/net 2>/dev/null") or ""
			for n in names:gmatch("[^\n]+") do
				if n:match("^wwan%d+$") then dev = n break end
			end
		end
		local r = iface_rates(dev)
		if r then
			d.rate_dl, d.rate_ul = r.dl, r.ul
			d.rate_src = "iface"
		end
		-- QMI 有实时值时优先（本机一般是 n/a，留着兼容别的固件）
		local cr = qmicli_retry(
			"timeout 2 qmicli -p -d /dev/wwan0qmi0 --wds-get-channel-rates 2>/dev/null")
		if cr and not cr:match("error:") then
			-- 注意方向：TX = 上行(ul)，RX = 下行(dl)。数值可能带 bps 后缀，
			-- 统一换算成 kbps。
			local function kbps(v, unit)
				local n = tonumber(((v or ""):gsub(",", "")))
				if not n then return nil end
				if unit == "bps" then n = n / 1000 end
				return tostring(math.floor(n + 0.5))
			end
			local tx, txu = cr:match("[Cc]urrent TX rate:%s*([%d,]+)%s*(bps)")
			local rx, rxu = cr:match("[Cc]urrent RX rate:%s*([%d,]+)%s*(bps)")
			if tx then d.rate_ul = kbps(tx, txu) end
			if rx then d.rate_dl = kbps(rx, rxu) end
		end
	end

	return d
end

-- 简易序列化/缓存：MM 瞬时未返回时用上次成功状态，避免整页报错
local CACHE = "/tmp/cell_status.lua"

local function ser(v)
	local t = type(v)
	if t == "string" then
		return ("%q"):format(v)
	elseif t == "number" or t == "boolean" then
		return tostring(v)
	elseif t == "table" then
		local parts = {}
		for k, val in pairs(v) do
			if type(k) == "number" and k >= 1 and k == math.floor(k) then
				parts[#parts + 1] = "[" .. k .. "]=" .. ser(val)
			else
				parts[#parts + 1] = "[" .. ("%q"):format(tostring(k)) .. "]=" .. ser(val)
			end
		end
		return "{" .. table.concat(parts, ",") .. "}"
	end
	return "nil"
end

local function fmt_age(sec)
	sec = math.max(0, sec or 0)
	if sec < 60 then return sec .. " 秒前"
	elseif sec < 3600 then return math.floor(sec / 60) .. " 分钟前"
	elseif sec < 86400 then return math.floor(sec / 3600) .. " 小时前"
	else return math.floor(sec / 86400) .. " 天前" end
end

local function write_cache(d)
	d._ts = os.time()
	local f = io.open(CACHE, "w")
	if not f then return end
	f:write("return " .. ser(d))
	f:close()
end

local function read_cache()
	local f = io.open(CACHE, "r")
	if not f then return nil end
	local s = f:read("*a")
	f:close()
	if not s or s == "" then return nil end
	-- Lua 5.1 用 loadstring，5.2+ 用 load(string)
	local chunk
	if loadstring then
		chunk = loadstring(s)
	else
		chunk = load(s)
	end
	if not chunk then return nil end
	local ok, res = pcall(chunk)
	if ok and type(res) == "table" then return res end
	return nil
end

local function collect(has_sim)
	local d = {}
	-- 跟随 modem 重枚举：MM 瞬时无数据（索引变动/重枚举）时短重试，
	-- 期间 modem 重新出现则用新鲜数据（页面跟随 modem，不显示缓存警告）；
	-- 仍空才回退缓存 + 提示。
	local out = ""
	for _ = 1, 3 do
		out = run(string.format("timeout 4 mmcli --modem=%s -K 2>/dev/null", DEVICE)) or ""
		if out ~= "" then break end
		os.execute("sleep 2")
	end
	if not out or out == "" then
		-- MM 仍未返回（modem 长时间不可用）：用缓存 + 提示，不整页报错
		local cached = read_cache()
		if cached then
			local age = cached._ts and (os.time() - cached._ts) or nil
			cached.warning = "ModemManager 瞬时未返回数据，以下为上次缓存状态"
			if age ~= nil then
				cached.warning = cached.warning .. "（" .. fmt_age(age) .. "）"
			end
			return cached
		end
		d.error = "ModemManager 未返回数据（modem 不可用或 MM 未运行）"
		return d
	end

	local kv = kvparse(out)
	-- IMEI 单列存入 d（mmcli 权威源），供 action_status 使用；
	-- 不能跨函数引用本函数局部的 kv（作用域外为 nil）。
	d.imei_mm = kv["modem.3gpp.imei"]
	for _, p in ipairs(FIELDS) do
		d[p[2]] = kv[p[1]] or "--"
	end

	-- APN：cellular-data 优先读 mmcli 的 initial bearer APN，这里展示
	-- uci 里的覆盖值；为空表示按运营商自动选（cmnet / 3gnet / ctnet）。
	d.apn = tostring(luci.sys.exec("uci -q get network.modem.apn 2>/dev/null"))
		:gsub("%s+$", "")

	-- MM 的频段字段是数组形式（modem.generic.X-bands.value[N]），需聚合
	-- 注意：Lua 模式中 '-' 是量词，故用 '.-' 抓前缀后做字符串相等比较
	local function band_array(prefix)
		local vals = {}
		for k, v in pairs(kv) do
			local base, idx = k:match("^(.-)%.value%[([0-9]+)%]$")
			if base == prefix and idx then
				vals[#vals + 1] = { tonumber(idx), v }
			end
		end
		if #vals > 0 then
			table.sort(vals, function(a, b) return a[1] < b[1] end)
			local parts = {}
			for _, e in ipairs(vals) do parts[#parts + 1] = e[2] end
			return table.concat(parts, ", ")
		end
		return nil
	end
	local cb = band_array("modem.generic.current-bands")
	if cb then d.current_bands = cb end
	local sb = band_array("modem.generic.supported-bands")
	if sb then d.supported_bands = sb end

	-- 频段能力：NV 6828 是 modem 硬件允许的 LTE 频段掩码，和上面的
	-- "运行期允许集合" 是两回事。它决定 supported-bands 里能出现哪些
	-- eutran-*，所以单独显示。
	local bc = tostring(luci.sys.exec("cellular-bandcap get 2>/dev/null"))
	bc = bc:gsub("%s+$", "")
	if bc:match("^[0-9a-fA-F]+$") and #bc >= 16 then
		bc = bc:sub(1, 16):lower()
		d.bandcap = bc
		local function hex2dw(h)
			local v = 0
			for i = 1, 4 do
				v = v + (tonumber(h:sub(i * 2 - 1, i * 2), 16) or 0) * 2 ^ (8 * (i - 1))
			end
			return v
		end
		local list = {}
		local function from_mask(off, dw)
			for b = 0, 31 do
				if math.floor(dw / 2 ^ b) % 2 == 1 then
					list[#list + 1] = off + b + 1
				end
			end
		end
		from_mask(0, hex2dw(bc:sub(1, 8)))
		from_mask(32, hex2dw(bc:sub(9, 16)))
		table.sort(list)
		d.bandcap_bands = (#list > 0) and table.concat(list, ", ") or "无"
	end

	-- 服务注册/漫游：qmicli serving-system。
	-- modemmanager 页(上游)只显示 mmcli 的 Cell Location(CID/LAC/MCC/MNC/TAC)，
	-- 没有服务注册状态/漫游，故本页补上（不重复 PLMN，上游已有 MCC/MNC）。
	local q
	if has_sim then
		q = qmicli_retry(
			"timeout 2 qmicli -p -d /dev/wwan0qmi0 --nas-get-serving-system 2>/dev/null")
	end
	if q then
		local s = q:match("Registration state:%s+'([^']*)'")
		if s then d.serving_reg = s end
		s = q:match("Roaming status:%s+'([^']*)'")
		if s then d.roaming = s end
	end

	-- 频段/信道：需 SIM
	local b
	if has_sim then
		b = qmicli_retry(
			"timeout 2 qmicli -p -d /dev/wwan0qmi0 --nas-get-rf-band-info 2>/dev/null")
	end
	if b then
		local cls = b:match("Active Band Class:%s+'([^']*)'")
		if cls then d.band = cls end
		local ch = b:match("Active Channel:%s+'([^']*)'")
		if ch then d.channel = ch end
	end

	d.cell = collect_signal(has_sim)

	return d
end

function action_status()
	-- 先注册文件上传回调（multipart 惰性解析：act 等普通字段先读到，
	-- backup 文件字段后读到，故须在 formvalue("act") 前注册）。
	-- 跨版本兼容 + 大文件流式落盘：备份归档约 4.7MB，若把整包累积成一个
	-- Lua 字符串再落盘，ucode 版 LuCI 桥接层内存峰值高、易崩溃，页面会报
	-- "Bad Gateway / The process did not produce any response"。故在回调里
	-- 逐块 io.write 到临时文件，内存峰值只有一块。
	local RESTORE_TMP = "/tmp/luci-nv-restore.tar.gz"
	local QCN_TMP = "/tmp/luci-qcn-upload.qcn"
	-- 上传字段名 → 本地落盘路径（NV 备份归档 / QCN 文件共用同一套流式落盘）
	local UP_PATH = { backup = RESTORE_TMP, qcn = QCN_TMP }
	local upload_received = {}
	local ufh = {}
	if luci.http.setfilehandler then
		luci.http.setfilehandler(function(meta, chunk, eof)
			local name = meta and meta.name
			local path = name and UP_PATH[name]
			if not path then return end
			if type(chunk) == "string" and chunk ~= "" then
				if not ufh[path] then ufh[path] = io.open(path, "wb") end
				if ufh[path] then
					ufh[path]:write(chunk)
					upload_received[name] = true
				end
			end
			if eof and ufh[path] then
				ufh[path]:close()
				ufh[path] = nil
			end
		end)
	end
	-- 回退读取：某些 LuCI 版本不回调 setfilehandler，此时 formvalue 返回
	-- string，或文件对象表（.data/.value/.content，或 .file/.tmpfile 路径）。
	local function read_upload(field)
		local v = luci.http.formvalue(field)
		if type(v) == "string" then return v end
		if type(v) == "table" then
			local data = v.data or v.value or v.content
			if (not data or data == "") and v.file then
				local fh = io.open(v.file, "rb")
				if fh then data = fh:read("*a"); fh:close() end
			end
			if (not data or data == "") and v.tmpfile then
				local fh = io.open(v.tmpfile, "rb")
				if fh then data = fh:read("*a"); fh:close() end
			end
			return data
		end
		return nil
	end
	local act = luci.http.formvalue("act")
	local msg

	if act == "switch" then
		local sel = luci.http.formvalue("select")
		if sel and (sel == "sim" or sel == "esim1" or sel == "esim2") then
			local out = luci.sys.exec("%s %s 2>&1" % { SIM_TOOL, sel })
			-- 切卡只把 SIM 引脚切到目标卡槽，modem 还持有旧卡的会话：
			-- 复位一次让它重新读卡，否则 MM 在 SIM/0→SIM/1 重建期间会报无卡。
			luci.sys.exec("(timeout 20 mmcli -m " .. DEVICE .. " --reset >/dev/null 2>&1) &")
			msg = luci.util.urlencode("切卡: " .. (out:gsub("%s+$", ""))
				.. "（modem 正在重新识别，请等 10 秒后刷新）")
		else
			msg = luci.util.urlencode("切卡失败: 无效的卡槽")
		end
		luci.http.redirect(luci.dispatcher.build_url("admin", "status", "cellular") .. "?msg=" .. msg)
		return
	end

	if act == "imei" then
		local imei = luci.http.formvalue("imei")
		if imei and imei:match("^%d%d%d%d%d%d%d%d%d%d%d%d%d%d%d$") and luhn_ok(imei) then
			-- 启动分步写流程（imei-write-flow）：异步、每步成功标志、
			-- 上一步成功才下一步、超时即提示、modem 复位后读回自愈防丢写。
			-- 立即返回，页面 JS 轮询 cellular_imei_progress 显示每步进度。
			luci.sys.exec("/usr/sbin/imei-write-flow %s >/dev/null 2>&1 &" % imei)
			msg = luci.util.urlencode("IMEI 写入已启动(后台分步执行)，页面下方将逐步显示每步完成状态")
		else
			msg = luci.util.urlencode("写入IMEI失败: IMEI 必须为 15 位数字，且第 15 位校验位(Luhn)需合法")
		end
		luci.http.redirect(luci.dispatcher.build_url("admin", "status", "cellular") .. "?msg=" .. msg)
		return
	end

	-- 还原 NV 备份：页面 multipart 上传备份归档（字段名 backup）。
	-- 流式落盘优先：setfilehandler 已逐块写 RESTORE_TMP（内存峰值只有一块，
	-- 避免 ucode 版 LuCI 缓冲整包导致 Bad Gateway）。若该版本未回调
	-- setfilehandler，则回退到 formvalue("backup")（不同 LuCI 版本返回
	-- string，或文件对象表：.data/.value/.content 或 .file/.tmpfile 路径）。
	-- 落盘后先校验是 gzip 归档（magic 1f 8b），再交给 imei-nv-restore.sh
	-- 后台写回并做三处验证；进度由 cellular_imei_progress 端点显示。
	if act == "restore" then
		-- 校验临时文件的 gzip magic 并启动后台还原（流式/回退两路共用）
		local function launch_restore()
			local fh = io.open(RESTORE_TMP, "rb")
			local magic = fh and fh:read(2)
			if fh then fh:close() end
			if not magic or magic ~= "\31\139" then
				msg = luci.util.urlencode("还原失败: 上传的文件不是 NV 备份归档（gzip，请用本页\"备份\"下载的包）")
			else
				luci.sys.exec("/usr/sbin/imei-nv-restore.sh %s >/dev/null 2>&1 &" % RESTORE_TMP)
				msg = luci.util.urlencode("NV 备份还原已启动（后台分步执行；完成后显示 NV550/QMI/mmcli 三处验证结果）")
			end
		end
		if upload_received["backup"] then
			-- 流式落盘路径：setfilehandler 已把内容逐块写入临时文件。
			launch_restore()
		else
			-- 回退路径：setfilehandler 未被触发（某些 LuCI 版本）。
			local data = read_upload("backup")
			if not data or data == "" or type(data) ~= "string" then
				msg = luci.util.urlencode("还原失败: 未收到备份文件（请选择文件后上传）")
			else
				local f = io.open(RESTORE_TMP, "wb")
				if not f then
					msg = luci.util.urlencode("还原失败: 无法保存上传文件")
				else
					f:write(data)
					f:close()
					launch_restore()
				end
			end
		end
		luci.http.redirect(luci.dispatcher.build_url("admin", "status", "cellular") .. "?msg=" .. msg)
		return
	end

	-- QCN 刷入：页面 multipart 上传 .qcn（字段名 qcn）。流式落盘到 QCN_TMP
	-- 后校验 OLE2 签名，再交给 /usr/sbin/qcn-flash 后台分步执行：
	-- 校验→解析→备份当前NV→写NV→写EFS→等EFS同步落盘→复位验证，
	-- 每步成功才进入下一步；进度由 cellular_qcn_progress 端点显示。
	if act == "qcnflash" then
		local function launch_qcn()
			local fh = io.open(QCN_TMP, "rb")
			local magic = fh and fh:read(8)
			local size = fh and fh:seek("end")
			if fh then fh:close() end
			if not magic or magic ~= "\208\207\17\224\161\177\26\225" then
				msg = luci.util.urlencode("QCN 刷入失败: 上传的不是 QCN 文件（OLE2 签名不符）")
			elseif not size or size < 512 then
				msg = luci.util.urlencode("QCN 刷入失败: 文件过小")
			else
				local opts = ""
				if luci.http.formvalue("keep_bandpref") == "1" then
					opts = opts .. " --keep-bandpref"
				else
					opts = opts .. " --no-keep-bandpref"
				end
				if luci.http.formvalue("keep_imei") == "1" then
					opts = opts .. " --keep-imei"
				else
					opts = opts .. " --no-keep-imei"
				end
				local scope = luci.http.formvalue("efs_scope") or "all"
				if scope == "rfnv" then opts = opts .. " --rfnv"
				elseif scope == "none" then opts = opts .. " --no-efs"
				else opts = opts .. " --all-efs" end
				luci.sys.exec("/usr/sbin/qcn-flash %s %s >/dev/null 2>&1 &" % { QCN_TMP, opts })
				msg = luci.util.urlencode("QCN 刷入已启动（后台分步执行，页面下方逐步显示每步状态）")
			end
		end
		if upload_received["qcn"] then
			launch_qcn()
		else
			local data = read_upload("qcn")
			if not data or data == "" or type(data) ~= "string" then
				msg = luci.util.urlencode("QCN 刷入失败: 未收到 QCN 文件（请选择文件后上传）")
			else
				local f = io.open(QCN_TMP, "wb")
				if not f then
					msg = luci.util.urlencode("QCN 刷入失败: 无法保存上传文件")
				else
					f:write(data)
					f:close()
					launch_qcn()
				end
			end
		end
		luci.http.redirect(luci.dispatcher.build_url("admin", "status", "cellular") .. "?msg=" .. msg)
		return
	end

	-- APN：写 network.modem.apn，覆盖 cellular-data 的按运营商自动选择
	-- （移动 cmnet / 联通 3gnet / 电信 ctnet）。留空 = 恢复自动。
	if act == "apn" then
		local apn = (luci.http.formvalue("apn") or ""):gsub("%s+", "")
		if apn ~= "" and not apn:match("^[%w%._%-]+$") then
			msg = luci.util.urlencode("APN 非法: " .. apn)
		else
			guard_begin("apn")
			luci.sys.exec("uci -q set network.modem.apn='" .. apn .. "'")
			luci.sys.exec("uci -q commit network")
			luci.sys.exec("/etc/init.d/network reload >/dev/null 2>&1")
			luci.sys.exec("/etc/init.d/cellular-data restart >/dev/null 2>&1")
			guard_watch("apn")
			msg = luci.util.urlencode(apn ~= ""
				and ("APN 已设为 " .. apn)
				or "APN 已恢复自动选择")
		end
		luci.http.redirect(luci.dispatcher.build_url("admin", "status", "cellular")
			.. "?msg=" .. msg)
		return
	end

	if act == "setcarrier" then
		local c = luci.http.formvalue("carrier")
		c = c and c:gsub("%s+", "") or ""
		if c == "" then c = "auto" end
		if c == "auto" or c:match("^%d%d%d%d%d$") then
			guard_begin("carrier:" .. c)
			local f = io.open(FORCE_CARRIER, "w")
			if f then
				f:write(c .. "\n")
				f:close()
			end
			luci.sys.exec("/etc/init.d/qcom-carrier-autocfg restart >/dev/null 2>&1")
			guard_watch("carrier:" .. c)
			msg = luci.util.urlencode("运营商配置: " .. c .. "（重新provision中，90秒内未恢复将自动回退）")
		else
			msg = luci.util.urlencode("运营商配置失败: 无效的值")
		end
		luci.http.redirect(luci.dispatcher.build_url("admin", "status", "cellular") .. "?msg=" .. msg)
		return
	end

	-- 网络模式：写 qcom-carrier-autocfg 的 allowed_mode / preferred_mode，
	-- 重启 autocfg 让 modem 按新 RAT 策略重新 provision。
	-- allowed_mode: auto(载波表)|any|2g|3g|4g|复合"X|Y"(后者 preferred)。
	-- preferred 由 allowed_mode 推导：auto→4g 默认；复合取后者；单 RAT→无。
	if act == "mode" then
		local am = (luci.http.formvalue("allowed_mode") or ""):gsub("%s+", "")
		local ok = (am == "auto" or am == "any" or am == "2g" or am == "3g"
			or am == "4g" or am == "3g|4g" or am == "4g|3g")
		local pm = ""
		if ok then
			if am == "auto" then pm = "4g"
			elseif am == "3g|4g" then pm = "4g"
			elseif am == "4g|3g" then pm = "3g"
			end
			guard_begin("mode:" .. am)
			luci.sys.exec("uci -q set qcom-carrier-autocfg.main.allowed_mode='" .. am .. "'")
			luci.sys.exec("uci -q set qcom-carrier-autocfg.main.preferred_mode='" .. pm .. "'")
			luci.sys.exec("uci -q commit qcom-carrier-autocfg")
			luci.sys.exec("/etc/init.d/qcom-carrier-autocfg restart >/dev/null 2>&1")
			guard_watch("mode:" .. am)
			msg = luci.util.urlencode("网络模式: " .. am
				.. ((pm ~= "") and (" / 首选 " .. pm) or "") .. "（重新provision中，90秒内未恢复将自动回退）")
		else
			msg = luci.util.urlencode("网络模式失败: 无效的值")
		end
		luci.http.redirect(luci.dispatcher.build_url("admin", "status", "cellular") .. "?msg=" .. msg)
		return
	end

	-- 飞行模式：禁用/启用 modem（mmcli --disable / --enable）。
	-- modem.generic.state 变为 disabled=飞行模式开、enabled=关。
	-- 开启时同步暂停 modem-bearer-watchdog（/tmp/disable_modem_watchdog，
	-- watchdog 每轮检查该标记：存在则跳过全部恢复逻辑——接口 re-drive、
	-- ZOMBIE nudge、stall/keepalive——避免它把故意关闭的 modem 当故障而
	-- 空转/对抗飞行模式）；关闭时恢复。
	local WATCHDOG_PAUSE = "/tmp/disable_modem_watchdog"
	if act == "airplane" then
		local on = luci.http.formvalue("on")
		local out = ""
		local ok = false
		if on == "1" then
			out = tostring(luci.sys.exec("mmcli -m " .. DEVICE .. " --disable 2>&1"))
			ok = out:find("successfully", 1, true) ~= nil
			if ok then luci.sys.exec("touch " .. WATCHDOG_PAUSE) end
		elseif on == "0" then
			out = tostring(luci.sys.exec("mmcli -m " .. DEVICE .. " --enable 2>&1"))
			ok = out:find("successfully", 1, true) ~= nil
			if ok then luci.sys.exec("rm -f " .. WATCHDOG_PAUSE) end
		end
		if ok then
			msg = luci.util.urlencode((on == "1") and "飞行模式已开启" or "飞行模式已关闭")
		else
			msg = luci.util.urlencode("飞行模式失败: "
				.. ((out:gsub("%s+$", "") ~= "") and out:gsub("%s+$", "") or "无效的参数"))
		end
		luci.http.redirect(luci.dispatcher.build_url("admin", "status", "cellular") .. "?msg=" .. msg)
		return
	end

	-- LTE 频段选择：只接受 supported-bands 里出现过的名字（eutran-1 / utran-1
	-- / egsm …），再交给 mmcli --set-current-bands 立即生效。这是运行期的
	-- 允许频段集合，不写 NV 6828，所以 modem 复位后会回到自己的默认值。
	if act == "bands" then
		local allowed = {}
		local sup = tostring(luci.sys.exec("mmcli -m " .. DEVICE
			.. " --output-keyvalue 2>/dev/null"))
		for v in sup:gmatch("supported%-bands%.value%[[0-9]+%]%s*:%s*([^%s]+)") do
			allowed[v] = true
		end
		local sel = luci.http.formvalue("band")
		local want = {}
		if type(sel) == "table" then
			want = sel
		elseif type(sel) == "string" and sel ~= "" then
			want = { sel }
		end
		local bad, clean = nil, {}
		for _, v in ipairs(want) do
			v = tostring(v):gsub("%s+", "")
			if v ~= "" then
				if allowed[v] then clean[#clean + 1] = v
				else bad = bad or v end
			end
		end
		local bmsg
		if bad then
			bmsg = luci.util.urlencode("频段不受支持: " .. bad)
		elseif #clean == 0 then
			bmsg = luci.util.urlencode("请至少选择一个频段")
		else
			local list = table.concat(clean, "|")
			guard_begin("bands:" .. list)
			local out = tostring(luci.sys.exec("mmcli -m " .. DEVICE
				.. " --set-current-bands='" .. list .. "' 2>&1"))
			if out:find("successfully", 1, true) then
				luci.sys.exec("uci -q set cellular.main.bands='" .. list
					.. "' && uci -q commit cellular")
				guard_watch("bands:" .. list)
				bmsg = luci.util.urlencode("频段已设置: "
					.. table.concat(clean, ", ") .. "（90秒内未联网将自动回退）")
			else
				local e = out:gsub("%s+$", "")
				bmsg = luci.util.urlencode("设置频段失败: "
					.. ((e ~= "") and e or "未知错误"))
			end
		end
		luci.http.redirect(luci.dispatcher.build_url("admin", "status", "cellular")
			.. "?msg=" .. bmsg)
		return
	end

	-- 频段能力（NV 6828）：这是 modem 硬件允许的 LTE 频段集合，比上面
	-- 的运行期允许集合更底层。写入后必须同步 EFS 再重启 modem，否则
	-- modem 会用 EFS 里的旧值覆盖回去（实测过）。
	if act == "bandcap" then
		local sel = luci.http.formvalue("lte")
		local want = {}
		if type(sel) == "table" then
			want = sel
		elseif type(sel) == "string" and sel ~= "" then
			want = { sel }
		end
		local d0, d1, names = 0, 0, {}
		for _, v in ipairs(want) do
			local n = tonumber(tostring(v))
			if n and n >= 1 and n <= 64 then
				if n <= 32 then
					d0 = d0 + 2 ^ (n - 1)
				else
					d1 = d1 + 2 ^ (n - 33)
				end
				names[#names + 1] = n
			end
		end
		local cmsg
		if #names == 0 then
			cmsg = luci.util.urlencode("请至少选择一个频段")
		else
			table.sort(names)
			local function u32hex(v)
				local b = {}
				for i = 1, 4 do
					b[i] = string.format("%02x",
						math.floor(v / 2 ^ (8 * (i - 1))) % 256)
				end
				return table.concat(b)
			end
			local hex = u32hex(d0) .. u32hex(d1)
			local out = tostring(luci.sys.exec(
				"cellular-bandcap set " .. hex .. " 2>&1"))
			if out:find("unchanged", 1, true) then
				cmsg = luci.util.urlencode("频段能力未变化: "
					.. table.concat(names, ", "))
			elseif out:find("ok", 1, true) then
				cmsg = luci.util.urlencode("频段能力已更新为: "
					.. table.concat(names, ", ") .. "（modem 重启中）")
			else
				local e = out:gsub("%s+$", "")
				cmsg = luci.util.urlencode("写入频段能力失败: "
					.. ((e ~= "") and e or "未知错误"))
			end
		end
		luci.http.redirect(luci.dispatcher.build_url("admin", "status", "cellular")
			.. "?msg=" .. cmsg)
		return
	end

	-- 借鉴 RieGan speedtest.uc：绑定蜂窝接口的负载下测速与延迟历史
	if act == "speedtest" then
		os.remove("/tmp/cellular-speedtest-progress")
		luci.sys.exec("nohup /usr/sbin/cellular-speedtest >/dev/null 2>&1 &")
		luci.http.redirect(luci.dispatcher.build_url("admin", "status", "cellular")
			.. "?msg=" .. luci.util.urlencode("已开始蜂窝测速，请等待结果..."))
		return
	end

	-- ACK 优先队列（借鉴 RieGan ackqueue.uc，默认关闭）
	if act == "ackqueue" then
		local on = (luci.http.formvalue("on") == "1") and "1" or "0"
		luci.sys.exec("uci -q set cellular.main.ackqueue='" .. on .. "' && uci -q commit cellular")
		luci.sys.exec("/etc/init.d/cellular-ackqueue " .. ((on == "1") and "start" or "stop"))
		luci.http.redirect(luci.dispatcher.build_url("admin", "status", "cellular")
			.. "?msg=" .. luci.util.urlencode((on == "1")
				and "ACK 优先队列已启用" or "ACK 优先队列已关闭"))
		return
	end

	-- 手动取消 90 秒联网守护（如用户主动切卡/改配置）
	if act == "rollback_cancel" then
		luci.sys.exec("/usr/sbin/cellular-rollback cancel >/dev/null 2>&1")
		luci.http.redirect(luci.dispatcher.build_url("admin", "status", "cellular")
			.. "?msg=" .. luci.util.urlencode("已取消联网守护与回退快照"))
		return
	end

	-- 先读 SIM：collect() 的 QMI 命令（endpoint hangup）会让 modem 短暂丢失
	-- SIM 路径，故在 QMI 命令之前抓取，配合 get_sim_ident 内的重试更稳。
	local sim = collect_sim()
	local has_sim = sim and (sim.iccid or sim.imsi) and true or false
	local d = collect(has_sim)

	if d.warning then
		-- collect 用了缓存（MM 瞬时未返回）。新鲜 sim 缺的字段从缓存补全。
		local fresh = sim or {}
		local cached_sim = d.sim or {}
		if fresh.select == nil then fresh.select = cached_sim.select end
		if fresh.iccid == nil or fresh.iccid == "" then fresh.iccid = cached_sim.iccid end
		if fresh.imsi == nil or fresh.imsi == "" then fresh.imsi = cached_sim.imsi end
		if (not fresh.slots or #fresh.slots == 0) and cached_sim.slots then
			fresh.slots = cached_sim.slots
		end
		d.sim = fresh
	else
		d.sim = sim
		if not d.error then
			write_cache(d)
		end
	end

	-- 无 SIM/eSIM：已跳过注册/基站读取，页面给出提示
	-- （用合并后的 d.sim，MM 瞬时失效时从缓存补全的 SIM 也算）
	local sim_final = d.sim or {}
	d.nosim = not (sim_final.iccid or sim_final.imsi)

	-- IMEI：优先 ModemManager 报告的 modem.3gpp.imei（真实设备 IMEI，
	-- 经 QMI DMS 读 NV 存储的 IMEI，可靠；collect() 已读入 d.imei_mm）。
	-- imei-tool 的 DIAG NV read（NV 550）作为回退；仅接受 15 位数字，
	-- 避免把工具的错误串填入输入框。写 IMEI 仍走 imei-write-flow。
	local imei_mm = d.imei_mm
	if imei_mm and imei_mm:match("^%d%d%d%d%d%d%d%d%d%d%d%d%d%d%d$") then
		d.imei_nv = imei_mm
	else
		local im = (run(IMEI_TOOL .. " get 2>&1") or ""):gsub("%s+$", "")
		if im:match("^%d%d%d%d%d%d%d%d%d%d%d%d%d%d%d$") then
			d.imei_nv = im
		else
			d.imei_nv = ""
		end
	end

	-- 最新 NV 备份归档（文件名 + 其中记录的 IMEI），供页面提示"备份对应哪个
	-- IMEI"。无备份时为空串。tar xzf ... -O 只取 manifest.txt，不落盘。
	d.nv_backup_latest = ""
	d.nv_backup_imei = ""
	local _lb = (luci.sys.exec(
		"ls -1t " .. NV_BACKUP_DIR .. "/nv-backup-*.tar.gz 2>/dev/null | head -1") or ""):gsub("%s+$", "")
	if _lb ~= "" then
		d.nv_backup_latest = _lb:match("([^/]+)$") or _lb
		local _mi = luci.sys.exec(
			"tar xzf " .. _lb .. " manifest.txt -O 2>/dev/null | sed -n 's/^imei=//p'") or ""
		d.nv_backup_imei = _mi:gsub("%s+$", "")
	end

	-- 当前强制运营商配置（运营商配置下拉），缺省 auto
	d.force_carrier = "auto"
	local fc = io.open(FORCE_CARRIER, "r")
	if fc then
		local v = fc:read("*l") or ""
		fc:close()
		v = v:gsub("%s+$", "")
		if v ~= "" then d.force_carrier = v end
	end

	-- 当前网络模式（allowed_mode / preferred_mode），缺省 auto / 4g
	d.allowed_mode = "auto"
	local am = luci.sys.exec("uci -q get qcom-carrier-autocfg.main.allowed_mode 2>/dev/null")
	am = am:gsub("%s+", "")
	if am ~= "" then d.allowed_mode = am end
	d.preferred_mode = ""
	local pm = luci.sys.exec("uci -q get qcom-carrier-autocfg.main.preferred_mode 2>/dev/null")
	pm = pm:gsub("%s+", "")
	if pm ~= "" then d.preferred_mode = pm end

	-- 借鉴 RieGan：自动回滚守护状态、负载下测速历史、ACK 优先队列状态
	d.rollback = (run("/usr/sbin/cellular-rollback status 2>/dev/null") or "idle"):gsub("%s+$", "")
	d.ackqueue = (run("/usr/sbin/cellular-ackqueue status 2>/dev/null") or "disabled"):gsub("%s+$", "")
	local aq = (luci.sys.exec("uci -q get cellular.main.ackqueue 2>/dev/null") or ""):gsub("%s+", "")
	d.ackqueue_enabled = (aq == "1")
	d.speedtest_rows = {}
	local hf = io.open("/root/log/cellular-speedtests.jsonl", "r")
	if hf then
		local lines = {}
		for line in hf:lines() do lines[#lines + 1] = line end
		hf:close()
		local start = math.max(1, #lines - 7)
		for i = #lines, start, -1 do
			local s = lines[i]
			d.speedtest_rows[#d.speedtest_rows + 1] = {
				time = s:match('"time":"([^"]+)"') or "",
				down = s:match('"down":([%d%.%-]+)') or "0",
				up = s:match('"up":([%d%.%-]+)') or "0",
				idle_ms = s:match('"idle_ms":([%d%.%-]+)') or "0",
				down_ms = s:match('"down_ms":([%d%.%-]+)') or "0",
				up_ms = s:match('"up_ms":([%d%.%-]+)') or "0",
			}
		end
	end

	d.msg = luci.util.urldecode(luci.http.formvalue("msg") or "")

	luci.template.render("cellular/status", { d = d })
end
