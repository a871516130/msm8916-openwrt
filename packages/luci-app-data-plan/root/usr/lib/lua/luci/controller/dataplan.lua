module("luci.controller.dataplan", package.seeall)

require "luci.dispatcher"

local i18n = require "luci.i18n"

function index()
    entry({"admin", "status", "dataplan"}, view("dataplan/status"),
          _("Cellular Data Plan"), 95)
    entry({"admin", "status", "dataplan", "data"}, call("action_data"))
end

local function tr(s)
    if not s or s == "" or s == "-" then return s end
    return i18n.translate(s)
end

-- Parse the "key=value" lines emitted by data-plan-monitor status.
local function read_status()
    local t = {}
    local p = io.popen("/usr/sbin/data-plan-monitor status 2>/dev/null")
    if not p then return t end
    for line in p:lines() do
        local k, v = line:match("^([%w_]+)=(.*)$")
        if k then t[k] = v end
    end
    p:close()
    return t
end

local function handle_actions()
    local http = require "luci.http"
    local uci  = require "luci.model.uci".cursor()
    local sys  = require "luci.sys"

    local act = http.formvalue("act")
    if act == "apply" then
        local enabled  = http.formvalue("enabled")
        local limit_mb = tonumber(http.formvalue("limit_mb"))
        local soft_pct = tonumber(http.formvalue("soft_pct"))
        local hard_pct = tonumber(http.formvalue("hard_pct"))
        local cycle_day = tonumber(http.formvalue("cycle_day"))
        local iface = http.formvalue("iface") or ""

        if not limit_mb or limit_mb < 0 or limit_mb > 1048576 then
            return "Invalid plan size (MiB), enter 0 or a positive number", true
        end
        if not soft_pct or soft_pct < 1 or soft_pct > 100 or
           not hard_pct or hard_pct < 1 or hard_pct > 100 or
           hard_pct <= soft_pct then
            return "Invalid thresholds: 1 <= soft_pct < hard_pct <= 100", true
        end
        if not cycle_day or cycle_day < 1 or cycle_day > 31 then
            return "Invalid cycle day, enter 1-31", true
        end
        if iface ~= "" and not iface:match("^[%w_.%-]+$") then
            return "Invalid interface name", true
        end

        uci:set("data-plan", "@plan[0]", "enabled",
                (enabled == "1") and "1" or "0")
        uci:set("data-plan", "@plan[0]", "limit_mb",
                tostring(math.floor(limit_mb)))
        uci:set("data-plan", "@plan[0]", "soft_pct",
                tostring(math.floor(soft_pct)))
        uci:set("data-plan", "@plan[0]", "hard_pct",
                tostring(math.floor(hard_pct)))
        uci:set("data-plan", "@plan[0]", "cycle_day",
                tostring(math.floor(cycle_day)))
        uci:set("data-plan", "@plan[0]", "iface", iface)
        uci:commit("data-plan")
        sys.call("/etc/init.d/data-plan-monitor restart >/dev/null 2>&1")
        return "Settings saved"
    elseif act == "reset" then
        sys.call("/usr/sbin/data-plan-monitor reset >/dev/null 2>&1")
        return "Usage reset"
    end
end

function action_data()
    local http = require "luci.http"
    local uci  = require "luci.model.uci".cursor()

    local flash, err = handle_actions()
    local st = read_status()

    local d = {
        used_bytes  = tonumber(st.used_bytes) or 0,
        limit_mb    = tonumber(st.limit_mb) or 0,
        soft_pct    = tonumber(st.soft_pct) or 90,
        hard_pct    = tonumber(st.hard_pct) or 100,
        cycle_start = st.cycle_start or "",
        limited     = (st.limited == "1"),
        enabled     = uci:get("data-plan", "@plan[0]", "enabled") or "0",
        cycle_day   = uci:get("data-plan", "@plan[0]", "cycle_day") or "1",
        iface       = uci:get("data-plan", "@plan[0]", "iface") or "",
    }
    if flash then
        d.flash = tr(flash)
        if err then d.flashclass = "bat-crit" end
    end
    http.prepare_content("application/json")
    http.write_json(d)
end
