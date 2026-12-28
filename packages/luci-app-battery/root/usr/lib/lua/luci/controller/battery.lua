module("luci.controller.battery", package.seeall)

require "luci.dispatcher"

local i18n = require "luci.i18n"

function index()
    entry({"admin", "status", "battery"}, view("battery/status"),
          _("Battery & Charge Limit"), 90)
    entry({"admin", "status", "battery", "data"}, call("action_data"))
end

local CHG     = "/sys/class/power_supply/pm8916-lbc-chgr"
local BATT    = "/sys/class/power_supply/pm8916-bms-vm"
local SESSION = "/etc/battery-session"

-- The PMIC's out-of-range answer for batt-therm: -400 tenths, i.e. -40.0 C.
-- That is also exactly what is returned with no cell connected at all, so this
-- sentinel must never reach the page: it would claim the pack is sitting at the
-- bottom of its datasheet window.  Gated on the value rather than on `absent`
-- below so a genuinely failed temperature read with a cell in place fails the
-- same way.
local TEMP_NONE = -400

-- UTF-8 middle dot.  This box runs ucLua 5.1, which knows neither \uXXXX
-- nor \xXX escapes: both are emitted verbatim, so a separator written as
-- "\u00b7" reached the browser as the literal text "u00b7" behind every
-- state string in this file.
local SEP = string.char(0xc2, 0xb7)

local function tr(s)
    if not s or s == "" or s == "-" then return s end
    return i18n.translate(s)
end

local function rd(p)
    local f = io.open(p, "r")
    if not f then return "-" end
    local v = f:read("*a")
    f:close()
    -- NOTE: the extra parentheses truncate gsub()'s second return value;
    -- without them callers like tonumber(rd(p)) receive (value, count).
    return ((v or ""):gsub("%s+$", ""))
end

-- Human-friendly units: sysfs gives uV and uA; the BMS temp is tenths of C.
local function fmt_v(ustr)
    local n = tonumber(ustr)
    if not n then return ustr end
    return string.format("%.3f V", n / 1000000)
end

local function fmt_temp(raw)
    local n = tonumber(raw)
    if not n then return raw end
    return string.format("%.1f C", n / 10)
end

-- Temperatures of the other sensors on the board: the SoC cluster, the 4G
-- modem and the PMIC, all exposed as thermal zones.  Look them up by zone
-- type rather than by index - thermal_zone0..N is not stable across boots.
-- The BMS gauge is zone 0 on this device but is reported separately from
-- power_supply, so it is dropped here to keep the two readings apart.
--
-- Note the scale differs from the BMS: power_supply exposes tenths of a
-- degree (fmt_temp) while a thermal zone exposes millidegrees.
local function fmt_mtemp(raw)
    local n = tonumber(raw)
    if not n then return raw end
    return string.format("%.1f C", n / 1000)
end

local function thermal_map()
    local out = {}
    local f = io.popen("for z in /sys/class/thermal/thermal_zone*/; do " ..
        "printf '%s %s\\n' \"$(cat ${z}type 2>/dev/null)\" " ..
        "\"$(cat ${z}temp 2>/dev/null)\"; done")
    if not f then return out end
    for line in f:lines() do
        local name, val = line:match("^(%S+)%s+(%d+)%s*$")
        if name and val and name ~= "pm8916-bms-vm" then
            out[name] = tonumber(val)
        end
    end
    f:close()
    return out
end

local function pick_zone(z, names)
    for _, n in ipairs(names) do
        if z[n] then return z[n] end
    end
    return nil
end

local function fmt_cur(ustr)
    local n = tonumber(ustr)
    if not n then return ustr end
    local ma = n / 1000
    if ma >= 1000 then return string.format("%.2f A", ma / 1000) end
    return string.format("%.0f mA", ma)
end

local function fmt_cap(uah)
    local n = tonumber(uah)
    if not n then return uah end
    local ma = n / 1000
    if ma >= 1000 then return string.format("%.2f Ah", ma / 1000) end
    return string.format("%.0f mAh", ma)
end

local function read_kv(path)
    local t = {}
    local f = io.open(path, "r")
    if not f then return t end
    for line in f:lines() do
        local k, v = line:match("^([%w_]+)=(.*)$")
        if k then t[k] = v end
    end
    f:close()
    return t
end

local function fmt_dur(sec)
    sec = tonumber(sec)
    if not sec or sec < 0 then return "-" end
    local h = math.floor(sec / 3600)
    local m = math.floor((sec % 3600) / 60)
    if h > 0 then return string.format("%dh %02dm", h, m) end
    if m > 0 then return string.format("%d min", m) end
    return "under 1 min"
end

local function handle_actions()
    local http = require "luci.http"
    local uci  = require "luci.model.uci".cursor()
    local sys  = require "luci.sys"

    local act = http.formvalue("act")
    if act == "apply" then
        local limit   = http.formvalue("limit")
        local resume  = http.formvalue("resume")
        local enabled = http.formvalue("enabled")
        local trickle = http.formvalue("trickle")
        local tmin    = http.formvalue("temp_derate_min")
        local tmax    = http.formvalue("temp_derate_max")
        local tstop   = http.formvalue("temp_stop")
        local adaptive = http.formvalue("adaptive")
        local ln = tonumber(limit)
        local rn = tonumber(resume)
        local tn = tonumber(trickle)
        local tminn = tonumber(tmin)
        local tmaxn = tonumber(tmax)
        local tstopn = tonumber(tstop)

        if not ln or not rn or ln < 1 or ln > 100 or rn < 1 or rn > 100 or rn >= ln then
            return "Invalid values, enter numbers between 1 and 100, resume below limit", true
        end
        if not tn or tn < 0 or tn > 120 then
            return "Invalid trickle time, enter 0-120 minutes", true
        end
        if not tminn or tminn < 0 or tminn > 60 or
           not tmaxn or tmaxn < 0 or tmaxn > 70 or tmaxn <= tminn or
           not tstopn or tstopn < 0 or tstopn > 80 or tstopn < tmaxn then
            return "Invalid thermal limits: 0 <= temp_derate_min < temp_derate_max <= temp_stop", true
        end

        uci:set("battery", "@charge[0]", "limit", limit)
        uci:set("battery", "@charge[0]", "resume", resume)
        uci:set("battery", "@charge[0]", "trickle", tostring(math.floor(tn)))
        uci:set("battery", "@charge[0]", "temp_derate_min", tostring(math.floor(tminn)))
        uci:set("battery", "@charge[0]", "temp_derate_max", tostring(math.floor(tmaxn)))
        uci:set("battery", "@charge[0]", "temp_stop", tostring(math.floor(tstopn)))
        uci:set("battery", "@charge[0]", "adaptive", (adaptive == "1") and "1" or "0")
        uci:set("battery", "@charge[0]", "enabled",
                (enabled == "1") and "1" or "0")
        uci:commit("battery")
        sys.call("/etc/init.d/battery-charge-limit restart >/dev/null 2>&1")
        return "Settings saved"
    elseif act == "charge" then
        local v = http.formvalue("val")
        sys.call("echo " .. ((v == "1") and "1" or "0") ..
                 " > " .. CHG .. "/charge_enabled")
        return (v == "1") and "Charging enabled" or "Charging disabled"
    elseif act == "curr" then
        local ctrl = http.formvalue("cctrl")
        local ma = tonumber(http.formvalue("curr_ma"))
        if ctrl == "1" and ma and ma >= 90 and ma <= 1440 then
            sys.call(string.format("echo %d > %s/constant_charge_current",
                     math.floor(ma * 1000), CHG))
            uci:set("battery", "@charge[0]", "curr_ctrl", "1")
            uci:set("battery", "@charge[0]", "curr_ma", tostring(math.floor(ma)))
            uci:commit("battery")
            return "Charge current set"
        else
            -- Restore the device tree default (qcom,fast-charge-safe-current,
            -- 1000 mA on the MF32) rather than leaving the last custom value.
            sys.call(string.format("echo %d > %s/constant_charge_current",
                     1000000, CHG))
            uci:set("battery", "@charge[0]", "curr_ctrl", "0")
            uci:commit("battery")
            return "Charge current control off"
        end
    elseif act == "led_apply" then
        local len = http.formvalue("led_enabled")
        local lt = tonumber(http.formvalue("led_time"))
        local lwt = tonumber(http.formvalue("led_waketime"))
        if not lt or lt < 1 or lt > 3600 then
            return "Invalid LED time, enter 1-3600 seconds", true
        end
        if not lwt or lwt < 1 or lwt > 3600 then
            return "Invalid LED wake time, enter 1-3600 seconds", true
        end
        if not uci:get("battery", "@led_power_save[0]") then
            uci:section("battery", "led_power_save", nil,
                        { enabled = "0", time = "10", wake_time = "15" })
        end
        uci:set("battery", "@led_power_save[0]", "enabled",
                (len == "1") and "1" or "0")
        uci:set("battery", "@led_power_save[0]", "time",
                tostring(math.floor(lt)))
        uci:set("battery", "@led_power_save[0]", "wake_time",
                tostring(math.floor(lwt)))
        uci:commit("battery")
        sys.call("/etc/init.d/led-power-save restart >/dev/null 2>&1")
        return "LED settings saved"
    end
end

local function collect()
    local uci = require "luci.model.uci".cursor()

    -- lbc-chgr/present is the one field the PMIC sets correctly.  With no cell
    -- connected the BMS has nothing to measure, yet its sysfs keeps answering:
    -- capacity, status and health from the last (or an empty) reading, and
    -- voltage_now from the unregulated charger rail climbing towards VDD_MAX.
    -- Those are not measurements of a battery, so they are withheld rather than
    -- displayed and left for the user to doubt.
    local present = rd(CHG .. "/present")
    local absent  = (present == "0")

    local function bmf(p)
        if absent then return nil end
        return rd(p)
    end

    local capraw  = bmf(BATT .. "/capacity")
    local tempraw = bmf(BATT .. "/temp")
    local capn    = tonumber(capraw)
    local tempn   = tonumber(tempraw)
    if tempn and tempn <= TEMP_NONE then
        tempn = nil
    end
    local rawst   = bmf(BATT .. "/status")
    local rawhlth = bmf(BATT .. "/health")

    -- The BMS driver returns -ENODATA (unreadable) when the batt-therm channel
    -- is absent or its VADC read fails, so the sysfs read fails and rd() yields
    -- "-" here.  A missing temperature is displayed as "-" rather than a fake
    -- 25 C: the OCV->capacity conversion still assumes 25 C internally, but the
    -- gauge must not present an unmeasured value as a real one.
    local tsensor = "bms"

    -- Other sensors on the board, so the overview panel can show them.
    -- Both spellings are accepted: thermal_zone *type* files use hyphens
    -- ("modem-thermal", "cpu0_1-thermal") while the hwmon *name* files use
    -- underscores for the same sensors, and a kernel change to either would
    -- otherwise silently hide the reading.
    local z = thermal_map()
    local socn   = pick_zone(z, {
        "cpu0_1-thermal", "cpu0_1_thermal",
        "cpu2-3-thermal", "cpu2_3_thermal",
        "soc-thermal",    "soc_thermal"
    })
    local modemn = pick_zone(z, { "modem-thermal", "modem_thermal", "modem" })

    local d = {
        online  = rd(CHG .. "/online"),
        ce      = rd(CHG .. "/charge_enabled"),
        curr    = fmt_cur(bmf(CHG .. "/constant_charge_current")),
        cvmax   = fmt_v(rd(CHG .. "/constant_charge_voltage_max")),
        cap     = capraw,
        vnow    = fmt_v(bmf(BATT .. "/voltage_now")),
        temp    = fmt_temp(tempn),
        tsensor = tsensor,
        -- lbc-chgr/present: the frontend shows a "no battery" notice from this
        -- rather than a page full of dashes.
        present = present,
        absent  = absent and "1" or "0",
        -- socn/modemn are millidegrees, unlike the BMS tenths in temp.
        soc     = fmt_mtemp(socn),
        socn    = socn,
        modem   = fmt_mtemp(modemn),
        modemn  = modemn,
        health  = tr(rawhlth),
        status  = tr(rawst),
        design  = fmt_cap(bmf(BATT .. "/charge_full_design")),
        enabled = uci:get("battery", "@charge[0]", "enabled") or "1",
        limit   = uci:get("battery", "@charge[0]", "limit")  or "85",
        resume  = uci:get("battery", "@charge[0]", "resume") or "80",
        trickle = uci:get("battery", "@charge[0]", "trickle") or "20",
        tmin    = uci:get("battery", "@charge[0]", "temp_derate_min") or "35",
        tmax    = uci:get("battery", "@charge[0]", "temp_derate_max") or "45",
        tstop   = uci:get("battery", "@charge[0]", "temp_stop") or "50",
        adaptive = uci:get("battery", "@charge[0]", "adaptive") or "1",
        led_enabled = uci:get("battery", "@led_power_save[0]", "enabled") or "0",
        led_time    = uci:get("battery", "@led_power_save[0]", "time") or "10",
        led_waketime = uci:get("battery", "@led_power_save[0]", "wake_time") or "15",
    }

    -- ---- runtime on battery -------------------------------------------------
    -- The gauge exposes no current_now/power_now, so the discharge rate is
    -- derived from the capacity drop across the session recorded by
    -- /usr/sbin/battery-session (fed by battery-led-monitor).
    local ss   = read_kv(SESSION)
    local now  = os.time()
    local onbat = (d.online == "0")
    local elapsed = 0

    if onbat and tonumber(ss.start) then
        elapsed = now - tonumber(ss.start)
        if elapsed < 0 then elapsed = 0 end
    end

    local scap = tonumber(ss.start_cap)
    local rate, remain, full

    if onbat and elapsed >= 300 and capn and scap and scap > capn then
        rate = (scap - capn) / (elapsed / 3600)
        if rate >= 0.2 then
            remain = capn / rate * 3600
            full   = 100 / rate * 3600
        end
    end

    -- ---- charging estimate -------------------------------------------------
    -- Same gauge limitation as above: derive the charge rate from the capacity
    -- gain since the charger was attached (recorded by battery-session).
    local chg_start = tonumber(ss.chg_start)
    local chg_start_cap = tonumber(ss.chg_start_cap)
    local chgrate, chgfull

    if not onbat and chg_start and capn and chg_start_cap and capn > chg_start_cap then
        local celapsed = now - chg_start
        if celapsed < 0 then celapsed = 0 end
        if celapsed >= 120 then
            chgrate = (capn - chg_start_cap) / (celapsed / 3600)
            if chgrate >= 0.2 then
                chgfull = (100 - capn) / chgrate * 3600
            end
        end
    end

    -- The PM8916 BMS has no coulomb counter, so the kernel never exposes
    -- charge_full; fall back to the design capacity read from the device tree.
    local fullraw = rd(BATT .. "/charge_full")
    if not tonumber(fullraw) then
        fullraw = rd(BATT .. "/charge_full_design")
    end

    local sstart = tonumber(ss.start)
    local lstart = tonumber(ss.last_start)

    local currraw = rd(CHG .. "/constant_charge_current")
    local currn = tonumber(currraw)

    d.onbat    = onbat
    d.uptime   = onbat and fmt_dur(elapsed) or nil
    d.rate     = rate and string.format("%.1f %%/h", rate) or nil
    d.remain   = remain and fmt_dur(remain) or nil
    d.full     = full and fmt_dur(full) or nil
    d.chgrate  = chgrate and string.format("%.1f %%/h", chgrate) or nil
    d.chgfull  = chgfull and fmt_dur(chgfull) or nil
    d.startcap = scap
    d.starttime = (onbat and sstart) and os.date("%H:%M", sstart) or nil
    d.fullcap  = fmt_cap(fullraw)
    d.cctrl    = uci:get("battery", "@charge[0]", "curr_ctrl") or "0"
    d.currma   = currn and math.floor(currn / 1000) or 1000

    if tonumber(ss.last) then
        local dur = fmt_dur(ss.last)
        d.lastsess = lstart and (dur .. " " .. SEP .. " " .. os.date("%H:%M", lstart)) or dur
    else
        d.lastsess = nil
    end

    -- No pack: nothing to grade.  bat-info is the neutral tone; bat-ok would
    -- green-light an absent battery, and cappct must stay nil so the hero shows
    -- a dash instead of a confident 0 %.
    if absent then
        d.capclass  = "bat-info"
        d.tempclass = "bat-info"
        d.cappct    = nil
    else
        if capn and capn < 15 then d.capclass = "bat-crit"
        elseif capn and capn < 40 then d.capclass = "bat-warn"
        else d.capclass = "bat-ok" end

        if capn then d.cappct = math.floor(capn) else d.cappct = 0 end

        if tempn and tempn >= 550 then d.tempclass = "bat-crit"
        elseif tempn and tempn >= 450 then d.tempclass = "bat-warn"
        else d.tempclass = "bat-ok" end
    end

    d.chgclass = (d.online == "1") and "bat-ok" or "bat-warn"
    d.ceclass  = (d.ce == "1") and "bat-ok" or "bat-warn"
    d.chgtext  = (d.online == "1") and tr("Online") or tr("Offline")
    d.cetext   = (d.ce == "1") and tr("Yes") or tr("No")

    if rawst == "Charging" then d.stclass = "bat-ok"
    elseif rawst == "Full" then d.stclass = "bat-info"
    elseif rawst == "Not charging" and d.online == "1" then d.stclass = "bat-info"
    elseif absent then d.stclass = "bat-info"
    else d.stclass = "bat-warn" end

    -- Explicit charging flag for the hero battery animation; the UI must not
    -- infer this from stclass, whose mapping is an implementation detail.
    d.ischarging = (rawst == "Charging") and "1" or "0"

    local limitn = tonumber(d.limit)
    if d.enabled ~= "1" then
        d.lstate = tr("Disabled")
        d.lstateclass = "bat-info"
    elseif capn and limitn and capn >= limitn then
        d.lstate = tr("Active")
        d.lstateclass = "bat-warn"
    else
        d.lstate = tr("Standby")
        d.lstateclass = "bat-ok"
    end

    -- ---- top-off (trickle) phase state ------------------------------------
    -- The monitor writes the epoch the 90 mA top-off started into
    -- /var/run/battery-charge-limit.trickle, and the window runs for trickle
    -- minutes.  When the window has elapsed it latches the file to "done"
    -- instead of deleting it: the latch must survive a monitor restart so the
    -- 90 mA floor stays put until capacity falls back to resume.
    --
    -- Parsing only the numeric timestamp loses that third phase.
    -- tonumber("done") is nil, so the state fell through to "Standby" -
    -- which means "the top-off has not started", the opposite of the truth.
    local tstate_remain, tstate_done
    local tfile = io.open("/var/run/battery-charge-limit.trickle", "r")
    if tfile then
        local raw = (tfile:read("*l") or ""):gsub("%s+$", "")
        tfile:close()
        local start = tonumber(raw)
        if start then
            local tk = tonumber(d.trickle) or 20
            local remain = (start + tk * 60) - os.time()
            if remain > 0 then
                tstate_remain = remain
            else
                tstate_done = true
            end
        elseif raw ~= "" then
            -- Any non-numeric latch marks a completed top-off.  Matching the
            -- raw word rather than requiring "done" means a later change to
            -- the latch spelling cannot silently regress to "Standby".
            tstate_done = true
        end
    end
    if tstate_remain then
        d.tstate = tr("Trickling") .. " " .. SEP .. " " .. fmt_dur(tstate_remain)
        d.tstateclass = "bat-warn"
    elseif tstate_done then
        -- d.curr is withheld when no cell is attached; concatenating it would
        -- emit the literal word "nil" behind the state string.
        local held = d.curr and (tr("held at") .. " " .. d.curr) or nil
        d.tstate = held and (tr("Top-off done") .. " " .. SEP .. " " .. held)
                              or tr("Top-off done")
        d.tstateclass = "bat-info"
    else
        d.tstate = tr("Standby")
        d.tstateclass = "bat-ok"
    end

    -- ---- thermal derating state -------------------------------------------
    -- The monitor ramps the charge current linearly from full (at tmin) down
    -- to the 90 mA floor (at tmax), and disables charging outright at tstop.
    -- Show the active state from the current temperature, plus whether the
    -- hard cutout has latched.
    local tminn = tonumber(d.tmin) or 35
    local tmaxn = tonumber(d.tmax) or 45
    local tstopn = tonumber(d.tstop) or 50
    local hot_latched = (io.open("/var/run/battery-charge-limit.hot", "r") ~= nil)
    local tc = tempn and (tempn / 10) or nil
    if hot_latched or (tc and tc >= tstopn) then
        d.thstate = tr("Held off (hot)")
        d.thstateclass = "bat-crit"
    elseif tc and tc > tminn then
        d.thstate = tr("Derating") .. " " .. SEP .. " " .. string.format("%.0f C", tc)
        d.thstateclass = "bat-warn"
    else
        d.thstate = tr("OK") .. (tc and (" " .. SEP .. " " .. string.format("%.0f C", tc)) or "")
        d.thstateclass = "bat-ok"
    end

    d.updated = os.date("%H:%M:%S")

    return d
end

function action_data()
    local http = require "luci.http"
    local flash, err = handle_actions()
    local d = collect()
    if flash then
        d.flash = tr(flash)
        if err then d.flashclass = "bat-crit" end
    end
    http.prepare_content("application/json")
    http.write_json(d)
end
