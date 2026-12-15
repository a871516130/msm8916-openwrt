-- nv-cmp.lua - 判断 diag_nv write 报的 "VERIFY: MISMATCH" 是不是真的不一致
--
-- 背景：diag_nv 走 SMD DIAG 通道，线路对 NV 载荷做 PPP/HDLC 式转义
--   (0x7d -> 7d 5d, 0x7e -> 7d 5e)，
-- 而且部分项的读回会在数据前多一个 1 字节头（长度/类型）。modem 实际
-- 存的是原始值，所以 diag_nv 自带 VERIFY 会把这类项全部误判为 MISMATCH。
-- 典型受害者是射频校准表（信道号里常有 0x7e）。
--
-- 用法: lua nv-cmp.lua <期望hex> <读回hex>
--   退出码 0 = 数据一致（允许转义、1 字节头、尾部因转义膨胀被截断）
--   退出码 1 = 真的不一致
--   退出码 2 = 参数错误

local function unhex(s)
	s = (s or ""):gsub("%s+", "")
	if #s % 2 ~= 0 then return nil end
	local t = {}
	for i = 1, #s, 2 do
		local b = tonumber(s:sub(i, i + 1), 16)
		if not b then return nil end
		t[#t + 1] = string.char(b)
	end
	return table.concat(t)
end

-- 反转义：0x7d 后跟的字节 XOR 0x20（Lua 5.1 没有 bit 库，按 bit5 加减）
local function unescape(s)
	local out, i = {}, 1
	while i <= #s do
		local b = s:byte(i)
		if b == 0x7d and i < #s then
			local e = s:byte(i + 1)
			if e % 64 >= 32 then e = e - 0x20 else e = e + 0x20 end
			out[#out + 1] = string.char(e)
			i = i + 2
		else
			out[#out + 1] = string.char(b)
			i = i + 1
		end
	end
	return table.concat(out)
end

local function same(a, b, n)
	for i = 1, n do
		if a:byte(i) ~= b:byte(i) then return false end
	end
	return true
end

local want = unhex(arg[1])
local got = unhex(arg[2])
if not want or not got or #want == 0 or #got == 0 then
	os.exit(2)
end
got = unescape(got)

if got == want then
	os.exit(0)
end
-- 转义膨胀：128 字节的项发出去变 129，modem 只收前 128 → 尾部少 1 字节
if #got < #want and same(got, want, #got) then
	os.exit(0)
end
-- 读回多一个 1 字节头
if #got == #want and same(got:sub(2), want, #want - 1) then
	os.exit(0)
end
os.exit(1)
