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
	luci.http.write(d and d:gsub("%s+$", "") or "idle")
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

-- IMEI 备份 / 还原。
-- 备份文件是纯文本 key=value（便于人读、便于校验），落在 /root/imei-backups/
-- （掉电不丢）。"下载备份"走 cellular_imei_backup 端点直接另存文件；
-- "上传还原"用 multipart 文件字段 backup 提交，解析出 15 位 IMEI 后交给
-- imei-write-flow 后台分步写入（与"写入 IMEI"同一路径），进度由
-- cellular_imei_progress 端点显示。
-- 取值取三处真实来源交叉记录：NV 550（imei-tool，写入目标/持久化源）、
-- QMI DMS（imei-tool verify）、mmcli（ModemManager 权威源）。
local IMEI_BACKUP_DIR = "/root/imei-backups"
local IMEI_BACKUP_LATEST = IMEI_BACKUP_DIR .. "/latest.txt"
local IMEI_BACKUP_KEEP = 5

-- 生成备份文件。返回 { ok=bool, path=, err= }；失败时 err 为原因。
local function make_imei_backup()
	local nv = (run(IMEI_TOOL .. " verify 2>&1") or ""):match("NV[%s ]*%d+:%s*(%d+)")
	local qmi = (run(IMEI_TOOL .. " verify 2>&1") or ""):match("QMI:%s*(%d+)")
	local mm = nil
	local kv = kvparse(run(string.format("timeout 4 mmcli --modem=%s -K 2>/dev/null", DEVICE)) or "")
	local m = kv["modem.3gpp.imei"]
	if m and m:match("^%d%d%d%d%d%d%d%d%d%d%d%d%d%d%d$") then mm = m end
	-- 主值优先 NV 550（写它的就是 imei-write-flow），缺失依次回落
	local imei = nv or qmi or mm
	if not imei then
		return { ok = false,
			err = "读取当前 IMEI 失败：imei-tool verify 与 mmcli 均无 15 位 IMEI" }
	end
	luci.sys.exec("mkdir -p " .. IMEI_BACKUP_DIR)
	local path = string.format("%s/imei-backup-%s.txt",
		IMEI_BACKUP_DIR, os.date("!%Y%m%d-%H%M%S"))
	local f = io.open(path, "w")
	if not f then
		return { ok = false, err = "无法创建备份文件 " .. path }
	end
	f:write("# MF32LT-IMEI-BACKUP v1\n")
	f:write("# 由 LuCI 高级蜂窝网络页生成；可原样上传到\"还原 IMEI\"恢复\n")
	f:write("imei=" .. imei .. "\n")
	f:write("nv_item=550\n")
	f:write("imei_nv=" .. (nv or "unknown") .. "\n")
	f:write("imei_qmi=" .. (qmi or "unknown") .. "\n")
	f:write("imei_mmcli=" .. (mm or "unknown") .. "\n")
	f:write("created_utc=" .. os.date("!%Y-%m-%dT%H:%M:%SZ") .. "\n")
	f:write("board=" .. ((luci.sys.exec(
		"cat /tmp/sysinfo/board_name 2>/dev/null") or ""):gsub("%s+", "")) .. "\n")
	f:close()
	-- 固定软链到 latest.txt：下载端点读它，避免依赖 glob 排序
	luci.sys.exec("cp -f " .. path .. " " .. IMEI_BACKUP_LATEST)
	-- 只保留最近 KEEP 份（latest.txt 不受影响）
	luci.sys.exec("ls -1t " .. IMEI_BACKUP_DIR .. "/imei-backup-*.txt 2>/dev/null"
		.. " | tail -n +" .. (IMEI_BACKUP_KEEP + 1) .. " | xargs -r rm -f")
	return { ok = true, path = path }
end

-- 解析备份文件内容，返回首个合法 15 位 IMEI；无则 nil。
-- 依次尝试 imei= / imei_nv= / imei_qmi= / imei_mmcli=。
-- [%z\r\n%s] 允许该键出现在文件开头（%z 为空子模式）。
local function parse_imei_backup(data)
	if not data or data == "" then return nil end
	for _, k in ipairs({ "imei", "imei_nv", "imei_qmi", "imei_mmcli" }) do
		local v = data:match("[%z\r\n%s]" .. k .. "=([%w%-]+)")
		if v and v:match("^%d%d%d%d%d%d%d%d%d%d%d%d%d%d%d$") then
			return v
		end
	end
	return nil
end

-- 下载 IMEI 备份文件（另存到本地）。
-- 固定读 latest.txt；不存在则先生成一份。act=regen 时强制重新生成再下载。
-- 页面上的"下载备份"/"生成新备份并下载"两个链接都指向它（GET，无需表单）。
-- 注意：必须在 make_imei_backup/IMEI_BACKUP_* 定义之后，否则 upvalue 绑定为 nil。
function action_imei_backup()
	if (luci.http.formvalue("act") or "") == "regen" then
		local b = make_imei_backup()
		if not b.ok then
			luci.http.prepare_content("text/plain; charset=utf-8")
			luci.http.write("备份失败: " .. (b.err or "未知错误"))
			return
		end
	end
	local f = io.open(IMEI_BACKUP_LATEST, "r")
	if not f then
		local b = make_imei_backup()
		if not b.ok then
			luci.http.prepare_content("text/plain; charset=utf-8")
			luci.http.write("备份失败: " .. (b.err or "未知错误"))
			return
		end
		f = io.open(IMEI_BACKUP_LATEST, "r")
		if not f then
			luci.http.prepare_content("text/plain; charset=utf-8")
			luci.http.write("备份文件不可读: " .. IMEI_BACKUP_LATEST)
			return
		end
	end
	local data = f:read("*a") or ""
	f:close()
	-- 显式 Content-Disposition 让浏览器另存，而不是在页面里打开
	luci.http.header("Content-Disposition", "attachment; filename=\""
		.. os.date("!imei-backup-%Y%m%d-%H%M%S.txt") .. "\"")
	luci.http.prepare_content("text/plain; charset=utf-8")
	luci.http.write(data)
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
	-- IMEI 单列存入 d（mmcli 权威源），供 action_status 使用；
	-- 不能跨函数引用本函数局部的 kv（作用域外为 nil）。
	d.imei_mm = kv["modem.3gpp.imei"]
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
			-- 启动分步写流程（imei-write-flow）：异步、每步成功标志、
			-- 上一步成功才下一步、超时即提示、modem 复位后读回自愈防丢写。
			-- 立即返回，页面 JS 轮询 cellular_imei_progress 显示每步进度。
			luci.sys.exec("/usr/sbin/imei-write-flow %s >/dev/null 2>&1 &" % imei)
			msg = luci.util.urlencode("IMEI 写入已启动(后台分步执行)，页面下方将逐步显示每步完成状态")
		else
			msg = luci.util.urlencode("写入IMEI失败: IMEI 必须为 15 位数字")
		end
		luci.http.redirect(luci.dispatcher.build_url("admin", "status", "cellular") .. "?msg=" .. msg)
		return
	end

	-- 还原 IMEI：页面 multipart 上传备份文件（字段名 backup）。
	-- 本版本 luci-lib-base 的 formvalue() 对文件字段直接返回文件内容，
	-- 故无需 setfilehandler。解析出 15 位 IMEI 后交给 imei-write-flow
	-- 后台分步写入（与"写入 IMEI"同一路径），进度由 cellular_imei_progress 显示。
	if act == "restore" then
		local data = luci.http.formvalue("backup")
		if not data or data == "" then
			msg = luci.util.urlencode("还原失败: 未收到备份文件（请选择文件后上传）")
		else
			local f = io.open("/tmp/luci-imei-restore.txt", "w")
			if f then
				f:write(data)
				f:close()
			end
			local ri = parse_imei_backup(data)
			if ri then
				luci.sys.exec("/usr/sbin/imei-write-flow %s >/dev/null 2>&1 &" % ri)
				msg = luci.util.urlencode("IMEI 还原已启动: " .. ri
					.. "（后台分步执行，页面下方逐步显示进度）")
			else
				msg = luci.util.urlencode("还原失败: 备份文件中没有有效的 15 位 IMEI（需要 imei= 或 imei_nv=/imei_qmi=/imei_mmcli= 行）")
			end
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

	-- 最新备份里记录的 IMEI 与生成时间，供页面提示"当前备份对应哪个 IMEI"，
	-- 让用户还原前能先核对，避免拿错备份文件。无备份时为空串。
	d.imei_backup_imei = ""
	d.imei_backup_date = ""
	local lb = io.open(IMEI_BACKUP_LATEST, "r")
	if lb then
		local bt = lb:read("*a") or ""
		lb:close()
		d.imei_backup_imei = parse_imei_backup(bt) or ""
		d.imei_backup_date = (bt:match("created_utc=([%w: TZ%-]+)") or "")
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
