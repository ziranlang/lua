-- Run this program unchanged with LuaJIT and the Lua compiler provider.
local parts = {"return ", 42, ", ", -1.25, ", ..."}
local i = 0
local chunk = assert(load(function()
    i = i + 1
    return parts[i], "ignored"
end, "=reader", "t"))
local a, b, c = chunk("tail")
assert(a == 42 and b == -1.25 and c == "tail" and i == 6)
local empty = assert(load(function() return "" end))
assert(select("#", empty()) == 0)
local env = {x = 13}
local scoped = assert(load("return x", "=scope", "t", env))
assert(scoped() == 13)
env.x = 21
assert(scoped() == 21)
local bad, why = loadstring("return 4", "=text", "b")
assert(bad == nil and why == "attempt to load chunk with wrong mode")
local broken, message = loadstring("return )", "=broken")
assert(broken == nil and message:find("broken:1:", 1, true))
assert(loadstring("return 6 * 7")() == 42 and chunk() == 42)
print("Lua reader and saved closure checks passed")
