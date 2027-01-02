-- Explicit bounds are inclusive. Raw reads preserve holes and trailing nils.
local source = {11, false, 33, 44, 55}
source[3], source[5] = nil, nil
source[0], source[9] = 'zero', 'nine'
setmetatable(source, {__index = function() error('unexpected __index') end})
local function check(...)
    assert(select('#', ...) == 4)
    local a, b, c, d = ...
    assert(a == false and b == nil and c == 44 and d == nil)
end
check(unpack(source, 2, 5))
check(unpack(source, '2', 5.9))
assert(select('#', unpack(source, 4, 3)) == 0)
assert(select('#', unpack(source, 3, 3)) == 1)
assert(unpack(source, 0, 1) == 'zero')
local a, b, c = unpack(source, 7, 9)
assert(a == nil and b == nil and c == 'nine')
local layer = {}
for i = 1, 239 do layer[i] = i end
local copy = {unpack(layer, 1, 239)}
layer[1], copy[239] = 0, 0
assert(#copy == 239 and copy[1] == 1 and layer[239] == 239)
for i = 240, 7998 do layer[i] = i end
assert(not pcall(unpack, layer, 1, 7998))
print('unpack ranges passed')
