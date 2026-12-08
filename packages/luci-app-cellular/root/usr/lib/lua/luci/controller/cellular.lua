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

-- qmicli 必须带 -p（QMI proxy）：直接 open /dev/wwan0qmi0 会从 ModemManager
-- 手里抢走端口，导致 modem 立即重枚举（实测：无 -p 跑 3 条 → Modem/N → N+1）。
-- 即便走 proxy，偶发 endpoint hangup 仍需重试兜底。
-- QMI_FAILED: 一旦某次探测失败（端口阻塞/争用），后续探测直接跳过
-- （用缓存/-- 兜底），避免页面因多个 qmicli 调用串行超时而假死。

-- 改 IMEI（NV 550）后必须让 modem 重新注册网络 + 让 ModemManager 重读
-- IMEI，否则：(a) 已注册会话仍用旧 IMEI 上报；(b) mmcli/LuCI 仍显示
-- MM 缓存的旧 IMEI。正确做法（已在设备验证）：
--   1. 重启 ModemManager 服务 -> MM 重新扫描、重读 NV 550 IMEI；
--   2. 软复位 modem（remoteproc0）-> 清 MM 重启后的 failed 状态，
--      modem 用新 IMEI 重新注册网络。
-- 注意：写 IMEI 后必须等 NV 提交持久化（imei-tool 内部 sleep 6s 等 GC，
-- 再额外延迟）才能复位 modem，否则提交中断、写入丢失。此函数只负责
-- re-attach（调用方须确保 NV 已持久化），异步执行不阻塞页面。
local function reattach_modem()
	os.execute("( /etc/init.d/modemmanager restart 2>/dev/null; " ..
		"sleep 5; echo stop > /sys/class/remoteproc/remoteproc0/state 2>/dev/null; " ..
		"sleep 4; echo start > /sys/class/remoteproc/remoteproc0/state 2>/dev/null ) > /dev/null 2>&1 &")
	return true
end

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
		for _ = 1, 10 do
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
	for _, p in ipairs(FIELDS) do
		d[p[2]] = kv[p[1]] or "--"
	end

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
	local act = luci.http.formvalue("act")
	local msg

	if act == "switch" then
		local sel = luci.http.formvalue("select")
		if sel and (sel == "sim" or sel == "esim1" or sel == "esim2") then
			local out = luci.sys.exec("%s %s 2>&1" % { SIM_TOOL, sel })
			msg = luci.util.urlencode("切卡: " .. (out:gsub("%s+$", "")))
		else
			msg = luci.util.urlencode("切卡失败: 无效的卡槽")
		end
		luci.http.redirect(luci.dispatcher.build_url("admin", "status", "cellular") .. "?msg=" .. msg)
		return
	end

	if act == "imei" then
		local imei = luci.http.formvalue("imei")
		if imei and imei:match("^%d%d%d%d%d%d%d%d%d%d%d%d%d%d%d$") then
			local out = luci.sys.exec("%s set %s 2>&1" % { IMEI_TOOL, imei })
			local msg_body = out:gsub("%s+$", "")
			-- 写入成功（含 "IMEI written and persisted"）才触发 re-attach。
			-- imei-tool set 内部已 sleep 6s 等 EFS2 GC 提交 NV；此处再延迟
			-- 数秒确保持久化，然后异步重启 MM + 复位 modem 让新 IMEI 生效。
			if msg_body:find("IMEI written and persisted", 1, true) then
				msg_body = msg_body .. " ; 等待NV持久化..."
				luci.sys.exec("sleep 8")  -- 确保 NV 提交落盘
				reattach_modem()
				msg_body = msg_body .. " 已触发重新注册(MM重启+modem复位)，约30s后页面显示新IMEI"
			end
			msg = luci.util.urlencode("写入IMEI: " .. msg_body)
		else
			msg = luci.util.urlencode("写入IMEI失败: IMEI 必须为 15 位数字")
		end
		luci.http.redirect(luci.dispatcher.build_url("admin", "status", "cellular") .. "?msg=" .. msg)
		return
	end

	if act == "setcarrier" then
		local c = luci.http.formvalue("carrier")
		c = c and c:gsub("%s+", "") or ""
		if c == "" then c = "auto" end
		if c == "auto" or c:match("^%d%d%d%d%d$") then
			local f = io.open(FORCE_CARRIER, "w")
			if f then
				f:write(c .. "\n")
				f:close()
			end
			luci.sys.exec("/etc/init.d/qcom-carrier-autocfg restart >/dev/null 2>&1")
			msg = luci.util.urlencode("运营商配置: " .. c .. "（重新provision中）")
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
			luci.sys.exec("uci -q set qcom-carrier-autocfg.main.allowed_mode='" .. am .. "'")
			luci.sys.exec("uci -q set qcom-carrier-autocfg.main.preferred_mode='" .. pm .. "'")
			luci.sys.exec("uci -q commit qcom-carrier-autocfg")
			luci.sys.exec("/etc/init.d/qcom-carrier-autocfg restart >/dev/null 2>&1")
			msg = luci.util.urlencode("网络模式: " .. am
				.. ((pm ~= "") and (" / 首选 " .. pm) or "") .. "（重新provision中）")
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
	-- 经 QMI DMS 读 NV 存储的 IMEI，可靠）。imei-tool 的 DIAG NV read 在
	-- 该平台不可靠（实测返回 "NV 550: bad reply cmd 0x26"），仅作回退；
	-- 且仅接受 15 位数字，避免把工具的错误串填入输入框。
	-- 写 IMEI 仍走 imei-tool set（NV 550 持久化）。
	local imei_mm = kv["modem.3gpp.imei"]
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

	d.msg = luci.util.urldecode(luci.http.formvalue("msg") or "")

	luci.template.render("cellular/status", { d = d })
end
