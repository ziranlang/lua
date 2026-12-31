-- A present element wins even when the table has a metatable. Missing
-- elements must still reach __index with the original key and receiver.
local function read(t, k) return t[k] end
local list = {false, 12, 0, 'last'}
local calls = 0
setmetatable(list, {__index = function(self, key)
    assert(self == list)
    calls = calls + 1
    return key, 'discarded'
end})
assert(read(list, 1) == false and read(list, 3) == 0 and read(list, 4) == 'last')
assert(calls == 0)
list[2] = nil
local missing, extra = read(list, 2)
assert(missing == 2 and extra == nil and calls == 1)
list[2] = 42
assert(read(list, 2) == 42 and calls == 1)
for _, key in ipairs({0, -1, 1.5, 1000001, math.huge, -math.huge, '2', false, {}}) do
    assert(read(list, key) == key)
    list[key] = 'stored'
    assert(read(list, key) == 'stored')
end
assert(calls == 10 and read(list, 2) == 42)
local redirected = setmetatable({}, {__index = list})
assert(read(redirected, 2) == 42 and read(redirected, 0) == 'stored')
assert(read(redirected, 5) == 5 and calls == 11)
local cycle = {}
setmetatable(cycle, {__index = cycle})
assert(not pcall(read, cycle, 1))
print('array reads passed')
