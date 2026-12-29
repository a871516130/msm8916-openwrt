--[[
LuCI - castd controller
DLNA cast receiver + HLS relay
]]--

local M = {}

local function uci_get(key, dflt)
	local v = luci.sys.exec("uci -q get cast.main." .. key .. " 2>/dev/null")
	v = (v or ""):gsub("%s+$", "")
	if v == "" then return dflt end
	return v
end

local function port()
	local p = tonumber(uci_get("http_port", "49152")) or 49152
	return p
end

local function proxy(method, path, body)
	local p = port()
	local url = "http://127.0.0.1:" .. p .. path
	local cmd
	if method == "POST" then
		local tmp = "/tmp/cast_proxy." .. tostring(os.time()) .. "." .. tostring(math.random(100000))
		local f = io.open(tmp, "wb")
		if f then
			f:write(body or "")
			f:close()
			cmd = "curl -s -m 10 -X POST --data-binary @" .. tmp .. " '" .. url .. "' 2>/dev/null"
		end
	else
		cmd = "curl -s -m 10 '" .. url .. "' 2>/dev/null"
	end
	local out = luci.sys.exec(cmd or "")
	if method == "POST" and tmp then os.remove(tmp) end
	return out or ""
end

function M.index()
	-- 父节点仅作为菜单入口与标签容器：跳到状态页
	entry({"admin", "services", "cast"}, alias("admin", "services", "cast", "status"),
	      _("投屏接收"), 61).dependent = false
	entry({"admin", "services", "cast", "status"}, template("cast/status"), _("投屏接收"), 61).leaf = true
	entry({"admin", "services", "cast", "config"}, cbi("cast"), _("设置"), 62).leaf = true
	entry({"admin", "services", "cast", "state"}, call("status")).leaf = true
	entry({"admin", "services", "cast", "info"}, call("config")).leaf = true
	entry({"admin", "services", "cast", "tasks"}, call("tasks")).leaf = true
	entry({"admin", "services", "cast", "cast"}, call("cast")).leaf = true
	entry({"admin", "services", "cast", "cancel"}, call("cancel")).leaf = true
	entry({"admin", "services", "cast", "pause"}, call("pause")).leaf = true
	entry({"admin", "services", "cast", "delete"}, call("delete")).leaf = true
	entry({"admin", "services", "cast", "resume"}, call("resume")).leaf = true
	entry({"admin", "services", "cast", "healthz"}, call("healthz")).leaf = true
end

function M.healthz()
	local out = proxy("GET", "/healthz")
	if out == "" then out = '{"ok":false}' end
	luci.http.prepare_content("application/json")
	luci.http.write(out)
end

function M.status()
	local p = port()
	local running = (luci.sys.call("pidof castd >/dev/null") == 0)
	local st = proxy("GET", "/api/status")
	luci.http.prepare_content("application/json")
	luci.http.write_json({ running = running, port = p, api = st })
end

function M.config()
	luci.http.prepare_content("application/json")
	luci.http.write_json({
		port = port(),
		dir = uci_get("download_dir", "/tmp/cast"),
		friendly = uci_get("friendly_name", ""),
		enabled = uci_get("enabled", "1")
	})
end

function M.tasks()
	local out = proxy("GET", "/api/tasks")
	if not out or out == "" then out = "[]" end
	luci.http.prepare_content("application/json")
	luci.http.write(out)
end

function M.cast()
	local http = require "luci.http"
	local body = http.content() or ""
	if body == "" then
		local url = http.formvalue("url") or ""
		local title = http.formvalue("title") or ""
		local ua = http.formvalue("ua") or ""
		local ref = http.formvalue("referer") or ""
		if url == "" then
			luci.http.prepare_content("application/json")
			luci.http.write('{"ok":false,"error":"url required"}')
			return
		end
		local function esc(s) return (s:gsub("([^%w%-%._~])", function(c) return string.format("%%%02X", string.byte(c)) end)) end
		body = "url=" .. esc(url) .. "&title=" .. esc(title) ..
			"&ua=" .. esc(ua) .. "&referer=" .. esc(ref)
	end
	local out = proxy("POST", "/api/cast", body)
	luci.http.prepare_content("application/json")
	luci.http.write(out ~= "" and out or '{"ok":false,"error":"backend"}')
end

local function task_action(action)
	local http = require "luci.http"
	local id = http.formvalue("id") or http.formvalue("taskid") or ""
	if not id:match("^[%w_%-]+$") then
		http.prepare_content("application/json")
		http.write('{"ok":false,"error":"bad id"}')
		return
	end
	local out = proxy("POST", "/api/task/" .. id .. "/" .. action, "")
	http.prepare_content("application/json")
	http.write(out ~= "" and out or '{"ok":false,"error":"backend"}')
end

function M.cancel() task_action("cancel") end
function M.pause() task_action("pause") end
function M.delete() task_action("delete") end
function M.resume() task_action("resume") end

return M
