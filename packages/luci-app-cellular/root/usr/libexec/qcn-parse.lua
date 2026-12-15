#!/usr/bin/lua
--
-- qcn-parse - 从 QPST QCN (OLE2/CFB 复合文档) 中提取 NV 项与 EFS 文件
--
-- 用法:
--   qcn-parse <file.qcn> <outdir> [--rfnv] [--all-efs]
--
-- 输出到 <outdir>:
--   nv.txt       每行一个 NV 项: "<item_id> <128字节hex>"
--   efs.list     每行一个 EFS 文件: "<序号>\t<efs 路径>"
--   efs/<序号>   对应 EFS 文件内容（原始字节）
--   meta.txt     key=value 汇总（计数、NV550/6828 是否存在、bandpref、来源）
--                字符串值已做 shell 引用，可直接被 `. meta.txt` 加载
--
-- QCN 结构（实测于 MF32LT 备份）:
--   NV_ITEM_ARRAY  流 = 136 字节/项: 88 00 01 00 + u32 item_id + 128B 数据
--   EFS_Dir  存储   = 子流名为文件 ID，内容为路径（部分含 8 字节头）
--   EFS_Data 存储   = 同 ID 子流，内容为文件数据
--   两者按 EFS_Dir/EFS_Data 存储的出现顺序成对匹配。
--
-- 出错时打印 "qcn-parse: ..." 到 stderr 并以非 0 退出。

local SIG = "\208\207\17\224\161\177\26\225" -- D0 CF 11 E0 A1 B1 1A E1
local FREE = 4294967295                       -- 0xFFFFFFFF
local ENDC = 4294967294                       -- 0xFFFFFFFE

local function die(msg)
	io.stderr:write("qcn-parse: " .. msg .. "\n")
	os.exit(2)
end

-- meta.txt 由 qcn-flash 用 `. meta.txt` 加载，值必须能被 shell 安全解析
-- （origin/tool 含空格与括号，不转义会导致 sh 语法错误并直接退出）
local function shq(s)
	return "'" .. tostring(s):gsub("'", "'\\''") .. "'"
end

local function u16(s, o)
	local a, b = s:byte(o, o + 1)
	if not a then return 0 end
	return a + b * 256
end

local function u32(s, o)
	local a, b, c, d = s:byte(o, o + 3)
	if not a then return 0 end
	return a + b * 256 + c * 65536 + d * 16777216
end

local function hex(s)
	local t = {}
	for i = 1, #s do t[i] = string.format("%02x", s:byte(i)) end
	return table.concat(t)
end

---------------------------------------------------------------------------
-- 参数
---------------------------------------------------------------------------
local qcn = arg[1]
local outdir = arg[2]
if not qcn or not outdir then
	io.stderr:write("usage: qcn-parse <file.qcn> <outdir> [--rfnv] [--all-efs]\n")
	os.exit(2)
end
local want_efs = "none"
for i = 3, #arg do
	if arg[i] == "--rfnv" then want_efs = "rfnv"
	elseif arg[i] == "--all-efs" then want_efs = "all" end
end

local fh = io.open(qcn, "rb")
if not fh then die("cannot open " .. qcn) end
local data = fh:read("*a")
fh:close()
if not data or #data < 512 then die("file too small") end
if data:sub(1, 8) ~= SIG then die("not an OLE2/CFB file (bad signature)") end

---------------------------------------------------------------------------
-- 复合文档头
---------------------------------------------------------------------------
local ssz = 2 ^ u16(data, 31)     -- 扇区大小 (通常 512)
local mssz = 2 ^ u16(data, 33)    -- 迷你扇区大小 (通常 64)
local nfat = u32(data, 45)
local dirstart = u32(data, 49)
local minicut = u32(data, 57)
local minifatstart = u32(data, 61)
local ndifat = u32(data, 73)
local difatstart = u32(data, 69)

local function sec_off(sid) return (sid + 1) * ssz + 1 end

-- DIFAT: 头部 109 项 + 扩展链
local difat = {}
for i = 0, 108 do
	local sid = u32(data, 77 + i * 4)
	if sid ~= FREE and sid ~= ENDC then difat[#difat + 1] = sid end
end
do
	local sid = difatstart
	local guard = 0
	while sid ~= FREE and sid ~= ENDC and guard < ndifat + 16 do
		guard = guard + 1
		local off = sec_off(sid)
		local per = math.floor(ssz / 4) - 1
		for i = 0, per - 1 do
			local v = u32(data, off + i * 4)
			if v ~= FREE and v ~= ENDC then difat[#difat + 1] = v end
		end
		sid = u32(data, off + per * 4)
	end
end

-- FAT
local fat = {}
for i = 1, math.min(nfat, #difat) do
	local off = sec_off(difat[i])
	for j = 0, math.floor(ssz / 4) - 1 do
		fat[#fat + 1] = u32(data, off + j * 4)
	end
end

local function chain(start, tbl)
	local out, seen, s, n = {}, {}, start, 0
	while s < ENDC and not seen[s] and n < 4000000 do
		seen[s] = true
		out[#out + 1] = s
		n = n + 1
		s = tbl[s + 1] or ENDC
	end
	return out
end

local function read_chain(start, size)
	local parts = {}
	for _, sid in ipairs(chain(start, fat)) do
		local o = sec_off(sid)
		parts[#parts + 1] = data:sub(o, o + ssz - 1)
	end
	local out = table.concat(parts)
	if size then out = out:sub(1, size) end
	return out
end

-- 目录
local dirraw = read_chain(dirstart)
local entries = {}
do
	local off = 0
	while off + 128 <= #dirraw do
		local e = dirraw:sub(off + 1, off + 128)
		local nlen = u16(e, 65)
		local name = ""
		if nlen >= 2 and nlen <= 64 then
			local raw = e:sub(1, nlen - 2)
			local t = {}
			for i = 1, #raw, 2 do
				local ch = raw:byte(i)
				if ch and ch ~= 0 then t[#t + 1] = string.char(ch) end
			end
			name = table.concat(t)
		end
		entries[#entries + 1] = {
			name = name,
			otype = e:byte(67),
			left = u32(e, 69),
			right = u32(e, 73),
			child = u32(e, 77),
			start = u32(e, 117),
			size = u32(e, 121),
		}
		off = off + 128
	end
end
if #entries < 1 then die("empty directory") end

-- 迷你流 + miniFAT
local ministream = read_chain(entries[1].start, entries[1].size)
local minifat = {}
do
	local raw = read_chain(minifatstart)
	local i = 1
	while i + 3 <= #raw do
		minifat[#minifat + 1] = u32(raw, i)
		i = i + 4
	end
end

local function read_stream(e)
	if e.size == 0 then return "" end
	if e.size < minicut then
		local parts = {}
		for _, sid in ipairs(chain(e.start, minifat)) do
			local o = sid * mssz + 1
			parts[#parts + 1] = ministream:sub(o, o + mssz - 1)
		end
		return table.concat(parts):sub(1, e.size)
	end
	return read_chain(e.start, e.size)
end

local function find_stream(name)
	for _, e in ipairs(entries) do
		if e.otype == 2 and e.name == name then return e end
	end
	return nil
end

---------------------------------------------------------------------------
-- NV 项
---------------------------------------------------------------------------
local nv_stream = find_stream("NV_ITEM_ARRAY")
if not nv_stream then die("NV_ITEM_ARRAY stream not found") end
local nvraw = read_stream(nv_stream)

os.execute("mkdir -p '" .. outdir .. "'")

local nv_count = 0
local nv_has550, nv_has6828 = false, false
local bandpref = ""
do
	local f = io.open(outdir .. "/nv.txt", "w")
	if not f then die("cannot write nv.txt") end
	local n = math.floor(#nvraw / 136)
	for k = 0, n - 1 do
		local base = k * 136 + 1
		local magic = nvraw:sub(base, base + 3)
		if magic == "\136\0\1\0" then
			local id = u32(nvraw, base + 4)
			local body = nvraw:sub(base + 8, base + 135)
			f:write(id, " ", hex(body), "\n")
			nv_count = nv_count + 1
			if id == 550 then nv_has550 = true end
			if id == 6828 then
				nv_has6828 = true
				bandpref = string.format("%02x", body:byte(1) or 0)
			end
		end
	end
	f:close()
end

---------------------------------------------------------------------------
-- EFS 文件
---------------------------------------------------------------------------
local efs_count, efs_rfnv, efs_skipped = 0, 0, 0
local efs_missing_data = 0

local function walk_children(storage)
	local out, seen = {}, {}
	local stack = { storage.child }
	while #stack > 0 do
		local i = stack[#stack]
		stack[#stack] = nil
		if i ~= FREE and i < #entries and not seen[i] then
			seen[i] = true
			local e = entries[i + 1]
			out[#out + 1] = e
			if e.left ~= FREE then stack[#stack + 1] = e.left end
			if e.right ~= FREE then stack[#stack + 1] = e.right end
		end
	end
	return out
end

local function clean_path(s)
	local p = s
	if p:byte(1) ~= 47 then p = p:sub(9) end -- 跳过 8 字节头
	local z = p:find("\0", 1, true)
	if z then p = p:sub(1, z - 1) end
	return p
end

if want_efs ~= "none" then
	os.execute("mkdir -p '" .. outdir .. "/efs'")
	local dirs, datas = {}, {}
	for _, e in ipairs(entries) do
		if e.otype == 1 and e.name == "EFS_Dir" then
			dirs[#dirs + 1] = e
		elseif e.otype == 1 and e.name == "EFS_Data" then
			datas[#datas + 1] = e
		end
	end
	local lst = io.open(outdir .. "/efs.list", "w")
	if not lst then die("cannot write efs.list") end
	for k = 1, math.min(#dirs, #datas) do
		local paths = {}
		for _, de in ipairs(walk_children(dirs[k])) do
			if de.otype == 2 then paths[de.name] = clean_path(read_stream(de)) end
		end
		for _, de in ipairs(walk_children(datas[k])) do
			if de.otype == 2 then
				local p = paths[de.name]
				if p and p ~= "" then
					local keep = (want_efs == "all") or p:find("^/nv/item_files/rfnv/")
					if keep then
						local content = read_stream(de)
						efs_count = efs_count + 1
						if p:find("^/nv/item_files/rfnv/") then efs_rfnv = efs_rfnv + 1 end
						lst:write(efs_count, "\t", p, "\n")
						local of = io.open(outdir .. "/efs/" .. efs_count, "wb")
						if of then
							of:write(content)
							of:close()
						end
					else
						efs_skipped = efs_skipped + 1
					end
				elseif p then
					efs_missing_data = efs_missing_data + 1
				end
			end
		end
	end
	lst:close()
end

---------------------------------------------------------------------------
-- 元数据（含 QCN 来源：Mobile_Property_Info 里的固件版本 + 生成工具）
---------------------------------------------------------------------------
local origin, tool = "", ""
do
	local mpi = find_stream("Mobile_Property_Info")
	if mpi then
		local raw = read_stream(mpi)
		local strs = {}
		for seg in raw:gmatch("[%w%s%._%(%)%-/:%+]+") do
			seg = seg:gsub("^%s+", ""):gsub("%s+$", "")
			if #seg >= 6 then strs[#strs + 1] = seg end
		end
		origin = strs[1] or ""
		tool = strs[2] or ""
	end
end

do
	local m = io.open(outdir .. "/meta.txt", "w")
	if m then
		m:write("nv_count=", nv_count, "\n")
		m:write("efs_count=", efs_count, "\n")
		m:write("efs_rfnv=", efs_rfnv, "\n")
		m:write("efs_skipped=", efs_skipped, "\n")
		m:write("efs_missing_data=", efs_missing_data, "\n")
		m:write("nv550=", nv_has550 and "1" or "0", "\n")
		m:write("nv6828=", nv_has6828 and "1" or "0", "\n")
		m:write("bandpref=", bandpref, "\n")
		m:write("origin=", shq(origin), "\n")
		m:write("tool=", shq(tool), "\n")
		m:close()
	end
end

print(string.format("nv=%d efs=%d rfnv=%d skipped=%d", nv_count, efs_count, efs_rfnv, efs_skipped))
