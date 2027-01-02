-- Exercise runtime byte keys across collisions, growth and deleted slots.
local function read(t, text)
    return t[string.sub(text, 2, -2)]
end
local codes, parts = {}, {}
for i = 0, 255 do
    local key = string.format('%02x', i)
    codes[key] = i
    parts[i + 1] = '[' .. key .. ']'
end
local sum = 0
for i = 1, #parts do
    sum = sum + read(codes, parts[i])
end
assert(sum == 32640)
local calls = 0
setmetatable(codes, {__index = function(t, k)
    assert(t == codes)
    calls = calls + 1
    return k, 'ignored'
end})
for i = 1, #parts, 2 do codes[string.sub(parts[i], 2, -2)] = nil end
for i = 1, #parts, 2 do
    local missing, extra = read(codes, parts[i])
    assert(missing == string.format('%02x', i - 1) and extra == nil)
    assert(read(codes, parts[i + 1]) == i)
end
assert(calls == 128)
local child = setmetatable({}, {__index = codes})
for _, key in ipairs({'', '\0', 'a\0b', '\255', string.rep('a', 65)}) do
    codes[key] = false
    assert(read(child, '[' .. key .. ']') == false)
end
assert(calls == 128)
print('byte key reads passed')
